#include <doctest/doctest.h>

#include <chrono>
#include <filesystem>
#include <fstream>

#include "app/DashModel.h"
#include "app/DashSaved.h"
#include "claude/Orchestrator.h"

using claude::OrchState;
using nlohmann::json;
namespace fs = std::filesystem;

namespace {

json saved(const char* state, const char* question = "", const char* window = "") {
    return {{"version", 5},
            {"state", state},
            {"cycle", 7},
            {"humanQuestion", question},
            {"usageWindow", window},
            {"settings", {{"maxCycles", 30}}},
            {"log",
             {{{"t", 100}, {"text", "✓ 01 Code a terminé"}},
              {{"t", 200}, {"text", "✓ 01 Code a terminé"}},
              {{"t", 300}, {"text", "01 Code : processus arrêté."}},
              {{"t", 400}, {"text", "autre chose"}}}}};
}

void check(const json& j) {
    CAPTURE(j.dump());
    claude::Orchestrator o;
    o.fromJson(j);
    const app::DashRecord a = app::dashRecord(j), b = app::dashRecord(o);
    CHECK(a.state == b.state);
    CHECK(a.cycle == b.cycle);
    CHECK(a.maxCycles == b.maxCycles);
    CHECK(a.done == b.done);
    CHECK(a.failed == b.failed);
}

void write(const fs::path& p, const std::string& text) { std::ofstream(p, std::ios::binary) << text; }

}  // namespace

TEST_CASE("tableau de bord : une pause reste visible quand une lecture est demandée") {
    claude::Orchestrator o;
    o.state = OrchState::Paused;
    REQUIRE(o.access.request({"/etc/hosts", "x"}, {}, "/nulle"));
    CHECK_FALSE(o.awaitsAccess());
    CHECK(app::dashSaved(app::dashRecord(o), 0).state == claude::orchStateLabel(OrchState::Paused));
    json j = saved("paused");
    j["access"] = o.access.toJson();
    CHECK(app::dashSaved(app::dashRecord(j), 0).state == claude::orchStateLabel(OrchState::Paused));
    o.state = OrchState::Working;  // plus rien d'autre en cours : la demande est bien ce qu'on attend
    CHECK(app::dashSaved(app::dashRecord(o), 0).waiting);
}

TEST_CASE("tableau de bord : mêmes valeurs qu'un chargement complet") {
    for (const char* state : {"idle", "thinking", "working", "waitingHuman", "paused", "usagePause", "finished", "inconnu"})
        for (const char* question : {"", "Quelle base choisir ?"})
            for (const char* window : {"", "brain", "five_hour"}) check(saved(state, question, window));
    check(json::object());
    // Annonce de pause enregistrée comme une question : ce n'est pas une question.
    claude::Orchestrator o;
    o.fromJson(saved("waitingHuman", "Je me mets en pause jusqu'à la réinitialisation de la limite."));
    check(saved("waitingHuman", "Je me mets en pause jusqu'à la réinitialisation de la limite."));
    check(saved("waitingHuman", "@@PAUSE\nreprise plus tard"));
}

TEST_CASE("tableau de bord : nouvelles depuis le dernier passage") {
    const DashSaved s = app::dashSaved(app::dashRecord(saved("finished")), 100);
    CHECK(s.done == 1);
    CHECK(s.failed == 1);
    CHECK(s.cycle == 7);
    CHECK(s.maxCycles == 30);
    CHECK_FALSE(s.waiting);
    CHECK(s.state == claude::orchStateLabel(OrchState::Finished));
}

TEST_CASE("tableau de bord : relu seulement si le fichier change ; abîmé ou absent") {
    const fs::path dir = fs::temp_directory_path() /
                         ("desk-dash-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(dir);
    const fs::path good = dir / "a.json", broken = dir / "b.json", missing = dir / "c.json";
    write(good, saved("finished").dump());
    write(broken, "{\"cycle\":");
    {
        app::DashSavedStore store;
        auto read = [&] {
            store.refresh({good, broken, missing});
            store.poll(true);
        };
        read();
        CHECK(store.reads() == 2);
        REQUIRE(store.find(good));
        CHECK(store.find(good)->cycle == 7);
        CHECK(store.find(broken) == nullptr);
        CHECK(store.find(missing) == nullptr);
        read();
        CHECK(store.reads() == 2);  // rien n'a changé

        json j = saved("finished");
        j["cycle"] = 12345;  // taille différente
        write(good, j.dump());
        read();
        CHECK(store.reads() == 3);
        CHECK(store.find(good)->cycle == 12345);

        write(good, "{\"cycle\":\"texte\"}");  // type inattendu
        read();
        CHECK(store.find(good) == nullptr);
        fs::remove(broken);
        read();
        CHECK(store.find(broken) == nullptr);

        write(good, saved("paused").dump());
        store.refresh({good});  // fermeture pendant la lecture
    }
    fs::remove_all(dir);
}
