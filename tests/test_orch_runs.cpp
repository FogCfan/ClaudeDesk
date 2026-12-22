#include <doctest/doctest.h>

#include <nlohmann/json.hpp>

#include "claude/OrchRuns.h"

using claude::OrchRun;
using claude::OrchRuns;
using nlohmann::json;

TEST_CASE("orchestrations chargées : recherche par projet, une seule par projet") {
    OrchRuns runs;
    CHECK(runs.find("/p/a") == nullptr);
    OrchRun& a = runs.add("/p/a");
    OrchRun& b = runs.add("/p/b");
    CHECK(runs.find("/p/a") == &a);
    CHECK(runs.find("/p/b") == &b);
    CHECK(&runs.add("/p/a") == &a);
    CHECK(runs.find("/p/c") == nullptr);
    CHECK_FALSE(runs.anyRunning());
    b.engine.state = claude::OrchState::Working;
    CHECK(runs.anyRunning());
}

TEST_CASE("orchestrations chargées : propriétaire d'une conversation") {
    OrchRuns runs;
    OrchRun& a = runs.add("/p/a");
    OrchRun& b = runs.add("/p/b");
    a.engine.brainConvId = "cerveau-a";
    b.engine.brainConvId = "cerveau-b";
    b.engine.agentConv["Code"] = "agent-b";
    claude::OrchTask t;
    t.agent = "Tests";
    t.convId = "tache-a";
    a.engine.tasks.push_back(t);
    CHECK(runs.ownerOf("cerveau-a") == &a);
    CHECK(runs.ownerOf("cerveau-b") == &b);
    CHECK(runs.ownerOf("agent-b") == &b);
    CHECK(runs.ownerOf("tache-a") == &a);
    CHECK(runs.ownerOf("inconnue") == nullptr);
    CHECK(runs.ownerOf("") == nullptr);  // tâche en file, sans conversation
}

TEST_CASE("orchestrations chargées : adresses stables après ajout") {
    OrchRuns runs;
    OrchRun* first = &runs.add("/p/0");
    claude::Orchestrator* engine = &first->engine;
    for (int i = 1; i < 100; ++i) runs.add("/p/" + std::to_string(i));
    CHECK(runs.find("/p/0") == first);
    CHECK(&runs.find("/p/0")->engine == engine);
}

TEST_CASE("orchestrations chargées : retrait différé") {
    OrchRuns runs;
    OrchRun& a = runs.add("/p/a");
    a.engine.brainConvId = "cerveau-a";
    a.engine.state = claude::OrchState::Working;
    runs.requestRemove("/p/a");
    runs.requestRemove("/p/inconnu");
    // Plus trouvée, mais pas détruite : une référence prise avant reste utilisable.
    CHECK(runs.find("/p/a") == nullptr);
    CHECK(runs.ownerOf("cerveau-a") == nullptr);
    CHECK_FALSE(runs.anyRunning());
    CHECK(a.engine.brainConvId == "cerveau-a");
    // Rechargée avant le balayage (projet remplacé au même chemin) : une neuve.
    OrchRun& again = runs.add("/p/a");
    CHECK(&again != &a);
    CHECK(again.engine.brainConvId.empty());
    runs.sweep();
    CHECK(runs.find("/p/a") == &again);
}

TEST_CASE("orchestrations chargées : fichier d'état d'une version précédente relu sans perte") {
    const json old = json::parse(R"({
        "version": 3,
        "settings": {"objective": "Livrer la calculatrice", "maxCycles": 8, "maxParallel": 2, "budgetMode": "medium"},
        "state": "paused", "resumeState": "working", "pauseReason": "pause demandée", "cycle": 3, "spentUsd": 1.25,
        "brainConvId": "cerveau", "agentConv": {"Code": "agent"},
        "tasks": [{"agent": "Code", "task": "Écrire le parseur", "convId": "agent", "cycle": 3, "sent": true,
                   "done": false, "id": 4}],
        "log": [{"t": 1700000000, "text": "Orchestration lancée", "important": false}],
        "questionSeq": 2
    })");
    OrchRuns runs;
    OrchRun& a = runs.add("/p/a");
    a.engine.fromJson(old);
    const json out = a.engine.toJson();

    // Chaque valeur de l'ancien fichier se retrouve dans le nouveau (seul le numéro de version monte).
    const json flat = old.flatten(), written = out.flatten();
    for (auto& [key, value] : flat.items()) {
        if (key == "/version") continue;
        INFO(key);
        REQUIRE(written.contains(key));
        CHECK(written.at(key) == value);
    }
    OrchRun& b = runs.add("/p/b");
    b.engine.fromJson(out);
    CHECK(b.engine.toJson() == out);
}
