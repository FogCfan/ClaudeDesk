#pragma once
// Client HTTP(S) de la passerelle vers les fournisseurs (amont). Windows : WinHTTP (Upstream_win.cpp) ; ailleurs :
// libcurl (Upstream_curl.cpp). Bloquant : la passerelle l'appelle depuis le thread de la connexion.
#include <atomic>
#include <functional>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace prov {

struct UpstreamRequest {
    std::string method = "POST";
    std::string url;
    std::vector<std::pair<std::string, std::string>> headers;
    std::string body;
    int connectTimeoutMs = 15000;
    int idleTimeoutMs = 300000;  // silence maximal entre deux paquets reçus (un modèle lent réfléchit longtemps)
    const std::atomic<bool>* cancel = nullptr;
};

struct UpstreamResult {
    int status = 0;                              // 0 = pas de réponse (error dit pourquoi)
    std::map<std::string, std::string> headers;  // noms en minuscules
    std::string body;                            // corps complet si pas de onData, ou si status hors 2xx
    std::string error;
    bool aborted = false;                        // onData a demandé l'arrêt, ou annulation
    std::string header(const std::string& lowerName) const {
        auto it = headers.find(lowerName);
        return it == headers.end() ? std::string() : it->second;
    }
};

// `onData` (facultatif) reçoit le corps au fil de l'eau quand la réponse est 2xx ; renvoyer false arrête la lecture.
UpstreamResult upstreamFetch(const UpstreamRequest& req, const std::function<bool(const char*, size_t)>& onData = {});

// Remplaçable dans les tests (faux amont).
using UpstreamFn = std::function<UpstreamResult(const UpstreamRequest&, const std::function<bool(const char*, size_t)>&)>;

// Délai demandé par un refus (en-tête retry-after : secondes ou date HTTP) ; 0 si absent.
int retryAfterSeconds(const UpstreamResult& r);

}  // namespace prov
