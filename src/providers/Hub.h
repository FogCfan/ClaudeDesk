#pragma once
// Assemblage des comptes pour l'application : carnet de comptes et d'abonnements, clés chiffrées, journal d'usage,
// passerelle locale, routeur, usage des comptes Claude supplémentaires, journal des décisions.
//
// L'application ne parle qu'au Hub : `route()` décide d'un compte, `environmentFor()` donne l'environnement du
// processus `claude` correspondant (passerelle, jeton d'un autre abonnement, clé API…), `tick()` relève les
// événements de la passerelle et enregistre ce qui a changé.
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "claude/ChildEnv.h"
#include "claude/UsageTracker.h"
#include "providers/Accounts.h"
#include "providers/Gateway.h"
#include "providers/Ledger.h"
#include "providers/Router.h"

namespace prov {

struct DecisionLog {
    int64_t time = 0;
    std::string who;      // « Agent 02 Build », « Récap : … », « conversation »
    std::string account;  // compte choisi
    std::string text;     // motif
    bool economized = false;
    bool error = false;
};

// Test d'un compte ou liste de ses modèles, lancé en arrière-plan depuis l'interface.
struct ProbeState {
    bool running = false, done = false, ok = false;
    std::string text, error;
    double seconds = 0;
    std::vector<std::string> models;
    int64_t at = 0;
};

class Hub {
public:
    Hub();
    ~Hub();

    // `defaultUsage` : l'usage du compte Claude par défaut (celui que l'application mesurait déjà).
    void init(const std::string& dataDir, claude::UsageTracker* defaultUsage);
    void shutdown();

    AccountBook& book() { return book_; }
    const AccountBook& book() const { return book_; }
    Ledger& ledger() { return ledger_; }
    const Ledger& ledger() const { return ledger_; }
    Gateway& gateway() { return *gateway_; }
    Router& router() { return router_; }

    // Le carnet a changé (interface) : enregistrement différé, passerelle mise à jour.
    void changed();
    void tick(int64_t now);
    void saveNow();

    // Clés et jetons (chiffrés sur disque). Chaîne vide = supprimer.
    bool setKey(const std::string& accountId, const std::string& key, std::string* error = nullptr);
    std::string key(const std::string& accountId) const;
    bool hasKey(const std::string& accountId) const;
    std::string maskedKey(const std::string& accountId) const;
    bool usable(const Account& a) const;  // activé, clé présente si nécessaire
    std::string unusableReason(const Account& a) const;

    // Routage.
    RouteDecision route(const RouteRequest& req, int64_t now);
    std::vector<ClaudeAccountState> claudeStates(int64_t now) const;
    // Environnement du processus `claude` pour cette décision. `routeKey` : clé stable de l'appelant (conversation) —
    // sa route de passerelle est créée puis mise à jour. `error` : passerelle impossible à démarrer…
    std::vector<claude::EnvOverride> environmentFor(const RouteDecision& d, const std::string& routeKey,
                                                    const std::string& label, std::string* error = nullptr);
    void releaseRoute(const std::string& routeKey);
    // Décision pour un compte précis (choix manuel d'une conversation) : la chaîne réduite à ce compte.
    RouteDecision decisionFor(const std::string& accountId) const;
    std::string accountName(const std::string& accountId) const;
    std::string servingAccount(const std::string& routeKey) const;  // dernier compte qui a répondu sur cette route

    // Usage d'un compte Claude (le compte par défaut = l'usage de l'application).
    claude::UsageTracker* claudeUsage(const std::string& accountId);
    const claude::UsageTracker* claudeUsage(const std::string& accountId) const;
    void recordClaudeTurn(const std::string& accountId, double costUsd, long long in, long long out, bool apiBilling,
                          int64_t now, const std::string& model);

    // Journal des décisions et des événements de la passerelle (les plus récents en tête).
    void logDecision(const std::string& who, const RouteDecision& d, int64_t now);
    void logError(const std::string& who, const std::string& text, int64_t now);
    const std::deque<DecisionLog>& decisions() const { return decisions_; }
    const std::deque<GatewayEvent>& events() const { return events_; }
    // Bascule sur Claude d'une conversation dont la passerelle n'a trouvé aucun compte : compteur pour l'interface.
    int fallbacks() const { return fallbacks_; }
    void noteFallback() { ++fallbacks_; }

    // Outils de l'interface (threads détachés ; l'état se lit à chaque image).
    void startProbe(const std::string& accountId, const std::string& model);
    void startModelList(const std::string& accountId);
    ProbeState probeState(const std::string& accountId) const;
    ProbeState modelListState(const std::string& accountId) const;

    // Économie et dépenses du mois (tous comptes).
    double savedThisMonth(int64_t now) const;
    double spentThisMonth(int64_t now) const;

    const std::string& dataDir() const { return dataDir_; }
    std::string keyPath(const std::string& accountId) const;

private:
    void syncGateway();
    bool ensureGateway(std::string* error);

    std::string dataDir_, bookPath_, ledgerPath_;
    AccountBook book_;
    Ledger ledger_;
    std::unique_ptr<Gateway> gateway_;
    Router router_;
    claude::UsageTracker* defaultUsage_ = nullptr;
    std::map<std::string, claude::UsageTracker> claudeUsage_;
    std::map<std::string, std::string> keys_;
    std::map<std::string, std::string> routes_;  // clé de l'appelant → id de route de la passerelle
    std::deque<DecisionLog> decisions_;
    std::deque<GatewayEvent> events_;
    bool bookDirty_ = false;
    int64_t lastSave_ = 0;
    int fallbacks_ = 0;

    struct Shared {
        std::mutex mutex;
        std::map<std::string, ProbeState> probes, models;
    };
    std::shared_ptr<Shared> shared_;
};

}  // namespace prov
