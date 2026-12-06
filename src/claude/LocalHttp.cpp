#include "claude/LocalHttp.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstring>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace claude {

namespace {

#ifdef _WIN32
using sock_t = SOCKET;
const sock_t kBadSocket = INVALID_SOCKET;
void closeSock(sock_t s) { closesocket(s); }
int lastSockError() { return WSAGetLastError(); }
bool wouldBlock(int e) { return e == WSAEWOULDBLOCK || e == WSAEINPROGRESS; }
int pollSock(sock_t s, short events, int ms) {
    WSAPOLLFD p{};
    p.fd = s;
    p.events = events;
    int r = WSAPoll(&p, 1, ms);
    return r <= 0 ? r : (p.revents & (events | POLLERR | POLLHUP)) ? 1 : 0;
}
bool setNonBlocking(sock_t s) {
    u_long on = 1;
    return ioctlsocket(s, FIONBIO, &on) == 0;
}
struct WinsockInit {
    bool ok = false;
    WinsockInit() {
        WSADATA d;
        ok = WSAStartup(MAKEWORD(2, 2), &d) == 0;
    }
    ~WinsockInit() {
        if (ok) WSACleanup();
    }
};
bool ensureSockets() {
    static WinsockInit init;
    return init.ok;
}
#else
using sock_t = int;
const sock_t kBadSocket = -1;
void closeSock(sock_t s) { ::close(s); }
int lastSockError() { return errno; }
bool wouldBlock(int e) { return e == EINPROGRESS || e == EWOULDBLOCK || e == EAGAIN; }
int pollSock(sock_t s, short events, int ms) {
    pollfd p{};
    p.fd = s;
    p.events = events;
    int r = ::poll(&p, 1, ms);
    return r <= 0 ? r : (p.revents & (events | POLLERR | POLLHUP)) ? 1 : 0;
}
bool setNonBlocking(sock_t s) {
    int f = fcntl(s, F_GETFL, 0);
    return f >= 0 && fcntl(s, F_SETFL, f | O_NONBLOCK) == 0;
}
bool ensureSockets() { return true; }
#endif

using Clock = std::chrono::steady_clock;

std::string lower(std::string s) {
    for (auto& c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}

// Corps « chunked » -> corps brut ; false si mal formé ou incomplet.
bool decodeChunked(const std::string& in, std::string& out) {
    out.clear();
    size_t pos = 0;
    while (true) {
        size_t eol = in.find("\r\n", pos);
        if (eol == std::string::npos) return false;
        std::string sizeHex = in.substr(pos, eol - pos);
        if (size_t semi = sizeHex.find(';'); semi != std::string::npos) sizeHex.resize(semi);
        size_t n = 0;
        try {
            n = std::stoul(sizeHex, nullptr, 16);
        } catch (...) {
            return false;
        }
        pos = eol + 2;
        if (n == 0) return true;
        if (pos + n > in.size()) return false;
        out.append(in, pos, n);
        pos += n + 2;  // « \r\n » après chaque morceau
    }
}

}  // namespace

bool parseLocalUrl(const std::string& url, LocalUrl& out, std::string* error) {
    auto fail = [&](const std::string& e) {
        if (error) *error = e;
        return false;
    };
    const std::string scheme = "http://";
    if (lower(url.substr(0, scheme.size())) != scheme)
        return fail("adresse refusée (seul http:// vers 127.0.0.1 est accepté) : " + url);
    std::string rest = url.substr(scheme.size());
    size_t slash = rest.find('/');
    std::string hostPort = slash == std::string::npos ? rest : rest.substr(0, slash);
    out.path = slash == std::string::npos ? "/" : rest.substr(slash);
    if (hostPort.find('@') != std::string::npos) return fail("identifiants refusés dans l'adresse : " + url);
    out.port = 80;
    std::string host = hostPort;
    if (size_t colon = hostPort.rfind(':'); colon != std::string::npos) {
        host = hostPort.substr(0, colon);
        std::string p = hostPort.substr(colon + 1);
        if (p.empty() || p.size() > 5 || !std::all_of(p.begin(), p.end(), [](char c) { return std::isdigit((unsigned char)c); }))
            return fail("port invalide : " + url);
        out.port = std::stoi(p);
        if (out.port <= 0 || out.port > 65535) return fail("port invalide : " + url);
    }
    host = lower(host);
    if (host != "127.0.0.1" && host != "localhost")
        return fail("hôte refusé : « " + host + " » (le serveur local doit écouter sur 127.0.0.1)");
    out.host = host;
    return true;
}

std::string joinUrl(const std::string& base, const std::string& path) {
    std::string b = base;
    while (!b.empty() && b.back() == '/') b.pop_back();
    if (path.empty()) return b;
    return b + (path.front() == '/' ? "" : "/") + path;
}

HttpResponse httpRequest(const std::string& method, const std::string& url, const std::string& body, int timeoutMs,
                         const std::atomic<bool>* cancelFlag) {
    HttpResponse r;
    const auto t0 = Clock::now();
    const auto deadline = t0 + std::chrono::milliseconds(std::max(1, timeoutMs));
    auto finish = [&](const std::string& err) {
        r.error = err;
        r.seconds = std::chrono::duration<double>(Clock::now() - t0).count();
        return r;
    };
    LocalUrl u;
    std::string err;
    if (!parseLocalUrl(url, u, &err)) return finish(err);
    if (!ensureSockets()) return finish("sockets indisponibles");

    sock_t s = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == kBadSocket) return finish("socket impossible");
    struct Closer {
        sock_t s;
        ~Closer() { closeSock(s); }
    } closer{s};
    if (!setNonBlocking(s)) return finish("socket non bloquante impossible");
#if !defined(_WIN32) && defined(SO_NOSIGPIPE)
    {  // macOS : un serveur qui coupe pendant l'envoi ne doit pas tuer ClaudeDesk (SIGPIPE)
        int one = 1;
        setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
    }
#endif

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons((unsigned short)u.port);
    inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);  // « localhost » = 127.0.0.1 (le serveur n'écoute pas sur ::1)

    auto cancelled = [&] { return cancelFlag && cancelFlag->load(); };
    auto remainingMs = [&] {
        auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
        return (int)std::max<long long>(0, std::min<long long>(left, 100));  // tranches de 100 ms : annulation réactive
    };
    // Attend `events` sur la socket ; false = délai dépassé, annulation ou erreur (err rempli).
    auto waitFor = [&](short events) {
        while (true) {
            if (cancelled()) {
                err = "Annulé";
                return false;
            }
            if (Clock::now() >= deadline) {
                err = "délai dépassé (" + std::to_string(timeoutMs / 1000) + " s)";
                return false;
            }
            int pr = pollSock(s, events, remainingMs());
            if (pr > 0) return true;
            if (pr < 0) {
                err = "erreur réseau";
                return false;
            }
        }
    };

    if (::connect(s, (sockaddr*)&addr, sizeof addr) != 0) {
        if (!wouldBlock(lastSockError())) return finish("connexion refusée (" + u.host + ":" + std::to_string(u.port) + ")");
        if (!waitFor(POLLOUT)) return finish(err == "Annulé" ? err : "connexion impossible : " + err);
        int soErr = 0;
#ifdef _WIN32
        int len = sizeof soErr;
        getsockopt(s, SOL_SOCKET, SO_ERROR, (char*)&soErr, &len);
#else
        socklen_t len = sizeof soErr;
        getsockopt(s, SOL_SOCKET, SO_ERROR, &soErr, &len);
#endif
        if (soErr != 0) return finish("connexion refusée (" + u.host + ":" + std::to_string(u.port) + ")");
    }

    std::string req = method + " " + u.path + " HTTP/1.1\r\nHost: " + u.host + ":" + std::to_string(u.port) +
                      "\r\nAccept: application/json\r\nConnection: close\r\n";
    if (!body.empty() || method == "POST" || method == "PUT")
        req += "Content-Type: application/json\r\nContent-Length: " + std::to_string(body.size()) + "\r\n";
    req += "\r\n";
    req += body;
    size_t sent = 0;
    while (sent < req.size()) {
        if (!waitFor(POLLOUT)) return finish(err);
#if !defined(_WIN32) && defined(MSG_NOSIGNAL)
        const int sendFlags = MSG_NOSIGNAL;  // Linux : pas de SIGPIPE
#else
        const int sendFlags = 0;
#endif
        int n = (int)::send(s, req.data() + sent, (int)std::min<size_t>(req.size() - sent, 1 << 16), sendFlags);
        if (n < 0) {
            if (wouldBlock(lastSockError())) continue;
            return finish("envoi interrompu");
        }
        sent += (size_t)n;
    }

    std::string raw;
    size_t headerEnd = std::string::npos;
    long long contentLength = -1;
    bool chunked = false;
    char buf[65536];
    constexpr size_t kMaxResponse = 64u << 20;
    while (true) {
        if (headerEnd != std::string::npos && contentLength >= 0 && raw.size() >= headerEnd + 4 + (size_t)contentLength) break;
        if (!waitFor(POLLIN)) return finish(err);
        int n = (int)::recv(s, buf, sizeof buf, 0);
        if (n < 0) {
            if (wouldBlock(lastSockError())) continue;
            return finish("réception interrompue");
        }
        if (n == 0) break;  // fin de connexion
        raw.append(buf, (size_t)n);
        if (raw.size() > kMaxResponse) return finish("réponse trop grande");
        if (headerEnd == std::string::npos) {
            headerEnd = raw.find("\r\n\r\n");
            if (headerEnd != std::string::npos) {
                std::string head = lower(raw.substr(0, headerEnd));
                size_t p = head.find("\r\ncontent-length:");
                if (p != std::string::npos) contentLength = std::atoll(head.c_str() + p + 17);
                chunked = head.find("\r\ntransfer-encoding: chunked") != std::string::npos;
                if (chunked) contentLength = -1;
            }
        }
    }
    if (headerEnd == std::string::npos) return finish(raw.empty() ? "aucune réponse du serveur" : "réponse HTTP mal formée");
    // Ligne d'état : « HTTP/1.1 200 OK »
    size_t sp = raw.find(' ');
    if (sp == std::string::npos || sp > headerEnd) return finish("réponse HTTP mal formée");
    r.status = std::atoi(raw.c_str() + sp + 1);
    std::string payload = raw.substr(headerEnd + 4);
    if (chunked) {
        std::string decoded;
        if (!decodeChunked(payload, decoded)) return finish("réponse tronquée");
        r.body = std::move(decoded);
    } else if (contentLength >= 0) {
        if (payload.size() < (size_t)contentLength) return finish("réponse tronquée");
        r.body = payload.substr(0, (size_t)contentLength);
    } else {
        r.body = std::move(payload);
    }
    return finish("");
}

// --- Transport asynchrone ---------------------------------------------------------------------------------------
ThreadHttpTransport::~ThreadHttpTransport() {
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto& [id, c] : calls_) c->cancel = true;
    for (auto& [id, c] : calls_)
        if (c->thread.joinable()) c->thread.join();
}

int ThreadHttpTransport::start(const std::string& method, const std::string& url, const std::string& body, int timeoutMs) {
    std::lock_guard<std::mutex> lock(mutex_);
    int id = next_++;
    auto call = std::make_unique<Call>();
    Call* c = call.get();
    c->thread = std::thread([c, method, url, body, timeoutMs] {
        HttpResponse r = httpRequest(method, url, body, timeoutMs, &c->cancel);
        c->response = std::move(r);
        c->done = true;  // publié après la réponse
    });
    calls_[id] = std::move(call);
    return id;
}

bool ThreadHttpTransport::poll(int id, HttpResponse& out) {
    std::unique_ptr<Call> finished;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = calls_.find(id);
        if (it == calls_.end() || !it->second->done) return false;
        finished = std::move(it->second);
        calls_.erase(it);
    }
    if (finished->thread.joinable()) finished->thread.join();
    out = std::move(finished->response);
    return true;
}

void ThreadHttpTransport::cancel(int id) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (auto it = calls_.find(id); it != calls_.end()) it->second->cancel = true;
}

}  // namespace claude
