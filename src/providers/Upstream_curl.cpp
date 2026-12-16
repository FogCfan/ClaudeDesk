// Client amont hors Windows : libcurl (fourni par macOS et les distributions Linux).
#include "providers/Upstream.h"

#include <curl/curl.h>

#include <algorithm>
#include <mutex>

#include "util/Strings.h"

namespace prov {

namespace {

void ensureCurl() {
    static std::once_flag once;
    std::call_once(once, [] { curl_global_init(CURL_GLOBAL_DEFAULT); });
}

struct Ctx {
    const UpstreamRequest* req = nullptr;
    const std::function<bool(const char*, size_t)>* onData = nullptr;
    UpstreamResult* res = nullptr;
    CURL* curl = nullptr;
    bool statusKnown = false;
};

size_t onHeader(char* buffer, size_t size, size_t n, void* user) {
    Ctx* c = static_cast<Ctx*>(user);
    std::string line(buffer, size * n);
    if (util::startsWith(line, "HTTP/")) {  // nouvelle réponse (100 Continue, redirection…) : on repart à zéro
        c->res->headers.clear();
        return size * n;
    }
    size_t colon = line.find(':');
    if (colon != std::string::npos)
        c->res->headers[util::toLower(util::trim(line.substr(0, colon)))] = util::trim(line.substr(colon + 1));
    return size * n;
}

size_t onBody(char* ptr, size_t size, size_t n, void* user) {
    Ctx* c = static_cast<Ctx*>(user);
    size_t len = size * n;
    if (!c->statusKnown) {
        long code = 0;
        curl_easy_getinfo(c->curl, CURLINFO_RESPONSE_CODE, &code);
        c->res->status = (int)code;
        c->statusKnown = true;
    }
    if (c->req->cancel && c->req->cancel->load()) {
        c->res->aborted = true;
        return 0;
    }
    bool stream = *c->onData && c->res->status >= 200 && c->res->status < 300;
    if (stream) {
        if (!(*c->onData)(ptr, len)) {
            c->res->aborted = true;
            return 0;
        }
    } else {
        c->res->body.append(ptr, len);
        if (c->res->body.size() > 64u * 1024 * 1024) return 0;
    }
    return len;
}

}  // namespace

UpstreamResult upstreamFetch(const UpstreamRequest& req, const std::function<bool(const char*, size_t)>& onData) {
    ensureCurl();
    UpstreamResult res;
    CURL* curl = curl_easy_init();
    if (!curl) {
        res.error = "libcurl indisponible";
        return res;
    }
    Ctx ctx{&req, &onData, &res, curl};
    curl_slist* hdrs = nullptr;
    for (auto& [k, v] : req.headers) hdrs = curl_slist_append(hdrs, (k + ": " + v).c_str());
    hdrs = curl_slist_append(hdrs, "Expect:");  // pas de « 100 Continue » sur les gros corps
    curl_easy_setopt(curl, CURLOPT_URL, req.url.c_str());
    curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, req.method.c_str());
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, hdrs);
    if (!req.body.empty() || req.method == "POST") {
        curl_easy_setopt(curl, CURLOPT_POSTFIELDS, req.body.data());
        curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE_LARGE, (curl_off_t)req.body.size());
    }
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, (long)req.connectTimeoutMs);
    // Délai d'inactivité : moins de 1 octet/s pendant idleTimeoutMs → abandon.
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 1L);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, (long)std::max(1, req.idleTimeoutMs / 1000));
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, onHeader);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, &ctx);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, onBody);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &ctx);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "ClaudeDesk");
    CURLcode rc = curl_easy_perform(curl);
    long code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code);
    if (code > 0) res.status = (int)code;
    if (rc != CURLE_OK && !res.aborted) res.error = curl_easy_strerror(rc);
    if (res.aborted && req.cancel && req.cancel->load()) res.error = "annulé";
    curl_slist_free_all(hdrs);
    curl_easy_cleanup(curl);
    return res;
}

}  // namespace prov
