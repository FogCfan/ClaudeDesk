#pragma once
// Passerelle locale : un petit serveur HTTP sur 127.0.0.1 qui se fait passer pour l'API Anthropic auprès de Claude
// Code (ANTHROPIC_BASE_URL) et envoie chaque requête au compte choisi — traduite (OpenAI) ou relayée (Anthropic).
//
// Chaque conversation reçoit une ROUTE : une liste ordonnée de comptes (le premier, puis les secours). À chaque
// requête, la passerelle prend le premier compte disponible (débit par minute, quotas du jour, budget, pause après un
// refus, requêtes simultanées) ; un refus de l'amont (429, 5xx, réseau) avant tout envoi à Claude Code fait passer au
// suivant. Quand aucun ne peut répondre : courte attente si un compte se libère bientôt, sinon une erreur marquée
// « [ClaudeDesk] » que l'application reconnaît pour renvoyer le message sur Claude.
//
// Sécurité : écoute sur 127.0.0.1 seulement, jeton secret tiré au lancement (ANTHROPIC_AUTH_TOKEN des enfants) exigé
// sur chaque requête ; les clés des comptes ne quittent jamais ClaudeDesk vers Claude Code.
#include <atomic>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "providers/Accounts.h"
#include "providers/Ledger.h"
#include "providers/Upstream.h"

namespace prov {

inline constexpr const char* kGatewayMarker = "[ClaudeDesk]";

struct RouteSpec {
    std::vector<std::string> accounts;  // ordre de préférence
    int tierHint = TierSonnet;          // niveau si le nom de modèle ne le dit pas
    std::string label;                  // « Agent 02 Build », pour le journal
};

struct GatewayEvent {
    int64_t time = 0;
    std::string route, account, label, model;
    int status = 0;
    bool ok = true;
    bool failover = false;  // ce compte a échoué, la requête est passée au suivant
    std::string message;
    long long inputTokens = 0, outputTokens = 0;
    double seconds = 0;
};

class Gateway {
public:
    explicit Gateway(Ledger& ledger);
    ~Gateway();
    Gateway(const Gateway&) = delete;
    Gateway& operator=(const Gateway&) = delete;

    bool start(int port, std::string* error = nullptr);  // 0 = port libre
    void stop();
    bool running() const { return running_.load(); }
    int port() const { return port_; }
    const std::string& secret() const { return secret_; }
    std::string baseUrl() const;                          // http://127.0.0.1:<port>
    std::string routeUrl(const std::string& routeId) const;  // http://127.0.0.1:<port>/r/<id>

    // Comptes et clés (copiés : les threads de connexion n'accèdent jamais aux réglages de l'application).
    void setAccounts(const std::vector<Account>& accounts, const std::map<std::string, std::string>& keys);
    void setReserve(double r) { reserve_.store(r); }
    void setMaxQueueWait(int seconds) { maxQueueWait_.store(seconds); }
    void setUpstream(UpstreamFn fn);  // tests : faux amont

    std::string addRoute(const RouteSpec& spec);  // renvoie l'id (aléatoire, dans l'URL)
    void updateRoute(const std::string& id, const RouteSpec& spec);
    void removeRoute(const std::string& id);
    bool hasRoute(const std::string& id) const;
    std::string currentAccount(const std::string& routeId) const;  // dernier compte qui a répondu ("" = aucun)

    std::vector<GatewayEvent> drainEvents();
    int activeRequests() const { return active_.load(); }

    // Outils de l'interface (bloquants : à lancer dans un thread). Liste des modèles du fournisseur (GET /models).
    static std::vector<std::string> listModels(const Account& a, const std::string& key, std::string& error,
                                               const UpstreamFn& fetch = {});
    // Petite requête de test (« Réponds OK ») : renvoie le texte reçu, ou "" avec `error`.
    static std::string probe(const Account& a, const std::string& key, const std::string& model, std::string& error,
                             double& seconds, const UpstreamFn& fetch = {});

private:
    struct Route {
        RouteSpec spec;
        std::string current;     // dernier compte qui a répondu
        int stickyIndex = -1;    // secours retenu après un échec du premier
        int64_t stickyUntil = 0;
    };
    struct Conn;
    void acceptLoop();
    void handle(std::intptr_t sock);
    void serveMessages(Conn& c, const std::string& routeId, const std::string& directAccount, bool countTokens);
    bool tryAccount(Conn& c, const Account& a, const std::string& key, const nlohmann::json& req, int tier,
                    const std::string& routeId, const std::string& label, std::string& failReason, int& failStatus,
                    bool& clientTouched);
    void pushEvent(GatewayEvent e);

    Ledger& ledger_;
    std::atomic<bool> running_{false}, stopping_{false};
    std::atomic<int> active_{0};
    std::atomic<double> reserve_{0.10};
    std::atomic<int> maxQueueWait_{45};
    int port_ = 0;
    std::string secret_;
    std::intptr_t listen_ = -1;
    std::thread acceptThread_;

    mutable std::mutex mutex_;  // comptes, clés, routes, amont
    std::map<std::string, Account> accounts_;
    std::map<std::string, std::string> keys_;
    std::map<std::string, Route> routes_;
    UpstreamFn upstream_;

    std::mutex eventsMutex_;
    std::deque<GatewayEvent> events_;
};

// Requête vers l'amont pour un compte (URL, en-têtes d'authentification) : partagé par la passerelle et les outils.
UpstreamRequest upstreamRequestFor(const Account& a, const std::string& key, const std::string& body, bool chat);

}  // namespace prov
