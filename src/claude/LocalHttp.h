#pragma once
// Client HTTP/1.1 minimal pour parler au serveur local (llama-server) des modes d'économie.
//
// Volontairement restreint : http seulement (pas de TLS), et UNIQUEMENT vers 127.0.0.1 / localhost — toute autre
// adresse est refusée avant la moindre connexion. Une requête bloque son thread ; HttpTransport les exécute dans
// des threads et l'appelant relève les réponses avec poll() (boucle de l'interface, moteur pas à pas).
#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace claude {

struct HttpResponse {
    int status = 0;        // code HTTP (0 = pas de réponse)
    std::string body;
    std::string error;     // vide si une réponse HTTP complète a été reçue
    double seconds = 0;    // durée de la requête
    bool ok() const { return error.empty() && status >= 200 && status < 300; }
};

struct LocalUrl {
    std::string host;  // "127.0.0.1" ou "localhost"
    int port = 80;
    std::string path = "/";
};

// Analyse « http://127.0.0.1:8080/chemin ». Refuse https, les identifiants, et tout hôte autre que la boucle locale.
bool parseLocalUrl(const std::string& url, LocalUrl& out, std::string* error = nullptr);
// Concatène une URL de base (« http://127.0.0.1:8080 ») et un chemin (« /v1/chat/completions »).
std::string joinUrl(const std::string& base, const std::string& path);

// Requête bloquante. `timeoutMs` : durée maximale totale (connexion + envoi + réception). `cancelFlag` (optionnel) :
// mis à vrai par un autre thread pour abandonner (« Annulé »).
HttpResponse httpRequest(const std::string& method, const std::string& url, const std::string& body, int timeoutMs,
                         const std::atomic<bool>* cancelFlag = nullptr);

// Exécution asynchrone, remplaçable par un faux dans les tests.
class HttpTransport {
public:
    virtual ~HttpTransport() = default;
    // Lance une requête ; renvoie son identifiant (> 0).
    virtual int start(const std::string& method, const std::string& url, const std::string& body, int timeoutMs) = 0;
    // Vrai (une seule fois) quand la requête `id` est finie : `out` reçoit la réponse.
    virtual bool poll(int id, HttpResponse& out) = 0;
    virtual void cancel(int id) = 0;
};

// Un thread par requête (le serveur local n'en traite de toute façon qu'une ou deux à la fois).
class ThreadHttpTransport : public HttpTransport {
public:
    ~ThreadHttpTransport() override;
    int start(const std::string& method, const std::string& url, const std::string& body, int timeoutMs) override;
    bool poll(int id, HttpResponse& out) override;
    void cancel(int id) override;

private:
    struct Call {
        std::thread thread;
        std::atomic<bool> cancel{false};
        std::atomic<bool> done{false};
        HttpResponse response;
    };
    std::mutex mutex_;
    std::map<int, std::unique_ptr<Call>> calls_;
    int next_ = 1;
};

}  // namespace claude
