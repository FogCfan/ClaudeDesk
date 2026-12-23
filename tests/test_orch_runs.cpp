#include <doctest/doctest.h>

#include <filesystem>

#include <nlohmann/json.hpp>

#include "claude/OrchRuns.h"
#include "util/Paths.h"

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

TEST_CASE("reprise au lancement : seules les orchestrations marquées, et celles que l'arbitre laisse passer") {
    OrchRuns runs;
    OrchRun& a = runs.add("/p/a");
    OrchRun& b = runs.add("/p/b");
    OrchRun& c = runs.add("/p/c");
    const auto dir = std::filesystem::temp_directory_path();
    runs.arbiter.members = [&] {  // « a » et « b » travaillent dans le même dossier
        std::vector<claude::ArbiterMember> out;
        for (OrchRun* r : runs.all())
            out.push_back({r->project, r->project, util::pathToUtf8(r == &c ? std::filesystem::path() : dir), &r->engine, {}});
        return out;
    };
    for (OrchRun* r : {&a, &b, &c}) r->engine.state = claude::OrchState::Paused;
    a.engine.resumeOnLaunch = b.engine.resumeOnLaunch = true;
    runs.queueLaunchResumes("repris");
    CHECK_FALSE(c.resumeWanted);
    CHECK(runs.nextResume("/p/b") == &b);
    b.engine.state = claude::OrchState::Working;
    CHECK(runs.nextResume("/p/b") == nullptr);
    CHECK(a.resumeWanted);
    CHECK(a.engine.pauseReason.find("/p/b travaille déjà") != std::string::npos);  // la raison de l'attente est visible
    b.engine.state = claude::OrchState::Finished;
    CHECK(runs.nextResume("/p/b") == &a);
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
    CHECK(runs.nextResume("/p/b") == &a);  // bien que « b » soit affichée
    CHECK(runs.nextResume("/p/b") == nullptr);
    CHECK(human.engine.pauseReason == "à votre demande");
}

TEST_CASE("connexion : une pause reprise puis voulue par l'humain reste une pause") {
    OrchRuns runs;
    OrchRun& a = working(runs, "/p/a");
    runs.pauseAll(claude::AutoPause::Auth, "connexion expirée");
    a.engine.state = claude::OrchState::Working;
    a.engine.pause("à votre demande");
    runs.release(claude::AutoPause::Auth, "repris");
    CHECK(runs.nextResume("/p/a") == nullptr);
    CHECK_FALSE(a.autoPaused());
}

TEST_CASE("connexion : nouvelle déconnexion avant la reprise") {
    OrchRuns runs;
    OrchRun& a = working(runs, "/p/a");
    runs.pauseAll(claude::AutoPause::Auth, "connexion expirée");
    runs.release(claude::AutoPause::Auth, "repris");
    runs.pauseAll(claude::AutoPause::Auth, "connexion expirée");
    CHECK(runs.nextResume("/p/a") == nullptr);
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

namespace {

claude::LaunchFacts facts(const std::string& name) {
    claude::LaunchFacts f;
    f.name = name;
    f.agents = 2;
    return f;
}
bool contains(const std::string& s, const std::string& part) { return s.find(part) != std::string::npos; }

// Orchestration non affichée en « laisser finir » : en pause, une tâche encore au travail.
void drain(OrchRun& r) {
    r.engine.fromJson(json::parse(R"({"version": 3, "state": "working", "brainConvId": "c",
        "settings": {"objective": "o"},
        "tasks": [{"agent": "Code", "task": "t", "convId": "a", "sent": true, "done": false, "id": 1}]})"));
    struct : claude::OrchestratorHost {
        std::vector<claude::AgentInfo> agents() override { return {}; }
        std::string openBrain(const std::string&, const std::string&, const std::vector<std::string>&,
                              const std::vector<std::string>&, const std::vector<std::string>&) override { return "c"; }
        std::string openAgent(const std::string&, const std::string&, const std::string&) override { return "a"; }
        bool ensureOpen(const std::string&) override { return true; }
        bool send(const std::string&, const std::string&, const claude::SendOptions&) override { return true; }
        claude::ParticipantStatus status(const std::string&) override {
            claude::ParticipantStatus s;
            s.exists = s.busy = true;
            return s;
        }
        double utilization(const std::string&) override { return 0.1; }
        int64_t resetsAt(const std::string&) override { return 900000; }
        bool isSubscription() override { return true; }
        int64_t now() override { return 1000; }
        std::string projectDir() override { return {}; }
    } h;
    r.engine.state = claude::OrchState::Working;  // la relecture met en pause
    r.engine.finishThenPause(h);
}

}  // namespace

TEST_CASE("synthèses : questions et autorisations d'abord, puis les actives, puis les autres") {
    OrchRuns runs;
    runs.add("repos").engine.state = claude::OrchState::Finished;
    OrchRun& w = runs.add("travaille");
    w.engine.state = claude::OrchState::Working;
    w.engine.settings.maxCostUsd = 0;  // illimité
    OrchRun& q = runs.add("question");
    q.engine.state = claude::OrchState::WaitingHuman;
    q.engine.questionSeq = 3;
    q.engine.questions.resize(1);
    q.engine.questions[0].title = "Quelle base ?";
    runs.add("autorisation").engine.state = claude::OrchState::Working;
    drain(runs.add("finit"));
    const auto list = runs.summarize("travaille", 2000, 0, [](const OrchRun& r) {
        claude::OrchFacts f;
        f.name = "Projet " + r.project;
        f.approvals = r.project == "autorisation" ? 1 : 0;
        f.agents = 2;
        return f;
    });
    std::vector<std::string> ids;
    for (auto& s : list) ids.push_back(s.id);
    CHECK(ids == std::vector<std::string>{"question", "autorisation", "travaille", "finit", "repos"});
    CHECK(list[0].questions == 1);
    CHECK(list[0].questionSeq == 3);
    CHECK(list[0].questionTitle == "Quelle base ?");
    CHECK(list[2].shown);
    CHECK(list[2].name == "Projet travaille");
    CHECK(list[2].budget == -1);
    CHECK(list[3].draining);
    CHECK(list[3].active);
    CHECK(list[3].working == 1);
    CHECK_FALSE(list[3].pauseReason.empty());
    CHECK_FALSE(list[4].active);
    const claude::OrchPool pool = runs.pool(0, 0.3, 0.9);
    CHECK(pool.automatic);
    CHECK(pool.working == 1);
    CHECK(pool.maxAgents >= 4);  // au moins une place par active
    CHECK(runs.pool(2, 0.3, 0.9).maxAgents == 2);
}

TEST_CASE("réponse : refusée si la question a changé, n'est plus attendue ou est vide") {
    OrchRuns runs;
    OrchRun& a = runs.add("a");
    a.engine.state = claude::OrchState::WaitingHuman;
    a.engine.questionSeq = 4;
    CHECK(runs.answerVerdict("a", 4, "oui").ok);
    CHECK(contains(runs.answerVerdict("a", 3, "oui").reason, "a changé"));
    CHECK_FALSE(runs.answerVerdict("a", 4, "  ").ok);
    CHECK_FALSE(runs.answerVerdict("b", 4, "oui").ok);
    a.engine.state = claude::OrchState::Working;
    CHECK_FALSE(runs.answerVerdict("a", 4, "oui").ok);
}

TEST_CASE("lancement et reprise : chaque raison de refus") {
    OrchRuns runs;
    auto why = [&](const claude::LaunchFacts& f, const char* id = "a") { return runs.launchVerdict(id, f).reason; };
    CHECK(runs.launchVerdict("a", facts("A")).ok);
    claude::LaunchFacts f = facts("A");
    f.exists = false;
    CHECK(contains(why(f), "n'existe plus"));
    f = facts("A"), f.agents = 0;
    CHECK(contains(why(f), "aucun agent"));
    f = facts("A"), f.cliFound = false;
    CHECK(contains(why(f), "introuvable"));
    f = facts("A"), f.objectiveMissing = true;
    CHECK(contains(why(f), "objectif"));
    f = facts("A"), f.refusal = "Dépôt pris.", f.conflictId = "z";
    CHECK(why(f) == "Dépôt pris.");
    CHECK(runs.launchVerdict("a", f).conflictId == "z");

    OrchRun& a = runs.add("a");
    a.engine.state = claude::OrchState::Working;
    CHECK(contains(why(facts("A")), "déjà au travail"));
    CHECK(runs.launchVerdict("b", facts("B")).ok);  // une autre au travail ne bloque pas
    a.engine.state = claude::OrchState::Paused;
    CHECK(contains(why(facts("A")), "est en pause"));
    CHECK(runs.resumeVerdict("a", facts("A")).ok);
    drain(a);
    CHECK(contains(why(facts("A")), "finit encore"));
    a.engine.state = claude::OrchState::Finished;
    CHECK(runs.launchVerdict("a", facts("A")).ok);

    CHECK(contains(runs.resumeVerdict("a", facts("A")).reason, "n'est pas en pause"));
    CHECK(contains(runs.resumeVerdict("absent", facts("X")).reason, "n'est pas en pause"));
    a.engine.state = claude::OrchState::Paused;
    runs.add("b").engine.state = claude::OrchState::Working;
    CHECK(runs.resumeVerdict("a", facts("A")).ok);
    f = facts("A"), f.refusal = "Dépôt pris.";
    CHECK(runs.resumeVerdict("a", f).reason == "Dépôt pris.");
}

TEST_CASE("conception et transfert : une orchestration non affichée qui finit ses tâches garde son projet") {
    OrchRuns runs;
    runs.add("affichée");  // au repos : ne doit pas masquer l'autre
    OrchRun& b = runs.add("b");
    CHECK(runs.designVerdict("b", "B").ok);
    CHECK(runs.replaceVerdict("b", "B").ok);
    drain(b);
    CHECK_FALSE(b.engine.running());
    CHECK(contains(runs.designVerdict("b", "B").reason, "finit encore"));
    CHECK(contains(runs.replaceVerdict("b", "B").reason, "finit encore"));
    CHECK(runs.designVerdict("affichée", "A").ok);
    b.engine.state = claude::OrchState::Working;
    CHECK(contains(runs.designVerdict("b", "B").reason, "travaille"));
    CHECK(contains(runs.replaceVerdict("b", "B").reason, "travaille"));
    // Arrêtée : la tâche restée ouverte n'avance plus, elle ne retient plus le projet.
    b.engine.stop();
    CHECK(runs.designVerdict("b", "B").ok);
    CHECK(runs.replaceVerdict("b", "B").ok);
}

TEST_CASE("limite d'usage du compte : toutes les actives en pause, la pause voulue par l'humain intacte") {
    struct : claude::OrchestratorHost {
        std::vector<claude::AgentInfo> agents() override { return {}; }
        std::string openBrain(const std::string&, const std::string&, const std::vector<std::string>&,
                              const std::vector<std::string>&, const std::vector<std::string>&) override { return "c"; }
        std::string openAgent(const std::string&, const std::string&, const std::string&) override { return "a"; }
        bool ensureOpen(const std::string&) override { return true; }
        bool send(const std::string&, const std::string&, const claude::SendOptions&) override { return true; }
        claude::ParticipantStatus status(const std::string&) override { return {}; }
        double utilization(const std::string&) override { return 1.0; }
        int64_t resetsAt(const std::string&) override { return 5000; }
        bool isSubscription() override { return true; }
        int64_t now() override { return 1000; }
        std::string projectDir() override { return {}; }
    } h;
    OrchRuns runs;
    OrchRun& a = runs.add("a");
    OrchRun& b = runs.add("b");
    OrchRun& human = runs.add("humain");
    a.engine.state = claude::OrchState::Working;
    b.engine.state = claude::OrchState::Thinking;
    human.engine.state = claude::OrchState::Working;
    human.engine.pause("mise en pause par vous");

    // Autre compte que celui par défaut : la seule propriétaire.
    CHECK(runs.limitTargets(&b, false) == std::vector<OrchRun*>{&b});
    CHECK(runs.limitTargets(nullptr, false).empty());

    for (OrchRun* r : runs.limitTargets(nullptr, true)) r->engine.limitReached(h, "five_hour");
    CHECK(a.engine.state == claude::OrchState::UsagePause);
    CHECK(b.engine.state == claude::OrchState::UsagePause);
    CHECK(human.engine.state == claude::OrchState::Paused);
    CHECK(human.engine.pauseReason == "mise en pause par vous");
    // Même quand la conversation refusée est la sienne.
    for (OrchRun* r : runs.limitTargets(&human, true)) r->engine.limitReached(h, "five_hour");
    CHECK(human.engine.state == claude::OrchState::Paused);
    CHECK(human.engine.pauseReason == "mise en pause par vous");
}

TEST_CASE("sélecteur de projet : un mot par état, chargé ou relu du disque") {
    claude::OrchSummary s;
    CHECK(std::string(claude::stateWord(s)) == "au repos");
    s.state = claude::OrchState::Working;
    CHECK(std::string(claude::stateWord(s)) == "travaille");
    s.approvals = 1;
    CHECK(std::string(claude::stateWord(s)) == "autorisation");
    s.questions = 1;
    CHECK(std::string(claude::stateWord(s)) == "question");
    s = {};
    s.state = claude::OrchState::Paused;
    CHECK(std::string(claude::stateWord(s)) == "en pause");
    s.draining = true;
    CHECK(std::string(claude::stateWord(s)) == "finit");
    claude::Orchestrator o;
    CHECK(std::string(claude::savedStateWord(o.toJson().dump())).empty());
    o.state = claude::OrchState::Working;  // interrompue : en pause une fois relue
    CHECK(std::string(claude::savedStateWord(o.toJson().dump())) == "en pause");
    o.state = claude::OrchState::WaitingHuman;
    CHECK(std::string(claude::savedStateWord(o.toJson().dump())) == "question");
    o.state = claude::OrchState::Finished;
    CHECK(std::string(claude::savedStateWord(o.toJson().dump())) == "terminée");
    CHECK(std::string(claude::savedStateWord("{illisible")).empty());
}
