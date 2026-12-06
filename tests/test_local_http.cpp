// Client HTTP local (claude/LocalHttp.h) : refus des hôtes distants, échanges avec un petit serveur de test sur la
// boucle locale (réponse simple, découpée « chunked », erreur, délai, annulation, transport asynchrone).
#include <doctest/doctest.h>

#include <atomic>
#include <chrono>
#include <functional>
#include <string>
#include <thread>

#include "claude/LocalHttp.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
using test_sock = SOCKET;
static void testClose(test_sock s) { closesocket(s); }
static bool testValid(test_sock s) { return s != INVALID_SOCKET; }
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
using test_sock = int;
static void testClose(test_sock s) { ::close(s); }
static bool testValid(test_sock s) { return s >= 0; }
#endif

using namespace claude;

namespace {

// Serveur d'une seule connexion sur 127.0.0.1 (port choisi par le système). `reply` reçoit la requête brute et
// renvoie ce qu'il faut écrire ; `holdMs` : attente avant de répondre (tests de délai).
class OneShotServer {
public:
    std::string request;

    explicit OneShotServer(std::function<std::string(const std::string&)> reply, int holdMs = 0) {
        // Initialise Winsock si besoin (une requête vers un port fermé suffit).
        httpRequest("GET", "http://127.0.0.1:1/", "", 200);
        listen_ = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        REQUIRE(testValid(listen_));
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_port = 0;
        inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
        REQUIRE(::bind(listen_, (sockaddr*)&a, sizeof a) == 0);
        REQUIRE(::listen(listen_, 1) == 0);
        socklen_t len = sizeof a;
        getsockname(listen_, (sockaddr*)&a, &len);
        port = ntohs(a.sin_port);
        thread_ = std::thread([this, reply, holdMs] {
            test_sock c = ::accept(listen_, nullptr, nullptr);
            if (!testValid(c)) return;
            char buf[4096];
            while (true) {
                size_t he = request.find("\r\n\r\n");
                if (he != std::string::npos) {
                    size_t cl = request.find("Content-Length: ");
                    size_t need = cl == std::string::npos ? 0 : (size_t)std::atoi(request.c_str() + cl + 16);
                    if (request.size() >= he + 4 + need) break;
                }
                int n = (int)::recv(c, buf, sizeof buf, 0);
                if (n <= 0) break;
                request.append(buf, (size_t)n);
            }
            for (int waited = 0; waited < holdMs && !stop_; waited += 10)
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            if (!stop_) {
                std::string out = reply(request);
                ::send(c, out.data(), (int)out.size(), 0);
            }
            testClose(c);
        });
    }
    ~OneShotServer() {
        stop_ = true;
        testClose(listen_);
        if (thread_.joinable()) thread_.join();
    }
    std::string url(const std::string& path) const { return "http://127.0.0.1:" + std::to_string(port) + path; }
    int port = 0;

private:
    test_sock listen_{};
    std::thread thread_;
    std::atomic<bool> stop_{false};
};

std::string okJson(const std::string& body, int status = 200) {
    return "HTTP/1.1 " + std::to_string(status) + " X\r\nContent-Type: application/json\r\nContent-Length: " +
           std::to_string(body.size()) + "\r\n\r\n" + body;
}

}  // namespace

TEST_CASE("http local : adresses acceptées et refusées") {
    LocalUrl u;
    std::string err;
    CHECK(parseLocalUrl("http://127.0.0.1:8080/health", u, &err));
    CHECK(u.host == "127.0.0.1");
    CHECK(u.port == 8080);
    CHECK(u.path == "/health");
    CHECK(parseLocalUrl("http://LOCALHOST", u, &err));
    CHECK(u.host == "localhost");
    CHECK(u.port == 80);
    CHECK(u.path == "/");
    CHECK_FALSE(parseLocalUrl("https://127.0.0.1:8080/", u, &err));
    CHECK_FALSE(parseLocalUrl("http://api.anthropic.com/v1/messages", u, &err));
    CHECK(err.find("hôte refusé") != std::string::npos);
    CHECK_FALSE(parseLocalUrl("http://192.168.1.10:8080/", u, &err));
    CHECK_FALSE(parseLocalUrl("http://0.0.0.0:8080/", u, &err));
    CHECK_FALSE(parseLocalUrl("http://user:pw@127.0.0.1/", u, &err));
    CHECK_FALSE(parseLocalUrl("http://127.0.0.1:99999/", u, &err));
    CHECK_FALSE(parseLocalUrl("http://127.0.0.1:80a/", u, &err));
    CHECK_FALSE(parseLocalUrl("http://127.0.0.1.evil.com/", u, &err));
    CHECK(joinUrl("http://127.0.0.1:8080/", "/v1/chat/completions") == "http://127.0.0.1:8080/v1/chat/completions");
    CHECK(joinUrl("http://127.0.0.1:8080", "health") == "http://127.0.0.1:8080/health");
}

TEST_CASE("http local : un hôte distant est refusé sans connexion") {
    HttpResponse r = httpRequest("GET", "http://example.com/", "", 1000);
    CHECK_FALSE(r.ok());
    CHECK(r.status == 0);
    CHECK(r.error.find("hôte refusé") != std::string::npos);
}

TEST_CASE("http local : port fermé") {
    HttpResponse r = httpRequest("GET", "http://127.0.0.1:1/health", "", 2000);
    CHECK_FALSE(r.ok());
    CHECK_FALSE(r.error.empty());
}

TEST_CASE("http local : requête POST et réponse JSON") {
    OneShotServer srv([](const std::string&) { return okJson(R"({"status":"ok"})"); });
    HttpResponse r = httpRequest("POST", srv.url("/v1/chat/completions"), R"({"a":1})", 5000);
    CHECK(r.ok());
    CHECK(r.status == 200);
    CHECK(r.body == R"({"status":"ok"})");
    CHECK(srv.request.rfind("POST /v1/chat/completions HTTP/1.1\r\n", 0) == 0);
    CHECK(srv.request.find("Content-Length: 7\r\n") != std::string::npos);
    CHECK(srv.request.find("\r\n\r\n{\"a\":1}") != std::string::npos);
}

TEST_CASE("http local : réponse découpée (chunked) et code d'erreur") {
    {
        OneShotServer srv([](const std::string&) {
            return std::string("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n4\r\n{\"a\"\r\n3\r\n:1}\r\n0\r\n\r\n");
        });
        HttpResponse r = httpRequest("GET", srv.url("/props"), "", 5000);
        CHECK(r.ok());
        CHECK(r.body == "{\"a\":1}");
    }
    {
        OneShotServer srv([](const std::string&) { return okJson(R"({"error":"Loading model"})", 503); });
        HttpResponse r = httpRequest("GET", srv.url("/health"), "", 5000);
        CHECK_FALSE(r.ok());
        CHECK(r.error.empty());
        CHECK(r.status == 503);
        CHECK(r.body.find("Loading") != std::string::npos);
    }
    {
        OneShotServer srv([](const std::string&) { return std::string("HTTP/1.1 200 OK\r\nContent-Length: 50\r\n\r\ncourt"); });
        HttpResponse r = httpRequest("GET", srv.url("/"), "", 5000);
        CHECK_FALSE(r.ok());
        CHECK(r.error == "réponse tronquée");
    }
}

TEST_CASE("http local : délai dépassé et annulation") {
    {
        OneShotServer srv([](const std::string&) { return okJson("{}"); }, 3000);
        HttpResponse r = httpRequest("GET", srv.url("/lent"), "", 300);
        CHECK_FALSE(r.ok());
        CHECK(r.error.find("délai") != std::string::npos);
        CHECK(r.seconds < 2.0);
    }
    {
        OneShotServer srv([](const std::string&) { return okJson("{}"); }, 3000);
        ThreadHttpTransport t;
        int id = t.start("GET", srv.url("/lent"), "", 10000);
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        t.cancel(id);
        HttpResponse r;
        bool done = false;
        for (int i = 0; i < 200 && !done; ++i) {
            done = t.poll(id, r);
            if (!done) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        REQUIRE(done);
        CHECK(r.error == "Annulé");
    }
}

TEST_CASE("http local : transport asynchrone") {
    OneShotServer srv([](const std::string&) { return okJson(R"({"n":42})"); });
    ThreadHttpTransport t;
    int id = t.start("GET", srv.url("/x"), "", 5000);
    CHECK(id > 0);
    HttpResponse r;
    bool done = false;
    for (int i = 0; i < 500 && !done; ++i) {
        done = t.poll(id, r);
        if (!done) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    REQUIRE(done);
    CHECK(r.ok());
    CHECK(r.body == R"({"n":42})");
    CHECK_FALSE(t.poll(id, r));  // relevée une seule fois
}
