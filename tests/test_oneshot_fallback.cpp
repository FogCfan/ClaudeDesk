// Banc : un récap servi par un compte qui ne répond pas repart sur Claude (OneShot::restartOnClaude).
// Le VRAI `claude -p`, deux faux serveurs Messages locaux : aucun appel à Anthropic.
//
// Désactivé par défaut. Pour le lancer (faux serveur : un script qui répond tout de suite, l'autre jamais) :
//   set CLAUDEDESK_ONESHOT_BENCH=http://127.0.0.1:<muet>      (« compte gratuit » qui reste muet)
//   set ANTHROPIC_BASE_URL=http://127.0.0.1:<rapide>          (joue « Claude » pour le processus relancé)
//   set ANTHROPIC_API_KEY=faux
//   desk_tests -tc="banc des récaps*"
#include <doctest/doctest.h>

#include <chrono>
#include <cstdlib>
#include <thread>

#include "claude/CommandLine.h"
#include "claude/OneShot.h"
#include "util/Paths.h"

TEST_CASE("banc des récaps : compte muet → relancé sur Claude" * doctest::skip(std::getenv("CLAUDEDESK_ONESHOT_BENCH") == nullptr)) {
    std::string exe = claude::findClaudeExecutable();
    REQUIRE_MESSAGE(!exe.empty(), "claude introuvable");
    claude::OneShot j;
    j.label = "Récap : banc";
    j.extraEnv = {{"ANTHROPIC_BASE_URL", std::string(std::getenv("CLAUDEDESK_ONESHOT_BENCH"))},
                  {"ANTHROPIC_API_KEY", std::string("faux")}};
    j.account = "oneshot:banc";
    j.fallbackAfterSec = 3;
    int done = 0;
    j.onDone = [&](claude::OneShot&) { ++done; };
    REQUIRE(j.start(exe, "haiku", "Fais un récap : bonjour.", util::pathToUtf8(util::homeDir())));
    bool moved = false;
    auto until = std::chrono::steady_clock::now() + std::chrono::seconds(60);
    while (!j.finished() && std::chrono::steady_clock::now() < until) {
        if (!moved && j.elapsedSec() > j.fallbackAfterSec) {
            CHECK(done == 0);  // le compte muet n'a rien rendu
            REQUIRE(j.restartOnClaude());
            moved = true;
            CHECK(j.account.empty());
            CHECK(j.extraEnv.empty());
        }
        j.update();
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    CHECK(moved);
    REQUIRE(j.finished());
    CHECK(done == 1);  // onDone une seule fois : pas pour l'appel abandonné
    CHECK(j.ok());
    CHECK(j.result() == "Récap de test.");
    CHECK(j.elapsedSec() < 30);  // compté depuis la relance
}
