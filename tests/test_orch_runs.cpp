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

TEST_CASE("orchestrations chargées : même nom d'agent dans deux projets") {
    OrchRuns runs;
    OrchRun& a = runs.add("/p/a");
    OrchRun& b = runs.add("/p/b");
    a.engine.agentConv["01 Code"] = "conv-a";
    b.engine.agentConv["01 Code"] = "conv-b";
    CHECK(runs.ownerOf("conv-a") == &a);
    CHECK(runs.ownerOf("conv-b") == &b);
    CHECK(runs.size() == 2);
    runs.requestRemove("/p/a");
    CHECK(runs.size() == 1);
}

TEST_CASE("orchestrations chargées : une conversation remplacée ne touche que sa propriétaire") {
    OrchRuns runs;
    OrchRun& a = runs.add("/p/a");
    OrchRun& b = runs.add("/p/b");
    a.engine.brainConvId = "cerveau-a";
    b.engine.brainConvId = "cerveau-b";
    a.engine.agentConv["01 Code"] = "agent-a";
    b.engine.agentConv["01 Code"] = "agent-b";

    runs.conversationReplaced("cerveau-b", "cerveau-b2");
    CHECK(b.engine.brainConvId == "cerveau-b2");
    CHECK(b.engine.changed);
    CHECK(a.engine.brainConvId == "cerveau-a");
    CHECK_FALSE(a.engine.changed);

    runs.conversationReplaced("agent-a", "agent-a2");
    CHECK(a.engine.agentConv["01 Code"] == "agent-a2");
    CHECK(b.engine.agentConv["01 Code"] == "agent-b");

    b.engine.changed = false;
    runs.conversationReplaced("inconnue", "autre");
    CHECK_FALSE(b.engine.changed);
}

TEST_CASE("orchestrations chargées : formulaires distincts à numéro de question égal") {
    OrchRuns runs;
    OrchRun& a = runs.add("/p/a");
    OrchRun& b = runs.add("/p/b");
    claude::HumanQuestion q;
    q.options = {"Oui", "Non (recommandé)"};

    a.form.sync(1, {q});
    CHECK(a.form.sel == std::vector<int>{1});  // option recommandée présélectionnée
    a.form.sel[0] = 0;
    a.form.other[0] = "réponse pour A";
    a.form.extra = "précision pour A";

    b.form.sync(1, {q});
    CHECK(b.form.sel == std::vector<int>{1});
    CHECK(b.form.other[0].empty());
    CHECK(b.form.extra.empty());

    a.form.sync(1, {q});  // même question : la saisie reste
    CHECK(a.form.sel == std::vector<int>{0});
    CHECK(a.form.other[0] == "réponse pour A");
    CHECK(a.form.extra == "précision pour A");

    a.form.sync(2, {q, q});  // question suivante : saisie remise à zéro
    CHECK(a.form.sel == std::vector<int>{1, 1});
    CHECK(a.form.extra.empty());
}

namespace {
OrchRun& working(OrchRuns& runs, const char* project) {
    OrchRun& r = runs.add(project);
    r.engine.state = claude::OrchState::Working;
    return r;
}
std::string plain(const std::string& p) { return p; }
}  // namespace

TEST_CASE("reprise au lancement : la plus récente, la liste, les disparus ; un vieux resumeOnLaunch hors liste ignoré") {
    auto exists = [](const std::string& p) { return p != "/p/disparu"; };
    auto plan = claude::planRestore("/p/recent", {"/p/a", "/p/disparu", "/p/recent", "/p/a"}, exists);
    CHECK(plan.load == std::vector<std::string>{"/p/recent", "/p/a"});  // « /p/vieux », hors liste, n'est pas lu
    CHECK(plan.missing == std::vector<std::string>{"/p/disparu"});
    // Sans liste (settings.json d'avant) : la plus récente seule.
    CHECK(claude::planRestore("/p/recent", {}, exists).load == std::vector<std::string>{"/p/recent"});
    CHECK(claude::planRestore("", {}, exists).load.empty());
}

TEST_CASE("reprise au lancement : seules les orchestrations marquées, une à la fois") {
    OrchRuns runs;
    OrchRun& a = runs.add("/p/a");
    OrchRun& b = runs.add("/p/b");
    OrchRun& c = runs.add("/p/c");
    for (OrchRun* r : {&a, &b, &c}) r->engine.state = claude::OrchState::Paused;
    a.engine.resumeOnLaunch = b.engine.resumeOnLaunch = true;
    runs.queueLaunchResumes("repris");
    CHECK_FALSE(c.resumeWanted);
    CHECK(runs.nextResume("/p/b", plain) == &b);
    b.engine.state = claude::OrchState::Working;
    CHECK(runs.nextResume("/p/b", plain) == nullptr);
    CHECK(a.resumeWanted);
    CHECK(a.engine.pauseReason.find("/p/b") != std::string::npos);  // la raison de l'attente est visible
    b.engine.state = claude::OrchState::Finished;
    CHECK(runs.nextResume("/p/b", plain) == &a);
    CHECK_FALSE(a.resumeWanted);
}

TEST_CASE("connexion : seules les orchestrations qu'elle a mises en pause repartent") {
    OrchRuns runs;
    OrchRun& a = working(runs, "/p/a");
    OrchRun& human = runs.add("/p/b");
    human.engine.state = claude::OrchState::Paused;
    human.engine.pauseReason = "à votre demande";
    CHECK(runs.pauseAll(claude::AutoPause::Auth, "connexion expirée") == 1);
    CHECK(a.engine.state == claude::OrchState::Paused);
    CHECK(a.pausedForAuth);
    CHECK_FALSE(human.pausedForAuth);
    CHECK(a.retained());  // l'humain change de projet : elle reste chargée
    CHECK_FALSE(human.retained());
    runs.release(claude::AutoPause::Api, "");  // un autre événement ne la relève pas
    CHECK_FALSE(a.resumeWanted);
    runs.release(claude::AutoPause::Auth, "repris");
    CHECK(runs.nextResume("/p/b", plain) == &a);  // bien que « b » soit affichée
    CHECK(runs.nextResume("/p/b", plain) == nullptr);
    CHECK(human.engine.pauseReason == "à votre demande");
}

TEST_CASE("connexion : une pause reprise puis voulue par l'humain reste une pause") {
    OrchRuns runs;
    OrchRun& a = working(runs, "/p/a");
    runs.pauseAll(claude::AutoPause::Auth, "connexion expirée");
    a.engine.state = claude::OrchState::Working;
    a.engine.pause("à votre demande");
    runs.release(claude::AutoPause::Auth, "repris");
    CHECK(runs.nextResume("/p/a", plain) == nullptr);
    CHECK_FALSE(a.autoPaused());
}

TEST_CASE("connexion : nouvelle déconnexion avant la reprise") {
    OrchRuns runs;
    OrchRun& a = working(runs, "/p/a");
    runs.pauseAll(claude::AutoPause::Auth, "connexion expirée");
    runs.release(claude::AutoPause::Auth, "repris");
    runs.pauseAll(claude::AutoPause::Auth, "connexion expirée");
    CHECK(runs.nextResume("/p/a", plain) == nullptr);
    CHECK(a.pausedForAuth);
}

TEST_CASE("liste à enregistrer, travail par projet et cibles de la fermeture") {
    OrchRuns runs;
    OrchRun& a = working(runs, "/p/a");
    OrchRun& b = runs.add("/p/b");
    b.engine.state = claude::OrchState::Paused;
    CHECK(runs.stopTargets() == std::vector<OrchRun*>{&a});  // la pause humaine de « b » ne bouge pas
    a.engaged = b.engaged = true;
    CHECK(runs.openList() == std::vector<std::string>{"/p/a", "/p/b"});
    b.engine.state = claude::OrchState::Idle;
    CHECK(runs.openList() == std::vector<std::string>{"/p/a"});
    // « Laisser finir » : tant que la dernière a une tâche en cours, il reste du travail.
    for (OrchRun* r : {&a, &b}) {
        claude::OrchTask t;
        t.sent = true;
        r->engine.tasks.push_back(t);
    }
    auto total = [&] {
        int n = 0;
        for (auto& w : runs.work()) n += w.tasks;
        return n;
    };
    CHECK(total() == 2);
    a.engine.tasks[0].done = true;
    CHECK(total() == 1);
    b.engine.tasks[0].done = true;
    CHECK(total() == 0);
    OrchRuns alone;  // une seule chargée : visée quel que soit son état, comme avant
    OrchRun& solo = alone.add("/p/s");
    solo.engine.state = claude::OrchState::Paused;
    CHECK(alone.stopTargets() == std::vector<OrchRun*>{&solo});
}
