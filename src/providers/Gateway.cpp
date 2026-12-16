#include "providers/Gateway.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <random>
#include <set>

#include "providers/Translate.h"
#include "util/Strings.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

using nlohmann::json;

namespace prov {

namespace {

#ifdef _WIN32
using sock_t = SOCKET;
const sock_t kBad = INVALID_SOCKET;
void closeSock(sock_t s) { closesocket(s); }
int pollRead(sock_t s, int ms) {
    WSAPOLLFD p{};
    p.fd = s;
    p.events = POLLRDNORM;
    int r = WSAPoll(&p, 1, ms);
    return r <= 0 ? r : 1;
}
bool ensureSockets() {
    static bool ok = [] {
        WSADATA d;
        return WSAStartup(MAKEWORD(2, 2), &d) == 0;
    }();
    return ok;
}
void setTimeouts(sock_t s, int ms) {
    DWORD t = (DWORD)ms;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char*)&t, sizeof t);
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (const char*)&t, sizeof t);
}
#else
using sock_t = int;
const sock_t kBad = -1;
void closeSock(sock_t s) { ::close(s); }
int pollRead(sock_t s, int ms) {
    pollfd p{};
    p.fd = s;
    p.events = POLLIN;
    int r = ::poll(&p, 1, ms);
    return r <= 0 ? r : 1;
}
bool ensureSockets() { return true; }
void setTimeouts(sock_t s, int ms) {
    timeval tv{ms / 1000, (ms % 1000) * 1000};
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
}
#endif

std::string randomHex(size_t n) {
    std::random_device rd;
    std::mt19937_64 rng(((uint64_t)rd() << 32) ^ rd() ^ (uint64_t)std::chrono::steady_clock::now().time_since_epoch().count());
    static const char* hex = "0123456789abcdef";
    std::string s;
    for (size_t i = 0; i < n; ++i) s.push_back(hex[rng() % 16]);
    return s;
}

const char* reasonPhrase(int status) {
    switch (status) {
        case 200: return "OK";
        case 400: return "Bad Request";
        case 401: return "Unauthorized";
        case 404: return "Not Found";
        case 405: return "Method Not Allowed";
        case 413: return "Payload Too Large";
        case 429: return "Too Many Requests";
        case 500: return "Internal Server Error";
        case 502: return "Bad Gateway";
        case 503: return "Service Unavailable";
        default: return "Status";
    }
}

int64_t nowS() { return util::nowUnix(); }

}  // namespace

int retryAfterSeconds(const UpstreamResult& r) {
    std::string v = util::trim(r.header("retry-after"));
    if (v.empty()) return 0;
    bool digits = std::all_of(v.begin(), v.end(), [](char c) { return std::isdigit((unsigned char)c) || c == '.'; });
    if (digits) return std::max(1, (int)std::atof(v.c_str()));
    return 60;  // date HTTP : on se contente d'une minute
}

UpstreamRequest upstreamRequestFor(const Account& a, const std::string& key, const std::string& body, bool chat) {
    UpstreamRequest r;
    std::string base = a.effectiveBaseUrl();
    bool openai = a.apiFormat() == ApiFormat::OpenAI;
    r.url = base + (openai ? (chat ? "/chat/completions" : "/models") : (chat ? "/v1/messages" : "/v1/models"));
    r.method = chat ? "POST" : "GET";
    r.body = body;
    if (chat) r.headers.push_back({"Content-Type", "application/json"});
    if (openai) {
        if (!key.empty()) r.headers.push_back({"Authorization", "Bearer " + key});
        if (a.provider == "openrouter") r.headers.push_back({"X-Title", "ClaudeDesk"});
    } else {
        if (!key.empty()) {
            r.headers.push_back({"x-api-key", key});
            r.headers.push_back({"Authorization", "Bearer " + key});
        }
        r.headers.push_back({"anthropic-version", "2023-06-01"});
    }
    if (a.isLocal()) r.idleTimeoutMs = 900000;  // modèle local : longues réflexions sans sortie
    return r;
}

// --- Connexion ----------------------------------------------------------------------------------------------------

struct Gateway::Conn {
    sock_t sock = kBad;
    std::string method, path, query;
    std::map<std::string, std::string> headers;
    std::string body;
    bool headersSent = false;
    bool clientGone = false;
    std::atomic<bool> cancel{false};

    bool writeAll(const std::string& data) {
        if (clientGone) return false;
        size_t off = 0;
        while (off < data.size()) {
            int n = ::send(sock, data.data() + off, (int)std::min<size_t>(data.size() - off, 1 << 20), 0);
            if (n <= 0) {
                clientGone = true;
                cancel = true;
                return false;
            }
            off += (size_t)n;
        }
        return true;
    }
    void sendStreamHeaders() {
        if (headersSent) return;
        headersSent = true;
        writeAll("HTTP/1.1 200 OK\r\nContent-Type: text/event-stream; charset=utf-8\r\nCache-Control: no-cache\r\n"
                 "Connection: close\r\n\r\n");
    }
    void respond(int status, const std::string& body, const std::string& type = "application/json",
                 const std::string& extraHeaders = {}) {
        if (headersSent) return;
        headersSent = true;
        std::string h = "HTTP/1.1 " + std::to_string(status) + " " + reasonPhrase(status) + "\r\nContent-Type: " + type +
                        "\r\nContent-Length: " + std::to_string(body.size()) + "\r\nConnection: close\r\n" + extraHeaders +
                        "\r\n";
        writeAll(h + body);
    }
};

Gateway::Gateway(Ledger& ledger) : ledger_(ledger), upstream_(upstreamFetch) {}

Gateway::~Gateway() { stop(); }

std::string Gateway::baseUrl() const { return "http://127.0.0.1:" + std::to_string(port_); }
std::string Gateway::routeUrl(const std::string& routeId) const { return baseUrl() + "/r/" + routeId; }

bool Gateway::start(int port, std::string* error) {
    if (running_) return true;
    if (!ensureSockets()) {
        if (error) *error = "sockets indisponibles";
        return false;
    }
    sock_t s = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == kBad) {
        if (error) *error = "socket impossible";
        return false;
    }
#ifndef _WIN32
    int yes = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes);
#endif
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);  // jamais exposée au réseau
    if (::bind(s, (sockaddr*)&addr, sizeof addr) != 0 || ::listen(s, 64) != 0) {
        closeSock(s);
        if (error) *error = "port " + std::to_string(port) + " indisponible";
        return false;
    }
    socklen_t len = sizeof addr;
    ::getsockname(s, (sockaddr*)&addr, &len);
    port_ = ntohs(addr.sin_port);
    listen_ = (std::intptr_t)s;
    secret_ = "cdk-" + randomHex(40);
    stopping_ = false;
    running_ = true;
    acceptThread_ = std::thread([this] { acceptLoop(); });
    return true;
}

void Gateway::stop() {
    if (!running_) return;
    stopping_ = true;
    if (acceptThread_.joinable()) acceptThread_.join();
    closeSock((sock_t)listen_);
    listen_ = -1;
    // Connexions en cours : elles voient stopping_ et s'arrêtent (attente bornée).
    for (int i = 0; i < 50 && active_.load() > 0; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(40));
    running_ = false;
}

void Gateway::acceptLoop() {
    sock_t ls = (sock_t)listen_;
    while (!stopping_) {
        if (pollRead(ls, 200) <= 0) continue;
        sock_t c = ::accept(ls, nullptr, nullptr);
        if (c == kBad) continue;
        ++active_;
        std::thread([this, c] {
            handle((std::intptr_t)c);
            closeSock(c);
            --active_;
        }).detach();
    }
}

void Gateway::setAccounts(const std::vector<Account>& accounts, const std::map<std::string, std::string>& keys) {
    std::lock_guard lock(mutex_);
    accounts_.clear();
    for (const Account& a : accounts) accounts_[a.id] = a;
    keys_ = keys;
}

void Gateway::setUpstream(UpstreamFn fn) {
    std::lock_guard lock(mutex_);
    upstream_ = fn ? std::move(fn) : UpstreamFn(upstreamFetch);
}

std::string Gateway::addRoute(const RouteSpec& spec) {
    std::lock_guard lock(mutex_);
    std::string id = randomHex(16);
    routes_[id].spec = spec;
    return id;
}

void Gateway::updateRoute(const std::string& id, const RouteSpec& spec) {
    std::lock_guard lock(mutex_);
    Route& r = routes_[id];
    if (r.spec.accounts != spec.accounts) {
        r.stickyIndex = -1;
        r.stickyUntil = 0;
    }
    r.spec = spec;
}

void Gateway::removeRoute(const std::string& id) {
    std::lock_guard lock(mutex_);
    routes_.erase(id);
}

bool Gateway::hasRoute(const std::string& id) const {
    std::lock_guard lock(mutex_);
    return routes_.count(id) > 0;
}

std::string Gateway::currentAccount(const std::string& routeId) const {
    std::lock_guard lock(mutex_);
    auto it = routes_.find(routeId);
    return it == routes_.end() ? std::string() : it->second.current;
}

std::vector<GatewayEvent> Gateway::drainEvents() {
    std::lock_guard lock(eventsMutex_);
    std::vector<GatewayEvent> out(events_.begin(), events_.end());
    events_.clear();
    return out;
}

void Gateway::pushEvent(GatewayEvent e) {
    std::lock_guard lock(eventsMutex_);
    events_.push_back(std::move(e));
    while (events_.size() > 2000) events_.pop_front();
}

// --- Requête HTTP -------------------------------------------------------------------------------------------------

void Gateway::handle(std::intptr_t sockv) {
    Conn c;
    c.sock = (sock_t)sockv;
    setTimeouts(c.sock, 60000);
    std::string buf;
    char tmp[16384];
    size_t headerEnd = std::string::npos;
    while (headerEnd == std::string::npos) {
        int n = ::recv(c.sock, tmp, sizeof tmp, 0);
        if (n <= 0) return;
        buf.append(tmp, (size_t)n);
        headerEnd = buf.find("\r\n\r\n");
        if (buf.size() > 1 << 20 && headerEnd == std::string::npos) return;
    }
    std::vector<std::string> lines = util::split(buf.substr(0, headerEnd), '\n');
    if (lines.empty()) return;
    {
        std::string first = util::trim(lines[0]);
        std::vector<std::string> parts = util::split(first, ' ');
        if (parts.size() < 2) return;
        c.method = parts[0];
        c.path = parts[1];
        size_t q = c.path.find('?');
        if (q != std::string::npos) {
            c.query = c.path.substr(q + 1);
            c.path.resize(q);
        }
    }
    for (size_t i = 1; i < lines.size(); ++i) {
        std::string l = lines[i];
        if (!l.empty() && l.back() == '\r') l.pop_back();
        size_t colon = l.find(':');
        if (colon == std::string::npos) continue;
        c.headers[util::toLower(util::trim(l.substr(0, colon)))] = util::trim(l.substr(colon + 1));
    }
    size_t want = 0;
    if (auto it = c.headers.find("content-length"); it != c.headers.end()) want = (size_t)std::atoll(it->second.c_str());
    if (want > 64u * 1024 * 1024) {
        c.respond(413, anthropicError(413, "requête trop grande").dump());
        return;
    }
    if (auto it = c.headers.find("transfer-encoding"); it != c.headers.end() && util::containsInsensitive(it->second, "chunked")) {
        c.respond(411, anthropicError(400, "corps « chunked » non pris en charge").dump());
        return;
    }
    c.body = buf.substr(headerEnd + 4);
    while (c.body.size() < want) {
        int n = ::recv(c.sock, tmp, sizeof tmp, 0);
        if (n <= 0) return;
        c.body.append(tmp, (size_t)n);
    }
    if (c.body.size() > want) c.body.resize(want);

    // Racine : sonde de vie (aucune donnée).
    if (c.path == "/" || c.path == "/health") {
        c.respond(200, "{\"ok\":true,\"service\":\"ClaudeDesk\"}");
        return;
    }
    // Authentification : le jeton secret de ce lancement.
    std::string token;
    if (auto it = c.headers.find("x-api-key"); it != c.headers.end()) token = it->second;
    if (auto it = c.headers.find("authorization"); it != c.headers.end() && util::startsWith(util::toLower(it->second), "bearer "))
        token = util::trim(it->second.substr(7));
    if (token != secret_) {
        c.respond(401, anthropicError(401, std::string(kGatewayMarker) + " jeton de la passerelle invalide").dump());
        return;
    }
    // /r/<route>/v1/... ou /a/<compte>/v1/...
    std::vector<std::string> seg;
    for (const std::string& s : util::split(c.path, '/'))
        if (!s.empty()) seg.push_back(s);
    if (seg.size() < 4 || (seg[0] != "r" && seg[0] != "a") || seg[2] != "v1") {
        c.respond(404, anthropicError(404, "chemin inconnu : " + c.path).dump());
        return;
    }
    std::string rest;
    for (size_t i = 3; i < seg.size(); ++i) rest += "/" + seg[i];
    std::string routeId = seg[0] == "r" ? seg[1] : "";
    std::string account = seg[0] == "a" ? seg[1] : "";
    if (rest == "/models" && c.method == "GET") {
        json data = json::array();
        for (const char* m : {"claude-opus-4-5", "claude-sonnet-4-5", "claude-haiku-4-5"})
            data.push_back({{"type", "model"}, {"id", m}, {"display_name", m}});
        c.respond(200, json{{"data", data}, {"has_more", false}}.dump());
        return;
    }
    if (c.method != "POST" || (rest != "/messages" && rest != "/messages/count_tokens")) {
        c.respond(404, anthropicError(404, "point d'accès non pris en charge : " + c.method + " " + rest).dump());
        return;
    }
    serveMessages(c, routeId, account, rest == "/messages/count_tokens");
}

void Gateway::serveMessages(Conn& c, const std::string& routeId, const std::string& directAccount, bool countTokens) {
    json req;
    try {
        req = json::parse(c.body);
    } catch (...) {
        c.respond(400, anthropicError(400, "corps JSON invalide").dump());
        return;
    }
    long long est = estimateInputTokens(req);
    if (countTokens) {
        c.respond(200, json{{"input_tokens", est}}.dump());
        return;
    }
    RouteSpec spec;
    int stickyIndex = -1;
    {
        std::lock_guard lock(mutex_);
        if (!directAccount.empty()) {
            spec.accounts = {directAccount};
            spec.label = "test";
        } else {
            auto it = routes_.find(routeId);
            if (it == routes_.end()) {
                c.respond(404, anthropicError(404, std::string(kGatewayMarker) + " route inconnue (ClaudeDesk a redémarré ?)").dump());
                return;
            }
            spec = it->second.spec;
            if (it->second.stickyUntil > nowS()) stickyIndex = it->second.stickyIndex;
        }
    }
    int tier = tierOfModel(req.value("model", ""));
    if (tier == TierNone) tier = spec.tierHint;

    // Ordre d'essai : le secours retenu (pendant sa période), puis la liste dans l'ordre.
    std::vector<int> order;
    if (stickyIndex > 0 && stickyIndex < (int)spec.accounts.size()) order.push_back(stickyIndex);
    for (int i = 0; i < (int)spec.accounts.size(); ++i)
        if (i != stickyIndex) order.push_back(i);

    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(maxQueueWait_.load());
    std::set<std::string> excluded;  // échecs définitifs pour CETTE requête (400, 401, 404…)
    for (;;) {
        std::vector<std::string> reasons;
        int64_t soonest = INT64_MAX;
        for (int idx : order) {
            if (stopping_) return;
            const std::string& id = spec.accounts[idx];
            Account a;
            std::string key;
            bool found = false;
            {
                std::lock_guard lock(mutex_);
                if (auto it = accounts_.find(id); it != accounts_.end()) {
                    a = it->second;
                    found = true;
                    if (auto k = keys_.find(id); k != keys_.end()) key = k->second;
                }
            }
            if (!found || !a.enabled || a.isClaude()) {
                reasons.push_back(id + " : compte absent ou désactivé");
                continue;
            }
            if (excluded.count(id)) continue;
            if (a.def() && a.def()->needsKey && key.empty()) {
                reasons.push_back(a.displayName() + " : clé manquante");
                continue;
            }
            Availability av = ledger_.check(a, nowS(), reserve_.load(), est);
            if (!av.ok) {
                reasons.push_back(a.displayName() + " : " + av.reason);
                if (av.retryAt > 0) soonest = std::min(soonest, av.retryAt);
                continue;
            }
            if (!ledger_.acquire(a.id, a.effectiveLimits().concurrent)) {
                reasons.push_back(a.displayName() + " : occupé");
                soonest = std::min(soonest, nowS() + 2);
                continue;
            }
            std::string failReason;
            int failStatus = 0;
            bool touched = false;
            bool ok = tryAccount(c, a, key, req, tier, routeId, spec.label, failReason, failStatus, touched);
            ledger_.release(a.id);
            if (ok) {
                std::lock_guard lock(mutex_);
                if (auto it = routes_.find(routeId); it != routes_.end()) {
                    it->second.current = a.id;
                    if (idx > 0) {
                        it->second.stickyIndex = idx;
                        it->second.stickyUntil = nowS() + 600;  // garder ce secours 10 min (cache, cohérence)
                    } else {
                        it->second.stickyIndex = -1;
                    }
                }
                return;
            }
            if (touched || c.clientGone) return;  // erreur déjà signalée dans le flux, ou client parti
            reasons.push_back(a.displayName() + " : " + failReason);
            // Refus de débit (429) : le compte resservira après sa pause, on peut l'attendre un peu. Panne (réseau, 5xx)
            // ou refus définitif : plus pour cette requête — attendre un serveur arrêté bloquerait la conversation ;
            // le compte suivant est essayé, puis le secours (Claude).
            if (failStatus != 429) excluded.insert(a.id);
            else if (Health h = ledger_.health(a.id); h.cooldownUntil > 0) soonest = std::min(soonest, h.cooldownUntil);
        }
        // Personne : attendre un peu si un compte se libère bientôt.
        auto now = std::chrono::steady_clock::now();
        if (soonest != INT64_MAX && !stopping_) {
            int64_t waitS = std::max<int64_t>(1, soonest - nowS());
            if (now + std::chrono::seconds(waitS) <= deadline) {
                auto until = now + std::chrono::seconds(waitS);
                while (std::chrono::steady_clock::now() < until && !stopping_)
                    std::this_thread::sleep_for(std::chrono::milliseconds(250));
                continue;
            }
        }
        std::string msg = std::string(kGatewayMarker) + " Aucun compte disponible pour cette conversation";
        if (!reasons.empty()) {
            msg += " — ";
            for (size_t i = 0; i < reasons.size() && i < 6; ++i) msg += (i ? " ; " : "") + reasons[i];
        }
        GatewayEvent e;
        e.time = nowS();
        e.route = routeId;
        e.label = spec.label;
        e.ok = false;
        e.status = 400;
        e.message = msg;
        pushEvent(e);
        // 400 : Claude Code ne réessaie pas en boucle ; ClaudeDesk reconnaît le marqueur et bascule sur Claude.
        c.respond(400, anthropicError(400, msg).dump());
        return;
    }
}

bool Gateway::tryAccount(Conn& c, const Account& a, const std::string& key, const json& req, int tier,
                         const std::string& routeId, const std::string& label, std::string& failReason, int& failStatus,
                         bool& clientTouched) {
    auto t0 = std::chrono::steady_clock::now();
    const bool stream = req.value("stream", false);
    const bool openai = a.apiFormat() == ApiFormat::OpenAI;
    const std::string requested = req.value("model", "claude-sonnet-4-5");
    std::string model = a.effectiveModels().forTier(tier);
    if (model.empty()) {
        failReason = "aucun modèle configuré";
        failStatus = 400;
        return false;
    }
    std::string body;
    const int maxOut = a.effectiveLimits().maxOutput > 0 ? a.effectiveLimits().maxOutput : openai ? 16384 : 0;
    try {
        body = openai ? anthropicToOpenAI(req, {model, maxOut, a.provider == "gemini"}).dump(-1, ' ', false, json::error_handler_t::replace)
                      : prepareAnthropicPassthrough(req, model, maxOut).dump(-1, ' ', false, json::error_handler_t::replace);
    } catch (const std::exception& e) {
        failReason = std::string("traduction impossible : ") + e.what();
        failStatus = 400;
        return false;
    }
    UpstreamRequest ur = upstreamRequestFor(a, key, body, true);
    ur.cancel = &c.cancel;
    if (stream) ur.headers.push_back({"Accept", "text/event-stream"});
    UpstreamFn fetch;
    {
        std::lock_guard lock(mutex_);
        fetch = upstream_;
    }

    long long est = estimateInputTokens(req);
    StreamUsage usage;
    long long outChars = 0;
    std::string streamError;  // erreur reçue dans le flux avant toute sortie
    std::string midError;     // erreur après le début de la réponse (signalée à Claude Code dans le flux)
    UpstreamResult res;

    if (stream) {
        SseParser parser;
        StreamTranslator tr(requested, est);
        AnthropicStreamFilter filter(requested);
        bool done = false;
        auto emit = [&](const std::string& out) -> bool {
            if (out.empty()) return true;
            c.sendStreamHeaders();
            return c.writeAll(out);
        };
        auto handleEvent = [&](const SseParser::Event& ev) -> bool {
            if (openai) {
                if (ev.data == "[DONE]") {
                    done = true;
                    return true;
                }
                json j;
                try {
                    j = json::parse(ev.data);
                } catch (...) {
                    return true;  // ligne illisible : ignorée
                }
                if (j.contains("error")) {
                    std::string m = upstreamErrorMessage(ev.data);
                    if (!c.headersSent) {
                        streamError = m.empty() ? "erreur dans le flux" : m;
                        return false;
                    }
                    midError = m;
                    emit(sseEvent("error", anthropicError(502, "amont : " + m)));
                    return false;
                }
                return emit(tr.onChunk(j));
            }
            std::string out = filter.onEvent(ev);
            if (filter.sawError() && !c.headersSent) {
                streamError = filter.errorMessage().empty() ? "erreur dans le flux" : filter.errorMessage();
                return false;
            }
            return emit(out);
        };
        res = fetch(ur, [&](const char* data, size_t n) {
            for (const SseParser::Event& ev : parser.feed(std::string(data, n)))
                if (!handleEvent(ev)) return false;
            return !done || !openai;
        });
        if (res.status >= 200 && res.status < 300 && streamError.empty())
            for (const SseParser::Event& ev : parser.flush()) handleEvent(ev);
        if (openai) {
            usage = tr.usage();
            outChars = tr.outputChars();
        } else {
            usage = filter.usage();
        }
        bool httpOk = res.status >= 200 && res.status < 300;
        if (httpOk && streamError.empty() && (res.error.empty() || done || res.aborted) && !c.clientGone) {
            if (openai) emit(tr.finish());
            else if (!filter.sawMessageStop() && !res.error.empty() && c.headersSent) {
                midError = res.error;
                emit(sseEvent("error", anthropicError(502, "flux interrompu : " + res.error)));
            }
            if (!openai && filter.sawError() && c.headersSent) midError = filter.errorMessage();
        } else if (httpOk && !res.error.empty() && c.headersSent && !c.clientGone) {
            midError = res.error;
            emit(sseEvent("error", anthropicError(502, "flux interrompu : " + res.error)));
        }
    } else {
        res = fetch(ur, {});
        if (res.status >= 200 && res.status < 300) {
            try {
                json j = json::parse(res.body);
                if (j.contains("error") && !j.contains("choices") && !j.contains("content")) {
                    streamError = upstreamErrorMessage(res.body);
                } else {
                    json out;
                    if (openai) {
                        out = openAIToAnthropic(j, requested);
                        if (j.contains("usage") && j["usage"].is_object()) {
                            usage.inputTokens = j["usage"].value("prompt_tokens", 0LL);
                            usage.outputTokens = j["usage"].value("completion_tokens", 0LL);
                            usage.known = true;
                        }
                    } else {
                        out = filterAnthropicResponse(j, requested, usage);
                    }
                    outChars = (long long)out.dump().size();
                    c.respond(200, out.dump(-1, ' ', false, json::error_handler_t::replace));
                }
            } catch (...) {
                streamError = "réponse illisible";
            }
        }
    }

    double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    bool httpOk = res.status >= 200 && res.status < 300;
    bool ok = stream ? httpOk && streamError.empty() && midError.empty() && c.headersSent
                     : httpOk && streamError.empty() && c.headersSent;
    clientTouched = c.headersSent;

    UsageRecord rec;
    rec.time = nowS();
    rec.ok = ok;
    rec.status = res.status;
    rec.model = model;
    rec.inputTokens = usage.known ? usage.inputTokens : est;
    rec.outputTokens = usage.known ? usage.outputTokens : outChars / 4;
    rec.cacheReadTokens = usage.cacheReadTokens;
    if (ok) {
        rec.costUsd = costOf(a.effectivePrice(), rec.inputTokens, rec.outputTokens);
        // L'équivalent Claude n'est PAS estimé ici : l'application l'ajoute avec le coût que la CLI calcule au tarif
        // en vigueur (addEquivalent), plus juste qu'une table de prix figée.
    } else {
        rec.inputTokens = 0;  // une requête refusée compte dans le débit, pas dans les jetons
        rec.outputTokens = 0;
    }
    if (!c.clientGone || ok) ledger_.record(a.id, rec);

    GatewayEvent e;
    e.time = rec.time;
    e.route = routeId;
    e.account = a.id;
    e.label = label;
    e.model = model;
    e.status = res.status;
    e.ok = ok;
    e.inputTokens = rec.inputTokens;
    e.outputTokens = rec.outputTokens;
    e.seconds = secs;

    if (ok) {
        pushEvent(e);
        return true;
    }
    // Échec : motif, pause éventuelle du compte.
    if (!httpOk) {
        failStatus = res.status;
        failReason = res.status == 0 ? (res.error.empty() ? "pas de réponse" : res.error)
                                     : "HTTP " + std::to_string(res.status) + " — " +
                                           util::truncateUtf8(upstreamErrorMessage(res.body), 200);
    } else if (!streamError.empty() || !midError.empty()) {
        failStatus = 502;
        failReason = util::truncateUtf8(streamError.empty() ? midError : streamError, 200);
    } else {
        failStatus = 0;
        failReason = res.error.empty() ? "réponse incomplète" : res.error;
    }
    if (c.clientGone) failReason = "Claude Code a interrompu la requête";
    int64_t now = nowS();
    if (!c.clientGone) {
        if (failStatus == 429) {
            int ra = retryAfterSeconds(res);
            ledger_.setCooldown(a.id, now + (ra > 0 ? ra : 60), failReason, now, true);
        } else if (failStatus == 401 || failStatus == 403) {
            ledger_.setCooldown(a.id, now + 3600, "clé refusée — " + failReason, now);
        } else if (failStatus == 404) {
            ledger_.setCooldown(a.id, now + 600, "modèle introuvable — " + failReason, now);
        } else if (failStatus == 0 || failStatus >= 500 || failStatus == 408) {
            ledger_.setCooldown(a.id, now + 20, failReason, now);
        } else {
            ledger_.noteError(a.id, failReason, now);
        }
    }
    e.failover = !clientTouched && !c.clientGone;
    e.message = failReason;
    pushEvent(e);
    return false;
}

// --- Outils de l'interface ----------------------------------------------------------------------------------------

std::vector<std::string> Gateway::listModels(const Account& a, const std::string& key, std::string& error,
                                             const UpstreamFn& fetch) {
    std::vector<std::string> out;
    UpstreamRequest r = upstreamRequestFor(a, key, "", false);
    r.idleTimeoutMs = 30000;
    UpstreamResult res = fetch ? fetch(r, {}) : upstreamFetch(r, {});
    if (res.status < 200 || res.status >= 300) {
        error = res.status == 0 ? (res.error.empty() ? "pas de réponse" : res.error)
                                : "HTTP " + std::to_string(res.status) + " — " + upstreamErrorMessage(res.body);
        return out;
    }
    try {
        json j = json::parse(res.body);
        const json& arr = j.contains("data") ? j["data"] : j.contains("models") ? j["models"] : j;
        if (arr.is_array())
            for (const json& m : arr) {
                if (m.is_string()) out.push_back(m.get<std::string>());
                else if (m.is_object()) {
                    std::string id = m.value("id", m.value("name", ""));
                    if (util::startsWith(id, "models/")) id = id.substr(7);  // Gemini
                    if (!id.empty()) out.push_back(id);
                }
            }
    } catch (...) {
        error = "réponse illisible";
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

std::string Gateway::probe(const Account& a, const std::string& key, const std::string& model, std::string& error,
                           double& seconds, const UpstreamFn& fetch) {
    json req = {{"model", "claude-haiku-4-5"},
                {"max_tokens", 64},
                {"messages", json::array({json{{"role", "user"}, {"content", "Réponds seulement : OK"}}})}};
    bool openai = a.apiFormat() == ApiFormat::OpenAI;
    std::string body = openai ? anthropicToOpenAI(req, {model, 0, a.provider == "gemini"}).dump()
                              : prepareAnthropicPassthrough(req, model, 0).dump();
    UpstreamRequest r = upstreamRequestFor(a, key, body, true);
    r.idleTimeoutMs = a.isLocal() ? 180000 : 60000;
    auto t0 = std::chrono::steady_clock::now();
    UpstreamResult res = fetch ? fetch(r, {}) : upstreamFetch(r, {});
    seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    if (res.status < 200 || res.status >= 300) {
        error = res.status == 0 ? (res.error.empty() ? "pas de réponse" : res.error)
                                : "HTTP " + std::to_string(res.status) + " — " + upstreamErrorMessage(res.body);
        return {};
    }
    try {
        json j = json::parse(res.body);
        json m = openai ? openAIToAnthropic(j, model) : j;
        std::string text;
        if (m.contains("content") && m["content"].is_array())
            for (const json& b : m["content"])
                if (b.value("type", "") == "text") text += b.value("text", "");
        text = util::trim(text);
        if (text.empty()) {
            error = "réponse vide (le modèle n'a rien écrit)";
            return {};
        }
        return text;
    } catch (...) {
        error = "réponse illisible";
        return {};
    }
}

}  // namespace prov
