// Voie locale : file du GPU (concurrence, ordre, attente estimée) et cycle de vie du serveur (santé, démarrage par
// script, délai, bascule du mode).
#include <doctest/doctest.h>

#include "claude/LocalScheduler.h"
#include "fake_local.h"

using namespace claude;

TEST_CASE("file GPU : jamais plus de maxConcurrency tâches, ordre d'arrivée") {
    LocalScheduler s(1);
    s.enqueue("a", "fix_bug", 0);
    s.enqueue("b", "fix_bug", 1);
    s.enqueue("a", "fix_bug", 2);  // déjà connue : ignorée
    CHECK(s.queued() == 2);
    CHECK_FALSE(s.tryStart("b", 3));  // pas la première
    CHECK(s.tryStart("a", 3));
    CHECK(s.running() == 1);
    CHECK(s.positionOf("b") == 0);
    CHECK_FALSE(s.tryStart("b", 4));  // place prise
    s.finish("a", 103);
    CHECK(s.running() == 0);
    CHECK(s.tryStart("b", 104));
    CHECK(s.isRunning("b"));
    CHECK_FALSE(s.isQueued("b"));

    LocalScheduler two(2);
    two.enqueue("x", "fix_bug", 0);
    two.enqueue("y", "fix_bug", 0);
    two.enqueue("z", "fix_bug", 0);
    CHECK(two.tryStart("x", 0));
    CHECK(two.tryStart("y", 0));
    CHECK_FALSE(two.tryStart("z", 0));
    two.remove("z");
    CHECK(two.queued() == 0);
}

TEST_CASE("file GPU : durées et attente estimées") {
    LocalScheduler s(1);
    CHECK(s.estimatedDuration("impl_function") == doctest::Approx(300));
    s.setPrior("fix_bug", 100);
    CHECK(s.estimatedDuration("fix_bug") == doctest::Approx(100));
    CHECK(s.estimatedWait(0) == doctest::Approx(0));  // rien en cours

    s.enqueue("a", "fix_bug", 0);
    REQUIRE(s.tryStart("a", 0));
    s.enqueue("b", "fix_bug", 0);
    // a : 100 s estimées, 40 déjà écoulées → 60 ; b en file : 100 → 160 s avant une nouvelle tâche.
    CHECK(s.estimatedWait(40) == doctest::Approx(160));
    s.finish("a", 200);  // mesure : 200 s
    CHECK(s.estimatedDuration("fix_bug") == doctest::Approx(200));
    REQUIRE(s.tryStart("b", 200));
    s.finish("b", 300);  // 100 s → moyenne des deux premières : 150
    CHECK(s.estimatedDuration("fix_bug") == doctest::Approx(150));
    s.enqueue("c", "fix_bug", 300);
    REQUIRE(s.tryStart("c", 300));
    s.finish("c", 301, false);  // abandonnée : ne compte pas
    CHECK(s.estimatedDuration("fix_bug") == doctest::Approx(150));
}

namespace {
struct LaunchSpy {
    int calls = 0;
    bool succeed = true;
    std::string script;
    LocalServer::Launcher fn() {
        return [this](const std::string& s, std::string& err) {
            ++calls;
            script = s;
            if (!succeed) err = "introuvable";
            return succeed;
        };
    }
};
}  // namespace

TEST_CASE("serveur local : déjà prêt") {
    FakeHttp http;
    http.queue.push_back(FakeHttp::ok(R"({"status":"ok"})"));
    LaunchSpy spy;
    LocalServer srv(http, spy.fn());
    srv.ensureUp(0);
    CHECK(srv.state() == LocalServerState::Checking);
    srv.tick(0);
    CHECK(srv.ready());
    CHECK(spy.calls == 0);
    REQUIRE(http.requests.size() == 1);
    CHECK(http.requests[0].url == "http://127.0.0.1:8080/health");
}

TEST_CASE("serveur local : arrêté puis démarré par le script") {
    FakeHttp http;
    LaunchSpy spy;
    LocalServer srv(http, spy.fn());
    srv.settings.startScript = "C:\\llm\\start-llm.ps1";
    // 1re vérification : refus ; puis chargement (503) ; puis prêt.
    http.queue = {FakeHttp::refused(), FakeHttp::ok(R"({"error":"Loading model"})", 503), FakeHttp::ok(R"({"status":"ok"})")};
    srv.ensureUp(0);
    srv.tick(0);
    CHECK(srv.state() == LocalServerState::Starting);
    CHECK(spy.calls == 1);
    CHECK(spy.script == "C:\\llm\\start-llm.ps1");
    srv.tick(1);  // pas encore l'heure de revérifier
    CHECK(http.requests.size() == 1);
    srv.tick(2);  // revérifie
    srv.tick(2);  // 503 : chargement
    CHECK(srv.state() == LocalServerState::Starting);
    CHECK(srv.message() == "modèle en chargement…");
    srv.tick(4);
    srv.tick(4);
    CHECK(srv.ready());
    CHECK(spy.calls == 1);  // lancé une seule fois

    // Un appel échoue ensuite : nouvelle vérification.
    http.queue = {FakeHttp::ok(R"({"status":"ok"})")};
    srv.reportFailure(10);
    CHECK(srv.state() == LocalServerState::Checking);
    srv.tick(10);
    CHECK(srv.ready());
}

TEST_CASE("serveur local : indisponible") {
    SUBCASE("pas de script") {
        FakeHttp http;
        LaunchSpy spy;
        LocalServer srv(http, spy.fn());
        srv.settings.startScript.clear();
        srv.ensureUp(0);
        srv.tick(0);
        CHECK(srv.down());
        CHECK(spy.calls == 0);
        CHECK(srv.message().find("aucun script") != std::string::npos);
    }
    SUBCASE("lancement en échec") {
        FakeHttp http;
        LaunchSpy spy;
        spy.succeed = false;
        LocalServer srv(http, spy.fn());
        srv.settings.startScript = "start.sh";
        srv.ensureUp(0);
        srv.tick(0);
        CHECK(srv.down());
        CHECK(srv.message().find("introuvable") != std::string::npos);
    }
    SUBCASE("délai de démarrage dépassé") {
        FakeHttp http;  // ne répond jamais (refus)
        LaunchSpy spy;
        LocalServer srv(http, spy.fn());
        srv.settings.startScript = "start.sh";
        srv.startTimeoutSeconds = 10;
        srv.ensureUp(0);
        srv.tick(0);
        REQUIRE(srv.state() == LocalServerState::Starting);
        for (int64_t t = 1; t <= 14 && !srv.down(); ++t) {
            srv.tick(t);
            srv.tick(t);
        }
        CHECK(srv.down());
        CHECK(spy.calls == 1);
        // Nouvelle demande plus tard : le script peut être relancé.
        srv.ensureUp(100);
        srv.tick(100);
        CHECK(spy.calls == 2);
    }
}

TEST_CASE("serveur local indisponible : bascule selon le mode") {
    LocalModesSettings s;
    s.mode = EconomyMode::Slow;
    LocalFallback f = localDownFallback(s, "délai dépassé");
    CHECK(f.defaultRouting);
    CHECK(f.warning.find("routage habituel") != std::string::npos);
    s.mode = EconomyMode::UltraLow;
    f = localDownFallback(s, "");
    CHECK_FALSE(f.defaultRouting);
    CHECK(f.model == "haiku");
    CHECK(f.warning.find("haiku") != std::string::npos);
}
