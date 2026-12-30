#include "app/DemoPanels.h"
#include "claude/Process.h"
#include <doctest/doctest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <map>
#include <thread>

#include <nlohmann/json.hpp>

#include "claude/Friction.h"
#include "claude/ClaudeSession.h"
#include "claude/Orchestrator.h"
#include "util/Paths.h"
#include "util/Strings.h"

using namespace claude;

// ---------------------------------------------------------------------------
// Analyse des directives
// ---------------------------------------------------------------------------

TEST_CASE("orchestrateur : directives @@DELEGUER / @@HUMAIN / @@TERMINE") {
    std::string txt =
        "J'ai regardé le dépôt.\n\n"
        "@@DELEGUER 02 Toolchain & Build\n"
        "Installe la toolchain.\nCritère : `e7twin doctor` vert.\n"
        "@@FIN\n"
        "@@DÉLÉGUER **04 Simulateur Renode**\r\n"
        "Spike Renode.\r\n"
        "@@FIN\r\n";
    Directives d = parseDirectives(txt);
    REQUIRE(d.delegations.size() == 2);
    CHECK(d.delegations[0].agent == "02 Toolchain & Build");
    CHECK(d.delegations[0].task == "Installe la toolchain.\nCritère : `e7twin doctor` vert.");
    CHECK(d.delegations[1].agent == "04 Simulateur Renode");
    CHECK(d.delegations[1].task == "Spike Renode.");
    CHECK(d.delegations[0].lane.empty());
    // Compte d'IA de la tâche : voie= (ou compte=)
    Directives v = parseDirectives("@@DELEGUER 03 Docs | modele=haiku voie=gratuit\nRelis.\n@@FIN\n"
                                   "@@DELEGUER 04 UI | compte=groq-2 effort=low\nFais.\n@@FIN");
    REQUIRE(v.delegations.size() == 2);
    CHECK(v.delegations[0].lane == "gratuit");
    CHECK(v.delegations[0].model == "haiku");
    CHECK(v.delegations[1].lane == "groq-2");
    CHECK(v.delegations[1].effort == "low");
    CHECK_FALSE(d.finished);
    CHECK_FALSE(d.needHuman);

    Directives h = parseDirectives("Bilan\n@@HUMAIN\nQuel UART pour le printf ?\n@@FIN");
    CHECK(h.needHuman);
    CHECK(h.question == "Quel UART pour le printf ?");

    Directives f = parseDirectives("@@TERMINE\nTout est livré et testé.");  // bloc non refermé accepté
    CHECK(f.finished);
    CHECK(f.summary == "Tout est livré et testé.");

    CHECK(parseDirectives("Aucune directive ici. @@DELEGUER en milieu de ligne").empty());
}

TEST_CASE("orchestrateur : correspondance des noms d'agents") {
    std::vector<std::string> a = {"00 Coordination", "01 Modèle de carte", "02 Toolchain & Build", "04 Simulateur Renode"};
    CHECK(matchAgent("02 Toolchain & Build", a) == 2);
    CHECK(matchAgent("02 toolchain & build", a) == 2);
    CHECK(matchAgent("02", a) == 2);
    CHECK(matchAgent("2", a) == 2);
    CHECK(matchAgent("Simulateur", a) == 3);
    CHECK(matchAgent("`01 Modèle de carte`", a) == 1);
    CHECK(matchAgent("Inconnu", a) == -1);
    CHECK(matchAgent("o", a) == -1);  // ambigu
    CHECK(matchAgent("", a) == -1);
}

TEST_CASE("orchestrateur : texte du dernier tour") {
    std::vector<Entry> e(6);
    e[0].kind = EntryKind::User, e[0].text = "ancien";
    e[1].kind = EntryKind::Assistant, e[1].text = "ancienne réponse";
    e[2].kind = EntryKind::User, e[2].text = "nouveau";
    e[3].kind = EntryKind::Assistant, e[3].text = "Je lis.";
    e[4].kind = EntryKind::ToolUse, e[4].text = "Read x";
    e[5].kind = EntryKind::Assistant, e[5].text = "Fini.";
    CHECK(lastTurnText(e) == "Je lis.\n\nFini.");
    Entry sub;
    sub.kind = EntryKind::Assistant, sub.text = "sous-agent", sub.parentToolUseId = "t1";
    e.push_back(sub);
    CHECK(lastTurnText(e) == "Je lis.\n\nFini.");
}

TEST_CASE("orchestrateur : compte rendu = message final de l'agent") {
    auto mk = [](EntryKind k, const std::string& text) {
        Entry e;
        e.kind = k, e.text = text;
        return e;
    };
    std::vector<Entry> e = {mk(EntryKind::User, "tâche"), mk(EntryKind::Assistant, "Je termine l'ajout du test."),
                            mk(EntryKind::ToolUse, "Bash pytest"), mk(EntryKind::Assistant, "**Fait** : test ajouté.")};
    CHECK(finalTurnText(e) == "**Fait** : test ajouté.");
    // Compte rendu écrit, puis un dernier appel d'outil et une ligne : le compte rendu reste entier.
    e.push_back(mk(EntryKind::ToolUse, "Bash git status"));
    e.push_back(mk(EntryKind::Assistant, "Rien d'autre à signaler."));
    CHECK(finalTurnText(e) == "**Fait** : test ajouté.\n\nRien d'autre à signaler.");
    // Sans « Fait » : le texte après le dernier appel d'outil.
    std::vector<Entry> f = {mk(EntryKind::User, "tâche"), mk(EntryKind::Assistant, "Je lis."),
                            mk(EntryKind::ToolUse, "Read x"), mk(EntryKind::Assistant, "Bloqué : fichier absent.")};
    CHECK(finalTurnText(f) == "Bloqué : fichier absent.");
    // Tour terminé sur un appel d'outil (interrompu) : tout le texte du tour.
    f.push_back(mk(EntryKind::ToolUse, "Bash"));
    CHECK(finalTurnText(f) == "Je lis.\n\nBloqué : fichier absent.");
    // « - **Fait :** » et « ## Fait » comptent aussi.
    std::vector<Entry> g = {mk(EntryKind::User, "t"), mk(EntryKind::Assistant, "Avant."), mk(EntryKind::ToolUse, "x"),
                            mk(EntryKind::Assistant, "## Fait\n- tout"), mk(EntryKind::ToolUse, "y")};
    CHECK(finalTurnText(g) == "## Fait\n- tout");
}

TEST_CASE("orchestrateur : résultat promis « en arrière-plan »") {
    auto mk = [](EntryKind k, const std::string& text) {
        Entry e;
        e.kind = k, e.text = text;
        return e;
    };
    std::vector<Entry> e = {mk(EntryKind::User, "Lance la suite complète")};
    Entry bg = mk(EntryKind::ToolUse, "Bash pytest");
    bg.toolInput = "{\n  \"command\": \"pytest\",\n  \"run_in_background\": true\n}";
    bg.toolResult = "Command running in background with ID: bkuxwo9ju. You will be notified when it completes.";
    e.push_back(bg);
    e.push_back(mk(EntryKind::Assistant, "La suite tourne en arrière-plan. Je rendrai le compte rendu une fois le run terminé."));
    CHECK(turnDeferredResult(e));
    // Attendue puis rapportée : rien à relancer.
    e.push_back(mk(EntryKind::ToolUse, "Bash attente"));
    e.push_back(mk(EntryKind::Assistant, "**Fait** : 509 passed."));
    CHECK_FALSE(turnDeferredResult(e));
    // Sans commande en arrière-plan, un texte sans « Fait » n'est pas une promesse.
    std::vector<Entry> f = {mk(EntryKind::User, "t"), mk(EntryKind::ToolUse, "Bash ls"), mk(EntryKind::Assistant, "Je ne peux pas.")};
    CHECK_FALSE(turnDeferredResult(f));
    // Un tour plus ancien ne compte pas.
    std::vector<Entry> g = e;
    g.resize(3);
    g.push_back(mk(EntryKind::User, "suite"));
    g.push_back(mk(EntryKind::Assistant, "Résultat : vert."));
    CHECK_FALSE(turnDeferredResult(g));
}

TEST_CASE("orchestrateur : fichiers modifiés par un agent") {
    auto tool = [](const std::string& name, const std::string& input, int64_t t, bool error = false) {
        Entry e;
        e.kind = EntryKind::ToolUse, e.toolName = name, e.toolInput = input, e.time = t, e.toolError = error;
        return e;
    };
    std::vector<Entry> e = {
        tool("Edit", "{\n  \"file_path\": \"C:\\\\Dev\\\\E7 Twin\\\\e7twin\\\\check.py\",\n  \"old_string\": \"a\"\n}", 100),
        tool("Read", "{\n  \"file_path\": \"C:\\\\Dev\\\\E7 Twin\\\\lu.py\"\n}", 200),
        tool("Write", "{\n  \"file_path\": \"c:/dev/e7 twin/tests/test_i18n.py\",\n  \"content\": \"\\\"file_path\\\"\"\n}", 210),
        tool("Edit", "{\n  \"file_path\": \"C:\\\\Dev\\\\E7 Twin\\\\tests\\\\test_i18n.py\"\n}", 220),
        tool("Edit", "{\n  \"file_path\": \"D:\\\\ailleurs\\\\x.txt\"\n}", 230),
        tool("Edit", "{\n  \"file_path\": \"C:\\\\Dev\\\\E7 Twin\\\\refus.py\"\n}", 240, true),
        tool("NotebookEdit", "{\n  \"notebook_path\": \"C:\\\\Dev\\\\E7 Twin\\\\n.ipynb\"\n}", 250),
    };
    auto f = fileEditsSince(e, 150, "C:\\Dev\\E7 Twin\\");
    REQUIRE(f.size() == 3);
    CHECK(f[0].path == "tests/test_i18n.py");  // deux modifications de suite : une seule ligne, dernière heure
    CHECK(f[0].time == 220);
    CHECK(f[1].path == "D:/ailleurs/x.txt");
    CHECK(f[2].path == "n.ipynb");
    CHECK(fileEditsSince(e, 0, "C:/Dev/E7 Twin")[0].path == "e7twin/check.py");
    CHECK(fileEditsSince(e, 300, "C:/Dev/E7 Twin").empty());
}

// ---------------------------------------------------------------------------
// Moteur, avec un hôte simulé
// ---------------------------------------------------------------------------

namespace {

struct FakeConv {
    ParticipantStatus st;
    std::vector<std::string> received;
    SendOptions last;
};

struct FakeHost : OrchestratorHost {
    std::vector<AgentInfo> agentList = {{"01 Modèle", "faits matériels"}, {"02 Build", "toolchain"}, {"03 Check", "barrière"}};
    std::map<std::string, FakeConv> convs;
    double usage = 0.1, weekly = 0.1;
    bool sub = false;
    int64_t t = 1000;
    std::string brainPrompt;

    std::vector<AgentInfo> agents() override { return agentList; }
    std::vector<std::string> quickAsked;  // conduite automatique
    QuickAnswer quick;
    bool askQuick(const std::string& prompt) override {
        quickAsked.push_back(prompt);
        quick = {QuickAnswer::State::Pending, {}, 0};
        return true;
    }
    QuickAnswer quickAnswer() override { return quick; }
    void quickReply(const std::string& text) { quick = {QuickAnswer::State::Done, text, 0.001}; }
    std::vector<std::string> brainTools;
    std::vector<std::string> interrupted;
    std::vector<std::string> brainRules;
    std::vector<std::string> brainDirs;
    std::string openBrain(const std::string& hint, const std::string& sp, const std::vector<std::string>& tools,
                          const std::vector<std::string>& rules, const std::vector<std::string>& dirs) override {
        brainDirs = dirs;
        brainPrompt = sp;
        brainTools = tools;
        brainRules = rules;
        std::string id = hint.empty() ? "brain" : hint;
        convs[id].st.exists = true;
        return id;
    }
    std::string lastAgentCwd;
    std::string openAgent(const std::string& agent, const std::string& hint, const std::string& cwd = {}) override {
        lastAgentCwd = cwd;
        std::string id = hint.empty() ? "conv:" + agent : hint;
        convs[id].st.exists = true;
        return id;
    }
    bool ensureOpen(const std::string& id) override { return convs.count(id) > 0; }
    bool send(const std::string& id, const std::string& text, const SendOptions& opt) override {
        auto& c = convs[id];
        c.received.push_back(text);
        c.last = opt;
        c.st.busy = true;
        return true;
    }
    ParticipantStatus status(const std::string& id) override {
        auto it = convs.find(id);
        return it == convs.end() ? ParticipantStatus{} : it->second.st;
    }
    double utilization(const std::string& w) override { return w == "five_hour" ? usage : weekly; }
    int64_t resetsAt(const std::string& w) override { return w == "five_hour" ? 5000 : 900000; }
    bool isSubscription() override { return sub; }
    bool api = false;  // facturation par clé API confirmée
    bool apiKeyBilling() override { return api; }
    // Rotation : un premier appel lance le « récap » (renvoie ""), le suivant crée la nouvelle conversation.
    std::map<std::string, int> rotateCalls;
    int rotations = 0;
    std::string rotate(const std::string& agent, const std::string& id) override {
        if (rotateCalls[id]++ == 0) return {};
        ++rotations;
        std::string nid = id + "#" + std::to_string(rotations);
        convs[nid].st.exists = true;
        (void)agent;
        return nid;
    }
    int64_t now() override { return t; }
    std::vector<std::string> notified;
    void notifyUser(const std::string& text) override { notified.push_back(text); }
    int permissions = 0;
    int pendingPermissions() override { return permissions; }
    std::string projDir;
    std::string projectDir() override { return projDir; }
    CommandRunner* git = nullptr;
    CommandRunner* gitRunner() override { return git; }
    void interrupt(const std::string& id) override { interrupted.push_back(id); }
    std::vector<std::pair<std::string, std::string>> steered;  // conversation, message
    bool steer(const std::string& id, const std::string& text) override {
        if (!convs[id].st.toolRunning) return false;
        steered.push_back({id, text});
        return true;
    }
    std::vector<std::string> forced;
    void forceStop(const std::string& id) override {
        forced.push_back(id);
        convs[id].st.busy = false;
        convs[id].st.stopped = true;
    }
    std::map<std::string, std::vector<FileEdit>> reads;
    std::vector<FileEdit> readsSince(const std::string& id, int64_t since) override {
        std::vector<FileEdit> out;
        for (auto& f : reads[id])
            if (f.time >= since) out.push_back(f);
        return out;
    }
    std::map<std::string, std::vector<AddedText>> added;
    std::vector<AddedText> addedSince(const std::string& id, int64_t) override { return added[id]; }
    std::map<std::string, std::vector<FileEdit>> edits;
    std::vector<FileEdit> editsSince(const std::string& id, int64_t since) override {
        std::vector<FileEdit> out;
        for (auto& f : edits[id])
            if (f.time >= since) out.push_back(f);
        return out;
    }

    // Simule la fin d'un tour.
    void answer(const std::string& id, const std::string& text, double cost = 0.5) {
        auto& c = convs[id];
        c.st.busy = false;
        c.st.turns++;
        c.st.costUsd += cost;
        c.st.lastText = text;
        c.st.lastTurnAt = t;
    }
};

}  // namespace

TEST_CASE("orchestrateur : titre= nomme la tâche, mal fermé ou trop long il ne la fait pas perdre") {
    Directives d = parseDirectives("@@DELEGUER 01 Modèle | modele=sonnet titre=\"Mode | ne pas déranger\" effort=low\nA.\n@@FIN\n"
                                   "@@DELEGUER 02 Build | titre=\"Jamais fermé modele=haiku\nB.\n@@FIN\n"
                                   "@@DELEGUER 03 Check titre=« " + std::string(300, 'z') + " »\nC.\n@@FIN");
    REQUIRE(d.delegations.size() == 3);
    CHECK(d.delegations[0].agent == "01 Modèle");
    CHECK(d.delegations[0].model == "sonnet");
    CHECK(d.delegations[0].effort == "low");
    CHECK(d.delegations[1].agent == "02 Build");
    CHECK(d.delegations[1].model == "haiku");
    CHECK(d.delegations[1].task == "B.");
    CHECK(d.delegations[2].agent == "03 Check");
    CHECK(d.delegations[2].task == "C.");
    FakeHost h;
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.maxParallel = 3;
    REQUIRE(o.start(h));
    CHECK(h.brainPrompt.find("titre=") != std::string::npos);
    h.answer("brain", "@@DELEGUER 01 Modèle | titre=\"Mode ne pas déranger\"\nReprends la zone des réglages.\n@@FIN");
    o.tick(h);
    h.answer("conv:01 Modèle", "**Fait** : A.");
    o.tick(h);
    CHECK(h.convs["brain"].received.back().find("**Tâche :** Mode ne pas déranger\n") != std::string::npos);
    bool named = false;
    for (auto& e : o.log) named = named || e.text.find("→ 01 Modèle : Mode ne pas déranger") != std::string::npos;
    CHECK(named);
    Orchestrator o2;
    o2.fromJson(o.toJson());
    CHECK(o2.toJson()["tasks"][0].value("title", "") == "Mode ne pas déranger");
}

TEST_CASE("orchestrateur : cycle complet jusqu'à @@TERMINE") {
    FakeHost h;
    Orchestrator o;
    o.settings.objective = "Construire E7 Twin";
    o.settings.maxParallel = 1;
    REQUIRE(o.start(h));
    CHECK(o.state == OrchState::Thinking);
    CHECK(h.brainPrompt.find("@@DELEGUER") != std::string::npos);
    REQUIRE(h.convs["brain"].received.size() == 1);
    CHECK(h.convs["brain"].received[0].find("02 Build") != std::string::npos);
    CHECK(h.convs["brain"].last.permissionMode == "dontAsk");  // lecture seule par défaut

    o.tick(h);  // le cerveau réfléchit encore
    CHECK(o.state == OrchState::Thinking);

    h.answer("brain", "Plan.\n@@DELEGUER 02\nInstalle.\n@@FIN\n@@DELEGUER 01 Modèle\nÉcris le YAML.\n@@FIN");
    o.tick(h);
    CHECK(o.state == OrchState::Working);
    CHECK(o.cycle == 1);
    REQUIRE(o.tasks.size() == 2);
    // Un seul agent à la fois (maxParallel = 1)
    CHECK(h.convs["conv:02 Build"].received.size() == 1);
    CHECK(h.convs["conv:02 Build"].received[0].find("Installe.") != std::string::npos);
    CHECK(h.convs.count("conv:01 Modèle") == 0);

    h.answer("conv:02 Build", "Fait : toolchain installée.");
    o.tick(h);
    CHECK(h.convs["conv:01 Modèle"].received.size() == 1);
    CHECK(o.state == OrchState::Working);

    h.answer("conv:01 Modèle", "Fait : YAML écrit.");
    o.tick(h);
    CHECK(o.state == OrchState::Thinking);
    REQUIRE(h.convs["brain"].received.size() == 2);
    const std::string& rep = h.convs["brain"].received[1];
    CHECK(rep.find("toolchain installée") != std::string::npos);
    CHECK(rep.find("YAML écrit") != std::string::npos);
    CHECK(o.spentUsd == doctest::Approx(1.5));  // cerveau 0,5 + 2 agents

    h.answer("brain", "Tout est vérifié.\n@@TERMINE\nLivré.\n@@FIN");
    o.tick(h);
    CHECK(o.state == OrchState::Finished);
    CHECK(o.finalSummary == "Livré.");
    CHECK_FALSE(o.running());
}

TEST_CASE("orchestrateur : discussion après la fin, une question relance l'orchestration (cas réel)") {
    FakeHost h;
    Orchestrator o;
    o.settings.objective = "x";
    REQUIRE(o.start(h));
    h.answer("brain", "@@TERMINE\nLivré.\n@@FIN");
    o.tick(h);
    REQUIRE(o.state == OrchState::Finished);
    o.tick(h);  // la réponse déjà traitée n'est pas relue
    CHECK(o.state == OrchState::Finished);

    // Simple discussion (pas de directive) : l'orchestration reste terminée.
    h.answer("brain", "Oui : le dashboard web fait office d'interface.");
    o.tick(h);
    CHECK(o.state == OrchState::Finished);

    // Le cerveau propose du travail en posant une question : elle devient cliquable (WaitingHuman).
    h.answer("brain", "Explications.\n@@HUMAIN\nVoulez-vous cet exemple ?\n- [ ] Oui, HP et HE (recommandé)\n- [ ] Non\n@@FIN");
    o.tick(h);
    REQUIRE(o.state == OrchState::WaitingHuman);
    REQUIRE(o.questions.size() == 1);
    CHECK(o.questions[0].options.size() == 2);
    CHECK(o.finalSummary == "Livré.");  // le bilan précédent reste lisible

    REQUIRE(o.answerHuman(h, "Oui, HP et HE"));
    CHECK(o.state == OrchState::Thinking);
    h.answer("brain", "@@DELEGUER 02 | modele=sonnet\nÉcris l'exemple.\n@@FIN");
    o.tick(h);
    CHECK(o.state == OrchState::Working);
    CHECK(h.convs["conv:02 Build"].received.size() == 1);
}

TEST_CASE("orchestrateur : discussion directe sans directive, ni relance ni bilan forcé") {
    FakeHost h;
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.maxParallel = 2;
    REQUIRE(o.start(h));
    CHECK(h.brainPrompt.find("Quand l'humain t'écrit directement") != std::string::npos);

    // Question en attente : vous posez une question à côté, il répond simplement → la question reste posée.
    h.answer("brain", "@@HUMAIN\nQuel UART ?\n- [ ] UART2\n- [ ] UART4\n@@FIN");
    o.tick(h);
    REQUIRE(o.state == OrchState::WaitingHuman);
    size_t sent = h.convs["brain"].received.size();
    h.answer("brain", "L'UART2 est relié au connecteur J4, l'UART4 au débogueur.");
    o.tick(h);
    CHECK(o.state == OrchState::WaitingHuman);
    CHECK(o.questions.size() == 1);
    CHECK(h.convs["brain"].received.size() == sent);  // pas de « Ta réponse ne contient aucune directive »

    // Réponse à la question → délégations → l'équipe travaille.
    REQUIRE(o.answerHuman(h, "UART2"));
    h.answer("brain", "@@DELEGUER 01\na\n@@FIN\n@@DELEGUER 02\nb\n@@FIN");
    o.tick(h);
    REQUIRE(o.state == OrchState::Working);
    o.tick(h);
    CHECK(o.tasks.size() == 2);

    // Pendant le travail : simple discussion → l'équipe continue, rien n'est relancé.
    sent = h.convs["brain"].received.size();
    h.answer("brain", "Le build se lance avec `cmake --build`.");
    o.tick(h);
    CHECK(o.state == OrchState::Working);
    CHECK(o.tasks.size() == 2);
    CHECK(h.convs["brain"].received.size() == sent);

    // Pendant le travail : la discussion aboutit à une délégation → appliquée.
    h.answer("brain", "Bonne idée.\n@@DELEGUER 03\nVérifie le README.\n@@FIN");
    o.tick(h);
    CHECK(o.tasks.size() == 3);
    CHECK(h.convs.count("conv:03 Check") == 0);  // en file : deux agents travaillent déjà (maxParallel = 2)
    o.tick(h);  // déjà lue : pas de doublon
    CHECK(o.tasks.size() == 3);
    h.answer("conv:01 Modèle", "ok");
    o.tick(h);
    CHECK(h.convs["conv:03 Check"].received.size() == 1);
}

TEST_CASE("orchestrateur : sauvegarde ancienne en plein travail, la dernière réponse n'est pas rejouée") {
    FakeHost h;
    Orchestrator o;
    o.settings.objective = "x";
    REQUIRE(o.start(h));
    h.answer("brain", "@@DELEGUER 01\na\n@@FIN");
    o.tick(h);
    REQUIRE(o.state == OrchState::Working);
    auto j = o.toJson();
    j.erase("brainSeenTurns");  // fichier d'une version précédente
    Orchestrator o2;
    o2.fromJson(j);
    o2.resume(h);
    o2.tick(h);
    o2.tick(h);
    CHECK(o2.tasks.size() == 1);
}

TEST_CASE("orchestrateur : bilan et question dans la même réponse : la question l'emporte") {
    FakeHost h;
    Orchestrator o;
    o.settings.objective = "x";
    REQUIRE(o.start(h));
    h.answer("brain", "@@TERMINE\nFait.\n@@FIN\n@@HUMAIN\nJe continue avec la suite ?\n- [ ] Oui\n- [ ] Non\n@@FIN");
    o.tick(h);
    CHECK(o.state == OrchState::WaitingHuman);
    CHECK(o.finalSummary == "Fait.");
}

TEST_CASE("orchestrateur : agent inconnu, relance sans directive, question humaine") {
    FakeHost h;
    Orchestrator o;
    o.settings.objective = "x";
    REQUIRE(o.start(h));

    h.answer("brain", "Je réfléchis…");  // pas de directive → relance
    o.tick(h);
    CHECK(o.state == OrchState::Thinking);
    REQUIRE(h.convs["brain"].received.size() == 2);
    CHECK(h.convs["brain"].received[1].find("aucune directive") != std::string::npos);

    h.answer("brain", "@@DELEGUER 99 Fantôme\nx\n@@FIN");  // agent inconnu → compte rendu d'échec immédiat
    o.tick(h);
    CHECK(o.state == OrchState::Thinking);
    CHECK(h.convs["brain"].received.back().find("Agent inconnu") != std::string::npos);

    h.answer("brain", "@@HUMAIN\nQuel UART ?\n@@FIN");
    o.tick(h);
    CHECK(o.state == OrchState::WaitingHuman);
    CHECK(o.humanQuestion == "Quel UART ?");
    o.tick(h);
    CHECK(o.state == OrchState::WaitingHuman);

    // L'utilisateur répond dans la conversation ; le cerveau délègue ensuite.
    h.answer("brain", "Merci.\n@@DELEGUER 03\nVérifie.\n@@FIN");
    o.tick(h);
    CHECK(o.state == OrchState::Working);
    CHECK(h.convs["conv:03 Check"].received.size() == 1);
}

TEST_CASE("orchestrateur : délégation + question dans la même réponse, réponse donnée dans la conversation") {
    // Cas réel (Harvest) : « je confie les contrats à 01 et, en parallèle, je vous demande le feu vert pour le push ».
    FakeHost h;
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.maxParallel = 2;
    REQUIRE(o.start(h));
    CHECK(h.brainPrompt.find("partent tout de suite, sans attendre la réponse") != std::string::npos);
    h.answer("brain", "@@DELEGUER 01 | modele=opus\nÉcris les contrats.\n@@FIN\n"
                      "@@HUMAIN\nOn pousse sur GitHub ?\n- [ ] Oui (recommandé)\n- [ ] Non\n@@FIN");
    o.tick(h);
    REQUIRE(o.state == OrchState::WaitingHuman);
    o.tick(h);
    // La tâche part pendant la question (avant : jetée, et le cerveau attendait un compte rendu qui ne venait pas).
    REQUIRE(o.tasks.size() == 1);
    CHECK(h.convs["conv:01 Modèle"].received.size() == 1);

    // L'humain répond dans la conversation ; le cerveau en prend acte et attend 01 (@@ATTENDRE) : question réglée.
    h.answer("brain", "C'est noté.\n@@ATTENDRE\nCompte rendu de 01.\n@@FIN");
    o.tick(h);
    CHECK(o.state == OrchState::Working);
    CHECK(o.questions.empty());
    CHECK(o.humanQuestion.empty());
}

TEST_CASE("orchestrateur : réponse par la carte alors qu'aucun agent ne travaille") {
    FakeHost h;
    Orchestrator o;
    o.settings.objective = "x";
    REQUIRE(o.start(h));
    h.answer("brain", "@@HUMAIN\nQuel UART ?\n- [ ] UART2\n- [ ] UART4\n@@FIN");
    o.tick(h);
    REQUIRE(o.state == OrchState::WaitingHuman);
    REQUIRE(o.answerHuman(h, "UART2"));
    CHECK(h.convs["brain"].received.back().find("Aucun agent ne travaille") != std::string::npos);
}

TEST_CASE("orchestrateur : garde-fous budget, cycles, usage et plantage") {
    SUBCASE("budget") {
        FakeHost h;
        Orchestrator o;
        o.settings.objective = "x";
        o.settings.maxCostUsd = 1.0;
        o.settings.strictBudget = false;
        o.settings.budgetTolerance = 0;
        REQUIRE(o.start(h));
        h.answer("brain", "@@DELEGUER 01\na\n@@FIN", 1.2);  // le cerveau seul dépasse le budget
        o.tick(h);
        CHECK(o.state == OrchState::Paused);
        CHECK(o.pauseReason.find("budget") != std::string::npos);
        CHECK(h.convs.count("conv:01 Modèle") == 0);
        o.settings.maxCostUsd = 10;
        o.resume(h);
        o.tick(h);
        CHECK(h.convs["conv:01 Modèle"].received.size() == 1);
    }
    SUBCASE("cycles") {
        FakeHost h;
        Orchestrator o;
        o.settings.objective = "x";
        o.settings.maxCycles = 1;
        REQUIRE(o.start(h));
        h.answer("brain", "@@DELEGUER 01\na\n@@FIN");
        o.tick(h);
        h.answer("conv:01 Modèle", "ok");
        o.tick(h);
        CHECK(o.state == OrchState::Paused);
        CHECK(o.pauseReason.find("cycles") != std::string::npos);
        o.settings.maxCycles = 5;
        o.resume(h);
        o.tick(h);
        CHECK(o.state == OrchState::Thinking);
        CHECK(h.convs["brain"].received.size() == 2);
    }
    SUBCASE("plus aucun cycle : la discussion confie du travail, il attend la reprise et cela se voit (cas Harvest)") {
        FakeHost h;
        Orchestrator o;
        o.settings.objective = "x";
        o.settings.maxCycles = 1;
        REQUIRE(o.start(h));
        h.answer("brain", "@@DELEGUER 01\na\n@@FIN");
        o.tick(h);
        h.answer("conv:01 Modèle", "ok");
        o.tick(h);
        REQUIRE(o.state == OrchState::Paused);
        CHECK(o.cyclesExhausted());
        CHECK_FALSE(o.directivesWaiting());

        // Vous écrivez au cerveau, il « fait ajouter » quelque chose : rien ne part, mais c'est signalé.
        h.answer("brain", "Je fais ajouter ces principes.\n@@DELEGUER 02\nb\n@@FIN");
        o.tick(h);
        CHECK(o.state == OrchState::Paused);
        CHECK(h.convs.count("conv:02 Build") == 0);
        CHECK(o.directivesWaiting());
        CHECK(o.log.back().text.find("rien ne partira avant la reprise") != std::string::npos);
        size_t logs = o.log.size();
        o.tick(h);
        CHECK(o.log.size() == logs);  // signalé une seule fois

        // Une réponse suivante sans directive ne fait pas oublier le travail confié.
        h.answer("brain", "D'accord, c'est noté.");
        o.tick(h);
        CHECK(o.directivesWaiting());

        // Rechargement (ClaudeDesk relancé) : l'état est gardé.
        Orchestrator o2;
        o2.fromJson(o.toJson());
        CHECK(o2.cyclesExhausted());
        CHECK(o2.directivesWaiting());

        // « +10 cycles et reprendre » : le travail confié part.
        o.addCyclesAndResume(h, 10);
        CHECK(o.settings.maxCycles == 11);
        CHECK_FALSE(o.cyclesExhausted());
        CHECK_FALSE(o.directivesWaiting());
        o.tick(h);
        CHECK(o.running());  // Thinking : le compte rendu de 01, resté en attente pendant la pause, part au cerveau
        CHECK(h.convs["conv:02 Build"].received.size() == 1);
    }
    SUBCASE("ancienne sauvegarde en pause de cycles : reconnue par sa raison") {
        Orchestrator o;
        nlohmann::json j = Orchestrator().toJson();
        j["state"] = "paused";
        j["pauseReason"] = "nombre maximal de cycles atteint (20) — augmentez-le puis reprenez";
        j.erase("cyclePause");
        o.fromJson(j);
        CHECK(o.cyclesExhausted());
    }
    SUBCASE("usage") {
        FakeHost h;
        Orchestrator o;
        o.settings.objective = "x";
        REQUIRE(o.start(h));
        h.usage = 0.95;
        h.answer("brain", "@@DELEGUER 01\na\n@@FIN");
        o.tick(h);
        CHECK(o.state == OrchState::UsagePause);
        o.tick(h);
        CHECK(o.state == OrchState::UsagePause);
        h.t = 6000;  // après la réinitialisation de la fenêtre
        o.tick(h);
        CHECK(o.state == OrchState::Working);
        o.tick(h);
        CHECK(h.convs["conv:01 Modèle"].received.size() == 1);
    }
    SUBCASE("agent planté") {
        FakeHost h;
        Orchestrator o;
        o.settings.objective = "x";
        REQUIRE(o.start(h));
        h.answer("brain", "@@DELEGUER 01\na\n@@FIN");
        o.tick(h);
        auto& c = h.convs["conv:01 Modèle"];
        c.st.busy = false;
        c.st.stopped = true;  // processus mort, aucun tour terminé
        o.tick(h);
        CHECK(o.state == OrchState::Thinking);
        CHECK(h.convs["brain"].received.back().find("ÉCHEC") != std::string::npos);
    }
}

TEST_CASE("orchestrateur : sauvegarde et reprise après fermeture") {
    FakeHost h;
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.maxParallel = 2;
    REQUIRE(o.start(h));
    h.answer("brain", "@@DELEGUER 01\na\n@@FIN\n@@DELEGUER 02\nb\n@@FIN");
    o.tick(h);
    REQUIRE(o.state == OrchState::Working);

    Orchestrator r;
    r.fromJson(o.toJson());
    CHECK(r.state == OrchState::Paused);
    CHECK(r.resumeState() == OrchState::Working);
    CHECK(r.settings.maxParallel == 2);
    CHECK(r.tasks.size() == 2);
    CHECK(r.agentConv.size() == 2);

    // Après redémarrage : processus disparus, aucun tour terminé → tâches renvoyées.
    for (auto& [id, c] : h.convs) c.st.busy = false;
    r.resume(h);
    CHECK(r.state == OrchState::Working);
    r.tick(h);
    CHECK(h.convs["conv:01 Modèle"].received.size() == 2);
    CHECK(h.convs["conv:02 Build"].received.size() == 2);
}

// ---------------------------------------------------------------------------
// Modèles, questions, budgets
// ---------------------------------------------------------------------------

TEST_CASE("orchestrateur : modèle et effort par délégation") {
    Directives d = parseDirectives("@@DELEGUER 04 Simulateur | modele=Opus effort=high\nSpike.\n@@FIN\n"
                                   "@@DELEGUER 02 Build | modèle=haiku, effort=low\nDoc.\n@@FIN\n"
                                   "@@DELEGUER 01 Modèle\nYAML.\n@@FIN");
    REQUIRE(d.delegations.size() == 3);
    CHECK(d.delegations[0].agent == "04 Simulateur");
    CHECK(d.delegations[0].model == "opus");
    CHECK(d.delegations[0].effort == "high");
    CHECK(d.delegations[1].model == "haiku");
    CHECK(d.delegations[1].effort == "low");
    CHECK(d.delegations[2].model.empty());

    std::vector<std::string> all = {"haiku", "sonnet", "opus", "fable"};
    std::vector<std::string> eco = {"haiku", "sonnet"};
    CHECK(clampModel("opus", all) == "opus");
    CHECK(clampModel("", all).empty());
    CHECK(clampModel("opus", eco) == "sonnet");  // plafonné au plus capable autorisé
    CHECK(clampModel("claude-opus-5-5", eco) == "sonnet");
    CHECK(clampModel("", eco) == "sonnet");  // liste restreinte : jamais le défaut du CLI
    CHECK(clampModel("haiku", {"sonnet", "opus"}) == "sonnet");  // rien en dessous : le plus modeste
    CHECK(clampEffort("max", "high") == "high");
    CHECK(clampEffort("low", "high") == "low");
    CHECK(clampEffort("xhigh", "") == "xhigh");
    CHECK(clampEffort("bizarre", "high").empty());

    FakeHost h;
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.allowedModels = eco;
    o.settings.maxEffort = "medium";
    o.settings.defaultWorkerModel = "haiku";
    REQUIRE(o.start(h));
    CHECK(h.convs["brain"].last.model == "sonnet");  // orchestrateur : le plus capable autorisé
    h.answer("brain", "@@DELEGUER 01 | modele=opus effort=max\na\n@@FIN\n@@DELEGUER 02\nb\n@@FIN");
    o.tick(h);
    CHECK(h.convs["conv:01 Modèle"].last.model == "sonnet");
    CHECK(h.convs["conv:01 Modèle"].last.effort == "medium");
    CHECK(h.convs["conv:02 Build"].last.model == "haiku");  // défaut des agents
    CHECK(o.tasks[0].model == "sonnet");
}

TEST_CASE("orchestrateur : questions à options") {
    Directives d = parseDirectives("@@HUMAIN\nQuel UART pour le printf ?\n- UART2 (recommandé)\n- UART4\n- LPUART\n@@FIN\n"
                                   "@@HUMAIN\nOn publie sur GitHub ?\n@@FIN");
    REQUIRE(d.questions.size() == 2);
    CHECK(d.questions[0].text == "Quel UART pour le printf ?");
    REQUIRE(d.questions[0].options.size() == 3);
    CHECK(d.questions[0].options[0] == "UART2 (recommandé)");
    CHECK(d.questions[1].options.empty());
    CHECK(splitQuestion("Choix :\n1. Renode\n2) QEMU").options.size() == 2);
    CHECK(splitQuestion("Choix :\nA) Renode\nB) QEMU").options.size() == 2);
    CHECK(splitQuestion("Une seule ligne :\n- seule option").options.empty());

    FakeHost h;
    Orchestrator o;
    o.settings.objective = "x";
    REQUIRE(o.start(h));
    h.answer("brain", "@@HUMAIN\nQuel UART ?\n- UART2\n- UART4\n@@FIN");
    o.tick(h);
    REQUIRE(o.state == OrchState::WaitingHuman);
    CHECK(o.questions.size() == 1);
    int seq = o.questionSeq;
    CHECK(o.answerHuman(h, "Quel UART ? → UART2"));
    CHECK(o.state == OrchState::Thinking);
    CHECK(h.convs["brain"].received.back().find("UART2") != std::string::npos);
    CHECK(o.questions.empty());
    REQUIRE(o.qaHistory.size() == 1);
    CHECK(o.qaHistory[0].answer == "Quel UART ? → UART2");
    CHECK(o.questionSeq == seq);
}

TEST_CASE("orchestrateur : budget strict, phase finale puis conclusion") {
    FakeHost h;
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.maxCostUsd = 2.0;
    o.settings.budgetTolerance = 0;  // sans marge : arrêt pile à la cible
    o.settings.maxParallel = 1;
    REQUIRE(o.start(h));
    CHECK_FALSE(o.subscription);
    h.answer("brain", "@@DELEGUER 01\na\n@@FIN\n@@DELEGUER 02\nb\n@@FIN", 0.5);
    o.tick(h);
    h.answer("conv:01 Modèle", "ok", 1.6);  // 2,1 $ : budget dépassé, la tâche 02 ne part pas
    o.tick(h);
    CHECK(h.convs.count("conv:02 Build") == 0);
    CHECK(o.tasks[1].failed);
    CHECK(o.finalPhase());
    CHECK(o.state == OrchState::Thinking);
    CHECK(h.convs["brain"].received.back().find("BUDGET ÉPUISÉ") != std::string::npos);

    // L'orchestrateur tente encore de déléguer : pause, rien n'est envoyé.
    h.answer("brain", "@@DELEGUER 02\nb\n@@FIN", 0.1);
    o.tick(h);
    CHECK(o.state == OrchState::Paused);
    CHECK(h.convs.count("conv:02 Build") == 0);
}

TEST_CASE("orchestrateur : phase finale annoncée à 75 % du budget") {
    FakeHost h;
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.maxCostUsd = 2.0;
    REQUIRE(o.start(h));
    h.answer("brain", "@@DELEGUER 01\na\n@@FIN", 0.5);
    o.tick(h);
    h.answer("conv:01 Modèle", "ok", 1.0);  // 1,5 / 2 $
    o.tick(h);
    CHECK(h.convs["brain"].received.back().find("Phase finale") != std::string::npos);
    CHECK_FALSE(o.finalPhase());
}

TEST_CASE("orchestrateur : budget en part de ce qui reste dans la session") {
    FakeHost h;
    h.sub = true;
    h.usage = 0.30;  // 60 points restent avant le plafond de 90 %
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.sessionShare = 0.5;  // la moitié de ce qui reste : 30 points
    o.settings.strictBudget = false;
    REQUIRE(o.start(h));
    CHECK(o.subscription);
    CHECK(o.sessionAllowance() == doctest::Approx(0.30));
    CHECK(o.budgetFraction() == doctest::Approx(0.0));
    CHECK(h.convs["brain"].received[0].find("ce qui restait") != std::string::npos);
    h.usage = 0.38;
    h.answer("brain", "@@DELEGUER 01\na\n@@FIN");
    o.tick(h);
    CHECK(o.windowSpent == doctest::Approx(0.08));
    CHECK(o.budgetFraction() == doctest::Approx(0.08 / 0.30));
    // Ces comptes valent pour la session mesurée (réinitialisation à 5000) : plus après sa fin, ni dans une
    // session suivante — une orchestration terminée ne les remet plus à zéro elle-même.
    CHECK_FALSE(o.windowStale(5000, h.t));
    CHECK(o.windowStale(5000 + 5 * 3600, h.t));
    CHECK(o.windowStale(5000, 5100));
    CHECK(o.budgetLabel().find("limite de 5 h") != std::string::npos);
    h.usage = 0.62;  // 32 points sur 30 : cible dépassée, mais dans la tolérance (+15 %) — on continue
    h.answer("conv:01 Modèle", "ok");
    o.tick(h);
    CHECK(o.state == OrchState::Thinking);
    CHECK(h.convs["brain"].received.back().find("Cible atteinte") != std::string::npos);
    h.answer("brain", "@@DELEGUER 01\nfinir\n@@FIN");
    o.tick(h);
    REQUIRE(o.state == OrchState::Working);
    h.usage = 0.66;  // 36 points sur 30 : au-delà de la tolérance
    h.answer("conv:01 Modèle", "ok");
    o.tick(h);
    CHECK(o.state == OrchState::UsagePause);  // abonnement : on attend la session suivante
    CHECK(o.pauseReason.find("réinitialisation de la limite de 5 h") != std::string::npos);
    CHECK(o.pauseReasonAt(h.t).find("(dans 1 h 06 min 40 s)") != std::string::npos);  // jusqu'à 5000, décompté

    // Nouvelle session de 5 h : budget renouvelé sur ce qui reste, l'orchestration repart seule.
    h.usage = 0.04;
    o.tick(h);
    CHECK(o.sessionAllowance() == doctest::Approx(0.43));  // moitié des 86 points qui restent
    CHECK(o.windowSpent == doctest::Approx(0.0));           // nouvelle référence : l'usage actuel de la session
    CHECK(o.usageSpent == doctest::Approx(0.36));           // total toutes sessions
    CHECK(o.state == OrchState::Working);

    // Forcer le mode API malgré l'abonnement, ou l'inverse
    o.settings.budgetMode = "api";
    CHECK_FALSE(Orchestrator::resolveSubscription(o.settings, true));
    o.settings.budgetMode = "subscription";
    CHECK(Orchestrator::resolveSubscription(o.settings, false));
}

TEST_CASE("orchestrateur : niveau bas en fin de session, sans fausse alerte") {
    // Cas réel : 13 % utilisés dans une session neuve, niveau « bas » (25 % du restant).
    FakeHost h;
    h.sub = true;
    h.usage = 0.13;
    Orchestrator o;
    o.settings.objective = "x";
    applyBudgetPreset(o.settings, BudgetPreset::Low);
    REQUIRE(o.start(h));
    CHECK(o.sessionAllowance() == doctest::Approx(0.25 * 0.77));
    CHECK(o.budgetFraction() < 0.01);  // rien de consommé : pas d'alerte
}

TEST_CASE("orchestrateur : abonnement détecté après le départ") {
    FakeHost h;  // pas encore de mesure : l'abonnement est inconnu au départ
    Orchestrator o;
    o.settings.objective = "x";
    REQUIRE(o.start(h));
    CHECK_FALSE(o.subscription);
    h.sub = true;
    h.usage = 0.40;
    o.tick(h);
    CHECK(o.subscription);
    h.usage = 0.45;
    o.tick(h);
    CHECK(o.usageSpent == doctest::Approx(0.05));

    Orchestrator forced;  // mode API imposé : pas de bascule
    forced.settings.objective = "x";
    forced.settings.budgetMode = "api";
    FakeHost h2;
    REQUIRE(forced.start(h2));
    h2.sub = true;
    forced.tick(h2);
    CHECK_FALSE(forced.subscription);
}

TEST_CASE("orchestrateur : plafond hebdomadaire") {
    FakeHost h;
    h.weekly = 0.97;
    Orchestrator o;
    o.settings.objective = "x";
    REQUIRE(o.start(h));
    CHECK(o.state == OrchState::UsagePause);
    CHECK(o.pauseReason.find("hebdomadaire") != std::string::npos);
    h.weekly = 0.2;  // nouvelle semaine
    o.tick(h);
    CHECK(o.state == OrchState::Thinking);
    CHECK(h.convs["brain"].received.size() == 1);
}

// Cas réel (AIDGE, 19/12) : pause « quota hebdomadaire à 98 % », passage à la clé API, « tu peux reprendre » au
// cerveau, qui délègue… et rien ne partait : la pause du quota restait, et sa réponse n'était pas lue en pause.
TEST_CASE("orchestrateur : passer à la clé API lève la pause du quota et envoie le travail confié") {
    FakeHost h;
    h.sub = true;
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.maxCostUsd = 200;
    REQUIRE(o.start(h));
    REQUIRE(o.subscription);
    h.answer("brain", "@@DELEGUER 01\nA.\n@@FIN");
    o.tick(h);
    REQUIRE(o.state == OrchState::Working);
    h.weekly = 0.99;
    h.answer("conv:01 Modèle", "Fait : A.");
    o.tick(h);
    REQUIRE(o.state == OrchState::UsagePause);
    double spentBefore = o.spentUsd;

    // Encore sous abonnement : la délégation donnée en discutant est gardée, rien ne part.
    h.answer("brain", "On reprend.\n@@DELEGUER 02\nB.\n@@FIN");
    o.tick(h);
    CHECK(o.state == OrchState::UsagePause);
    CHECK(o.waitingDirectives().find("@@DELEGUER 02") != std::string::npos);
    CHECK(h.convs["conv:02 Build"].received.empty());

    // Clé API confirmée : budget en dollars à partir de maintenant, pause levée, travail envoyé.
    h.api = true;
    o.tick(h);
    CHECK_FALSE(o.subscription);
    CHECK(o.budgetSpentUsd() == doctest::Approx(0.0));
    CHECK(o.spentUsd == doctest::Approx(spentBefore));
    CHECK(o.state == OrchState::Working);
    REQUIRE(h.convs["conv:02 Build"].received.size() == 1);
    CHECK(h.convs["conv:02 Build"].received[0].find("B.") != std::string::npos);
    // Le quota de l'abonnement, toujours affiché à 99 %, ne remet pas en pause : le compte rendu de 01 part.
    o.tick(h);
    CHECK(o.state == OrchState::Thinking);
    CHECK(h.convs["brain"].received.back().find("01") != std::string::npos);
}

// Clé API : cache de 5 min. Le cerveau attend ses agents plus longtemps : sans cache d'1 h, presque chaque compte
// rendu le faisait repartir d'un récap (4 rotations en 35 min sur AIDGE, le 19/12).
TEST_CASE("économie : clé API, le cerveau garde son cache 1 h, les agents restent à 5 min") {
    Orchestrator o;
    o.subscription = false;
    CHECK(o.cacheTtlSeconds(true) == 55 * 60);
    CHECK(o.cacheTtlSeconds(false) == 4 * 60);
    ParticipantStatus st;
    st.exists = true;
    st.contextTokens = 71000;
    st.lastTurnAt = 1000;
    const int64_t now = 1000 + 8 * 60;  // 8 min sans activité
    CHECK(rotationReason(o.settings, st, 1, true, now, o.cacheTtlSeconds(true), {}, {}).empty());
    CHECK(rotationReason(o.settings, st, 1, false, now, o.cacheTtlSeconds(false), {}, {}).find("cache expiré") == 0);
    o.settings.brainLongCache = false;  // option retirée : comportement d'avant
    CHECK(o.cacheTtlSeconds(true) == 4 * 60);
    o.settings.cacheTtlMinutes = 30;    // réglage explicite : il prime
    CHECK(o.cacheTtlSeconds(true) == 30 * 60);
}

TEST_CASE("orchestrateur : clé API dès le départ, le quota de l'abonnement ne bloque pas") {
    FakeHost h;
    h.api = true;
    h.weekly = 0.99;
    h.usage = 0.99;
    Orchestrator o;
    o.settings.objective = "x";
    REQUIRE(o.start(h));
    CHECK(o.state == OrchState::Thinking);
    CHECK(h.convs["brain"].received.size() == 1);
}

// ---------------------------------------------------------------------------
// Questions réelles, niveaux de budget, messages au cerveau
// ---------------------------------------------------------------------------

TEST_CASE("orchestrateur : deux questions numérotées avec sous-puces (cas réel)") {
    std::string body =
        "Deux décisions sont toujours en attente. Elles bloquent la compilation des vrais exemples du SDK Alif.\n"
        "1. **Licences des packs CMSIS.** `cpackget` attend une acceptation pour trois packs :\n"
        "   - ARM::CMSIS 6.1.0 et ARM::CMSIS-Compiler 2.1.0, sous licence Apache-2.0 ;\n"
        "   - AlifSemiconductor::Ensemble 2.2.1, sous licence propriétaire.\n"
        "Les textes sont dans `tools\\packs`. Soit tu lances toi-même le script, soit tu me réponds explicitement "
        "« j'accepte les licences des packs » et je le ferai lancer par l'agent 02.\n"
        "2. **Version de GCC** : 14.3.1, celle que nous avons fixée, ou 13.x, celle du template Alif ? "
        "Si personne ne compile encore pour la carte, je recommande de garder 14.3.1.";
    Directives d = parseDirectives("Point d'étape.\n@@HUMAIN\n" + body + "\n@@FIN");
    REQUIRE(d.questions.size() == 2);
    CHECK(d.questions[0].options.empty());  // les sous-puces sont du contexte, pas des choix
    CHECK(d.questions[0].title.find("Licences des packs CMSIS.") == 0);
    CHECK(d.questions[0].text.find("Deux décisions") == 0);  // contexte commun en tête de la 1re question
    CHECK(d.questions[0].text.find("ARM::CMSIS 6.1.0") != std::string::npos);
    REQUIRE(d.questions[0].suggestions.size() == 1);
    CHECK(d.questions[0].suggestions[0] == "j'accepte les licences des packs");
    CHECK(d.questions[1].title.find("Version de GCC") == 0);
    CHECK(d.questions[1].options.empty());

    // Courtes lignes numérotées sans question : ce sont des choix
    CHECK(splitQuestions("Quel simulateur ?\n1. Renode\n2. QEMU").size() == 1);
    CHECK(splitQuestions("Quel simulateur ?\n1. Renode\n2. QEMU")[0].options.size() == 2);
    // Puces de contexte suivies de texte : pas des choix
    CHECK(splitQuestion("État :\n- build OK\n- tests KO\nOn continue ?").options.empty());
    // Cases explicites : des choix, même suivies de texte
    HumanQuestion q = splitQuestion("Quel UART ?\n- [ ] UART2 (recommandé)\n- [ ] UART4\nPrécise si autre.");
    REQUIRE(q.options.size() == 2);
    CHECK(q.options[0] == "UART2 (recommandé)");
    CHECK(q.title == "Quel UART ?");
}

TEST_CASE("orchestrateur : niveaux de budget") {
    OrchestratorSettings s;
    s.objective = "garder";
    s.workerMode = "acceptEdits";
    for (BudgetPreset p : kBudgetPresets) {
        applyBudgetPreset(s, p);
        CHECK(budgetPresetMatches(s, p));
        CHECK(s.objective == "garder");
        CHECK(s.workerMode == "acceptEdits");
        for (BudgetPreset other : kBudgetPresets)
            if (other != p) CHECK_FALSE(budgetPresetMatches(s, other));
        CHECK_FALSE(budgetPresetSummary(p, true).empty());
    }
    applyBudgetPreset(s, BudgetPreset::Low);
    CHECK(s.sessionShare == doctest::Approx(0.25));
    CHECK(clampModel("opus", s.allowedModels) == "sonnet");
    s.maxParallel = 5;  // réglage avancé modifié : plus aucun niveau ne correspond (« personnalisé »)
    for (BudgetPreset p : kBudgetPresets) CHECK_FALSE(budgetPresetMatches(s, p));
    applyBudgetPreset(s, BudgetPreset::Max);
    CHECK(s.sessionShare == 0.0);  // sans limite, en enchaînant les sessions
    CHECK(std::string(budgetPresetLabel(BudgetPreset::Max, true)) == "Max abonnement");
    CHECK(budgetPresetSummary(BudgetPreset::Low, false).find("$") != std::string::npos);
}

TEST_CASE("orchestrateur : le cerveau connaît le budget et le quota réels") {
    FakeHost h;
    h.sub = true;
    h.usage = 0.87;
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.sessionShare = 0;  // sans limite
    REQUIRE(o.start(h));
    const std::string& first = h.convs["brain"].received[0];
    CHECK(first.find("aucune limite fixée") != std::string::npos);
    CHECK(first.find("Budget : 0 % de la fenêtre") == std::string::npos);  // l'ancien libellé trompeur
    CHECK(first.find("fenêtre de 5 h à 87 %") != std::string::npos);
    CHECK(first.find("Marge faible") != std::string::npos);
    CHECK(first.find("doit tenir dans ce budget") == std::string::npos);  // pas de budget : pas de contrainte annoncée
    CHECK(first.find("optimise dans tous les cas") != std::string::npos);  // même sans limite, on économise
    CHECK(Orchestrator::systemPrompt().find("PLAFOND, pas un objectif") != std::string::npos);

    // Même au niveau maximal, les agents travaillent par défaut sur un modèle économique.
    OrchestratorSettings mx;
    applyBudgetPreset(mx, BudgetPreset::Max);
    CHECK(mx.defaultWorkerModel == "sonnet");
}

// --- Prévision du quota : rapport fenêtre / dollars et coûts par sorte de tâche ------------------------------------

namespace {
// Une mesure : « window » de fenêtre consommée pour « cost » dollars, notée quand le coût est connu.
void measure(Orchestrator& o, double window, double cost) {
    o.usageSpent += window;
    o.spentUsd += cost;
    o.learnRatio();
}
// Message de compte rendu après un cycle, forfait à 59 %, avec l'historique donné.
std::string reportWith(std::vector<double> costs, int samples) {
    FakeHost h;
    h.sub = true;
    h.usage = 0.59;
    Orchestrator o;
    o.settings.objective = "x";
    REQUIRE(o.start(h));
    for (int i = 0; i < samples; ++i) o.ratioSamples.push_back({0.07, 2.0});  // 3,5 % par dollar
    o.costHistory["sonnet/medium"] = std::move(costs);
    h.answer("brain", "@@DELEGUER 01 Modèle | modele=opus effort=high\nfaire\n@@FIN");
    o.tick(h);
    h.answer("conv:01 Modèle", "**Fait** : A");
    o.tick(h);
    return h.convs["brain"].received.back();
}
const std::vector<double> kCosts = {0.5, 0.6, 0.6, 0.7, 0.8, 0.9, 0.9, 1.0, 1.1, 1.2, 1.3, 1.3, 1.4, 3.0};
}  // namespace

TEST_CASE("prévision : mesures bruitées, l'estimation reste stable") {
    Orchestrator o;
    o.subscription = true;
    // Vrai rapport : 2,5 % par dollar, avec arrondi au pour cent, coûts notés en retard et usage d'ailleurs.
    const std::pair<double, double> noisy[] = {{0.06, 2.0}, {0.05, 2.4}, {0.09, 2.2}, {0.05, 2.0}, {0.06, 2.6},
                                               {0.30, 2.0}, {0.07, 2.8}, {0.05, 1.8}, {0.05, 2.2}, {0.06, 2.2}};
    double lo = 1, hi = 0;
    for (auto& [w, c] : noisy) {
        measure(o, w, c);
        if (const double r = o.windowPerUsd(); r > 0) lo = std::min(lo, r), hi = std::max(hi, r);
    }
    CHECK(o.ratioSamples.size() == 10);
    CHECK(o.windowPerUsd() == doctest::Approx(0.027).epsilon(0.1));
    CHECK(lo > 0.022);
    CHECK(hi < 0.034);
}

TEST_CASE("prévision : mesures trop petites cumulées, historique borné, remise à zéro sans mesure fausse") {
    Orchestrator o;
    o.subscription = true;
    measure(o, 0.01, 0.2);
    measure(o, 0.02, 0.4);
    CHECK(o.ratioSamples.empty());
    CHECK(o.windowPerUsd() < 0);
    measure(o, 0.03, 0.6);
    REQUIRE(o.ratioSamples.size() == 1);
    CHECK(o.ratioSamples[0].window == doctest::Approx(0.06));
    CHECK(o.ratioSamples[0].cost == doctest::Approx(1.2));
    CHECK(o.windowPerUsd() < 0);  // une seule mesure ne suffit pas
    o.usageSpent = o.spentUsd = 0;  // nouvel objectif
    o.learnRatio();
    CHECK(o.ratioSamples.size() == 1);
    for (int i = 0; i < 80; ++i) measure(o, 0.05, 1.0);
    CHECK(o.ratioSamples.size() == 40);
}

TEST_CASE("prévision : historique enregistré ; un ancien enregistrement se relit sans lui") {
    Orchestrator o;
    o.subscription = true;
    for (int i = 0; i < 4; ++i) measure(o, 0.06, 2.0);
    o.costHistory["sonnet/medium"] = {0.6, 0.9};
    Orchestrator o2;
    o2.fromJson(o.toJson());
    CHECK(o2.ratioSamples.size() == 4);
    CHECK(o2.windowPerUsd() == doctest::Approx(0.03));
    CHECK(o2.costHistory == o.costHistory);
    auto j = o.toJson();
    j.erase("ratioSamples");
    j.erase("ratioAnchor");
    j.erase("costHistory");
    Orchestrator old;
    old.fromJson(j);
    CHECK(old.ratioSamples.empty());
    CHECK(old.costHistory.empty());
    CHECK(old.windowPerUsd() < 0);
    measure(old, 0.01, 0.1);  // le passé ne devient pas une mesure
    CHECK(old.ratioSamples.empty());
}

TEST_CASE("prévision : les coûts de toutes les tâches restent, même sorties de la liste") {
    FakeHost h;
    Orchestrator o;
    o.settings.objective = "x";
    REQUIRE(o.start(h));
    for (int i = 0; i < 4; ++i) {
        h.answer("brain", "@@DELEGUER 01 Modèle | modele=sonnet effort=medium\nfaire\n@@FIN");
        o.tick(h);
        h.answer("conv:01 Modèle", "**Fait** : A", 0.5 + 0.1 * i);
        o.tick(h);
    }
    CHECK(o.tasks.size() == 1);
    REQUIRE(o.costHistory["sonnet/medium"].size() == 3);
    CHECK(h.convs["brain"].received.back().find("sur 4 tâches") != std::string::npos);
}

TEST_CASE("prévision : fourchette, tâches encore possibles et estimation incertaine") {
    const std::string m = reportWith(kCosts, 4);
    CHECK(m.find("sonnet/medium : 0,60 à 1,30 $ (2 à 5 %)") != std::string::npos);
    CHECK(m.find("sur 14 tâches") != std::string::npos);
    CHECK(m.find("opus/high : estimation incertaine (1 tâche)") != std::string::npos);
    CHECK(m.find("tâches sonnet/medium avant la pause automatique") != std::string::npos);
    // Sans assez de mesures du quota : des dollars, aucune part de fenêtre ni nombre de tâches.
    const std::string few = reportWith(kCosts, 1);
    CHECK(few.find("part de fenêtre : estimation incertaine") != std::string::npos);
    CHECK(few.find("avant la pause automatique.") == std::string::npos);
    CHECK(few.find("de fenêtre de 5 h)") == std::string::npos);
    // Une seule ligne.
    const size_t at = m.find("Coûts observés");
    REQUIRE(at != std::string::npos);
    CHECK(m.substr(at, m.find('\n', at) - at).find("Sers-t'en") != std::string::npos);
    MESSAGE(m.substr(0, m.find("Modèles autorisés")));
}

TEST_CASE("prévision : la consommation annoncée dit ce qu'elle mesure") {
    const std::string m = reportWith({}, 0);
    CHECK(m.find("par cette orchestration depuis son dernier départ ou la réinitialisation") != std::string::npos);
    CHECK(m.find("consommé dans cette session") == std::string::npos);
}

// --- Rythme (« Économiser », « Équilibré », « Au plus vite ») ------------------------------------------------------

namespace {
// Premier message au cerveau : forfait à 87 % (marge faible), sans limite de budget.
std::string firstWithPace(const char* pace, bool excellence = false) {
    FakeHost h;
    h.sub = true;
    h.usage = 0.87;
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.sessionShare = 0;
    o.settings.pace = pace;
    if (excellence) o.settings.setQuality(kQualityExcellence);
    REQUIRE(o.start(h));
    return h.convs["brain"].received[0];
}
bool says(const std::string& s, const char* what) { return s.find(what) != std::string::npos; }
}  // namespace

TEST_CASE("rythme : « Équilibré » garde les messages actuels") {
    CHECK(OrchestratorSettings().pace == kPaceBalanced);
    const std::string m = firstWithPace(kPaceBalanced);
    CHECK(says(m, " Un modèle plus puissant ou un effort plus élevé consomme le quota plus vite."));
    CHECK(says(m, "\n**Marge faible** : il reste 3 % avant la pause automatique. Préfère des tâches courtes et des modèles "
                  "économiques ; l'orchestration reprendra seule après la réinitialisation de la fenêtre. Si rien d'utile ne "
                  "tient dans cette marge, réponds @@PAUSE (état + plan de reprise) plutôt qu'@@HUMAIN."));
    CHECK(says(m, "\nLe budget est un maximum : optimise dans tous les cas (le modèle le plus économique qui suffit à chaque tâche)."));
    CHECK_FALSE(says(m, "Rythme"));
}

TEST_CASE("rythme : « Économiser » ajoute sa consigne sans rien retirer") {
    const std::string base = firstWithPace(kPaceBalanced), eco = firstWithPace(kPaceSave);
    const std::string note = "\nRythme « Économiser » : une tâche à la fois sauf nécessité, modèles économiques, pas de travail facultatif.";
    REQUIRE(says(eco, note.c_str()));
    std::string without = eco;
    without.erase(without.find(note), note.size());
    CHECK(without == base);
    const std::string ex = firstWithPace(kPaceSave, true);
    CHECK(says(ex, "Rythme « Économiser » : une tâche à la fois sauf nécessité, effort juste nécessaire, pas de travail facultatif."));
    CHECK_FALSE(says(ex, "modèles économiques"));
}

TEST_CASE("rythme : « Au plus vite » remplace les phrases d'économie") {
    for (bool excellence : {false, true}) {
        const std::string m = firstWithPace(kPaceFast, excellence);
        for (const char* gone : {"Marge faible", "consomme le quota plus vite", "optimise dans tous les cas", "modèles économiques",
                                 "Préfère des tâches courtes"})
            CHECK_FALSE(says(m, gone));
        CHECK(says(m, "Rythme « Au plus vite »"));
        CHECK(says(m, "quota disponible avant sa réinitialisation (dans "));
        CHECK(says(m, "agents libres"));
        CHECK(says(m, "sans remplissage"));
        CHECK(says(m, "Ne conclus pas tant qu'il reste du travail utile"));
        CHECK(says(m, "fenêtre de 5 h à 87 %"));  // les chiffres restent donnés
    }
}

TEST_CASE("rythme : les plafonds restent stricts dans les trois rythmes") {
    for (const char* pace : {kPaceSave, kPaceBalanced, kPaceFast}) {
        FakeHost h;
        Orchestrator o;
        o.settings.objective = "x";
        o.settings.maxCostUsd = 2.0;
        o.settings.budgetTolerance = 0;
        o.settings.maxParallel = 1;
        o.settings.allowedModels = {"haiku", "sonnet"};
        o.settings.maxEffort = "medium";
        o.settings.pace = pace;
        REQUIRE(o.start(h));
        CHECK(says(h.convs["brain"].received[0], "Modèles autorisés : haiku, sonnet · effort maximal : medium."));
        h.answer("brain", "@@DELEGUER 01 | modele=opus effort=max\na\n@@FIN\n@@DELEGUER 02\nb\n@@FIN", 0.5);
        o.tick(h);
        CHECK(clampModel("opus", o.settings.allowedModels) == "sonnet");
        CHECK(o.settings.allowedModels == std::vector<std::string>{"haiku", "sonnet"});
        CHECK(o.settings.maxEffort == "medium");
        CHECK(o.settings.maxCostUsd == 2.0);
        h.answer("conv:01 Modèle", "ok", 1.6);
        o.tick(h);
        CHECK(h.convs.count("conv:02 Build") == 0);
        CHECK(o.finalPhase());
        const std::string last = h.convs["brain"].received.back();
        CHECK(says(last, "BUDGET ÉPUISÉ"));
        CHECK_FALSE(says(last, "Ne conclus pas"));
    }
}

TEST_CASE("rythme : en phase finale, « Au plus vite » ne pousse ni à économiser ni à dépasser") {
    FakeHost h;
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.maxCostUsd = 2.0;
    o.settings.pace = kPaceFast;
    REQUIRE(o.start(h));
    h.answer("brain", "@@DELEGUER 01\na\n@@FIN", 0.5);
    o.tick(h);
    h.answer("conv:01 Modèle", "ok", 1.0);
    o.tick(h);
    const std::string last = h.convs["brain"].received.back();
    CHECK(says(last, "Phase finale"));
    CHECK_FALSE(says(last, "préfère les modèles économiques"));
    CHECK_FALSE(says(last, "Ne conclus pas"));
}

TEST_CASE("rythme : enregistré et relu, « Équilibré » pour un ancien enregistrement ou une valeur inconnue") {
    Orchestrator o;
    o.settings.objective = "x";
    for (const char* pace : {kPaceSave, kPaceFast}) {
        o.settings.pace = pace;
        Orchestrator o2;
        o2.fromJson(o.toJson());
        CHECK(o2.settings.pace == pace);
    }
    auto j = o.toJson();
    j["settings"].erase("pace");
    Orchestrator old;
    old.fromJson(j);
    CHECK(old.settings.pace == kPaceBalanced);
    j["settings"]["pace"] = "turbo";
    Orchestrator bad;
    bad.fromJson(j);
    CHECK(bad.settings.pace == kPaceBalanced);
}

TEST_CASE("rythme : changement en cours de route, annoncé au message suivant") {
    FakeHost h;
    Orchestrator o;
    o.settings.objective = "x";
    REQUIRE(o.start(h));
    auto& got = h.convs["brain"].received;
    auto cycle = [&] {
        h.answer("brain", "@@DELEGUER 01 Modèle\nfaire\n@@FIN");
        o.tick(h);
        h.answer("conv:01 Modèle", "**Fait** : A");
        o.tick(h);
        return got.back();
    };
    o.settings.pace = kPaceFast;
    std::string m = cycle();
    CHECK(says(m, "Rythme « Au plus vite » choisi par l'utilisateur"));
    CHECK(says(m, "agents libres"));
    CHECK_FALSE(says(cycle(), "choisi par l'utilisateur"));  // annoncé une seule fois
    o.settings.pace = kPaceBalanced;
    m = cycle();
    CHECK(says(m, "Rythme « Équilibré » rétabli par l'utilisateur"));
    CHECK_FALSE(says(m, "agents libres"));
    o.settings.pace = kPaceSave;
    CHECK(says(cycle(), "Rythme « Économiser » choisi par l'utilisateur"));
}

TEST_CASE("rythme : consignes du cerveau identiques, avec la primauté du rythme") {
    Orchestrator o;
    o.settings.objective = "x";
    std::vector<std::string> prompts;
    for (const char* pace : {kPaceSave, kPaceBalanced, kPaceFast}) {
        o.settings.pace = pace;
        prompts.push_back(o.brainPrompt("p"));
    }
    CHECK(prompts[0] == prompts[1]);
    CHECK(prompts[1] == prompts[2]);
    CHECK(says(prompts[0], "Le rythme indiqué dans les messages prime"));
    o.settings.setQuality(kQualityExcellence);
    CHECK(says(o.brainPrompt("p"), "Le rythme indiqué dans les messages prime"));
}

TEST_CASE("orchestrateur : relance et reprise signalées au cerveau") {
    FakeHost h;
    Orchestrator o;
    o.settings.objective = "x";
    REQUIRE(o.start(h));
    h.answer("brain", "@@TERMINE\nfini\n@@FIN");
    o.tick(h);
    REQUIRE(o.state == OrchState::Finished);
    REQUIRE(o.start(h));  // relance dans la même conversation
    CHECK(h.convs["brain"].received.back().find("Relance de l'orchestration") == 2);

    // Fermeture de ClaudeDesk pendant la réflexion, puis reprise : message renvoyé une seule fois annoté.
    Orchestrator r;
    r.fromJson(o.toJson());
    h.convs["brain"].st.busy = false;
    r.resume(h);
    CHECK(h.convs["brain"].received.back().find("Reprise après interruption") == 2);
    Orchestrator r2;
    r2.fromJson(r.toJson());
    h.convs["brain"].st.busy = false;
    r2.resume(h);
    const std::string& again = h.convs["brain"].received.back();
    CHECK(again.find("Reprise après interruption") == 2);
    CHECK(again.find("Reprise après interruption", 10) == std::string::npos);
}

TEST_CASE("orchestrateur : relance sur une conversation neuve, l'objectif n'est envoyé qu'une fois") {
    FakeHost h;
    Orchestrator o;
    o.settings.objective = "Construire E7 Twin";
    const auto file = std::filesystem::temp_directory_path() / ("cd_friction_r_" + util::newUuid().substr(0, 8) + ".jsonl");
    o.frictionFile = file;
    REQUIRE(o.start(h));
    h.answer("brain", "@@TERMINE\nfini\n@@FIN");
    o.tick(h);
    REQUIRE(o.state == OrchState::Finished);
    h.convs["brain"].st.contextTokens = 900000;  // trop chargée : remplacée à la relance
    REQUIRE(o.start(h));                         // récap en cours
    o.tick(h);
    REQUIRE(o.brainConvId == "brain#1");
    REQUIRE(h.convs["brain#1"].received.size() == 1);
    const std::string& m = h.convs["brain#1"].received[0];
    const size_t first = m.find("Construire E7 Twin");
    REQUIRE(first != std::string::npos);
    CHECK(m.find("Construire E7 Twin", first + 1) == std::string::npos);
    CHECK(m.find("Cycle 0") == std::string::npos);
    CHECK(m.find("Contexte allégé") != std::string::npos);

    // Remplacement en cours de route : le rappel reste complet.
    h.answer("brain#1", "@@DELEGUER 02\nInstalle.\n@@FIN");
    o.tick(h);
    h.convs["brain#1"].st.contextTokens = 900000;
    h.answer("conv:02 Build", "Fait.");
    o.tick(h);  // récap en cours
    o.tick(h);
    REQUIRE(o.brainConvId == "brain#1#2");
    const std::string& r = h.convs[o.brainConvId].received.back();
    CHECK(r.find("# Rappel de l'objectif\nConstruire E7 Twin") != std::string::npos);
    CHECK(r.find("Cycle 1 ;") != std::string::npos);
    CHECK(summarizeFrictions(readFrictions(file)).byType.at("contexte") == 2);
    std::error_code ec;
    std::filesystem::remove(file, ec);
}

TEST_CASE("frictions : le moteur note les directives refusées, les réponses sans directive et les relances") {
    const auto dir = std::filesystem::temp_directory_path() / ("cd_friction_o_" + util::newUuid().substr(0, 8));
    std::filesystem::create_directories(dir);
    FakeHost h;
    Orchestrator o;
    o.frictionFile = dir / kFrictionFile;
    o.settings.objective = "x";
    REQUIRE(o.start(h));
    h.answer("brain", "@@DELEGUER 09 Inconnu\nA.\n@@FIN\n@@DELEGUER 02 | branche=orch/x\nB.\n@@FIN\n"
                      "@@DELEGUER 01 | apres=personne\nC.\n@@FIN\n@@INTERROMPRE 09\nstop\n@@FIN");
    o.tick(h);
    h.answer("conv:01 Modèle", "");
    o.tick(h);  // compte rendu vide : relancé
    h.answer("conv:01 Modèle", "Fait.");
    if (h.convs["conv:02 Build"].st.busy) h.answer("conv:02 Build", "Fait.");
    for (int i = 0; i < 4; ++i) {
        o.tick(h);
        if (h.convs["conv:02 Build"].st.busy) h.answer("conv:02 Build", "Fait.");
    }
    h.answer("brain", "Je réfléchis encore.");
    o.tick(h);

    const auto list = readFrictions(o.frictionFile);
    auto has = [&](const char* type, const char* actor, const char* target, const char* reason) {
        for (auto& f : list)
            if (f.type == type && f.actor == actor && f.target == target && f.reason == reason) return true;
        return false;
    };
    for (auto& f : list) MESSAGE(frictionLine(f));
    CHECK(has("directive", "cerveau", "@@DELEGUER", "agent inconnu"));
    CHECK(has("directive", "cerveau", "branche=", "branche refusée"));
    CHECK(has("directive", "cerveau", "apres=", "agent inconnu"));
    CHECK(has("directive", "cerveau", "@@INTERROMPRE", "agent inconnu"));
    CHECK(has("compte_rendu", "01 Modèle", "", "compte rendu vide, relancé"));
    CHECK(has("sans_directive", "cerveau", "", "réponse sans directive"));
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

TEST_CASE("frictions : les outils refusés sont notés au nom de l'agent ou du cerveau") {
    const auto dir = std::filesystem::temp_directory_path() / ("cd_friction_r_" + util::newUuid().substr(0, 8));
    std::filesystem::create_directories(dir);
    FakeHost h;
    Orchestrator o;
    o.frictionFile = dir / kFrictionFile;
    o.settings.objective = "x";
    REQUIRE(o.start(h));
    h.answer("brain", "@@DELEGUER 01\nA.\n@@FIN");
    o.tick(h);
    o.noteRefusals("conv:01 Modèle", {{"Bash", "règle du projet", "git push origin main"}}, 50);
    o.noteRefusals("brain", {{"Edit", "lecture seule", "/tmp/a.cpp"}}, 60);
    o.noteRefusals("inconnue", {{"Bash", "règle du projet", "ls"}}, 70);
    const auto list = readFrictions(o.frictionFile);
    REQUIRE(list.size() == 2);
    CHECK(list[0].type == "outil_refuse");
    CHECK(list[0].actor == "01 Modèle");
    CHECK(list[0].target == "Bash");
    CHECK(list[0].reason == "règle du projet");
    CHECK(list[0].excerpt == "git push origin main");
    CHECK(list[0].time == 50);
    CHECK(list[1].actor == "cerveau");
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

TEST_CASE("orchestrateur : segments d'affichage et messages de ClaudeDesk") {
    auto segs = splitDirectiveSegments("Analyse.\n\n@@DELEGUER 02 Build | modele=sonnet\nInstalle.\n@@FIN\n"
                                       "Puis :\n@@HUMAIN\nQuel UART ?\n- [ ] UART2\n@@FIN\n@@TERMINE\nFini.");
    REQUIRE(segs.size() == 5);
    CHECK(segs[0].kind == TextSegment::Text);
    CHECK(segs[0].body == "Analyse.");
    CHECK(segs[1].kind == TextSegment::Delegate);
    CHECK(segs[1].header == "02 Build | modele=sonnet");
    CHECK(segs[1].body == "Installe.");
    CHECK(segs[2].body == "Puis :");
    CHECK(segs[3].kind == TextSegment::Human);
    CHECK(segs[4].kind == TextSegment::Done);
    CHECK(segs[4].body == "Fini.");
    CHECK(splitDirectiveSegments("Pas de directive").size() == 1);

    CHECK(orchestratorMessageTitle("# Objectif\nx") == "Mission : objectif, équipe et moyens");
    CHECK(orchestratorMessageTitle("# Comptes rendus — cycle 3\n\n## 02") == "Comptes rendus de l'équipe — cycle 3");
    CHECK(orchestratorMessageTitle("_(Reprise après interruption : …)_\n\n# Objectif") == "Reprise après interruption");
    CHECK(orchestratorMessageTitle("Peux-tu accélérer ?").empty());
}

TEST_CASE("orchestrateur : tolérance de dépassement pour finir sans bâcler") {
    FakeHost h;
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.maxCostUsd = 2.0;  // tolérance par défaut : +15 % → arrêt ferme à 2,30 $
    o.settings.maxParallel = 1;
    REQUIRE(o.start(h));
    CHECK(h.convs["brain"].received[0].find("Tolérance") != std::string::npos);
    h.answer("brain", "@@DELEGUER 01\na\n@@FIN\n@@DELEGUER 02\nb\n@@FIN", 0.5);
    o.tick(h);
    h.answer("conv:01 Modèle", "ok", 1.6);  // 2,10 $ : cible dépassée, dans la tolérance → la tâche 02 part quand même
    o.tick(h);
    CHECK(h.convs["conv:02 Build"].received.size() == 1);
    CHECK_FALSE(o.finalPhase());
    h.answer("conv:02 Build", "ok", 0.3);  // 2,40 $ : au-delà de la tolérance
    o.tick(h);
    CHECK(o.finalPhase());
    CHECK(h.convs["brain"].received.back().find("BUDGET ÉPUISÉ") != std::string::npos);

    // Le message « Phase finale » rappelle la marge et demande de réduire le périmètre, pas la qualité.
    Orchestrator p;
    p.settings.objective = "x";
    p.settings.maxCostUsd = 2.0;
    FakeHost h2;
    REQUIRE(p.start(h2));
    h2.answer("brain", "@@DELEGUER 01\na\n@@FIN", 0.5);
    p.tick(h2);
    h2.answer("conv:01 Modèle", "ok", 1.0);
    p.tick(h2);
    const std::string& m = h2.convs["brain"].received.back();
    CHECK(m.find("Phase finale") != std::string::npos);
    CHECK(m.find("plutôt que la qualité") != std::string::npos);
    CHECK(m.find("sans te précipiter") != std::string::npos);
}

TEST_CASE("orchestrateur : la consommation des autres n'est pas comptée, la part suit le restant") {
    // Cas réel : l'orchestration attend votre réponse ; la mesure passe de 13 % (périmée) à 25 %.
    FakeHost h;
    h.sub = true;
    h.usage = 0.13;
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.sessionShare = 0.5;
    REQUIRE(o.start(h));
    h.answer("brain", "@@HUMAIN\nQuel UART ?\n@@FIN");
    o.tick(h);
    REQUIRE(o.state == OrchState::WaitingHuman);
    h.t += 120;  // l'équipe est au repos depuis 2 min
    h.usage = 0.25;
    o.tick(h);
    CHECK(o.windowSpent == doctest::Approx(0.0));                // rien n'est attribué à l'orchestration
    CHECK(o.sessionAllowance() == doctest::Approx(0.5 * 0.65));  // la part suit ce qui reste réellement
    CHECK(o.budgetFraction() == doctest::Approx(0.0));
    // Changer de niveau met la part à jour immédiatement.
    applyBudgetPreset(o.settings, BudgetPreset::Low);
    CHECK(o.sessionAllowance() == doctest::Approx(0.25 * 0.65));
}

TEST_CASE("orchestrateur : relancer le budget garde la limite, plafonnée par ce qui reste") {
    // Exemple de l'utilisateur : 25 consommés sur une limite de 50 ; relance → 0 / 50 ;
    // si l'usage total de la session atteint ensuite 80 %, la limite tombe à 20 (ce qui reste).
    FakeHost h;
    h.sub = true;
    h.usage = 0.0;
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.usagePause = 0;  // pas de plafond : la session entière
    o.settings.weeklyPause = 0;
    o.settings.sessionShare = 0.5;
    REQUIRE(o.start(h));
    CHECK(o.sessionAllowance() == doctest::Approx(0.50));
    h.answer("brain", "@@DELEGUER 01\na\n@@FIN");
    h.usage = 0.25;
    o.tick(h);
    CHECK(o.windowSpent == doctest::Approx(0.25));
    o.resetBudget(h);
    CHECK(o.windowSpent == 0.0);
    CHECK(o.sessionAllowance() == doctest::Approx(0.50));  // la limite reste 50
    CHECK(o.budgetFraction() == doctest::Approx(0.0));
    // Consommation ailleurs pendant que l'équipe est au repos : la session n'a plus que 20 % → limite 20
    h.convs["conv:01 Modèle"].st.busy = false;
    h.t += 120;
    h.usage = 0.80;
    o.tick(h);
    CHECK(o.sessionAllowance() == doctest::Approx(0.20));
    // Changer de niveau annule la limite figée
    o.settings.sessionShare = 0.25;
    CHECK(o.sessionAllowance() == doctest::Approx(0.25 * 0.20));
}

TEST_CASE("orchestrateur : relancer le budget en API") {
    FakeHost h;
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.maxCostUsd = 2.0;
    REQUIRE(o.start(h));
    h.answer("brain", "@@DELEGUER 01\na\n@@FIN", 1.5);
    o.tick(h);
    CHECK(o.budgetFraction() == doctest::Approx(0.75));
    o.resetBudget(h);
    CHECK(o.budgetFraction() == doctest::Approx(0.0));
    CHECK(o.spentUsd == doctest::Approx(1.5));  // le total reste affiché
    h.answer("conv:01 Modèle", "ok", 0.5);
    o.tick(h);
    CHECK(o.budgetSpentUsd() == doctest::Approx(0.5));
}

TEST_CASE("orchestrateur : une petite baisse de la mesure n'est pas une nouvelle session") {
    // Cas réel : en plein cycle, une mesure légèrement plus basse faisait repartir le budget de zéro et
    // attribuait toute la session (43 %) à l'orchestration.
    FakeHost h;
    h.sub = true;
    h.usage = 0.30;
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.sessionShare = 0.5;
    REQUIRE(o.start(h));
    h.answer("brain", "@@DELEGUER 01\na\n@@FIN\n@@DELEGUER 02\nb\n@@FIN");
    h.usage = 0.36;
    o.tick(h);
    CHECK(o.windowSpent == doctest::Approx(0.06));
    h.usage = 0.35;  // mesure reçue dans le désordre
    o.tick(h);
    CHECK(o.windowSpent == doctest::Approx(0.06));
    CHECK(o.windowBase == doctest::Approx(0.30));  // la référence de départ est conservée
    h.usage = 0.40;
    o.tick(h);
    CHECK(o.windowSpent == doctest::Approx(0.10));  // écart depuis le départ, sans double comptage
    // Vraie nouvelle session : forte chute de la mesure (ou date de réinitialisation qui change)
    h.usage = 0.02;
    o.tick(h);
    CHECK(o.windowBase == doctest::Approx(0.02));
    CHECK(o.windowSpent == doctest::Approx(0.0));
}

TEST_CASE("orchestrateur : rappel quand le modèle n'est pas choisi, niveau moyen") {
    FakeHost h;
    Orchestrator o;
    o.settings.objective = "x";
    applyBudgetPreset(o.settings, BudgetPreset::Medium);
    CHECK(o.settings.brainModel == "opus");  // l'orchestrateur décide : modèle capable
    CHECK(o.settings.defaultWorkerModel == "sonnet");
    REQUIRE(o.start(h));
    CHECK(h.convs["brain"].last.model == "opus");
    h.answer("brain", "@@DELEGUER 01\na\n@@FIN\n@@DELEGUER 02 | modele=haiku effort=low\nb\n@@FIN");
    o.tick(h);
    CHECK(h.convs["conv:02 Build"].last.model == "haiku");
    h.answer("conv:01 Modèle", "ok");
    h.answer("conv:02 Build", "ok");
    o.tick(h);
    const std::string& rep = h.convs["brain"].received.back();
    CHECK(rep.find("tu n'as pas choisi de modèle pour 01 Modèle") != std::string::npos);
    CHECK(rep.find("pour 01 Modèle — le défaut") != std::string::npos);  // 02 avait un modèle choisi : absent du rappel
    CHECK(rep.find("le code vérifiable par des tests") != std::string::npos);  // consigne Haiku rappelée
}

TEST_CASE("orchestrateur : haiku pour le code vérifiable, tests sur sonnet") {
    const std::string p = Orchestrator::systemPrompt();
    CHECK(p.find("haiku, effort medium : implémenter ou corriger du code VÉRIFIABLE") != std::string::npos);
    CHECK(p.find("sonnet, effort medium : écrire les tests, les interfaces") != std::string::npos);
    CHECK(p.find("haiku a\n  échoué deux fois") != std::string::npos);  // reprise par sonnet
    CHECK(p.find("les tests d'abord (sonnet), puis l'implémentation par un agent") != std::string::npos);
    // Les préréglages ne changent pas : seules les consignes évoluent.
    OrchestratorSettings md;
    applyBudgetPreset(md, BudgetPreset::Medium);
    CHECK(md.defaultWorkerModel == "sonnet");
    OrchestratorSettings lw;
    applyBudgetPreset(lw, BudgetPreset::Low);
    CHECK(lw.defaultWorkerModel == "haiku");
    CHECK(clampEffort(lw.defaultWorkerEffort, lw.maxEffort) == "high");  // le plafond ne l'annule pas
}

TEST_CASE("audit : un « Bas budget » d'avant reprend les valeurs actuelles, un budget personnel reste tel quel") {
    auto reload = [](const char* maxEffort, const char* effort, double share) {
        Orchestrator a, b;
        applyBudgetPreset(a.settings, BudgetPreset::Low);
        a.settings.maxEffort = maxEffort;
        a.settings.defaultWorkerEffort = effort;
        a.settings.sessionShare = share;
        b.fromJson(a.toJson());
        return b.settings;
    };
    const OrchestratorSettings old = reload("medium", "low", 0.25);
    CHECK(budgetPresetMatches(old, BudgetPreset::Low));
    CHECK(old.defaultWorkerEffort == "high");
    const OrchestratorSettings mine = reload("medium", "low", 0.30);
    CHECK(mine.defaultWorkerEffort == "low");
    CHECK(mine.maxEffort == "medium");
}

TEST_CASE("orchestrateur : contexte allégé par récap + nouvelle conversation") {
    FakeHost h;
    Orchestrator o;
    o.settings.objective = "Construire E7 Twin";
    o.settings.rotateAtTokens = 120000;
    o.settings.rotateAfterTasks = 2;
    REQUIRE(o.start(h));
    // Cycle 1 : une tâche pour 01
    h.answer("brain", "@@DELEGUER 01\na\n@@FIN");
    o.tick(h);
    REQUIRE(h.convs["conv:01 Modèle"].received.size() == 1);
    h.convs["conv:01 Modèle"].st.contextTokens = 180000;  // la conversation de l'agent a beaucoup grossi
    h.answer("conv:01 Modèle", "ok");
    o.tick(h);
    // Cycle 2 : nouvelle tâche pour 01 → récap d'abord (en cours), puis nouvelle conversation
    h.answer("brain", "@@DELEGUER 01\nb\n@@FIN");
    o.tick(h);
    CHECK(h.convs["conv:01 Modèle"].received.size() == 1);  // rien n'est envoyé à l'ancienne conversation
    CHECK(o.state == OrchState::Working);
    o.tick(h);  // le récap est prêt
    REQUIRE(h.convs.count("conv:01 Modèle#1"));
    CHECK(h.convs["conv:01 Modèle#1"].received.size() == 1);
    CHECK(o.agentConv["01 Modèle"] == "conv:01 Modèle#1");
    bool logged = false;
    for (auto& l : o.log) logged |= l.text.find("contexte allégé") != std::string::npos;
    CHECK(logged);

    // L'orchestrateur aussi : son contexte chargé → nouvelle conversation, avec un rappel de l'objectif.
    h.convs["brain"].st.contextTokens = 150000;
    h.answer("conv:01 Modèle#1", "ok");
    o.tick(h);  // récap de l'orchestrateur en cours
    o.tick(h);
    CHECK(o.brainConvId == "brain#2");
    REQUIRE(h.convs["brain#2"].received.size() == 1);
    CHECK(h.convs["brain#2"].received[0].find("Contexte allégé") != std::string::npos);
    CHECK(h.convs["brain#2"].received[0].find("Construire E7 Twin") != std::string::npos);
    CHECK(h.convs["brain#2"].received[0].find("Comptes rendus") != std::string::npos);
}

TEST_CASE("orchestrateur : « Repartir du récap » — le cerveau et l'agent suivent la nouvelle conversation") {
    FakeHost h;
    Orchestrator o;
    o.settings.objective = "Construire E7 Twin";
    o.settings.contextRotation = false;
    REQUIRE(o.start(h));
    h.answer("brain", "@@DELEGUER 01\na\n@@FIN");
    o.tick(h);
    REQUIRE(o.agentConv["01 Modèle"] == "conv:01 Modèle");
    // L'utilisateur remet à zéro la conversation de l'agent, puis celle de l'orchestrateur.
    o.conversationReplaced("conv:01 Modèle", "neuve-01");
    CHECK(o.agentConv["01 Modèle"] == "neuve-01");
    o.conversationReplaced("brain", "brain-neuf");
    CHECK(o.brainConvId == "brain-neuf");
    // Le rappel attendu survit à un rechargement.
    Orchestrator o2;
    o2.fromJson(o.toJson());
    CHECK(o2.toJson().value("brainRefresh", false));
    // La tâche en vol (ancienne conversation) se termine : le compte rendu part au nouveau cerveau, avec le rappel.
    h.answer("conv:01 Modèle", "ok");
    o.tick(h);
    REQUIRE(h.convs["brain-neuf"].received.size() == 1);
    const std::string& first = h.convs["brain-neuf"].received[0];
    CHECK(first.find("Contexte allégé") != std::string::npos);
    CHECK(first.find("Construire E7 Twin") != std::string::npos);
    CHECK_FALSE(o.toJson().value("brainRefresh", true));  // une seule fois
}

TEST_CASE("orchestrateur : rotation après N tâches, et désactivable") {
    FakeHost h;
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.rotateAfterTasks = 1;
    REQUIRE(o.start(h));
    h.answer("brain", "@@DELEGUER 01\na\n@@FIN");
    o.tick(h);
    h.answer("conv:01 Modèle", "ok");
    o.tick(h);
    h.answer("brain", "@@DELEGUER 01\nb\n@@FIN");
    o.tick(h);
    o.tick(h);
    CHECK(o.agentConv["01 Modèle"] == "conv:01 Modèle#1");

    FakeHost h2;
    Orchestrator off;
    off.settings.objective = "x";
    off.settings.contextRotation = false;
    REQUIRE(off.start(h2));
    h2.answer("brain", "@@DELEGUER 01\na\n@@FIN");
    off.tick(h2);
    h2.convs["conv:01 Modèle"].st.contextTokens = 900000;
    h2.answer("conv:01 Modèle", "ok");
    off.tick(h2);
    h2.answer("brain", "@@DELEGUER 01\nb\n@@FIN");
    off.tick(h2);
    CHECK(h2.convs["conv:01 Modèle"].received.size() == 2);  // même conversation
}

TEST_CASE("orchestrateur : le plafond du compte suspend, il ne fait pas conclure") {
    // Cas réel : compte à 97 % (plafond 90 %) → la part restante tombait à 0 et l'orchestrateur devait conclure
    // « objectif non atteint ». Il doit au contraire attendre la prochaine session de 5 h.
    FakeHost h;
    h.sub = true;
    h.usage = 0.30;
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.sessionShare = 0.5;
    REQUIRE(o.start(h));
    h.answer("brain", "@@DELEGUER 01\na\n@@FIN");
    o.tick(h);
    h.answer("conv:01 Modèle", "ok");
    h.usage = 0.97;
    o.tick(h);
    CHECK(o.state == OrchState::UsagePause);
    CHECK_FALSE(o.finalPhase());
    CHECK(h.convs["brain"].received.size() == 1);  // aucun « BUDGET ÉPUISÉ » envoyé
    // Nouvelle session : reprise, budget renouvelé, comptes rendus envoyés normalement.
    h.usage = 0.03;
    o.tick(h);  // reprise (état Working) …
    o.tick(h);  // … puis envoi des comptes rendus
    CHECK(o.state == OrchState::Thinking);
    CHECK(h.convs["brain"].received.back().find("Comptes rendus") != std::string::npos);
    CHECK(h.convs["brain"].received.back().find("BUDGET ÉPUISÉ") == std::string::npos);
}

// ---------------------------------------------------------------------------
// Comptes rendus au fil de l'eau
// ---------------------------------------------------------------------------

TEST_CASE("orchestrateur : un agent termine, l'orchestrateur relance pendant que les autres travaillent") {
    FakeHost h;
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.maxParallel = 3;
    REQUIRE(o.start(h));
    h.answer("brain", "@@DELEGUER 01\na\n@@FIN\n@@DELEGUER 02\nb\n@@FIN");
    o.tick(h);
    REQUIRE(o.state == OrchState::Working);
    CHECK(o.tasksInFlight() == 2);

    // 01 termine, 02 travaille encore : compte rendu intermédiaire immédiat.
    h.answer("conv:01 Modèle", "Fait : A.");
    o.tick(h);
    CHECK(o.state == OrchState::Thinking);
    REQUIRE(h.convs["brain"].received.size() == 2);
    const std::string rep = h.convs["brain"].received[1];
    CHECK(rep.find("# Compte rendu intermédiaire") == 0);
    CHECK(rep.find("Fait : A.") != std::string::npos);
    CHECK(rep.find("Toujours en cours") != std::string::npos);
    CHECK(rep.find("02 Build") != std::string::npos);
    CHECK(orchestratorMessageTitle(rep).find("Compte rendu intermédiaire") == 0);

    // Pendant que le cerveau réfléchit, 02 termine : relevé, rapporté plus tard.
    h.answer("conv:02 Build", "Fait : B.");
    o.tick(h);
    CHECK(o.state == OrchState::Thinking);
    CHECK(o.tasksInFlight() == 0);

    // Le cerveau relance 03 : la tâche part, 01 (déjà rapportée) disparaît, 02 attend son compte rendu.
    h.answer("brain", "@@DELEGUER 03 | modele=haiku\nc\n@@FIN");
    o.tick(h);
    CHECK(o.state == OrchState::Working);
    CHECK(o.cycle == 2);
    CHECK(h.convs["conv:03 Check"].received.size() == 1);
    REQUIRE(o.tasks.size() == 2);
    CHECK(o.tasks[0].agent == "02 Build");
    CHECK_FALSE(o.tasks[0].reported);

    // 02 non rapporté + 03 au travail : nouveau compte rendu intermédiaire avec B.
    o.tick(h);
    CHECK(o.state == OrchState::Thinking);
    CHECK(h.convs["brain"].received.back().find("Fait : B.") != std::string::npos);
    CHECK(h.convs["brain"].received.back().find("03 Check") != std::string::npos);

    // @@ATTENDRE : on attend 03, sans relance « aucune directive ».
    h.answer("brain", "Rien d'indépendant à lancer.\n@@ATTENDRE\n03 doit finir.\n@@FIN");
    o.tick(h);
    CHECK(o.state == OrchState::Working);
    size_t n = h.convs["brain"].received.size();
    o.tick(h);
    CHECK(h.convs["brain"].received.size() == n);

    // 03 termine : plus personne au travail → comptes rendus complets (seulement le nouveau).
    h.answer("conv:03 Check", "Fait : C.");
    o.tick(h);
    CHECK(o.state == OrchState::Thinking);
    const std::string full = h.convs["brain"].received.back();
    CHECK(full.find("# Comptes rendus") == 0);
    CHECK(full.find("Fait : C.") != std::string::npos);
    CHECK(full.find("Fait : B.") == std::string::npos);

    // @@ATTENDRE alors que plus rien ne tourne : relance.
    h.answer("brain", "@@ATTENDRE\n@@FIN");
    o.tick(h);
    CHECK(o.state == OrchState::Thinking);
    CHECK(h.convs["brain"].received.back().find("aucune directive") != std::string::npos);
}

TEST_CASE("orchestrateur : pas de compte rendu intermédiaire inutile") {
    SUBCASE("option désactivée : on attend toute l'équipe") {
        FakeHost h;
        Orchestrator o;
        o.settings.objective = "x";
        o.settings.rollingReports = false;
        REQUIRE(o.start(h));
        h.answer("brain", "@@DELEGUER 01\na\n@@FIN\n@@DELEGUER 02\nb\n@@FIN");
        o.tick(h);
        h.answer("conv:01 Modèle", "A");
        o.tick(h);
        CHECK(o.state == OrchState::Working);
        CHECK(h.convs["brain"].received.size() == 1);
        h.answer("conv:02 Build", "B");
        o.tick(h);
        CHECK(o.state == OrchState::Thinking);
        CHECK(h.convs["brain"].received.back().find("# Comptes rendus") == 0);
    }
    SUBCASE("aucune place libre (parallélisme atteint par la file)") {
        FakeHost h;
        Orchestrator o;
        o.settings.objective = "x";
        o.settings.maxParallel = 1;
        REQUIRE(o.start(h));
        h.answer("brain", "@@DELEGUER 01\na\n@@FIN\n@@DELEGUER 02\nb\n@@FIN");
        o.tick(h);
        h.answer("conv:01 Modèle", "A");
        o.tick(h);  // 02 part aussitôt : la seule place est prise
        CHECK(o.state == OrchState::Working);
        CHECK(h.convs["brain"].received.size() == 1);
    }
    SUBCASE("tous les agents occupés") {
        FakeHost h;
        h.agentList = {{"01 Modèle", ""}, {"02 Build", ""}};
        Orchestrator o;
        o.settings.objective = "x";
        o.settings.maxParallel = 3;
        REQUIRE(o.start(h));
        // Deux tâches pour 01 (la seconde en file) et une pour 02.
        h.answer("brain", "@@DELEGUER 01\na\n@@FIN\n@@DELEGUER 02\nb\n@@FIN\n@@DELEGUER 01\na2\n@@FIN");
        o.tick(h);
        h.answer("conv:01 Modèle", "A");
        o.tick(h);  // a2 part sur 01, 02 travaille : plus d'agent libre
        CHECK(h.convs["conv:01 Modèle"].received.size() == 2);
        CHECK(o.state == OrchState::Working);
        CHECK(h.convs["brain"].received.size() == 1);
    }
}

TEST_CASE("compte rendu intermédiaire : une tâche en file qui ne peut pas partir ne bloque pas") {
    FakeHost h;
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.maxParallel = 3;
    REQUIRE(o.start(h));
    std::string queued;
    SUBCASE("suite apres= d'un agent encore au travail") { queued = "@@DELEGUER 03 | apres=02\nc\n@@FIN"; }
    SUBCASE("agent encore occupé") { queued = "@@DELEGUER 02\nb2\n@@FIN"; }
    SUBCASE("ressource réservée") {
        queued = "@@DELEGUER 03 | ressource=carte\nc\n@@FIN";
    }
    h.answer("brain", "@@DELEGUER 01\na\n@@FIN\n@@DELEGUER 02 | ressource=carte\nb\n@@FIN\n" + queued);
    o.tick(h);
    REQUIRE(o.tasks.size() == 3);
    REQUIRE_FALSE(o.tasks[2].sent);
    h.answer("conv:01 Modèle", "Fait : A.");
    o.tick(h);
    REQUIRE(h.convs["brain"].received.size() == 2);
    CHECK(h.convs["brain"].received[1].find("Fait : A.") != std::string::npos);
    CHECK_FALSE(o.tasks[2].sent);
    h.answer("brain", "@@ATTENDRE\n02 travaille.\n@@FIN");
    o.tick(h);
    o.tick(h);
    CHECK(h.convs["brain"].received.size() == 2);  // pas d'envoi en rafale
}

TEST_CASE("compte rendu intermédiaire : l'agent d'une tâche en file n'est pas libre") {
    FakeHost h;
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.maxParallel = 3;
    REQUIRE(o.start(h));
    // 01 a fini, mais sa suite attend 02 ; 03 travaille : aucun agent à qui confier quelque chose.
    h.answer("brain", "@@DELEGUER 01\na\n@@FIN\n@@DELEGUER 02\nb\n@@FIN\n@@DELEGUER 03\nc\n@@FIN\n"
                      "@@DELEGUER 01 | apres=02\na2\n@@FIN");
    o.tick(h);
    h.answer("conv:01 Modèle", "Fait : A.");
    o.tick(h);
    CHECK(h.convs["brain"].received.size() == 1);
}

TEST_CASE("compte rendu intermédiaire : une suite retenue ne retient pas le compte rendu préalable") {
    FakeHost h;
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.maxParallel = 3;
    REQUIRE(o.start(h));
    h.answer("brain", "@@DELEGUER 01\na\n@@FIN\n@@DELEGUER 02 | ressource=carte\nb\n@@FIN\n"
                      "@@DELEGUER 03 | apres=01 ressource=carte\nc\n@@FIN");
    o.tick(h);
    h.answer("conv:01 Modèle", "Fait : A.");
    o.tick(h);
    REQUIRE(h.convs["brain"].received.size() == 2);
    CHECK(h.convs["brain"].received[1].find("Fait : A.") != std::string::npos);
}

TEST_CASE("compte rendu intermédiaire : personne au travail, la file attend l'utilisateur") {
    FakeHost h;
    Orchestrator o;
    o.settings.objective = "x";
    REQUIRE(o.start(h));
    h.convs["conv:02 Build"].st.exists = true;
    h.convs["conv:02 Build"].st.busy = true;  // l'utilisateur s'en sert
    h.answer("brain", "@@DELEGUER 01\na\n@@FIN\n@@DELEGUER 02\nb\n@@FIN");
    o.tick(h);
    h.answer("conv:01 Modèle", "Fait : A.");
    o.tick(h);
    REQUIRE(h.convs["brain"].received.size() == 2);
    CHECK(h.convs["brain"].received[1].find("Fait : A.") != std::string::npos);
}

namespace {

// Contexte d'un agent au travail, puis passage du moteur.
void grow(FakeHost& h, Orchestrator& o, const std::string& conv, int64_t context, bool tool = true) {
    auto& st = h.convs[conv].st;
    st.contextTokens = context;
    st.toolRunning = tool;
    st.apiCalls += 1;
    o.tick(h);
}

}  // namespace

TEST_CASE("taille de tâche : un seul avertissement par seuil, lu pendant le tour") {
    FakeHost h;
    Orchestrator o;
    o.settings.objective = "x";
    REQUIRE(o.start(h));
    h.answer("brain", "@@DELEGUER 01\na\n@@FIN");
    o.tick(h);
    const std::string conv = "conv:01 Modèle";
    grow(h, o, conv, 90000);
    CHECK(h.steered.empty());
    grow(h, o, conv, 110000, false);  // aucun outil en cours : le message ouvrirait un tour, il attend
    CHECK(h.steered.empty());
    grow(h, o, conv, 112000);
    grow(h, o, conv, 130000);
    REQUIRE(h.steered.size() == 1);
    CHECK(h.steered[0].first == conv);
    CHECK(h.steered[0].second.find("Termine l'essentiel") != std::string::npos);
    grow(h, o, conv, 155000);
    grow(h, o, conv, 180000);
    REQUIRE(h.steered.size() == 2);
    CHECK(h.steered[1].second.find("qui compile") != std::string::npos);
    CHECK(h.convs[conv].received.size() == 1);  // aucun envoi ordinaire, donc aucun tour de plus

    // Sauvegarde / rechargement : les seuils déjà signalés ne le sont pas deux fois.
    Orchestrator r;
    r.fromJson(o.toJson());
    REQUIRE(r.tasks.size() == 1);
    CHECK(r.tasks[0].warned == 2);
}

TEST_CASE("taille de tâche : ni mission, ni tâche finie") {
    FakeHost h;
    Orchestrator o;
    o.settings.objective = "x";
    REQUIRE(o.start(h));
    h.answer("brain", "@@DELEGUER 01\na\n@@FIN\n@@DELEGUER 02\nb\n@@FIN");
    o.tick(h);
    SUBCASE("mission") {
        o.tasks[0].mission = true;
        grow(h, o, "conv:01 Modèle", 160000);
        CHECK(h.steered.empty());
    }
    SUBCASE("tâche finie") {
        h.answer("conv:01 Modèle", "Fait : a.");
        grow(h, o, "conv:01 Modèle", 160000);
        CHECK(o.tasks[0].done);
        CHECK(h.steered.empty());
    }
}

TEST_CASE("taille de tâche : un contexte déjà chargé au départ n'avertit pas au premier appel") {
    FakeHost h;
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.contextRotation = false;
    REQUIRE(o.start(h));
    const std::string conv = "conv:01 Modèle";
    h.convs[conv].st.contextTokens = 120000;
    h.answer("brain", "@@DELEGUER 01\na\n@@FIN");
    o.tick(h);
    grow(h, o, conv, 125000);
    CHECK(h.steered.empty());
    grow(h, o, conv, 151000);
    CHECK(h.steered.size() == 1);
}

TEST_CASE("taille de tâche : signalée au cerveau au-delà de 150 k, en cours et au compte rendu") {
    const std::string flag = "tâche trop grosse : découper la suite";
    for (const int64_t context : {int64_t(90000), int64_t(160000)}) {
        CAPTURE(context);
        FakeHost h;
        Orchestrator o;
        o.settings.objective = "x";
        o.settings.maxParallel = 3;
        REQUIRE(o.start(h));
        h.answer("brain", "@@DELEGUER 01\na\n@@FIN\n@@DELEGUER 02\nb\n@@FIN");
        o.tick(h);
        grow(h, o, "conv:02 Build", context);
        h.convs["conv:01 Modèle"].st.contextTokens = context;
        h.convs["conv:01 Modèle"].st.apiCalls = 9;
        h.answer("conv:01 Modèle", "Fait : A.");
        o.tick(h);
        REQUIRE(h.convs["brain"].received.size() == 2);
        const std::string rep = h.convs["brain"].received[1];
        const size_t running = rep.find("au travail depuis");
        REQUIRE(running != std::string::npos);
        const size_t first = rep.find(flag);
        if (context < 150000) {
            CHECK(first == std::string::npos);
        } else {
            CHECK(first < running);                                  // sous le coût de la tâche finie
            CHECK(rep.find(flag, running) != std::string::npos);     // et sur la tâche en cours
        }
    }
}

TEST_CASE("taille de tâche : petite tâche dans une conversation déjà chargée, pas jugée trop grosse") {
    FakeHost h;
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.contextRotation = false;
    REQUIRE(o.start(h));
    const std::string conv = "conv:01 Modèle";
    h.convs[conv].st.contextTokens = 148000;
    h.answer("brain", "@@DELEGUER 01\na\n@@FIN");
    o.tick(h);
    grow(h, o, conv, 153000);  // 5 k ajoutés
    REQUIRE(h.steered.size() == 1);  // le contexte total, lui, coûte : averti
    CHECK(h.steered[0].second.find("travail antérieur compris") != std::string::npos);
    h.answer(conv, "Fait : A.");
    o.tick(h);
    REQUIRE(h.convs["brain"].received.size() == 2);
    CHECK(h.convs["brain"].received[1].find("tâche trop grosse") == std::string::npos);
}

TEST_CASE("taille de tâche : les consignes du cerveau ne donnent qu'un seuil de redécoupage") {
    Orchestrator o;
    o.settings.objective = "x";
    const std::string p = o.brainPrompt({});
    CHECK(p.find("au-delà de 150 k, elle est trop grosse") != std::string::npos);
    CHECK(p.find("au-delà de ~100 k") == std::string::npos);
    CHECK(p.find("au-delà de 100 k") == std::string::npos);
}

TEST_CASE("taille de tâche : le repère du cerveau est en jetons et ne varie pas") {
    Orchestrator o;
    o.settings.objective = "x";
    FakeHost h;
    REQUIRE(o.start(h));
    const std::string first = h.brainPrompt;
    CHECK(first.find("100 k jetons") != std::string::npos);
    CHECK(first.find("150 k") != std::string::npos);
    CHECK(first.find("60 appels") == std::string::npos);
    h.answer("brain", "@@DELEGUER 01\na\n@@FIN");
    o.tick(h);
    grow(h, o, "conv:01 Modèle", 160000);
    CHECK(o.brainPrompt(h.projectDir()) == first);
}

TEST_CASE("session : un message glissé dans le tour ne laisse pas la conversation occupée") {
    ClaudeSession s;
    s.state = SessionState::Busy;
    CHECK_FALSE(s.steer("rappel"));  // la CLI n'a pas encore montré qu'elle suit les messages
    s.handleLine(R"({"type":"command_lifecycle","command_uuid":"premier","state":"started"})");
    CHECK_FALSE(s.steer("rappel"));  // aucun outil en cours : il ouvrirait un tour
    const std::string tool = R"({"type":"assistant","message":{"id":"m1","role":"assistant","content":[{"type":"tool_use","id":"t1","name":"Bash","input":{"command":"sleep 4"}}]},"parent_tool_use_id":null})";
    const std::string toolEnd = R"({"type":"user","message":{"role":"user","content":[{"type":"tool_result","tool_use_id":"t1","content":"ok"}]},"parent_tool_use_id":null})";
    const std::string result = R"({"type":"result","subtype":"success","is_error":false,"session_id":"sid","usage":{}})";
    auto lifecycle = [&](const std::string& id, const char* state) {
        s.handleLine(R"({"type":"command_lifecycle","command_uuid":")" + id + R"(","state":")" + state + R"("})");
    };
    s.handleLine(tool);
    REQUIRE(s.steer("rappel"));
    REQUIRE(s.pendingMessages().size() == 1);
    CHECK(s.queuedMessages == 1);
    const std::string id = s.pendingMessages()[0];
    SUBCASE("lu au retour de l'outil : un seul résultat") {
        s.handleLine(toolEnd);
        lifecycle(id, "started");
        CHECK(s.queuedMessages == 0);
        s.handleLine(result);
        CHECK(s.state == SessionState::Idle);
    }
    SUBCASE("arrivé trop tard : il ouvre un second tour") {
        s.handleLine(toolEnd);
        s.handleLine(result);
        CHECK(s.state == SessionState::Busy);
        lifecycle(id, "started");
        s.handleLine(result);
        CHECK(s.state == SessionState::Idle);
    }
    SUBCASE("annulé") {
        lifecycle(id, "cancelled");
        CHECK(s.queuedMessages == 0);
        CHECK(s.pendingMessages().empty());
    }
    // Le rappel n'est pas un début de tour : le compte rendu garde le texte écrit avant lui.
    for (auto& e : s.entries) CHECK(e.kind != EntryKind::User);
}

TEST_CASE("session : processus arrêté avec un message en file, la conversation redevient libre") {
#ifndef _WIN32
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / ("desk_file_" + util::newUuid());
    fs::create_directories(dir);
    const fs::path cli = dir / "claude";
    util::writeFileAtomic(cli, R"SH(#!/bin/sh
echo '{"type":"system","subtype":"init","session_id":"sid"}'
echo '{"type":"command_lifecycle","command_uuid":"premier","state":"started"}'
echo '{"type":"assistant","message":{"id":"m1","role":"assistant","content":[{"type":"tool_use","id":"t1","name":"Bash","input":{"command":"sleep 9"}}]},"parent_tool_use_id":null}'
while [ ! -f "$0.stop" ]; do sleep 0.05; done
exit 1
)SH");
    fs::permissions(cli, fs::perms::owner_all);
    ClaudeSession s;
    s.claudeExe = cli.string();
    s.cwd = dir.string();
    s.promptDir = dir.string();
    s.send("travaille");
    auto wait = [&](auto done) {
        for (int i = 0; i < 400 && !done(); ++i) {
            s.update(i * 0.01);
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return done();
    };
    REQUIRE(wait([&] { return s.toolRunning(); }));
    s.send("et aussi ceci");  // écrit par l'utilisateur, pas encore lu
    REQUIRE(s.queuedMessages == 1);
    auto kept = [&] {
        return std::any_of(s.entries.begin(), s.entries.end(),
                           [](const auto& e) { return e.kind == EntryKind::User && e.text == "et aussi ceci"; });
    };
    SUBCASE("le processus meurt") {
        util::writeFileAtomic(dir / "claude.stop", "x");
        REQUIRE(wait([&] { return s.state == SessionState::Stopped; }));
        CHECK(s.queuedMessages == 0);  // l'hôte dit « occupée » tant qu'il en reste
        CHECK(s.pendingMessages().empty());
        CHECK(kept());
    }
    SUBCASE("un message part avant que la mort soit remarquée") {
        util::writeFileAtomic(dir / "claude.stop", "x");
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        s.send("toujours là ?");
        CHECK(s.queuedMessages == 0);
        CHECK(s.pendingMessages().empty());
        CHECK(kept());
    }
    SUBCASE("la relance échoue") {
        util::writeFileAtomic(dir / "claude.stop", "x");
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        s.claudeExe.clear();
        s.send("toujours là ?");
        CHECK(s.state == SessionState::Stopped);
        CHECK(s.queuedMessages == 0);
    }
    s.stop();
    fs::remove_all(dir);
#endif
}

TEST_CASE("orchestrateur : l'équipe continue pendant une question, la réponse joint l'avancement") {
    FakeHost h;
    Orchestrator o;
    o.settings.objective = "x";
    REQUIRE(o.start(h));
    h.answer("brain", "@@DELEGUER 01\na\n@@FIN\n@@DELEGUER 02\nb\n@@FIN");
    o.tick(h);
    h.answer("conv:01 Modèle", "A");
    o.tick(h);  // compte rendu intermédiaire
    h.answer("brain", "@@HUMAIN\nOn garde UART2 ?\n- [ ] Oui\n- [ ] Non\n@@FIN");
    o.tick(h);
    REQUIRE(o.state == OrchState::WaitingHuman);
    h.answer("conv:02 Build", "Fait : B pendant la question.");
    o.tick(h);
    CHECK(o.state == OrchState::WaitingHuman);
    CHECK(o.tasksInFlight() == 0);

    // Sauvegarde / rechargement : le compte rendu non transmis est conservé.
    Orchestrator r;
    r.fromJson(o.toJson());
    CHECK(r.settings.rollingReports);
    REQUIRE(r.tasks.size() == 2);
    CHECK(r.tasks[0].reported);
    CHECK_FALSE(r.tasks[1].reported);

    REQUIRE(o.answerHuman(h, "Oui"));
    const std::string msg = h.convs["brain"].received.back();
    CHECK(msg.find("Oui") != std::string::npos);
    CHECK(msg.find("Fait : B pendant la question.") != std::string::npos);
    CHECK(o.tasks[1].reported);
}

TEST_CASE("orchestrateur : @@ATTENDRE analysé et affiché") {
    Directives d = parseDirectives("Je patiente.\n@@ATTENDRE\n02 doit finir.\n@@FIN");
    CHECK(d.wait);
    CHECK(d.empty());
    auto segs = splitDirectiveSegments("Texte\n@@ATTENDRE\nraison\n@@FIN");
    REQUIRE(segs.size() == 2);
    CHECK(segs[1].kind == TextSegment::Wait);
    CHECK(segs[1].body == "raison");
}

// ---------------------------------------------------------------------------
// Pause décidée par l'orchestrateur
// ---------------------------------------------------------------------------

TEST_CASE("orchestrateur : annonce de pause reconnue, vraie question conservée") {
    const std::string notice =
        "Orchestration en pause : le quota de la fenêtre de 5 h est presque épuisé.\n"
        "Relance-moi après la réinitialisation du quota (dans environ 4 h 20). Le prochain cycle est prévu :\n"
        "- **04** : terminer le stub MHU ;\n- **02** : terminer `build/package`.";
    CHECK(looksLikePauseNotice(notice));
    CHECK_FALSE(looksLikePauseNotice("On met en pause le dashboard ?"));
    CHECK_FALSE(looksLikePauseNotice("Quel UART ?\n- [ ] UART2\n- [ ] UART4"));
    CHECK_FALSE(looksLikePauseNotice("Installe GCC 14 puis préviens-moi."));

    Directives d = parseDirectives("Bilan.\n@@HUMAIN\n" + notice + "\n@@FIN");
    CHECK(d.pause);
    CHECK_FALSE(d.needHuman);
    CHECK(d.pauseNote.find("Relance-moi") != std::string::npos);
    Directives p = parseDirectives("@@PAUSE\nQuota épuisé, reprise : 04 puis 02.\n@@FIN");
    CHECK(p.pause);
    CHECK(p.pauseNote == "Quota épuisé, reprise : 04 puis 02.");
    CHECK_FALSE(p.empty());

    auto segs = splitDirectiveSegments("x\n@@HUMAIN\n" + notice + "\n@@FIN\n@@PAUSE\ny\n@@FIN");
    REQUIRE(segs.size() == 3);
    CHECK(segs[1].kind == TextSegment::Pause);
    CHECK(segs[2].kind == TextSegment::Pause);
}

TEST_CASE("orchestrateur : @@PAUSE suspend sans question puis reprend seul à la session suivante") {
    FakeHost h;  // fenêtre de 5 h réinitialisée à t = 5000
    h.sub = true;
    Orchestrator o;
    o.settings.objective = "x";
    REQUIRE(o.start(h));
    h.answer("brain", "Le quota est presque épuisé.\n@@PAUSE\nReprise : 04 puis 02.\n@@FIN");
    o.tick(h);
    CHECK(o.state == OrchState::UsagePause);
    CHECK(o.brainPaused());
    CHECK(o.questions.empty());
    CHECK(o.humanQuestion.empty());
    CHECK(o.pauseUntil == 5000);
    CHECK(o.running());

    // Sauvegarde / rechargement : la pause reste automatique.
    Orchestrator r;
    r.fromJson(o.toJson());
    CHECK(r.state == OrchState::UsagePause);
    CHECK(r.pauseNote == "Reprise : 04 puis 02.");

    size_t n = h.convs["brain"].received.size();
    h.t = 3000;
    o.tick(h);
    CHECK(o.state == OrchState::UsagePause);
    CHECK(h.convs["brain"].received.size() == n);

    h.t = 6000;  // nouvelle session
    o.tick(h);
    CHECK(o.state == OrchState::Thinking);
    CHECK_FALSE(o.brainPaused());
    REQUIRE(h.convs["brain"].received.size() == n + 1);
    const std::string msg = h.convs["brain"].received.back();
    CHECK(msg.find("# Reprise après ta pause") == 0);
    CHECK(msg.find("> Reprise : 04 puis 02.") != std::string::npos);
    CHECK(msg.find("Reprise après interruption") == std::string::npos);
    CHECK(orchestratorMessageTitle(msg).find("Reprise après sa pause") == 0);
}

TEST_CASE("orchestrateur : conversation du cerveau perdue — la reprise en ouvre une neuve et garde le plan") {
    for (const char* lost : {"", "disparue"}) {
        CAPTURE(lost);
        FakeHost h;
        Orchestrator o;
        o.settings.objective = "Construire E7 Twin";
        REQUIRE(o.start(h));
        // État relevé le 2026-12-23 : en pause, plan de reprise écrit, identifiant du cerveau vide.
        nlohmann::json j = o.toJson();
        j["state"] = "paused";
        j["resumeState"] = "thinking";
        j["pauseReason"] = "conversation de l'orchestrateur introuvable";
        j["pauseNote"] = "Reprise : 04 puis 02.";
        j["cycle"] = 11;
        j["brainConvId"] = lost;
        Orchestrator r;
        r.fromJson(j);
        h.convs.clear();
        r.resume(h);
        CHECK(r.state == OrchState::Thinking);
        CHECK(r.pauseReason.empty());
        REQUIRE_FALSE(r.brainConvId.empty());
        REQUIRE(h.convs[r.brainConvId].received.size() == 1);
        const std::string msg = h.convs[r.brainConvId].received.back();
        CHECK(msg.find("Construire E7 Twin") != std::string::npos);     // rappel de l'objectif
        CHECK(msg.find("> Reprise : 04 puis 02.") != std::string::npos);  // plan de reprise
    }
}

TEST_CASE("orchestrateur : une annonce de pause enregistrée comme question est convertie au rechargement") {
    FakeHost h;
    Orchestrator o;
    o.settings.objective = "x";
    REQUIRE(o.start(h));
    h.answer("brain", "(réponse affichée comme une question)");
    // Simule l'état laissé par une version précédente : question en attente qui n'est qu'une annonce de pause.
    nlohmann::json j = o.toJson();
    j["state"] = "waitingHuman";
    j["humanQuestion"] = "Orchestration en pause : quota presque épuisé. Relance-moi après la réinitialisation du quota.";
    j["windowResetsAt"] = 5000;
    Orchestrator r;
    r.fromJson(j);
    CHECK(r.state == OrchState::UsagePause);
    CHECK(r.brainPaused());
    CHECK(r.questions.empty());
    CHECK(r.pauseUntil == 5000);
    h.t = 6000;
    r.tick(h);
    CHECK(r.state == OrchState::Thinking);
    CHECK(h.convs["brain"].received.back().find("# Reprise après ta pause") == 0);
}

// ---------------------------------------------------------------------------
// Économie de contexte et de cache (diagnostic du 2026-11-21 : contextes à 470 k, cache réécrit après les pauses
// et les changements de modèle, cerveau Opus qui lançait lui-même les tests)
// ---------------------------------------------------------------------------

TEST_CASE("économie : raisons de repartir d'une conversation neuve") {
    OrchestratorSettings s;
    ParticipantStatus st;
    st.contextTokens = 50000;
    st.lastTurnAt = 1000;
    st.model = "claude-sonnet-5-5";
    st.effort = "medium";
    const int64_t ttl = 3300;
    CHECK(rotationReason(s, st, 0, false, 1100, ttl, "sonnet", "medium").empty());
    // Seuil en jetons, quelle que soit la fenêtre du modèle
    st.contextTokens = 130000;
    CHECK(rotationReason(s, st, 0, false, 1100, ttl, "", "").find("contexte de 130 k") == 0);
    // Cache froid : seulement au-delà de la taille où réécrire coûte plus que repartir du récap
    st.contextTokens = 90000;
    CHECK(rotationReason(s, st, 0, false, 1000 + 3300, ttl, "", "").find("cache expiré") == 0);
    CHECK(rotationReason(s, st, 0, false, 1000 + 3200, ttl, "", "").empty());
    st.contextTokens = 60000;  // au-dessus du seuil de 50 k : un agent repris à 78 k réécrivait tout (29/11)
    CHECK(rotationReason(s, st, 0, false, 1000 + 9999, ttl, "", "").find("cache expiré") == 0);
    st.contextTokens = 40000;
    CHECK(rotationReason(s, st, 0, false, 1000 + 9999, ttl, "", "").empty());
    // Ancien fichier resté au seuil par défaut de 80 k : migré ; une valeur choisie à la main est gardée.
    {
        Orchestrator old;
        nlohmann::json j = old.toJson();
        j["version"] = 2;
        j["settings"]["coldRotateTokens"] = 80000;
        Orchestrator o2;
        o2.fromJson(j);
        CHECK(o2.settings.coldRotateTokens == 50000);
        j["settings"]["coldRotateTokens"] = 90000;
        Orchestrator o3;
        o3.fromJson(j);
        CHECK(o3.settings.coldRotateTokens == 90000);
    }
    // Changement de modèle (cache propre au modèle) ou d'effort
    st.contextTokens = 70000;
    CHECK(rotationReason(s, st, 0, false, 1100, ttl, "haiku", "").find("changement de modèle") == 0);
    CHECK(rotationReason(s, st, 0, false, 1100, ttl, "sonnet", "").empty());  // alias = même modèle
    CHECK(rotationReason(s, st, 0, false, 1100, ttl, "", "high").find("changement de réflexion") == 0);
    st.contextTokens = 30000;
    CHECK(rotationReason(s, st, 0, false, 1100, ttl, "haiku", "high").empty());  // petite conversation : on garde
    // Nombre de tâches : agents seulement
    CHECK(!rotationReason(s, st, 6, false, 1100, ttl, "", "").empty());
    CHECK(rotationReason(s, st, 6, true, 1100, ttl, "", "").empty());
    // Désactivations
    st.contextTokens = 90000;
    s.rotateWhenCold = false;
    CHECK(rotationReason(s, st, 0, false, 1000 + 9999, ttl, "", "").empty());
    s.rotateOnSwitch = false;
    CHECK(rotationReason(s, st, 0, false, 1100, ttl, "haiku", "").empty());
    s.contextRotation = false;
    st.contextTokens = 900000;
    CHECK(rotationReason(s, st, 0, false, 1100, ttl, "", "").empty());
    CHECK(kTokens(1234567) == "1,2 M");
    CHECK(kTokens(120000) == "120 k");
}

TEST_CASE("économie : un agent froid ou qui change de modèle repart du récap") {
    FakeHost h;
    h.sub = true;  // cache d'1 h
    Orchestrator o;
    o.settings.objective = "x";
    REQUIRE(o.start(h));
    h.answer("brain", "@@DELEGUER 01 | modele=sonnet\na\n@@FIN");
    o.tick(h);
    auto& a = h.convs["conv:01 Modèle"];
    a.st.contextTokens = 90000;  // sous le seuil de taille (100 k) : seule l'expiration du cache joue
    a.st.model = "sonnet";
    h.answer("conv:01 Modèle", "ok");
    o.tick(h);
    // Deux heures plus tard (le cerveau, lui, est léger) : le cache de l'agent a expiré
    h.t += 2 * 3600;
    h.answer("brain", "@@DELEGUER 01 | modele=sonnet\nb\n@@FIN");
    o.tick(h);
    o.tick(h);
    CHECK(o.agentConv["01 Modèle"] == "conv:01 Modèle#1");
    bool cold = false;
    for (auto& l : o.log) cold |= l.text.find("cache expiré") != std::string::npos;
    CHECK(cold);

    // Changement de modèle sur une conversation chargée (cache encore chaud)
    auto& b = h.convs["conv:01 Modèle#1"];
    b.st.contextTokens = 90000;
    b.st.model = "sonnet";
    h.answer("conv:01 Modèle#1", "ok");
    o.tick(h);
    h.answer("brain", "@@DELEGUER 01 | modele=haiku effort=low\nc\n@@FIN");
    o.tick(h);
    o.tick(h);
    CHECK(o.agentConv["01 Modèle"] == "conv:01 Modèle#1#2");
    CHECK(h.convs["conv:01 Modèle#1#2"].last.model == "haiku");
}

TEST_CASE("économie : orchestrateur en lecture seule, et son contexte froid repart du récap") {
    FakeHost h;
    h.sub = true;
    Orchestrator o;
    o.settings.objective = "Construire E7 Twin";
    REQUIRE(o.start(h));
    // Lecture seule, sauf les documents de coordination (docs/) : Edit/Write limités par règle de chemin.
    CHECK(h.brainTools == std::vector<std::string>{"Read", "Glob", "Grep", "Bash", "Edit", "Write"});
    std::vector<std::string> rules = brainReadCommands();  // Bash limité aux commandes de consultation…
    rules.insert(rules.end(), brainDocRules().begin(), brainDocRules().end());
    CHECK(h.brainRules == rules);
    CHECK(h.brainPrompt.find("Documents de coordination") != std::string::npos);
    CHECK(h.convs["brain"].last.permissionMode == "dontAsk");  // …tout le reste refusé sans question
    CHECK(h.brainPrompt.find("LECTURE SEULE") != std::string::npos);
    CHECK(h.brainPrompt.find("`git status`") != std::string::npos);
    CHECK(h.brainPrompt.find("@@ROLE@@") == std::string::npos);
    CHECK(h.brainPrompt.find("@@VERIFY@@") == std::string::npos);

    h.answer("brain", "@@DELEGUER 01\na\n@@FIN");
    h.convs["brain"].st.contextTokens = 100000;  // sous le seuil de 120 k, mais au-dessus de celui du cache froid
    o.tick(h);
    // L'agent travaille longtemps : le cache du cerveau expire
    h.t += 3 * 3600;
    h.answer("conv:01 Modèle", "fini");
    o.tick(h);  // récap du cerveau en cours : le compte rendu attend
    CHECK(o.brainConvId == "brain");
    CHECK(h.convs["brain"].received.size() == 1);
    o.tick(h);
    CHECK(o.brainConvId == "brain#1");
    REQUIRE(h.convs["brain#1"].received.size() == 1);
    CHECK(h.convs["brain#1"].received[0].find("Contexte allégé") != std::string::npos);
    CHECK(h.convs["brain#1"].received[0].find("fini") != std::string::npos);

    FakeHost h2;
    Orchestrator full;
    full.settings.objective = "x";
    full.settings.brainReadOnly = false;
    REQUIRE(full.start(h2));
    CHECK(h2.brainTools.empty());
    CHECK(h2.brainRules.empty());
    CHECK(h2.convs["brain"].last.permissionMode == "auto");
    CHECK(h2.brainPrompt.find("LECTURE SEULE") == std::string::npos);
    CHECK(h2.brainPrompt.find("Documents de coordination") == std::string::npos);

    // Réglage décoché, ou isolation des agents : strictement en lecture seule.
    for (int k = 0; k < 2; ++k) {
        FakeHost h3;
        Orchestrator ro;
        ro.settings.objective = "x";
        if (k == 0) ro.settings.brainEditDocs = false;
        else ro.settings.isolation.enabled = true;
        REQUIRE(ro.start(h3));
        CHECK(h3.brainTools == std::vector<std::string>{"Read", "Glob", "Grep", "Bash"});
        CHECK(h3.brainRules == brainReadCommands());
        CHECK(h3.brainPrompt.find("Documents de coordination") == std::string::npos);
    }
    // Le réglage est sauvegardé.
    Orchestrator saved;
    saved.settings.brainEditDocs = false;
    Orchestrator back;
    back.fromJson(saved.toJson());
    CHECK_FALSE(back.settings.brainEditDocs);
}

TEST_CASE("économie : un message direct au cerveau froid attend son récap") {
    FakeHost h;
    h.sub = true;
    Orchestrator o;
    o.settings.objective = "Construire E7 Twin";
    REQUIRE(o.start(h));
    h.answer("brain", "Bilan.\n@@TERMINE\nFini.\n@@FIN");
    o.tick(h);
    REQUIRE(o.state == OrchState::Finished);
    h.convs["brain"].st.contextTokens = 91000;

    // Cache encore chaud : le message part tout de suite.
    h.t += 600;
    CHECK(o.holdChatForRotation(h).empty());
    CHECK_FALSE(o.chatRotationPending());

    // Treize heures plus tard : tout le contexte serait réécrit → récap d'abord.
    h.t += 13 * 3600;
    std::string why = o.holdChatForRotation(h);
    CHECK(why.find("cache expiré") != std::string::npos);
    CHECK(o.chatRotationPending());
    CHECK(o.holdChatForRotation(h).empty());  // déjà retenu : pas de second récap
    CHECK(o.brainConvId == "brain");          // récap lancé, conversation pas encore remplacée
    CHECK(o.chatRotationReady(h));            // récap fini : conversation neuve prête
    CHECK(o.brainConvId == "brain#1");
    CHECK_FALSE(o.chatRotationPending());
    CHECK(h.rotations == 1);

    // Le message (envoyé par l'application) obtient une réponse avec une question : elle est bien lue.
    h.convs["brain#1"].st.busy = true;
    h.answer("brain#1", "Une précision ?\n@@HUMAIN\nQuel port ?\n@@FIN");
    o.tick(h);
    CHECK(o.state == OrchState::WaitingHuman);

    // Réglage désactivé : rien n'est retenu.
    FakeHost h2;
    Orchestrator off;
    off.settings.objective = "x";
    off.settings.rotateWhenCold = false;
    REQUIRE(off.start(h2));
    h2.answer("brain", "ok");
    h2.convs["brain"].st.contextTokens = 91000;
    h2.t += 13 * 3600;
    CHECK(off.holdChatForRotation(h2).empty());
}

TEST_CASE("économie : garde-fou d'une tâche qui s'emballe, mesures et compte rendu court") {
    FakeHost h;
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.maxCallsPerTask = 100;
    o.settings.reportMaxChars = 1000;
    REQUIRE(o.start(h));
    h.answer("brain", "@@DELEGUER 01\na\n@@FIN");
    o.tick(h);
    auto& a = h.convs["conv:01 Modèle"];
    REQUIRE(a.st.busy);
    a.st.apiCalls = 60;
    o.tick(h);
    CHECK(h.interrupted.empty());
    a.st.apiCalls = 120;
    a.st.contextTokens = 210000;
    o.tick(h);
    REQUIRE(h.interrupted.size() == 1);
    o.tick(h);
    CHECK(h.interrupted.size() == 1);  // une seule fois
    a.st.cacheReadTokens = 5000000;
    h.answer("conv:01 Modèle", "Long travail " + std::string(5000, 'x') + " **Fait** : FIN-DU-COMPTE-RENDU");
    o.tick(h);
    const std::string& rep = h.convs["brain"].received.back();
    CHECK(rep.find("INTERROMPUE") != std::string::npos);
    CHECK(rep.find("120 appels") != std::string::npos);
    CHECK(rep.find("≈ 0,5000 $ équiv. API") != std::string::npos);  // le cerveau voit ce que la tâche a coûté
    CHECK(rep.find("contexte final 210 k") != std::string::npos);
    CHECK(rep.find("FIN-DU-COMPTE-RENDU") != std::string::npos);  // la fin (le compte rendu) est gardée
    CHECK(rep.find("omis —") != std::string::npos);
    CHECK(rep.find("Long travail") != std::string::npos);  // le début aussi
    CHECK(rep.size() < 3000);
}

TEST_CASE("économie : réglages persistés, ancien seuil en pourcentage ignoré") {
    Orchestrator o;
    o.settings.rotateAtTokens = 90000;
    o.settings.rotateWhenCold = false;
    o.settings.brainReadOnly = false;
    o.settings.maxCallsPerTask = 42;
    o.settings.taskContextLimit = 300000;
    o.settings.reportMaxChars = 2000;
    Orchestrator r;
    r.fromJson(o.toJson());
    CHECK(r.settings.rotateAtTokens == 90000);
    CHECK_FALSE(r.settings.rotateWhenCold);
    CHECK_FALSE(r.settings.brainReadOnly);
    CHECK(r.settings.maxCallsPerTask == 42);
    CHECK(r.settings.taskContextLimit == 300000);
    CHECK(r.settings.reportMaxChars == 2000);
    nlohmann::json old = {{"settings", {{"rotateAtContext", 0.45}}}};
    Orchestrator legacy;
    legacy.fromJson(old);
    CHECK(legacy.settings.rotateAtTokens == OrchestratorSettings{}.rotateAtTokens);
    // Ancien défaut de 120 k (avant la version 4) ramené au nouveau ; un réglage choisi est gardé.
    nlohmann::json v3 = {{"version", 3}, {"settings", {{"rotateAtTokens", 120000}}}};
    Orchestrator m;
    m.fromJson(v3);
    CHECK(m.settings.rotateAtTokens == 100000);
    v3["settings"]["rotateAtTokens"] = 150000;
    m.fromJson(v3);
    CHECK(m.settings.rotateAtTokens == 150000);
    nlohmann::json v4 = {{"version", 4}, {"settings", {{"rotateAtTokens", 120000}}}};
    m.fromJson(v4);
    CHECK(m.settings.rotateAtTokens == 120000);
}

TEST_CASE("économie : conversations allégées demandées pour les agents et le cerveau") {
    FakeHost h;
    Orchestrator o;
    o.settings.objective = "x";
    REQUIRE(o.start(h));
    CHECK(h.convs["brain"].last.lean);
    h.answer("brain", "@@DELEGUER 01\na\n@@FIN");
    o.tick(h);
    CHECK(h.convs["conv:01 Modèle"].last.lean);
    Orchestrator r;
    o.settings.leanAgents = false;
    r.fromJson(o.toJson());
    CHECK_FALSE(r.settings.leanAgents);
}

TEST_CASE("économie : un agent allégé ne charge que les outils utiles") {
    auto toolsOf = [](auto&& tune) {
        FakeHost h;
        Orchestrator o;
        o.settings.objective = "x";
        tune(o.settings);
        REQUIRE(o.start(h));
        h.answer("brain", "@@DELEGUER 01\na\n@@FIN");
        o.tick(h);
        return h.convs["conv:01 Modèle"].last.tools;
    };
    auto has = [](const std::vector<std::string>& v, const char* t) { return std::find(v.begin(), v.end(), t) != v.end(); };
    const auto usual = toolsOf([](OrchestratorSettings&) {});
    for (const char* t : {"Bash", "Read", "Edit", "Write", "Glob", "Grep", "WebFetch", "TaskStop"}) {
        CAPTURE(t);
        CHECK(has(usual, t));
    }
    for (const char* t : {"Agent", "Task", "ToolSearch", "AskUserQuestion", "NotebookEdit"}) {
        CAPTURE(t);
        CHECK_FALSE(has(usual, t));
    }
    CHECK(has(toolsOf([](OrchestratorSettings& s) { s.browserAgents = {"01 Modèle"}; }), "ToolSearch"));
    CHECK(has(toolsOf([](OrchestratorSettings& s) { s.agentApprovals = "ask"; }), "AskUserQuestion"));
    CHECK(has(toolsOf([](OrchestratorSettings& s) { s.projectKind = "data"; }), "NotebookEdit"));
    CHECK(toolsOf([](OrchestratorSettings& s) { s.leanAgents = false; }).empty());
}

TEST_CASE("un seul agent : l'objectif lui est confié et se termine sans aucun tour d'orchestrateur") {
    FakeHost h;
    Orchestrator o;
    o.settings.objective = "Traduire l'interface";
    o.settings.soloAgent = "02 Build";
    o.settings.standingRules = "Ne touche pas au dossier vendor.";
    o.settings.maxCallsPerTask = 10;
    REQUIRE(o.start(h));
    CHECK(o.state == OrchState::Working);
    CHECK(h.convs["brain"].received.empty());
    REQUIRE(h.convs["conv:02 Build"].received.size() == 1);
    const std::string msg = h.convs["conv:02 Build"].received[0];
    CHECK(msg.find("Traduire l'interface") != std::string::npos);
    CHECK(msg.find("SEUL cet objectif") != std::string::npos);
    CHECK(msg.find("redécoupera") == std::string::npos);
    CHECK(msg.find("Ne touche pas au dossier vendor.") != std::string::npos);
    // Il mène tout l'objectif : ni coupé par la taille du contexte, ni par la limite d'appels d'une simple tâche.
    h.convs["conv:02 Build"].st.contextTokens = 300000;
    h.convs["conv:02 Build"].st.apiCalls = 25;
    h.convs["conv:02 Build"].st.toolRunning = true;
    o.tick(h);
    CHECK(h.interrupted.empty());
    CHECK(h.steered.empty());
    // Fermée puis rouverte en cours de route : le mode est gardé.
    Orchestrator r;
    r.fromJson(o.toJson());
    CHECK(r.settings.soloAgent == "02 Build");
    REQUIRE(r.tasks.size() == 1);
    CHECK(r.tasks[0].solo);
    h.answer("conv:02 Build", "**Fait** : tout est traduit.\n**Vérifié** : 12 tests, 0 échec.");
    o.tick(h);
    o.tick(h);
    CHECK(o.state == OrchState::Finished);
    CHECK(o.finalSummary.find("tout est traduit") != std::string::npos);
    CHECK(h.convs["brain"].received.empty());
    CHECK(o.brainSpentUsd == 0);
}

TEST_CASE("un seul agent : bloqué ou coupé, l'orchestrateur prend la suite avec l'objectif") {
    for (const bool blocked : {true, false}) {
        CAPTURE(blocked);
        FakeHost h;
        Orchestrator o;
        o.settings.objective = "Traduire l'interface";
        o.settings.soloAgent = "02 Build";
        o.settings.maxCallsPerTask = 10;
        REQUIRE(o.start(h));
        if (!blocked) {
            h.convs["conv:02 Build"].st.apiCalls = 30;
            o.tick(h);
            REQUIRE(h.interrupted.size() == 1);
        }
        h.answer("conv:02 Build", blocked ? "**BLOQUÉ** : le fichier de langue manque." : "Moitié faite.");
        o.tick(h);
        o.tick(h);
        CHECK(o.state == OrchState::Thinking);
        REQUIRE(h.convs["brain"].received.size() == 1);
        const std::string& msg = h.convs["brain"].received[0];
        CHECK(msg.find("Traduire l'interface") != std::string::npos);
        CHECK(msg.find("a d'abord mené cet objectif seul") != std::string::npos);
        CHECK(msg.find(blocked ? "le fichier de langue manque" : "Moitié faite") != std::string::npos);
        // Ensuite, orchestration ordinaire : l'objectif n'est pas redit.
        h.answer("brain", "@@DELEGUER 01 Modèle\nsuite\n@@FIN");
        o.tick(h);
        h.answer("conv:01 Modèle", "**Fait** : suite");
        o.tick(h);
        o.tick(h);
        REQUIRE(h.convs["brain"].received.size() == 2);
        CHECK(h.convs["brain"].received[1].find("a d'abord mené") == std::string::npos);
    }
}

TEST_CASE("un seul agent : bloqué, l'orchestrateur tranche, rend la main et se rendort") {
    FakeHost h;
    Orchestrator o;
    o.settings.objective = "Traduire l'interface";
    o.settings.soloAgent = "02 Build";
    o.settings.maxCallsPerTask = 10;
    REQUIRE(o.start(h));
    h.answer("conv:02 Build", "BLOQUÉ : tutoyer ou vouvoyer ?");
    o.tick(h);
    o.tick(h);
    REQUIRE(h.convs["brain"].received.size() == 1);
    CHECK(h.convs["brain"].received[0].find("jusquaubout=oui") != std::string::npos);
    h.answer("brain", "@@DELEGUER 02 Build | jusquaubout=oui titre=\"Finir\"\nVouvoie, puis finis.\n@@FIN");
    o.tick(h);
    REQUIRE(h.convs["conv:02 Build"].received.size() == 2);
    CHECK(h.convs["conv:02 Build"].received[1].find("SEUL cet objectif") != std::string::npos);
    Orchestrator r;
    r.fromJson(o.toJson());
    REQUIRE(r.tasks.size() == 1);
    CHECK(r.tasks[0].handback);
    SUBCASE("il finit : terminé sans autre tour") {
        h.answer("conv:02 Build", "**Fait** : tout est traduit.");
        o.tick(h);
        o.tick(h);
        CHECK(o.state == OrchState::Finished);
        CHECK(o.finalSummary.find("tout est traduit") != std::string::npos);
        CHECK(h.convs["brain"].received.size() == 1);
        o.tick(h);
        CHECK(h.convs["conv:02 Build"].received.size() == 2);  // l'ancienne consigne n'est pas relue
    }
    SUBCASE("bloqué de nouveau : il se réveille, sans que l'objectif lui soit redit") {
        h.answer("conv:02 Build", "BLOQUÉ : le fichier manque.");
        o.tick(h);
        o.tick(h);
        CHECK(o.state == OrchState::Thinking);
        REQUIRE(h.convs["brain"].received.size() == 2);
        CHECK(h.convs["brain"].received[1].find("# Agents disponibles") == std::string::npos);
        CHECK(h.convs["brain"].received[1].find("le fichier manque") != std::string::npos);
    }
}

TEST_CASE("un seul agent : agent disparu ou recherche d'améliorations, l'équipe complète démarre") {
    FakeHost h;
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.soloAgent = "99 Parti";
    REQUIRE(o.start(h));
    CHECK(o.state == OrchState::Thinking);
    CHECK(h.convs["brain"].received.size() == 1);
}

namespace {
const char* kTwoParts =
    "{\"mode\":\"parallele\",\"lots\":[{\"agent\":\"01 Modèle\",\"titre\":\"Lecture\",\"tache\":\"csv et ini\",\"lignes\":1200},"
    "{\"agent\":\"02 Build\",\"titre\":\"Texte\",\"tache\":\"glob et diff\",\"lignes\":900}],\"raison\":\"modules indépendants\"}";
Orchestrator autoOrch() {
    Orchestrator o;
    o.settings.objective = "Écrire les modules";
    o.settings.autoLead = true;
    return o;
}
}  // namespace

TEST_CASE("conduite automatique : lecture de la réponse") {
    const std::vector<AgentInfo> ag = {{"01 Modèle", ""}, {"02 Build", ""}, {"03 Check", ""}};
    const auto mode = [&](const std::string& s, int parallel = 3) { return parseLead(s, ag, parallel).mode; };
    LeadPlan p = parseLead("```json\n{\"mode\":\"seul\",\"agent\":\"02 Build\",\"raison\":\"petit.\"}\n```", ag, 3);
    CHECK(p.mode == LeadMode::Solo);
    CHECK(p.agent == "02 Build");
    CHECK(p.why == "petit");
    CHECK(mode("{\"mode\":\"ouvert\",\"raison\":\"flou\"}") == LeadMode::Open);
    p = parseLead(kTwoParts, ag, 3);
    CHECK(p.mode == LeadMode::Split);
    REQUIRE(p.parts.size() == 2);
    CHECK(p.parts[1].task == "glob et diff");
    // Doute, lots trop petits ou mal répartis : la conduite la moins chère.
    CHECK(mode(kTwoParts, 1) == LeadMode::Solo);
    for (const char* bad : {"", "je ne sais pas", "{\"mode\":3}", "[]", "{\"mode\":\"parallele\"}", "{\"mode\":\"parallele\",\"lots\":[1,2]}"}) {
        CAPTURE(bad);
        CHECK(mode(bad) == LeadMode::Solo);
        CHECK(parseLead(bad, ag, 3).agent == "01 Modèle");
    }
    const auto changed = [&](const std::string& from, const std::string& to) {
        std::string s = kTwoParts;
        s.replace(s.find(from), from.size(), to);
        return parseLead(s, ag, 3);
    };
    CHECK(changed("900", "500").mode == LeadMode::Solo);
    CHECK(changed("900", "500").why == "lots trop petits pour plusieurs agents");
    CHECK(changed("02 Build", "01 Modèle").mode == LeadMode::Solo);  // deux lots pour un même agent
    CHECK(changed("02 Build", "09 Inconnu").mode == LeadMode::Solo);
    CHECK(changed("glob et diff", "").mode == LeadMode::Solo);
    const std::string prompt = leadPrompt("Écrire X", ag, 2);
    CHECK(prompt.find("# Objectif\nÉcrire X") != std::string::npos);
    CHECK(prompt.find("- 03 Check") != std::string::npos);
}

TEST_CASE("conduite automatique : un seul agent, sur Sonnet, sans orchestrateur") {
    FakeHost h;
    Orchestrator o = autoOrch();
    REQUIRE(o.start(h));
    REQUIRE(h.quickAsked.size() == 1);
    o.tick(h);
    CHECK(o.tasks.empty());  // la réponse n'est pas arrivée
    CHECK(o.state == OrchState::Working);
    h.quickReply("{\"mode\":\"seul\",\"agent\":\"02 Build\",\"raison\":\"étapes qui se suivent\"}");
    o.tick(h);
    REQUIRE(h.convs["conv:02 Build"].received.size() == 1);
    CHECK(h.convs["conv:02 Build"].last.model == "sonnet");
    CHECK(o.log.back().text.find("Automatique") == std::string::npos);
    h.answer("conv:02 Build", "**Fait** : tout.\n**Vérifié** : 3 tests, 0 échec.");
    o.tick(h);
    o.tick(h);
    CHECK(o.state == OrchState::Finished);
    CHECK(h.convs["brain"].received.empty());
    CHECK(o.spentUsd > 0.001);  // le choix est compté
}

TEST_CASE("conduite automatique : demandes successives, chaque agent garde sa conversation") {
    FakeHost h;
    Orchestrator o = autoOrch();
    const auto run = [&](const char* objective, const std::string& agent) {
        o.settings.objective = objective;
        REQUIRE(o.start(h));
        h.quickReply("{\"mode\":\"seul\",\"agent\":\"" + agent + "\",\"raison\":\"son domaine\"}");
        o.tick(h);
        h.answer("conv:" + agent, std::string("**Fait** : ") + objective);
        o.tick(h);
        o.tick(h);
        CHECK(o.state == OrchState::Finished);
    };
    run("demande A", "02 Build");
    run("demande B", "01 Modèle");
    run("demande C", "02 Build");
    CHECK(h.convs["conv:02 Build"].received.size() == 2);
    CHECK(h.convs["conv:01 Modèle"].received.size() == 1);
    CHECK(h.rotations == 0);
    CHECK(h.convs["brain"].received.empty());
}

TEST_CASE("conduite automatique : lots en parallèle, puis un agent assemble, sans orchestrateur") {
    FakeHost h;
    Orchestrator o = autoOrch();
    o.settings.standingRules = "Rien dans vendor.";
    REQUIRE(o.start(h));
    h.quickReply(kTwoParts);
    o.tick(h);
    auto &a = h.convs["conv:01 Modèle"], &b = h.convs["conv:02 Build"];
    REQUIRE(a.received.size() == 1);
    REQUIRE(b.received.size() == 1);
    CHECK(a.received[0].find("Écrire les modules") != std::string::npos);
    CHECK(a.received[0].find("# Ton lot, et lui seul\ncsv et ini") != std::string::npos);
    CHECK(a.received[0].find("- 02 Build : glob et diff") != std::string::npos);
    CHECK(a.received[0].find("Rien dans vendor.") != std::string::npos);
    // Un lot fini : ni compte rendu intermédiaire, ni assemblage avant l'autre. L'application peut être relancée.
    a.st.contextTokens = 50000;
    h.answer("conv:01 Modèle", "**Fait** : csv, ini");
    o.tick(h);
    o.tick(h);
    CHECK(h.convs["brain"].received.empty());
    CHECK(a.received.size() == 1);
    Orchestrator r;
    r.fromJson(o.toJson());
    CHECK(r.settings.autoLead);
    b.st.contextTokens = 20000;
    h.answer("conv:02 Build", "**Fait** : glob, diff ; README à compléter");
    o.tick(h);
    o.tick(h);
    REQUIRE(b.received.size() == 2);  // le contexte le plus court assemble
    CHECK(a.received.size() == 1);
    CHECK(b.received[1].find("csv, ini") != std::string::npos);
    CHECK(o.state == OrchState::Working);
    h.answer("conv:02 Build", "**Fait** : ensemble assemblé, 40 tests, 0 échec");
    o.tick(h);
    o.tick(h);
    CHECK(o.state == OrchState::Finished);
    CHECK(o.finalSummary.find("ensemble assemblé") != std::string::npos);
    CHECK(h.convs["brain"].received.empty());
    CHECK(o.brainSpentUsd == 0);
}

TEST_CASE("conduite automatique : un lot bloqué, l'orchestrateur prend la suite avec les deux comptes rendus") {
    FakeHost h;
    Orchestrator o = autoOrch();
    REQUIRE(o.start(h));
    h.quickReply(kTwoParts);
    o.tick(h);
    h.answer("conv:01 Modèle", "**Fait** : csv, ini");
    h.answer("conv:02 Build", "BLOQUÉ : le format de diff n'est pas dit");
    o.tick(h);
    o.tick(h);
    CHECK(o.state == OrchState::Thinking);
    REQUIRE(h.convs["brain"].received.size() == 1);
    const std::string& msg = h.convs["brain"].received[0];
    CHECK(msg.find("Écrire les modules") != std::string::npos);
    CHECK(msg.find("L'équipe a d'abord mené cet objectif sans toi") != std::string::npos);
    CHECK(msg.find("le format de diff n'est pas dit") != std::string::npos);
    CHECK(msg.find("csv, ini") != std::string::npos);
    CHECK(h.convs["conv:01 Modèle"].received.size() == 1);
}

TEST_CASE("relecture : un gros objectif fini par un agent seul est relu par lui, dans la même conversation") {
    FakeHost h;
    Orchestrator o = autoOrch();
    REQUIRE(o.start(h));
    h.quickReply("{\"mode\":\"seul\",\"agent\":\"02 Build\",\"raison\":\"étapes qui se suivent\"}");
    o.tick(h);
    const auto finish = [&](const std::string& id, const std::string& text, int64_t written) {
        h.convs[id].st.outputTokens += written;
        h.answer(id, text);
        o.tick(h);
        o.tick(h);
    };
    SUBCASE("petit objectif, relecture désactivée ou projet sans code : terminé tout de suite") {
        for (int i = 0; i < 3; ++i) {
            CAPTURE(i);
            FakeHost g;
            Orchestrator p = autoOrch();
            if (i == 1) p.settings.soloReviewTokens = 0;
            if (i == 2) p.settings.projectKind = "document";
            REQUIRE(p.start(g));
            g.quickReply("{\"mode\":\"seul\",\"agent\":\"02 Build\",\"raison\":\"petit\"}");
            p.tick(g);
            g.convs["conv:02 Build"].st.outputTokens = i == 0 ? kSoloReviewTokens - 1 : kSoloReviewTokens * 3;
            g.answer("conv:02 Build", "**Fait** : tout.");
            p.tick(g);
            p.tick(g);
            CHECK(p.state == OrchState::Finished);
            CHECK(g.convs["conv:02 Build"].received.size() == 1);
        }
    }
    SUBCASE("relu et corrigé, sans orchestrateur, même si l'application est relancée") {
        h.convs["conv:02 Build"].st.contextTokens = 160000;
        finish("conv:02 Build", "**Fait** : tout est écrit.", kSoloReviewTokens);
        CHECK(o.state == OrchState::Working);
        REQUIRE(h.convs["conv:02 Build"].received.size() == 2);
        CHECK(h.rotations == 0);  // contexte chargé, mais c'est lui qui sert à la relecture
        CHECK(h.convs["conv:02 Build"].last.model == "sonnet");
        const std::string msg = h.convs["conv:02 Build"].received[1];
        CHECK(msg.find("ton propre travail") != std::string::npos);
        CHECK(msg.find("à la place de la personne") != std::string::npos);
        Orchestrator r;
        r.fromJson(o.toJson());
        REQUIRE(r.tasks.size() == 1);
        CHECK(r.tasks[0].review);
        // Une relecture, même longue, n'en appelle pas une autre.
        finish("conv:02 Build", "**Fait** : 2 défauts corrigés.", kSoloReviewTokens * 2);
        CHECK(o.state == OrchState::Finished);
        CHECK(o.finalSummary.find("tout est écrit") != std::string::npos);
        CHECK(o.finalSummary.find("## Relecture\n\n**Fait** : 2 défauts corrigés.") != std::string::npos);
        CHECK(h.convs["brain"].received.empty());
    }
    SUBCASE("relecture bloquée : l'orchestrateur reçoit les deux comptes rendus") {
        finish("conv:02 Build", "**Fait** : tout est écrit.", kSoloReviewTokens);
        finish("conv:02 Build", "BLOQUÉ : le compilateur manque.", 100);
        CHECK(o.state == OrchState::Thinking);
        REQUIRE(h.convs["brain"].received.size() == 1);
        CHECK(h.convs["brain"].received[0].find("tout est écrit") != std::string::npos);
        CHECK(h.convs["brain"].received[0].find("le compilateur manque") != std::string::npos);
    }
    SUBCASE("relecture arrêtée par l'utilisateur : l'objectif reste atteint") {
        finish("conv:02 Build", "**Fait** : tout est écrit.", kSoloReviewTokens);
        REQUIRE(o.tasks.size() == 1);
        CHECK(o.interruptAgent(h, o.tasks[0].agent, "inutile", false).empty());
        finish("conv:02 Build", "", 0);
        CHECK(o.state == OrchState::Finished);
        CHECK(o.finalSummary.find("Arrêtée à votre demande") != std::string::npos);
        CHECK(h.convs["brain"].received.empty());
    }
}

TEST_CASE("objectif ouvert : trois questions au plus avant de commencer") {
    CHECK(openQuestionsPrompt("Un jeu").find("# Objectif\nUn jeu") != std::string::npos);
    CHECK(parseOpenQuestions("AUCUNE").empty());
    CHECK(parseOpenQuestions("1. A ?\n\n**2.** B ?\n3) C ?\n4. D ?") == std::vector<std::string>{"A ?", "B ?", "C ?"});
    FakeHost h;
    Orchestrator o = autoOrch();
    REQUIRE(o.start(h));
    h.quickReply("{\"mode\":\"ouvert\",\"agent\":\"02 Build\",\"raison\":\"produit entier\"}");
    auto& build = h.convs["conv:02 Build"];
    SUBCASE("« ne pas déranger » : aucune question") {
        o.settings.quietUntil = h.t + 3600;
        o.tick(h);
        CHECK(h.quickAsked.size() == 1);
        CHECK(build.received.size() == 1);
        return;
    }
    o.tick(h);
    REQUIRE(h.quickAsked.size() == 2);
    CHECK(h.quickAsked[1].find("3 questions au plus") != std::string::npos);
    CHECK(build.received.empty());
    SUBCASE("rien à demander, ou pas de réponse de Haiku") {
        SUBCASE("aucune") { h.quickReply("AUCUNE"); }
        SUBCASE("échec") { h.quick = {QuickAnswer::State::Failed, "", 0}; }
        SUBCASE("trop long") { h.t += kLeadWaitSeconds; }
        o.tick(h);
        CHECK(o.state == OrchState::Working);
        CHECK(build.received.size() == 1);
        CHECK(build.received[0].find("Précisions données") == std::string::npos);
        return;
    }
    h.quickReply("1. Quel usage ?\n2. Quelle monnaie : euro, franc ?\n3. Que faut-il éviter ?");
    o.tick(h);
    REQUIRE(o.state == OrchState::WaitingHuman);
    REQUIRE(o.questions.size() == 3);
    CHECK(o.questions[1].text.find("Quelle monnaie") != std::string::npos);
    CHECK(o.openQuestionsUntil() == h.t + kOpenWaitSeconds);
    CHECK(build.received.empty());
    Orchestrator r;  // relancée pendant la question
    r.fromJson(o.toJson());
    CHECK(r.state == OrchState::WaitingHuman);
    CHECK(r.questions.size() == 3);
    r.tick(h);
    CHECK(r.openQuestionsUntil() == h.t + kOpenWaitSeconds);
    SUBCASE("réponse : jointe à l'objectif, sans tour d'orchestrateur, et connue de lui s'il est réveillé") {
        REQUIRE(r.answerHuman(h, "**2. Quelle monnaie**\nEuros et francs suisses"));
        CHECK(r.openQuestionsUntil() == 0);
        REQUIRE(build.received.size() == 1);
        CHECK(build.received[0].find("Quel usage ?") != std::string::npos);
        CHECK(build.received[0].find("francs suisses") != std::string::npos);
        CHECK(h.convs["brain"].received.empty());
        Orchestrator again;
        again.fromJson(r.toJson());
        again.resume(h);
        h.answer("conv:02 Build", "BLOQUÉ : le compilateur manque.");
        again.tick(h);
        again.tick(h);
        REQUIRE(h.convs["brain"].received.size() == 1);
        CHECK(h.convs["brain"].received[0].find("francs suisses") != std::string::npos);
        REQUIRE(again.start(h));  // nouvel objectif : les précisions du précédent n'y sont plus
        CHECK(again.toJson()["openNotes"] == "");
    }
    SUBCASE("sans réponse : l'agent commence seul, sauf pendant la saisie") {
        h.t += kOpenWaitSeconds - 1;
        r.holdOpenQuestions(h.t);
        h.t += 2;
        r.tick(h);
        CHECK(r.state == OrchState::WaitingHuman);
        h.t += kOpenWaitSeconds;
        r.tick(h);
        CHECK(r.state == OrchState::Working);
        CHECK(r.questions.empty());
        REQUIRE(build.received.size() == 1);
        CHECK(build.received[0].find("Précisions données") == std::string::npos);
    }
}

TEST_CASE("conduite automatique : orchestrateur, absence de réponse, relance, exceptions") {
    SUBCASE("objectif ouvert : un seul agent, qui se relit même si le résultat est petit") {
        for (const bool review : {true, false}) {
            CAPTURE(review);
            FakeHost h;
            Orchestrator o = autoOrch();
            if (!review) o.settings.soloReviewTokens = 0;
            REQUIRE(o.start(h));
            h.quickReply("{\"mode\":\"ouvert\",\"agent\":\"02 Build\",\"raison\":\"produit entier\"}");
            o.tick(h);
            h.quickReply("AUCUNE");
            o.tick(h);
            Orchestrator r;  // relancée pendant le travail
            r.fromJson(o.toJson());
            r.resume(h);
            h.convs["conv:02 Build"].st.outputTokens = 500;
            h.answer("conv:02 Build", "**Fait** : tout.");
            r.tick(h);
            r.tick(h);
            CHECK(h.convs["conv:02 Build"].received.size() == (review ? 2u : 1u));
            if (review) {
                h.answer("conv:02 Build", "**Fait** : 3 défauts corrigés.");
                r.tick(h);
                r.tick(h);
            }
            CHECK(r.state == OrchState::Finished);
            CHECK(h.convs["brain"].received.empty());
        }
    }
    SUBCASE("échec ou silence : un seul agent") {
        for (const bool silent : {true, false}) {
            CAPTURE(silent);
            FakeHost h;
            Orchestrator o = autoOrch();
            REQUIRE(o.start(h));
            if (silent) h.t += kLeadWaitSeconds;
            else h.quick.state = QuickAnswer::State::Failed;
            o.tick(h);
            CHECK(h.convs["conv:01 Modèle"].received.size() == 1);
        }
    }
    SUBCASE("application relancée pendant le choix : la question est reposée") {
        FakeHost h;
        Orchestrator o = autoOrch();
        REQUIRE(o.start(h));
        Orchestrator r;
        r.fromJson(o.toJson());
        h.quick = {};
        if (r.state == OrchState::Paused) r.resume(h);
        r.tick(h);
        CHECK(h.quickAsked.size() == 2);
        h.quickReply("{\"mode\":\"seul\",\"agent\":\"02 Build\",\"raison\":\"petit\"}");
        r.tick(h);
        CHECK(h.convs["conv:02 Build"].received.size() == 1);
        CHECK(h.convs["brain"].received.empty());
    }
    SUBCASE("agent désigné, propositions ou Excellence : aucune question") {
        for (int i = 0; i < 3; ++i) {
            CAPTURE(i);
            FakeHost h;
            Orchestrator o = autoOrch();
            if (i == 0) o.settings.soloAgent = "02 Build";
            if (i == 1) o.settings.suggest = true;
            if (i == 2) o.settings.quality = kQualityExcellence;
            REQUIRE(o.start(h));
            CHECK(h.quickAsked.empty());
        }
    }
}

// ---------------------------------------------------------------------------
// Équipe évolutive : nouveaux agents proposés par le cerveau, toujours soumis à l'humain
// ---------------------------------------------------------------------------

namespace {
struct TeamHost : FakeHost {
    std::vector<std::pair<std::string, std::string>> created;  // nom, notes
    std::string createAgent(const std::string& name, const std::string& notes, std::string& error) override {
        for (auto& a : agentList)
            if (a.name == name) {
                error = "Un dossier porte déjà ce nom.";
                return {};
            }
        created.push_back({name, notes});
        agentList.push_back({name, notes});
        return name;
    }
};
}  // namespace

TEST_CASE("orchestrateur : directive @@NOUVEL_AGENT (variantes d'écriture)") {
    Directives d = parseDirectives(
        "Il faut une interface.\n"
        "@@NOUVEL_AGENT **09 Interface**\nPourquoi : une appli de bureau.\nMission : …\n@@FIN\n"
        "@@NOUVEL AGENT 10 Docs | inutile\nPourquoi : doc.\n@@FIN\n"
        "@@CRÉER_AGENT 11 Perf/Bench\nPourquoi : mesures.\n@@FIN\n");
    REQUIRE(d.newAgents.size() == 3);
    CHECK(d.newAgents[0].name == "09 Interface");
    CHECK(d.newAgents[0].notes == "Pourquoi : une appli de bureau.\nMission : …");
    CHECK(d.newAgents[1].name == "10 Docs");
    CHECK(d.newAgents[2].name == "11 Perf Bench");  // « / » interdit dans un nom de dossier
    CHECK_FALSE(d.empty());
    auto segs = splitDirectiveSegments("@@NOUVEL_AGENT 09 Interface\nPourquoi : x\n@@FIN");
    REQUIRE(segs.size() == 1);
    CHECK(segs[0].kind == TextSegment::NewAgent);
    CHECK(cleanAgentName("  `a:b`.  ") == "a b");
}

TEST_CASE("orchestrateur : un nouvel agent n'est créé qu'avec l'accord de l'humain") {
    TeamHost h;
    Orchestrator o;
    o.settings.objective = "x";
    REQUIRE(o.start(h));
    CHECK(h.brainPrompt.find("@@NOUVEL_AGENT") != std::string::npos);
    CHECK(h.convs["brain"].received[0].find("proposer un nouvel agent") != std::string::npos);

    // Proposition + tâche pour un agent existant + tâche (prématurée) pour l'agent proposé.
    h.answer("brain",
             "@@NOUVEL_AGENT 09 Interface\nPourquoi : une appli de bureau distincte.\nMission : l'UI.\n@@FIN\n"
             "@@DELEGUER 02 Build | modele=haiku\nCompile.\n@@FIN\n"
             "@@DELEGUER 09 Interface\nFais l'UI.\n@@FIN");
    o.tick(h);
    CHECK(h.created.empty());  // rien de créé sans réponse
    CHECK(o.state == OrchState::WaitingHuman);
    REQUIRE(o.pendingAgents.size() == 1);
    REQUIRE(o.questions.size() == 1);
    CHECK(o.questions[0].text.find("une appli de bureau distincte") != std::string::npos);
    REQUIRE(o.questions[0].options.size() == 2);
    CHECK(o.questions[0].options[0] == Orchestrator::agentAcceptLabel("09 Interface"));
    // L'agent existant travaille pendant que l'humain décide ; la tâche de l'agent proposé est écartée.
    CHECK(h.convs["conv:02 Build"].received.size() == 1);
    CHECK(h.convs.count("conv:09 Interface") == 0);

    // Rechargement pendant l'attente : la question est reconstruite.
    Orchestrator o2;
    o2.fromJson(o.toJson());
    REQUIRE(o2.pendingAgents.size() == 1);
    REQUIRE(o2.questions.size() == 1);
    CHECK(o2.questions[0].options[1] == Orchestrator::agentRefuseLabel("09 Interface"));

    REQUIRE(o.answerHuman(h, "**" + o.questions[0].title + "**\n" + Orchestrator::agentAcceptLabel("09 Interface") +
                                 "\n\nPrécisions : en Python/Qt."));
    REQUIRE(h.created.size() == 1);
    CHECK(h.created[0].first == "09 Interface");
    CHECK(h.created[0].second.find("Mission : l'UI.") != std::string::npos);
    CHECK(h.created[0].second.find("en Python/Qt.") != std::string::npos);  // précisions gardées dans la fiche
    CHECK(o.pendingAgents.empty());
    const std::string& msg = h.convs["brain"].received.back();
    CHECK(msg.find("accepté et créé") != std::string::npos);
    CHECK(msg.find("n'existe pas encore") != std::string::npos);  // la tâche écartée est rapportée

    // L'agent créé est aussitôt délégable.
    h.answer("brain", "@@DELEGUER 09 Interface | modele=sonnet\nFais l'UI.\n@@FIN");
    o.tick(h);
    CHECK(h.convs["conv:09 Interface"].received.size() == 1);
}

TEST_CASE("orchestrateur : nouvel agent refusé, ou précisions à intégrer") {
    TeamHost h;
    Orchestrator o;
    o.settings.objective = "x";
    REQUIRE(o.start(h));
    h.answer("brain", "@@NOUVEL_AGENT 09 Interface\nPourquoi : UI.\n@@FIN");
    o.tick(h);
    REQUIRE(o.state == OrchState::WaitingHuman);
    REQUIRE(o.answerHuman(h, Orchestrator::agentRefuseLabel("09 Interface")));
    CHECK(h.created.empty());
    CHECK(h.convs["brain"].received.back().find("refusé par l'humain") != std::string::npos);

    // Réponse libre (« Autre ») : pas de création, le cerveau révise et soumet de nouveau.
    h.answer("brain", "@@NOUVEL_AGENT 09 Interface\nPourquoi : UI.\n@@FIN");
    o.tick(h);
    REQUIRE(o.state == OrchState::WaitingHuman);
    REQUIRE(o.answerHuman(h, "Plutôt une page web servie par 05, pas une appli de bureau."));
    CHECK(h.created.empty());
    CHECK(h.convs["brain"].received.back().find("révise ta proposition") != std::string::npos);
    CHECK(o.pendingAgents.empty());
}

TEST_CASE("orchestrateur : propositions écartées d'office (désactivé, plafond, nom pris)") {
    TeamHost h;
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.maxAgents = 4;  // 3 agents au départ
    REQUIRE(o.start(h));
    h.answer("brain",
             "@@NOUVEL_AGENT 02 Build\nPourquoi : doublon.\n@@FIN\n"
             "@@NOUVEL_AGENT 09 Interface\nPourquoi : UI.\n@@FIN\n"
             "@@NOUVEL_AGENT 10 Docs\nPourquoi : doc.\n@@FIN");
    o.tick(h);
    // Seule « 09 Interface » est soumise : « 02 Build » existe, « 10 Docs » dépasserait le plafond.
    REQUIRE(o.pendingAgents.size() == 1);
    CHECK(o.pendingAgents[0].name == "09 Interface");
    REQUIRE(o.answerHuman(h, Orchestrator::agentAcceptLabel("09 Interface")));
    const std::string& msg = h.convs["brain"].received.back();
    CHECK(msg.find("un agent porte déjà ce nom") != std::string::npos);
    CHECK(msg.find("plafond de 4 agents") != std::string::npos);

    // Désactivé : rien n'est soumis, le motif part aussitôt au cerveau (personne ne travaille).
    o.settings.allowNewAgents = false;
    size_t before = h.convs["brain"].received.size();
    h.answer("brain", "@@NOUVEL_AGENT 11 Perf\nPourquoi : mesures.\n@@FIN");
    o.tick(h);
    CHECK(o.state != OrchState::WaitingHuman);
    CHECK(o.pendingAgents.empty());
    REQUIRE(h.convs["brain"].received.size() == before + 1);
    CHECK(h.convs["brain"].received.back().find("désactivée par l'humain") != std::string::npos);
    CHECK(Orchestrator::systemPrompt(true, false).find("tu ne peux pas créer d'agent") != std::string::npos);
}

// ---------------------------------------------------------------------------
// Fin de phase : récaps de l'équipe (sans fermer les conversations)
// ---------------------------------------------------------------------------

namespace {
struct RecapHost : FakeHost {
    std::vector<std::vector<std::string>> recaps;
    void recapConversations(const std::vector<std::string>& ids) override { recaps.push_back(ids); }
};
}  // namespace

TEST_CASE("orchestrateur : récaps de l'équipe à @@TERMINE, agents encore au travail exclus") {
    RecapHost h;
    Orchestrator o;
    o.settings.objective = "x";
    REQUIRE(o.start(h));
    h.answer("brain", "@@DELEGUER 01\nA.\n@@FIN\n@@DELEGUER 02\nB.\n@@FIN");
    o.tick(h);
    h.answer("conv:01 Modèle", "Fait.");
    o.tick(h);  // compte rendu intermédiaire
    h.answer("brain", "@@TERMINE\nLivré (02 finit sa tâche).\n@@FIN");
    o.tick(h);
    REQUIRE(o.state == OrchState::Finished);
    REQUIRE(h.recaps.size() == 1);
    const auto& ids = h.recaps[0];
    CHECK(std::find(ids.begin(), ids.end(), "brain") != ids.end());
    CHECK(std::find(ids.begin(), ids.end(), "conv:01 Modèle") != ids.end());
    CHECK(std::find(ids.begin(), ids.end(), "conv:02 Build") == ids.end());  // encore au travail
    CHECK(o.toJson()["settings"]["recapOnPhaseEnd"] == true);
}

TEST_CASE("orchestrateur : récaps à la pause de l'orchestrateur, pas sur le plafond du compte ni si désactivé") {
    {
        RecapHost h;
        h.sub = true;
        Orchestrator o;
        o.settings.objective = "x";
        REQUIRE(o.start(h));
        h.answer("brain", "@@PAUSE\nQuota bas : reprise demain.\n@@FIN");
        o.tick(h);
        REQUIRE(o.state == OrchState::UsagePause);
        CHECK(h.recaps.size() == 1);
    }
    {
        RecapHost h;
        h.sub = true;
        Orchestrator o;
        o.settings.objective = "x";
        o.settings.usagePause = 0.9;
        REQUIRE(o.start(h));
        h.answer("brain", "@@DELEGUER 01\nA.\n@@FIN");
        h.usage = 0.95;  // plafond du compte atteint : pause, sans récap (quota à préserver)
        o.tick(h);
        o.tick(h);
        CHECK(o.state == OrchState::UsagePause);
        CHECK(h.recaps.empty());
    }
    {
        RecapHost h;
        Orchestrator o;
        o.settings.objective = "x";
        o.settings.recapOnPhaseEnd = false;
        REQUIRE(o.start(h));
        h.answer("brain", "@@TERMINE\nLivré.\n@@FIN");
        o.tick(h);
        REQUIRE(o.state == OrchState::Finished);
        CHECK(h.recaps.empty());
    }
}

TEST_CASE("vérification visuelle : captures et agents équipés du navigateur") {
    FakeHost h;
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.browserAgents = {"02 Build"};
    REQUIRE(o.start(h));
    // Le cerveau sait qu'il peut regarder les captures et qui a le navigateur
    CHECK(h.brainPrompt.find("Vérification VISUELLE") != std::string::npos);
    CHECK(h.brainPrompt.find("Agents équipés du navigateur") != std::string::npos);
    CHECK(h.convs["brain"].received[0].find("**02 Build** 🌐 navigateur") != std::string::npos);
    CHECK(h.convs["brain"].received[0].find("**01 Modèle** —") != std::string::npos);
    h.answer("brain", "@@DELEGUER 01 | modele=sonnet\na\n@@FIN\n@@DELEGUER 02 | modele=sonnet\nb\n@@FIN");
    o.tick(h);
    auto& a1 = h.convs["conv:01 Modèle"];
    auto& a2 = h.convs["conv:02 Build"];
    REQUIRE(!a1.received.empty());
    REQUIRE(!a2.received.empty());
    CHECK_FALSE(a1.last.chrome);
    CHECK(a2.last.chrome);
    CHECK(a2.last.lean);  // le navigateur reste compatible avec les conversations allégées
    CHECK(a1.received.back().find("_captures/") != std::string::npos);
    CHECK(a1.received.back().find("Claude in Chrome") == std::string::npos);
    CHECK(a2.received.back().find("Claude in Chrome") != std::string::npos);

    // Désactivée : ni consigne de capture, ni section dans le prompt du cerveau
    o.settings.visualChecks = false;
    o.settings.browserAgents.clear();
    CHECK(o.brainPrompt("").find("VISUELLE") == std::string::npos);
    CHECK(o.brainPrompt("").find("navigateur (🌐)") == std::string::npos);

    // Réglages sauvegardés
    OrchestratorSettings s;
    s.visualChecks = false;
    s.browserAgents = {"03 Check"};
    Orchestrator p;
    p.settings = s;
    Orchestrator q;
    q.fromJson(p.toJson());
    CHECK_FALSE(q.settings.visualChecks);
    REQUIRE(q.settings.browserAgents.size() == 1);
    CHECK(q.settings.browserAgents[0] == "03 Check");
}

TEST_CASE("orchestrateur : usage consommé ailleurs après la fin, puis budget recalculé") {
    // Cas réel : orchestration terminée à 19 % de la session ; l'usage monte à 28 % ailleurs. La zone de budget
    // partait encore de 19 %, au milieu de ce qui était déjà consommé, et la limite figée (5 %) d'une relance
    // précédente restait bloquée, le bouton « Relancer » étant grisé (rien de consommé).
    FakeHost h;
    h.sub = true;
    h.usage = 0.19;
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.sessionShare = 0.5;
    o.settings.usagePause = 0.90;
    REQUIRE(o.start(h));
    CHECK(o.windowBase == doctest::Approx(0.19));
    // Une relance alors que le reste était faible fige la limite à 5 %.
    h.usage = 0.80;
    o.tick(h);  // le cerveau travaille : consommé par l'orchestration
    o.resetBudget(h);
    CHECK(o.budgetOverridden());
    double frozen = o.sessionAllowance();
    CHECK(frozen == doctest::Approx(0.90 - 0.80));  // limite gardée, plafonnée par ce qui reste
    // Fin de l'orchestration
    h.answer("brain", "@@TERMINE\nFini.\n@@FIN");
    o.tick(h);
    REQUIRE(o.state == OrchState::Finished);
    // Même session de 5 h : l'usage monte ailleurs pendant que l'orchestration est terminée.
    h.t += 600;
    h.usage = 0.85;
    o.tick(h);  // terminée : l'écart est reporté sur l'usage hors orchestration
    CHECK(o.windowBase == doctest::Approx(0.85));
    CHECK(o.windowSpent == doctest::Approx(0.0));
    // Rien de consommé depuis la relance : « Relancer » revient à la part du niveau sur ce qui reste.
    o.resetBudget(h);
    CHECK_FALSE(o.budgetOverridden());
    CHECK(o.sessionAllowance() == doctest::Approx(0.5 * (0.90 - 0.85)));
}

TEST_CASE("orchestrateur : la reprise après une pause ne perd pas l'usage consommé ailleurs") {
    FakeHost h;
    h.sub = true;
    h.usage = 0.20;
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.sessionShare = 0.5;
    o.settings.usagePause = 0.90;
    REQUIRE(o.start(h));
    o.pause("test");
    h.usage = 0.30;  // pas de tick pendant la pause : la mesure n'a pas été suivie
    o.resume(h);
    CHECK(o.windowBase == doctest::Approx(0.30));
    CHECK(o.windowSpent == doctest::Approx(0.0));
    CHECK(o.sessionAllowance() == doctest::Approx(0.5 * (0.90 - 0.30)));
}

TEST_CASE("orchestrateur : limite du compte atteinte en pleine tâche") {
    FakeHost h;
    Orchestrator o;
    o.settings.objective = "x";
    REQUIRE(o.start(h));
    h.answer("brain", "@@DELEGUER 01 Modèle\nfaire a\n@@FIN");
    o.tick(h);
    REQUIRE(h.convs["conv:01 Modèle"].received.size() == 1);
    // Le tour de l'agent est refusé (limite de 5 h) : il ne compte pas, la conversation est libre.
    h.convs["conv:01 Modèle"].st.busy = false;
    o.limitReached(h, "five_hour");
    CHECK(o.state == OrchState::UsagePause);
    CHECK(o.pauseReason.find("limite du compte") != std::string::npos);
    // Temps restant recalculé à l'affichage, à la seconde (réinitialisation 5000 + 30 s de marge)
    CHECK(o.pauseReasonAt(h.t).find("reprise automatique dans 1 h 07 min 10 s") != std::string::npos);
    CHECK(o.pauseReasonAt(3000).find("dans 33 min 50 s") != std::string::npos);
    CHECK(o.pauseReasonAt(5029).find("dans 1 s") != std::string::npos);
    CHECK(o.pauseReasonAt(6000).find("dans quelques instants") != std::string::npos);
    h.usage = 0.5;  // mesure périmée sous le plafond : on attend quand même la réinitialisation
    h.t = 3000;
    o.tick(h);
    o.tick(h);
    CHECK(o.state == OrchState::UsagePause);
    CHECK(h.convs["conv:01 Modèle"].received.size() == 1);  // aucun renvoi en boucle
    h.t = 5100;  // après la réinitialisation (5000)
    o.tick(h);
    o.tick(h);
    CHECK(o.state == OrchState::Working);
    REQUIRE(h.convs["conv:01 Modèle"].received.size() == 2);
    CHECK(h.convs["conv:01 Modèle"].received[1].rfind("_(Reprise après interruption", 0) == 0);
}

TEST_CASE("orchestrateur : un agent qui rend la main avant la fin de sa commande en arrière-plan est relancé") {
    FakeHost h;
    Orchestrator o;
    o.settings.objective = "Tests";
    REQUIRE(o.start(h));
    h.answer("brain", "@@DELEGUER 03 Check\nLance la suite complète.\n@@FIN");
    o.tick(h);
    REQUIRE(h.convs["conv:03 Check"].received.size() == 1);
    CHECK(h.convs["conv:03 Check"].received[0].find("Ne lance pas en arrière-plan") != std::string::npos);

    h.answer("conv:03 Check", "La suite tourne en arrière-plan, je rendrai le résultat.");
    h.convs["conv:03 Check"].st.deferredResult = true;
    o.tick(h);
    // ClaudeDesk relance l'agent lui-même : rien n'est rapporté au cerveau.
    REQUIRE(h.convs["conv:03 Check"].received.size() == 2);
    CHECK(h.convs["conv:03 Check"].received[1].find("Suite de la tâche") != std::string::npos);
    CHECK_FALSE(o.tasks[0].done);
    CHECK(h.convs["brain"].received.size() == 1);

    // Deuxième fin sur une promesse : pas de relance en boucle, le cerveau reçoit le compte rendu.
    h.answer("conv:03 Check", "Toujours en cours.");
    o.tick(h);
    CHECK(h.convs["conv:03 Check"].received.size() == 2);
    CHECK(o.tasks[0].done);
    REQUIRE(h.convs["brain"].received.size() == 2);
    CHECK(h.convs["brain"].received[1].find("Toujours en cours.") != std::string::npos);

    // La relance survit à une sauvegarde.
    Orchestrator o2;
    o2.fromJson(o.toJson());
    CHECK(o2.tasks[0].followedUp);
}

TEST_CASE("orchestrateur : compte rendu = message final, et fichiers modifiés par d'autres agents pendant la tâche") {
    FakeHost h;
    Orchestrator o;
    o.settings.objective = "Traduction";
    REQUIRE(o.start(h));
    h.answer("brain", "@@DELEGUER 03 Check\nLance les tests.\n@@FIN\n@@DELEGUER 02 Build\nCorrige les textes.\n@@FIN\n"
                      "@@DELEGUER 01 Modèle\nDocumente.\n@@FIN");
    o.tick(h);
    REQUIRE(o.tasks.size() == 3);
    // 02 modifie check.py pendant que 03 teste ; 01 modifie un autre fichier, mais après la fin des tests.
    h.edits["conv:02 Build"] = {{"e7twin/check.py", 1010}, {"/private/tmp/essai/brouillon.py", 1011}};
    h.edits["conv:03 Check"] = {{"build/pytest.txt", 1005}};
    h.t = 1020;
    h.answer("conv:03 Check", "**Fait** : 521 passed.");
    h.convs["conv:03 Check"].st.reportText = "**Fait** : 521 passed.";
    h.convs["conv:03 Check"].st.lastText = "Je lance la suite.\n\n**Fait** : 521 passed.";
    o.tick(h);
    REQUIRE(h.convs["brain"].received.size() == 2);
    const std::string& r = h.convs["brain"].received[1];
    CHECK(r.find("Je lance la suite.") == std::string::npos);
    CHECK(r.find("**Fait** : 521 passed.") != std::string::npos);
    // 03 n'a pas lu check.py : du code modifié ailleurs, rappelé à part (ses tests ont pu porter dessus).
    CHECK(r.find("Modifiés par d'autres agents") == std::string::npos);
    CHECK(r.find("Code modifié ailleurs pendant la tâche") != std::string::npos);
    CHECK(r.find("`e7twin/check.py` (02 Build)") != std::string::npos);
    CHECK(r.find("brouillon.py") == std::string::npos);  // hors du dossier de travail : jamais cité
    REQUIRE(o.tasks[0].agent == "03 Check");
    REQUIRE(o.tasks[0].files.size() == 1);
    CHECK(o.tasks[0].files[0].path == "build/pytest.txt");
    // Une modification faite après la fin de la tâche ne la concerne pas.
    h.edits["conv:01 Modèle"] = {{"docs/guide.md", 1030}};
    h.t = 1040;
    h.answer("brain", "@@ATTENDRE\n@@FIN");
    h.answer("conv:01 Modèle", "**Fait** : doc.");
    o.tick(h);
    for (auto& t : o.tasks)
        if (t.agent == "03 Check") CHECK(o.toJson()["tasks"][0]["files"][0][0] == "build/pytest.txt");
}

TEST_CASE("orchestrateur : le journal date la fin et la remise de chaque tâche, avec la raison d'un retard") {
    FakeHost h;
    Orchestrator o;
    o.settings.objective = "x";
    REQUIRE(o.start(h));
    h.answer("brain", "@@DELEGUER 01 Modèle\nA.\n@@FIN\n@@DELEGUER 02 Build\nB.\n@@FIN");
    o.tick(h);
    h.answer("conv:01 Modèle", "**Fait** : A.");
    h.convs["brain"].st.busy = true;  // l'utilisateur discute avec l'orchestrateur
    o.tick(h);
    h.t += 60;
    o.tick(h);
    h.convs["brain"].st.busy = false;
    h.answer("conv:02 Build", "**Fait** : B.");
    o.tick(h);
    std::string late, prompt;
    for (auto& e : o.log) {
        if (e.text.find("Remise de 01 Modèle") == 0) late = e.text;
        if (e.text.find("Remise de 02 Build") == 0) prompt = e.text;
    }
    CHECK(late.find("tâche finie à ") != std::string::npos);
    CHECK(late.find("remise à l'orchestrateur à ") != std::string::npos);
    CHECK(late.find("1 min") != std::string::npos);
    CHECK(late.find("orchestrateur occupé") != std::string::npos);
    CHECK(prompt.find("remise à l'orchestrateur à ") != std::string::npos);
    CHECK(prompt.find("retard") == std::string::npos);
}

TEST_CASE("orchestrateur : tâches typées (@@TACHE_LOCALE), tests d'abord") {
    FakeHost h;
    Orchestrator o;
    o.settings.objective = "Parser";
    o.settings.maxParallel = 3;
    o.settings.localModes.mode = EconomyMode::UltraLow;
    REQUIRE(o.start(h));
    CHECK(h.brainPrompt.find("@@TACHE_LOCALE") != std::string::npos);

    h.answer("brain",
             "@@TACHE_LOCALE\n{\"id\":\"tests_p\",\"type\":\"write_tests\",\"agent\":\"03 Check\",\"goal\":\"Tests du parser\","
             "\"write\":[\"tests/test_p.cpp\"],\"criterion\":\"compile\"}\n@@FIN\n"
             "@@TACHE_LOCALE\n{\"id\":\"impl_p\",\"type\":\"impl_function\",\"agent\":\"02 Build\",\"goal\":\"parse()\","
             "\"write\":[\"src/p.cpp\"],\"criterion\":\"tests verts\",\"depends_on\":[\"tests_p\"]}\n@@FIN\n"
             "@@TACHE_LOCALE\n{\"id\":\"vague\",\"type\":\"impl_module\",\"agent\":\"01\",\"goal\":\"tout\",\"write\":[\"a.cpp\"]}\n@@FIN\n");
    o.tick(h);
    CHECK(o.state == OrchState::Working);
    REQUIRE(o.tasks.size() == 3);
    // Les tests partent ; l'implémentation attend ; la tâche sans critère est refusée.
    REQUIRE(h.convs["conv:03 Check"].received.size() == 1);
    CHECK(h.convs["conv:03 Check"].received[0].find("CACHÉS") != std::string::npos);
    CHECK(h.convs.count("conv:02 Build") == 0);
    CHECK(o.tasks[2].failed);
    CHECK(o.tasks[2].report.find("critère de fin OBJECTIF") != std::string::npos);
    CHECK(o.localTaskTypes.size() == 2);

    // Sauvegarde / reprise en plein travail : les tâches typées et leurs dépendances survivent.
    Orchestrator copy;
    copy.fromJson(o.toJson());
    CHECK(copy.localTaskTypes == o.localTaskTypes);
    REQUIRE(copy.tasks.size() == 3);
    CHECK(copy.tasks[1].localId == "impl_p");
    CHECK(copy.tasks[1].localDeps == std::vector<std::string>{"tests_p"});

    h.answer("conv:03 Check", "Fait : tests écrits.");
    o.tick(h);
    CHECK(o.localTaskDone["tests_p"]);
    REQUIRE(h.convs["conv:02 Build"].received.size() == 1);
    const std::string& msg = h.convs["conv:02 Build"].received[0];
    CHECK(msg.find("**Tâche impl_p**") != std::string::npos);
    CHECK(msg.find("Tests figés") != std::string::npos);
}

TEST_CASE("orchestrateur : tâche typée dont les tests ont échoué, mode standard inchangé") {
    FakeHost h;
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.localModes.mode = EconomyMode::Slow;
    REQUIRE(o.start(h));
    h.answer("brain",
             "@@TACHE_LOCALE\n{\"id\":\"t\",\"type\":\"write_tests\",\"agent\":\"03\",\"goal\":\"g\",\"write\":[\"tests/a.cpp\"],"
             "\"criterion\":\"c\"}\n@@FIN\n@@TACHE_LOCALE\n{\"id\":\"i\",\"type\":\"fix_bug\",\"agent\":\"02\",\"goal\":\"g\","
             "\"write\":[\"src/a.cpp\"],\"criterion\":\"c\",\"depends_on\":[\"t\"]}\n@@FIN\n");
    o.tick(h);
    h.convs["conv:03 Check"].st.busy = false;  // processus arrêté sans tour terminé : échec
    o.tick(h);
    CHECK_FALSE(o.localTaskDone["t"]);
    REQUIRE(o.tasks.size() == 2);
    CHECK(o.tasks[1].failed);
    CHECK(o.tasks[1].report.find("« t » a échoué") != std::string::npos);
    CHECK(h.convs.count("conv:02 Build") == 0);

    FakeHost h2;
    Orchestrator s;
    s.settings.objective = "x";
    REQUIRE(s.start(h2));
    CHECK(h2.brainPrompt.find("@@TACHE_LOCALE") == std::string::npos);
}

// ---------------------------------------------------------------------------
// Audit de Harvest (07/12) : commit, lecture de l'état, comptes rendus
// ---------------------------------------------------------------------------

TEST_CASE("orchestrateur : compte rendu tronqué au milieu, début et section structurée gardés") {
    std::string preface = "COMMIT-FAIT abc123. " + std::string(4000, 'x');
    std::string section = "**Commit** : abc123\n**Fait** : zones\n**Vérifié** : 12/12\n**Fichiers** : a\n**Reste** : rien";
    std::string out = clipReport(preface + "\n" + section, 1000);
    CHECK(out.size() <= 1000);
    CHECK(out.find("COMMIT-FAIT") == 0);           // le début reste
    CHECK(out.find(section) != std::string::npos);  // la section structurée entière
    CHECK(out.find("omis") != std::string::npos);
    // Sans section structurée : un tiers au début, le reste à la fin.
    std::string plain = "DEBUT" + std::string(5000, 'y') + "FIN";
    std::string o2 = clipReport(plain, 900);
    CHECK(o2.find("DEBUT") == 0);
    CHECK(o2.find("FIN") != std::string::npos);
    // Court : inchangé. UTF-8 : jamais coupé au milieu d'un caractère.
    CHECK(clipReport("court", 900) == "court");
    std::string accents;
    for (int i = 0; i < 2000; ++i) accents += "é";
    std::string o3 = clipReport(accents, 901);
    for (size_t i = 0; i + 1 < o3.size(); ++i)
        if ((unsigned char)o3[i] == 0xC3) CHECK((unsigned char)o3[i + 1] == 0xA9);
}

TEST_CASE("orchestrateur : git des agents, consignes du cerveau et des tâches cohérentes") {
    // Ni commit ni push (choisi par l'humain) : interdits des deux côtés.
    {
        FakeHost h;
        Orchestrator o;
        o.settings.objective = "x";
        o.settings.agentGit = "";
        REQUIRE(o.start(h));
        CHECK(h.brainPrompt.find("Ne demande jamais de commit") != std::string::npos);
        CHECK(h.brainPrompt.find("## Commits") == std::string::npos);
        h.answer("brain", "@@DELEGUER 01\na\n@@FIN");
        o.tick(h);
        const std::string& task = h.convs["conv:01 Modèle"].received.at(0);
        CHECK(task.find("ni commit, ni push") != std::string::npos);
        CHECK(task.find("**Commit**") == std::string::npos);
    }
    // Commit (défaut) : plus d'interdiction nulle part, ajout nommé des fichiers, ligne **Commit** en tête ; le push
    // est décidé par l'orchestrateur (@@POUSSER), jamais demandé aux agents.
    {
        FakeHost h;
        Orchestrator o;
        o.settings.objective = "x";
        CHECK(o.settings.agentGit == "commit");
        REQUIRE(o.start(h));
        CHECK(h.brainPrompt.find("Ne demande jamais de commit") == std::string::npos);
        CHECK(h.brainPrompt.find("## Commits") != std::string::npos);
        CHECK(h.brainPrompt.find("Le push, c'est ClaudeDesk qui le fait") != std::string::npos);
        CHECK(h.brainPrompt.find("## Publication (dépôt distant)") != std::string::npos);
        CHECK(h.brainPrompt.find("@@POUSSER") != std::string::npos);
        h.answer("brain", "@@DELEGUER 01\na\n@@FIN");
        o.tick(h);
        const std::string& task = h.convs["conv:01 Modèle"].received.at(0);
        CHECK(task.find("ni commit") == std::string::npos);
        CHECK(task.find("ni push, ni envoi") != std::string::npos);
        CHECK(task.find("git add <chemins>") != std::string::npos);
        CHECK(task.find("Co-Authored-By") != std::string::npos);
        CHECK(task.find("**Commit** en première ligne") != std::string::npos);
        CHECK(task.find("n'en crée pas") != std::string::npos);  // pas de dépôt : pas de commit
    }
    // Commit, push laissé à l'humain : le cerveau le demande par @@HUMAIN.
    {
        FakeHost h;
        Orchestrator o;
        o.settings.objective = "x";
        o.settings.publish = kPublishNever;
        REQUIRE(o.start(h));
        CHECK(h.brainPrompt.find("La publication est désactivée") != std::string::npos);
        CHECK(h.brainPrompt.find("@@POUSSER") == std::string::npos);
    }
    // Commit + push : la CI est suivie par un seul agent.
    {
        FakeHost h;
        Orchestrator o;
        o.settings.objective = "x";
        o.settings.agentGit = "push";
        REQUIRE(o.start(h));
        CHECK(h.brainPrompt.find("UN seul agent") != std::string::npos);
        CHECK(h.brainPrompt.find("gh run list") != std::string::npos);
        h.answer("brain", "@@DELEGUER 01\na\n@@FIN");
        o.tick(h);
        const std::string& task = h.convs["conv:01 Modèle"].received.at(0);
        CHECK(task.find("ni push") == std::string::npos);
        CHECK(task.find("et pousse") != std::string::npos);
        // Réglage enregistré avec l'orchestration.
        Orchestrator back;
        back.fromJson(o.toJson());
        CHECK(back.settings.agentGit == "push");
    }
}

TEST_CASE("orchestrateur : comptes rendus numérotés dans un cycle, consommation des tâches en cours") {
    FakeHost h;
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.maxParallel = 3;
    REQUIRE(o.start(h));
    h.answer("brain", "@@DELEGUER 01\na\n@@FIN\n@@DELEGUER 02\nb\n@@FIN");
    o.tick(h);
    h.convs["conv:02 Build"].st.apiCalls = 23;
    h.convs["conv:02 Build"].st.contextTokens = 64000;
    h.answer("conv:01 Modèle", "Fait : A.");
    o.tick(h);
    const std::string first = h.convs["brain"].received.back();
    CHECK(first.find("# Compte rendu intermédiaire — cycle 1\n") == 0);
    CHECK(first.find("(23 appels API · 0 outil, contexte 64 k") != std::string::npos);  // ce que 02 a déjà consommé
    h.answer("brain", "@@ATTENDRE\n02 doit finir.\n@@FIN");
    o.tick(h);
    h.answer("conv:02 Build", "Fait : B.");
    o.tick(h);
    const std::string second = h.convs["brain"].received.back();
    CHECK(second.find("# Comptes rendus — cycle 1, n° 2") == 0);  // plus deux fois le même titre
    CHECK(orchestratorMessageTitle(second) == "Comptes rendus de l'équipe — cycle 1, n° 2");
}

TEST_CASE("orchestrateur : le reste du budget de session est donné en clair") {
    FakeHost h;
    h.sub = true;
    h.usage = 0.10;
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.sessionShare = 0.5;
    REQUIRE(o.start(h));
    CHECK(h.convs["brain"].received.at(0).find("Reste avant la cible :") != std::string::npos);
}

// ---------------------------------------------------------------------------
// Isolation des agents (worktrees) : orchestrateur + vrai dépôt git
// ---------------------------------------------------------------------------

namespace {
struct IsoRepo {
    ProcessRunner runner;
    std::filesystem::path base, dir;
    IsoRepo() {
        base = std::filesystem::temp_directory_path() / ("cd_orchwt_" + util::newUuid().substr(0, 8));
        dir = base / "depot";
        std::filesystem::create_directories(dir);
        for (auto args : std::vector<std::vector<std::string>>{{"init", "-q", "-b", "main"},
                                                               {"config", "user.name", "Test"},
                                                               {"config", "user.email", "test@example.invalid"},
                                                               {"config", "core.autocrlf", "false"}})
            git(args);
        util::writeFileAtomic(dir / "a.txt", "1\n2\n3\n");
        git({"add", "-A"});
        git({"commit", "-q", "-m", "départ"});
    }
    ~IsoRepo() {
        std::error_code ec;
        std::filesystem::remove_all(base, ec);
    }
    CommandResult git(const std::vector<std::string>& args) {
        int id = runner.start("git", args, util::pathToUtf8(dir), 60);
        CommandResult out;
        while (!runner.poll(id, out)) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        return out;
    }
};

template <class F>
bool spin(Orchestrator& o, FakeHost& h, F cond) {
    auto t0 = std::chrono::steady_clock::now();
    while (std::chrono::steady_clock::now() - t0 < std::chrono::seconds(30)) {
        h.t += 1;
        o.tick(h);
        if (cond()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return false;
}
}  // namespace

TEST_CASE("isolation : l'agent travaille dans son worktree, le compte rendu arrive après l'intégration vérifiée") {
    IsoRepo repo;
    FakeHost h;
    h.projDir = util::pathToUtf8(repo.dir);
    h.git = &repo.runner;
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.isolation.enabled = true;
    o.settings.isolation.verifyCommand = "exit 0";
    REQUIRE(o.start(h));
    CHECK(h.brainPrompt.find("## Isolation des agents") != std::string::npos);
    CHECK(h.brainPrompt.find("Ne demande jamais de commit") == std::string::npos);
    h.answer("brain", "@@DELEGUER 01 Modèle | modele=haiku tests=Zones,mine\nfaire A\n@@FIN");
    REQUIRE(spin(o, h, [&] { return h.convs["conv:01 Modèle"].received.size() == 1; }));
    CHECK(o.tasks[0].tests == "Zones|mine");  // casse gardée, virgules → alternative
    CHECK(h.lastAgentCwd.find("depot.agents/01-modele") != std::string::npos);
    const std::string& task = h.convs["conv:01 Modèle"].received[0];
    CHECK(task.find("orch/01-modele") != std::string::npos);
    CHECK(task.find("Ne committe pas") != std::string::npos);

    // L'agent écrit dans son worktree puis termine : la tâche n'est pas « done » avant l'intégration.
    util::writeFileAtomic(util::pathFromUtf8(h.lastAgentCwd) / "zones.txt", "zones\n");
    h.answer("conv:01 Modèle", "**Fait** : zones");
    o.tick(h);
    CHECK(o.tasks[0].integrating);
    CHECK_FALSE(o.tasks[0].done);
    REQUIRE(spin(o, h, [&] { return h.convs["brain"].received.size() == 2; }));
    const std::string rep = h.convs["brain"].received[1];
    CHECK(rep.find("**Intégration** : fusionnée dans `orch/integration`") != std::string::npos);
    CHECK(rep.find("**Fait** : zones") != std::string::npos);
    // main avance (arbre propre)
    REQUIRE(spin(o, h, [&] { return std::filesystem::exists(repo.dir / "zones.txt"); }));

    // Sauvegarde : réglages et état de l'intégrateur
    Orchestrator back;
    back.fromJson(o.toJson());
    CHECK(back.settings.isolation.enabled);
    CHECK(back.settings.isolation.verifyCommand == "exit 0");
    CHECK(back.integ.verifiedHead == o.integ.verifiedHead);
}

TEST_CASE("isolation : conflit renvoyé à l'agent, puis intégré après sa correction") {
    IsoRepo repo;
    FakeHost h;
    h.projDir = util::pathToUtf8(repo.dir);
    h.git = &repo.runner;
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.maxParallel = 2;
    o.settings.isolation.enabled = true;
    o.settings.isolation.verifyCommand = "exit 0";
    o.frictionFile = repo.base / kFrictionFile;
    REQUIRE(o.start(h));
    h.answer("brain", "@@DELEGUER 01 Modèle\nA\n@@FIN\n@@DELEGUER 02 Build\nB\n@@FIN");
    REQUIRE(spin(o, h, [&] {
        return h.convs["conv:01 Modèle"].received.size() == 1 && h.convs["conv:02 Build"].received.size() == 1;
    }));
    std::string wa = util::pathToUtf8(repo.base / "depot.agents" / "01-modele");
    std::string wb = util::pathToUtf8(repo.base / "depot.agents" / "02-build");
    util::writeFileAtomic(util::pathFromUtf8(wa) / "a.txt", "1\nA\n3\n");
    util::writeFileAtomic(util::pathFromUtf8(wb) / "a.txt", "1\nB\n3\n");
    h.answer("conv:01 Modèle", "**Fait** : A");
    REQUIRE(spin(o, h, [&] { return o.integ.lane("01 Modèle").stage == AgentStage::Integrated || o.tasks[0].done; }));
    h.answer("conv:02 Build", "**Fait** : B");
    // 02 en conflit : ClaudeDesk lui renvoie la correction, sans passer par le cerveau.
    REQUIRE(spin(o, h, [&] { return h.convs["conv:02 Build"].received.size() == 2; }));
    CHECK(h.convs["conv:02 Build"].received[1].find("conflit sur a.txt") != std::string::npos);
    CHECK(h.convs["conv:02 Build"].received[1].find("git merge orch/integration") != std::string::npos);
    // Le compte rendu intermédiaire de 01 est parti au cerveau, qui attend 02.
    REQUIRE(spin(o, h, [&] { return h.convs["brain"].received.size() == 2; }));
    h.answer("brain", "@@ATTENDRE\n02 doit finir.\n@@FIN");
    // L'agent résout dans son worktree.
    {
        int id = repo.runner.start("git", {"merge", "-q", "orch/integration"}, wb, 60);
        CommandResult r;
        while (!repo.runner.poll(id, r)) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    util::writeFileAtomic(util::pathFromUtf8(wb) / "a.txt", "1\nA+B\n3\n");
    h.answer("conv:02 Build", "**Fait** : conflit résolu");
    REQUIRE(spin(o, h, [&] {
        for (auto& m : h.convs["brain"].received)
            if (m.find("conflit résolu") != std::string::npos) return true;
        return false;
    }));
    const std::string& last = h.convs["brain"].received.back();
    CHECK(last.find("**Fait** : B") != std::string::npos);  // compte rendu initial gardé
    CHECK(last.find("Après correction demandée par ClaudeDesk (1)") != std::string::npos);
    // Liste des tâches terminées : une seule ligne pour la tâche renvoyée, avec le résultat final et son commit.
    REQUIRE(o.tasks.size() == 2);
    h.answer("brain", "@@ATTENDRE\n@@FIN");
    o.tick(h);
    const auto done = o.toJson().at("doneLog").get<std::vector<std::string>>();
    REQUIRE(done.size() == 2);
    CHECK(done[1].find("02 Build · réussie · B (" + o.tasks[1].commit + ")") != std::string::npos);
    CHECK(o.tasks[1].commit.size() == 8);
    CHECK(last.find("**Intégration** : fusionnée") != std::string::npos);
    const auto noted = summarizeFrictions(readFrictions(o.frictionFile));
    CHECK(noted.byType.at("conflit") == 1);
    CHECK(noted.byActor.at("02 Build") == 1);
}

TEST_CASE("isolation : après un conflit, le coût annoncé est celui de la tâche entière, compté une seule fois") {
    IsoRepo repo;
    FakeHost h;
    h.projDir = util::pathToUtf8(repo.dir);
    h.git = &repo.runner;
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.maxParallel = 2;
    o.settings.isolation.enabled = true;
    o.settings.isolation.verifyCommand = "exit 0";
    REQUIRE(o.start(h));
    h.answer("brain", "@@DELEGUER 01 Modèle\nA\n@@FIN\n@@DELEGUER 02 Build\nB\n@@FIN");
    REQUIRE(spin(o, h, [&] {
        return h.convs["conv:01 Modèle"].received.size() == 1 && h.convs["conv:02 Build"].received.size() == 1;
    }));
    const auto wa = repo.base / "depot.agents" / "01-modele", wb = repo.base / "depot.agents" / "02-build";
    util::writeFileAtomic(wa / "a.txt", "1\nA\n3\n");
    util::writeFileAtomic(wb / "a.txt", "1\nB\n3\n");
    h.answer("conv:01 Modèle", "**Fait** : A");
    REQUIRE(spin(o, h, [&] { return o.integ.lane("01 Modèle").stage == AgentStage::Integrated || o.tasks[0].done; }));
    const double before = o.spentUsd;
    h.convs["conv:02 Build"].st.apiCalls = 30;
    h.answer("conv:02 Build", "**Fait** : B", 1.50);
    REQUIRE(spin(o, h, [&] { return h.convs["conv:02 Build"].received.size() == 2; }));
    CHECK(o.spentUsd - before == doctest::Approx(1.50));
    Orchestrator r;  // fermée pendant la correction : la part déjà comptée est gardée
    r.fromJson(o.toJson());
    REQUIRE(r.tasks.size() == 2);
    CHECK(r.tasks[1].billed == doctest::Approx(1.50));
    {
        CommandResult r;
        int id = repo.runner.start("git", {"merge", "-q", "orch/integration"}, util::pathToUtf8(wb), 60);
        while (!repo.runner.poll(id, r)) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    util::writeFileAtomic(wb / "a.txt", "1\nA+B\n3\n");
    h.convs["conv:02 Build"].st.apiCalls = 34;
    h.answer("conv:02 Build", "**Fait** : conflit résolu", 0.08);
    REQUIRE(spin(o, h, [&] { return o.tasks[1].done; }));
    CHECK(o.tasks[1].cost == doctest::Approx(1.58));  // et non 0,08 (la seule correction)
    CHECK(o.tasks[1].calls == 34);
    CHECK(o.spentUsd - before == doctest::Approx(1.58));
}

TEST_CASE("isolation : titre du commit tiré du compte rendu") {
    CHECK(commitTitle("Bla.\n**Fait** : module dates et 4 tests\n**Vérifié** : ok", "Contexte : x\nFaire dates") ==
          "module dates et 4 tests");
    CHECK(commitTitle("**Fait**\n- `dates.cpp` écrit", "t") == "dates.cpp écrit");
    CHECK(commitTitle("rien", "Contexte : projet C++\n\nImplémente le module dates.") == "Implémente le module dates.");

    // « Commit proposé : » avec le deux-points dans le gras, au lieu de la consigne.
    const std::string docs = "docs(refonte): mise à jour des essais, du vocabulaire et du banc au 2026-12-23";
    CHECK(commitTitle("**Commit proposé :** `" + docs + "`\n**Fait :** quatre corrections",
                      "Quatre corrections de texte dans des documents, plus un ajout. Aucun code.") == docs);
    CHECK(commitTitle("**Fait :** vocabulaire revu dans les deux documents",
                      "les deux documents sont mis à jour, sans commit ni build.") ==
          "vocabulaire revu dans les deux documents");

    for (const char* label : {"**Message de commit** : ", "**Message de commit :** ", "message de commit: ",
                              "MESSAGE DE COMMIT : ", "- **Commit proposé**\u00a0: ", "COMMIT PROPOSÉ : ",
                              "**Commit :** ", "commit : ", "**Message de commit**\n\n", "**Message de commit proposé** : "})
        CHECK_MESSAGE(commitTitle(std::string(label) + "`fix(ui): barre`\n**Fait** : autre", "t") == "fix(ui): barre",
                      label);
    for (const char* label : {"**Fait :** ", "fait: ", "FAIT : ", "## Fait\n", "**Fait** "})
        CHECK_MESSAGE(commitTitle(std::string(label) + "barre réparée", "consigne") == "barre réparée", label);
    CHECK(commitTitle("Fait intéressant à noter", "consigne") == "consigne");

    // Ce qui n'a pas été fait n'est jamais un titre.
    const std::string none = "Aucun commit, push ni build effectué";
    for (const char* label : {"**Commit** : ", "**Commit :** ", "Commit proposé : ", "Message de commit : ", "**Fait** : ", ""})
        CHECK_MESSAGE(commitTitle(label + none, "consigne") == "consigne", label);
    CHECK(commitTitle("**Commit** : non (rien à enregistrer)\n**Fait** : mesure faite", "t") == "mesure faite");

    // Sans libellé : une ligne conventionnelle passe avant « Fait » ; avec portée avant une ligne de vérification.
    CHECK(commitTitle("**Fait** : seuil\n\n`feat(detecteur): seuil adaptatif`", "t") == "feat(detecteur): seuil adaptatif");
    CHECK(commitTitle("build: 0 avertissement\nfix(ui): barre", "t") == "fix(ui): barre");
    CHECK(commitTitle("**Fait** : x\nchore: ménage", "t") == "chore: ménage");
}

// ---------------------------------------------------------------------------
// Arrêt propre des agents (fermeture de ClaudeDesk, menu « Agents »)
// ---------------------------------------------------------------------------

namespace {
// Orchestration avec deux agents au travail (cycle 1).
void twoAgentsWorking(FakeHost& h, Orchestrator& o) {
    o.settings.objective = "x";
    o.settings.maxParallel = 2;
    REQUIRE(o.start(h));
    h.answer("brain", "@@DELEGUER 01\nA.\n@@FIN\n@@DELEGUER 02\nB.\n@@FIN");
    o.tick(h);
    REQUIRE(o.tasksWorking() == 2);
}
}  // namespace

TEST_CASE("arrêt des agents : interrompre arrête tout et marque les tâches") {
    FakeHost h;
    Orchestrator o;
    twoAgentsWorking(h, o);
    o.interruptAll(h);
    CHECK(o.state == OrchState::Idle);
    CHECK(h.interrupted.size() == 2);
    CHECK(o.tasksWorking() == 0);
    for (auto& t : o.tasks) {
        CHECK(t.failed);
        CHECK(t.report.find("interrompue") != std::string::npos);
    }
}

TEST_CASE("arrêt des agents : laisser finir relève les tâches pendant la pause, sans rien envoyer") {
    FakeHost h;
    Orchestrator o;
    twoAgentsWorking(h, o);
    size_t brainMsgs = h.convs["brain"].received.size();
    o.finishThenPause(h);
    CHECK(o.state == OrchState::Paused);
    CHECK(o.draining());
    CHECK(h.interrupted.empty());  // personne n'est coupé
    h.answer("conv:01 Modèle", "Fait : A.");
    o.tick(h);
    CHECK(o.draining());
    CHECK(o.tasksWorking() == 1);
    h.answer("conv:02 Build", "Fait : B.");
    o.tick(h);
    CHECK_FALSE(o.draining());
    CHECK(o.tasksWorking() == 0);
    CHECK(o.state == OrchState::Paused);
    CHECK(h.convs["brain"].received.size() == brainMsgs);  // rien envoyé pendant la pause
    // Reprise : les deux comptes rendus partent à l'orchestrateur
    o.resume(h);
    o.tick(h);
    REQUIRE(h.convs["brain"].received.size() == brainMsgs + 1);
    CHECK(h.convs["brain"].received.back().find("Fait : A.") != std::string::npos);
    CHECK(h.convs["brain"].received.back().find("Fait : B.") != std::string::npos);
}

TEST_CASE("arrêt des agents : suspendre interrompt, puis la reprise renvoie les tâches et l'orchestrateur") {
    FakeHost h;
    Orchestrator o;
    twoAgentsWorking(h, o);
    o.suspend(h, true);
    CHECK(o.state == OrchState::Paused);
    CHECK(o.resumeOnLaunch);
    CHECK(h.interrupted.size() == 2);
    CHECK(o.pauseReason.find("prochain lancement") != std::string::npos);
    // Les tours interrompus se terminent (résultat partiel) : ils ne valent pas compte rendu.
    h.answer("conv:01 Modèle", "(interrompu)");
    h.answer("conv:02 Build", "(interrompu)");
    // Sauvegarde puis rechargement (prochain lancement)
    Orchestrator o2;
    o2.fromJson(o.toJson());
    CHECK(o2.resumeOnLaunch);
    CHECK(o2.state == OrchState::Paused);
    o2.resume(h);
    CHECK_FALSE(o2.resumeOnLaunch);
    o2.tick(h);
    REQUIRE(h.convs["conv:01 Modèle"].received.size() == 2);
    CHECK(h.convs["conv:01 Modèle"].received.back().find("Reprise après interruption") != std::string::npos);
    CHECK(h.convs["conv:02 Build"].received.back().find("Reprise après interruption") != std::string::npos);
    CHECK(o2.tasksWorking() == 2);
}

TEST_CASE("arrêt des agents : suspendre pendant que l'orchestrateur réfléchit renvoie son message") {
    FakeHost h;
    Orchestrator o;
    o.settings.objective = "x";
    REQUIRE(o.start(h));
    REQUIRE(h.convs["brain"].st.busy);
    o.suspend(h, false);
    REQUIRE(h.interrupted.size() == 1);
    h.answer("brain", "(interrompu)");
    o.resume(h);
    REQUIRE(h.convs["brain"].received.size() == 2);
    CHECK(h.convs["brain"].received.back().find("Reprise après interruption") != std::string::npos);
}

TEST_CASE("budget : repères ancrés à la main, fixes quand l'usage hors orchestration grandit") {
    Orchestrator o;
    o.subscription = true;
    o.settings.usagePause = 0.9;
    o.settings.sessionShare = 0.5;
    o.windowBase = 0.30;
    // Part proportionnelle : la fin du budget avance avec l'usage global (comportement des niveaux)
    double endProp = o.windowBase + o.sessionAllowance();
    o.windowBase = 0.40;
    CHECK(o.windowBase + o.sessionAllowance() > endProp + 0.04);
    // Repères ancrés : fin du budget à 75 %, tolérance jusqu'à 85 %
    o.windowBase = 0.30;
    o.settings.budgetEnd = 0.75;
    o.settings.toleranceEnd = 0.85;
    CHECK(o.sessionAllowance() == doctest::Approx(0.45));
    CHECK(o.windowBase + o.sessionAllowance() * (1 + o.tolerance()) == doctest::Approx(0.85));
    o.windowBase = 0.40;  // 10 points consommés ailleurs
    CHECK(o.sessionAllowance() == doctest::Approx(0.35));  // le budget restant diminue d'autant
    CHECK(o.windowBase + o.sessionAllowance() == doctest::Approx(0.75));
    CHECK(o.windowBase + o.sessionAllowance() * (1 + o.tolerance()) == doctest::Approx(0.85));
    o.windowBase = 0.80;  // usage global au-delà de la fin du budget : plus rien
    CHECK(o.sessionAllowance() == doctest::Approx(0.0));
    // Un niveau de budget efface les repères
    applyBudgetPreset(o.settings, BudgetPreset::Medium);
    CHECK(o.settings.budgetEnd < 0);
    CHECK(o.settings.toleranceEnd < 0);
}

TEST_CASE("orchestrateur : coût du cerveau isolé, coûts observés et consignes git sans cd") {
    FakeHost h;
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.maxParallel = 2;
    REQUIRE(o.start(h));
    // Consignes vérifiées sur la CLI : `cd … && git log` et `git -C` sont refusés en mode dontAsk.
    CHECK(h.brainPrompt.find("DÉJÀ à la racine du dépôt") != std::string::npos);
    CHECK(h.brainPrompt.find("git -C") != std::string::npos);

    h.answer("brain", "@@DELEGUER 01 Modèle\nA.\n@@FIN\n@@DELEGUER 02 Build\nB.\n@@FIN", 0.8);
    o.tick(h);
    REQUIRE(o.state == OrchState::Working);
    CHECK(o.brainSpentUsd == doctest::Approx(0.8));
    h.convs["conv:01 Modèle"].st.apiCalls = 12;
    h.convs["conv:02 Build"].st.apiCalls = 20;
    h.answer("conv:01 Modèle", "Fait A.", 0.4);
    h.answer("conv:02 Build", "Fait B.", 0.6);
    o.tick(h);
    o.tick(h);
    REQUIRE(o.state == OrchState::Thinking);
    CHECK(o.spentUsd == doctest::Approx(1.8));
    CHECK(o.brainSpentUsd == doctest::Approx(0.8));  // les agents n'y sont pas comptés
    const std::string& rep = h.convs["brain"].received.back();
    CHECK(rep.find("Toi (orchestrateur") != std::string::npos);
    CHECK(rep.find("Coûts observés par tâche") != std::string::npos);
    CHECK(rep.find("estimation incertaine (2 tâches)") != std::string::npos);

    // Sauvegarde / reprise : la part du cerveau est gardée.
    Orchestrator o2;
    o2.fromJson(o.toJson());
    CHECK(o2.brainSpentUsd == doctest::Approx(0.8));
}

namespace {
struct PushRunner : CommandRunner {
    std::vector<std::string> commands;
    std::vector<CommandResult> answers;  // une réponse par commande, dans l'ordre
    std::map<int, CommandResult> pending;
    int next = 1;
    int start(const std::string& exe, const std::vector<std::string>& args, const std::string&, int) override {
        std::string c = exe;
        for (auto& a : args) c += " " + a;
        commands.push_back(c);
        pending[next] = answers.empty() ? CommandResult{0, "", "", 0} : answers.front();
        if (!answers.empty()) answers.erase(answers.begin());
        return next++;
    }
    bool poll(int id, CommandResult& out) override {
        auto it = pending.find(id);
        if (it == pending.end()) return false;
        out = it->second;
        pending.erase(it);
        return true;
    }
    void cancel(int) override {}
};
}  // namespace

namespace {

namespace fs = std::filesystem;

// Dépôts temporaires : « projet » sur main et, en option, un dépôt distant local « --bare ». Jamais GitHub.
struct PubRepo {
    ProcessRunner runner;
    fs::path root, work, bare;
    explicit PubRepo(const char* name, bool withRemote = true) {
        root = fs::temp_directory_path() /
               ("desk_publish_" + std::string(name) + "_" +
                std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        work = root / "projet";
        bare = root / "distant.git";
        fs::create_directories(work);
        git({"init", "-q", "-b", "main"});
        git({"config", "user.name", "Essai"});
        git({"config", "user.email", "essai@example.invalid"});
        git({"config", "commit.gpgsign", "false"});
        commit("LISEZMOI.md", "projet\n", "départ");
        if (withRemote) {
            git({"init", "-q", "--bare", "-b", "main", bare.string()}, root);
            git({"remote", "add", "origin", bare.string()});
            git({"push", "-q", "-u", "origin", "main"});
        }
    }
    ~PubRepo() {
        std::error_code ec;
        fs::remove_all(root, ec);
    }
    std::string git(const std::vector<std::string>& args, const fs::path& cwd = {}) {
        int id = runner.start("git", args, (cwd.empty() ? work : cwd).string(), 60);
        CommandResult r;
        while (!runner.poll(id, r)) std::this_thread::sleep_for(std::chrono::milliseconds(2));
        INFO(r.output);
        CHECK(r.ok());
        return util::trim(r.output);
    }
    void write(const std::string& file, const std::string& text, const fs::path& cwd = {}) {
        std::ofstream((cwd.empty() ? work : cwd) / file, std::ios::binary) << text;
    }
    std::string commit(const std::string& file, const std::string& text, const std::string& title, const fs::path& cwd = {}) {
        write(file, text, cwd);
        git({"add", file}, cwd);
        git({"commit", "-q", "-m", title}, cwd);
        return git({"rev-parse", "HEAD"}, cwd);
    }
    std::string remoteHead() { return git({"rev-parse", "main"}, bare); }
};

template <typename F>
bool tickUntil(Orchestrator& o, FakeHost& h, F done) {
    for (int i = 0; i < 4000; ++i) {
        o.tick(h);
        if (done()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(3));
    }
    return false;
}
bool settle(Orchestrator& o, FakeHost& h) {
    return tickUntil(o, h, [&] { return !o.publishBusy() && o.publishRequest().state != PublishState::Checking; });
}

// Orchestration démarrée sur le dépôt, puis réponse du cerveau.
void startOn(PubRepo& repo, FakeHost& h, Orchestrator& o, const std::string& answer = "@@POUSSER\nLa page d'accueil\n@@FIN") {
    h.git = &repo.runner;
    h.projDir = repo.work.string();
    o.settings.objective = "x";
    REQUIRE(o.start(h));
    h.answer("brain", answer);
    o.tick(h);
    REQUIRE(settle(o, h));
}

}  // namespace

TEST_CASE("publication : l'accord envoie le sha affiché, même si un commit s'est ajouté") {
    Directives d = parseDirectives("Étape vérifiée.\n@@POUSSER\nJalon 1 fini, CI\n@@FIN");
    CHECK(d.push);
    CHECK(d.pushNote == "Jalon 1 fini, CI");

    PubRepo repo("accord");
    const std::string before = repo.remoteHead();
    const std::string sha = repo.commit("a.txt", "a\n", "ajoute la page d'accueil");
    repo.write("brouillon.txt", "pas enregistré\n");
    FakeHost h;
    Orchestrator o;
    startOn(repo, h, o);
    const PublishRequest& p = o.publishRequest();
    CHECK(p.state == PublishState::Pending);
    CHECK(p.summary == "La page d'accueil");
    CHECK(p.sha == sha);
    CHECK(p.branch == "main");
    CHECK(p.remote == "origin");
    CHECK(p.commitCount == 1);
    REQUIRE(p.commits.size() == 1);
    CHECK(p.commits[0] == "ajoute la page d'accueil");
    CHECK_FALSE(p.verified);
    CHECK(p.uncommittedCount == 1);
    CHECK(p.warnings.empty());
    CHECK(repo.remoteHead() == before);  // rien sans accord
    // Le cerveau, seul sur son @@POUSSER, apprend que la demande attend.
    CHECK(tickUntil(o, h, [&] { return h.convs["brain"].received.size() == 2; }));
    CHECK(h.convs["brain"].received[1].find("attend son accord") != std::string::npos);

    repo.commit("b.txt", "b\n", "travail arrivé entre-temps");
    REQUIRE(o.publishAccept(h));
    CHECK(p.state == PublishState::Sending);
    REQUIRE(settle(o, h));
    CHECK(p.state == PublishState::Published);
    CHECK(repo.remoteHead() == sha);
    CHECK_FALSE(o.publishAccept(h));
}

TEST_CASE("publication : la même demande répétée attend l'humain, le refus n'envoie rien") {
    PubRepo repo("refus");
    const std::string before = repo.remoteHead();
    repo.commit("a.txt", "a\n", "a");
    FakeHost h;
    Orchestrator o;
    startOn(repo, h, o);
    REQUIRE(tickUntil(o, h, [&] { return h.convs["brain"].received.size() == 2; }));
    h.answer("brain", "@@POUSSER\nencore\n@@FIN");
    o.tick(h);
    REQUIRE(settle(o, h));
    for (int i = 0; i < 20; ++i) o.tick(h);
    CHECK(h.convs["brain"].received.size() == 2);  // pas réveillé pour rien
    REQUIRE(o.publishRefuse(h));
    CHECK(o.publishRequest().state == PublishState::Refused);
    CHECK_FALSE(o.publishAccept(h));
    CHECK(tickUntil(o, h, [&] { return h.convs["brain"].received.size() == 3; }));
    CHECK(h.convs["brain"].received[2].find("refusé la publication") != std::string::npos);
    CHECK(repo.remoteHead() == before);
}

TEST_CASE("publication : accord après @@TERMINE et après un redémarrage, sans réveiller le cerveau") {
    PubRepo repo("termine");
    const std::string sha = repo.commit("a.txt", "a\n", "a");
    FakeHost h;
    Orchestrator o;
    startOn(repo, h, o, "@@POUSSER\nFini\n@@FIN\n@@TERMINE\nbilan\n@@FIN");
    CHECK(o.state == OrchState::Finished);
    CHECK(o.publishRequest().state == PublishState::Pending);

    Orchestrator back;
    back.fromJson(o.toJson());
    CHECK(back.publishRequest().state == PublishState::Pending);
    CHECK(back.publishRequest().sha == sha);
    CHECK(back.publishRequest().summary == "Fini");
    CHECK(back.publishRequest().commits == o.publishRequest().commits);
    REQUIRE(back.publishAccept(h));
    // Fermé pendant l'envoi : on ne prétend pas qu'il a abouti, et « réessayer » renvoie le même sha.
    Orchestrator cut;
    cut.fromJson(back.toJson());
    CHECK(cut.publishRequest().state == PublishState::Failed);
    CHECK(cut.publishRequest().approved);
    REQUIRE(cut.publishRetry(h));
    REQUIRE(settle(cut, h));
    CHECK(cut.publishRequest().state == PublishState::Published);
    CHECK(repo.remoteHead() == sha);
    CHECK(cut.state == OrchState::Finished);
    CHECK(h.convs["brain"].received.size() == 1);
}

TEST_CASE("publication : un secret dans l'historique bloque, l'humain peut lever l'avertissement") {
    PubRepo repo("secret");
    const std::string before = repo.remoteHead();
    const std::string key = std::string("sk-ant-") + "api03-FAUSSEFAUSSEFAUSSEFAUSSE";
    const std::string bad = repo.commit("config.txt", "cle=" + key + "\n", "config");
    repo.commit("config.txt", "cle=\n", "retire la clé");  // retirée ensuite : elle part quand même avec l'historique
    repo.commit(".env", "A=1\n", "environnement");
    FakeHost h;
    Orchestrator o;
    o.settings.publish = kPublishAuto;
    startOn(repo, h, o);
    const PublishRequest& p = o.publishRequest();
    CHECK(p.state == PublishState::Pending);
    REQUIRE(p.warnings.size() == 2);
    bool keyFound = false, envFound = false;
    for (auto& w : p.warnings) {
        keyFound = keyFound || (w.file == "config.txt" && w.kind == "clé Anthropic" && bad.rfind(w.commit, 0) == 0);
        envFound = envFound || (w.file == ".env" && w.kind == "fichier .env");
    }
    CHECK(keyFound);
    CHECK(envFound);
    CHECK(o.toJson().dump().find(key) == std::string::npos);  // jamais la valeur
    CHECK(repo.remoteHead() == before);
    CHECK_FALSE(o.publishAccept(h));
    REQUIRE(o.publishAcceptDespiteWarnings(h));
    REQUIRE(settle(o, h));
    CHECK(p.state == PublishState::Published);
    CHECK(repo.remoteHead() == p.sha);
}

TEST_CASE("publication : contrôle des secrets et classement des échecs") {
    const std::string gh = std::string("ghp") + "_abcdefghijklmnopqrstuvwxyz0123456789";
    CHECK(secretKindIn("token = " + gh) == "jeton GitHub");
    CHECK(secretKindIn(std::string("-----BEGIN OPENSSH ") + "PRIVATE KEY-----") == "clé privée");
    CHECK(secretKindIn("une risk-analysis-de-tres-grande-longueur-sans-aucune-cle").empty());
    CHECK(secretKindIn("sk-ant-… et ghp_ cités dans un texte").empty());
    CHECK(secretKindIn(std::string("sk-") + std::string(200000, 'a')) == "clé d'API");  // ligne énorme
    CHECK(maskSecrets("a " + gh + " b") == "a *** b");
    CHECK(sensitiveFileKind("app/.env.local") == "fichier .env");
    CHECK(sensitiveFileKind(".env.example").empty());
    CHECK(sensitiveFileKind("cles/serveur.pem") == "fichier de clé");
    CHECK(sensitiveFileKind("src/env.cpp").empty());
    CHECK(classifyPublishFailure("fatal: could not read Username for 'https://github.com': terminal prompts disabled") ==
          PublishFailure::Auth);
    CHECK(classifyPublishFailure("git@github.com: Permission denied (publickey).") == PublishFailure::Auth);
    CHECK(classifyPublishFailure("fatal: unable to access 'x': Could not resolve host: github.com") == PublishFailure::Network);
    CHECK(classifyPublishFailure(" ! [rejected] main -> main (fetch first)") == PublishFailure::RemoteAhead);
    CHECK(classifyPublishFailure("fatal: 'x' does not appear to be a git repository") == PublishFailure::NoRemote);
    CHECK(classifyPublishFailure("remote: error: GH006: Protected branch") == PublishFailure::Other);
}

TEST_CASE("publication : dépôt distant en avance, puis absent") {
    {
        PubRepo repo("avance");
        const fs::path other = repo.root / "autre";
        repo.git({"clone", "-q", repo.bare.string(), other.string()}, repo.root);
        repo.git({"config", "user.name", "Autre"}, other);
        repo.git({"config", "user.email", "autre@example.invalid"}, other);
        repo.commit("a.txt", "a\n", "a");
        FakeHost h;
        Orchestrator o;
        startOn(repo, h, o);
        const std::string theirs = repo.commit("c.txt", "c\n", "ailleurs", other);
        repo.git({"push", "-q"}, other);
        REQUIRE(o.publishAccept(h));
        REQUIRE(settle(o, h));
        CHECK(o.publishRequest().state == PublishState::Failed);
        CHECK(o.publishRequest().failure == PublishFailure::RemoteAhead);
        CHECK_FALSE(o.publishRequest().message.empty());
        CHECK(repo.remoteHead() == theirs);  // jamais forcé
        // Les changements sont récupérés : « réessayer » propose la nouvelle version au lieu de renvoyer l'ancienne.
        repo.git({"pull", "-q", "--rebase"});
        const std::string rebased = repo.git({"rev-parse", "HEAD"});
        REQUIRE(o.publishRetry(h));
        REQUIRE(settle(o, h));
        CHECK(o.publishRequest().state == PublishState::Pending);
        CHECK(o.publishRequest().sha == rebased);
        CHECK(repo.remoteHead() == theirs);
    }
    {
        PubRepo repo("sansdistant", false);
        FakeHost h;
        Orchestrator o;
        startOn(repo, h, o);
        CHECK(o.publishRequest().state == PublishState::Failed);
        CHECK(o.publishRequest().failure == PublishFailure::NoRemote);
        // Le dépôt est ajouté : « réessayer » refait la demande, qui attend l'accord.
        repo.git({"init", "-q", "--bare", "-b", "main", repo.bare.string()}, repo.root);
        repo.git({"remote", "add", "origin", repo.bare.string()});
        REQUIRE(o.publishRetry(h));
        REQUIRE(settle(o, h));
        CHECK(o.publishRequest().state == PublishState::Pending);
        CHECK(o.publishRequest().commitCount == 1);
        REQUIRE(o.publishAccept(h));
        REQUIRE(settle(o, h));
        CHECK(o.publishRequest().state == PublishState::Published);
        CHECK(repo.remoteHead() == o.publishRequest().sha);
    }
}

TEST_CASE("publication : sans demander, ou jamais") {
    {
        PubRepo repo("auto");
        const std::string sha = repo.commit("a.txt", "a\n", "a");
        FakeHost h;
        Orchestrator o;
        o.settings.publish = kPublishAuto;
        startOn(repo, h, o);
        CHECK(o.publishRequest().state == PublishState::Published);
        CHECK(repo.remoteHead() == sha);
        CHECK(tickUntil(o, h, [&] { return h.convs["brain"].received.size() == 2; }));
        CHECK(h.convs["brain"].received[1].find("Publication faite") != std::string::npos);
    }
    {
        PubRepo repo("jamais");
        const std::string before = repo.remoteHead();
        repo.commit("a.txt", "a\n", "a");
        FakeHost h;
        Orchestrator o;
        o.settings.publish = kPublishNever;
        startOn(repo, h, o);
        CHECK(h.brainPrompt.find("@@POUSSER") == std::string::npos);
        CHECK(o.publishRequest().state == PublishState::None);
        REQUIRE(tickUntil(o, h, [&] { return h.convs["brain"].received.size() == 2; }));
        CHECK(h.convs["brain"].received[1].find("@@POUSSER refusé") != std::string::npos);
        CHECK(repo.remoteHead() == before);
    }
}

TEST_CASE("publication : avec isolation, la branche en attente retient la demande") {
    PubRepo repo("isolation");
    const std::string before = repo.remoteHead();
    FakeHost h;
    Orchestrator o;
    h.git = &repo.runner;
    h.projDir = repo.work.string();
    o.settings.objective = "x";
    o.settings.isolation.enabled = true;
    REQUIRE(o.start(h));
    CHECK(h.brainPrompt.find("@@POUSSER") != std::string::npos);
    const fs::path integDir = repo.root / "projet.agents" / "_integration";
    REQUIRE(tickUntil(o, h, [&] {
        return o.toJson()["integrator"].value("verifiedHead", "").size() == 40 && fs::exists(integDir / "LISEZMOI.md");
    }));
    // L'intégrateur a fini de préparer ses copies.
    REQUIRE(tickUntil(o, h, [&] { return o.integ.ready() && o.integ.idle(); }));
    // Un travail vérifié attend : l'arbre de l'humain est modifié.
    repo.write("LISEZMOI.md", "en cours\n");
    const std::string verified = repo.commit("a.txt", "a\n", "travail vérifié", integDir);
    repo.git({"reset", "-q", "HEAD"});
    o.integ.verifiedHead = verified;
    o.integ.pokeTarget();
    REQUIRE(tickUntil(o, h, [&] { return !o.integ.targetNote.empty(); }));
    h.answer("brain", "@@POUSSER\nLe travail\n@@FIN");
    o.tick(h);
    REQUIRE(settle(o, h));
    const PublishRequest& p = o.publishRequest();
    CHECK(p.state == PublishState::Pending);
    CHECK(p.sha == verified);
    CHECK(p.blocked.find("modifications non committées") != std::string::npos);
    CHECK_FALSE(o.publishAccept(h));
    CHECK(repo.remoteHead() == before);
    // L'arbre redevient propre : la branche avance, la demande se débloque.
    repo.git({"checkout", "-q", "LISEZMOI.md"});
    REQUIRE(tickUntil(o, h, [&] {
        h.t += 5;
        return p.state == PublishState::Pending && p.blocked.empty() && !o.publishBusy();
    }));
    CHECK(p.sha == verified);
    REQUIRE(o.publishAccept(h));
    REQUIRE(settle(o, h));
    CHECK(p.state == PublishState::Published);
    CHECK(repo.remoteHead() == verified);
}

namespace {

// Git réel, `gh` factice : aucune requête ne sort de la machine.
struct GhRunner : CommandRunner {
    ProcessRunner real;
    std::vector<std::vector<std::string>> calls;
    CommandResult answer;
    std::map<int, CommandResult> fake;
    int next = 1000000;
    GhRunner() { reply("[]"); }
    void reply(const std::string& out, int code = 0, const std::string& error = {}) {
        answer.exitCode = code, answer.output = out, answer.error = error;
    }
    static bool isGh(const std::string& exe) { return exe == "gh" || util::endsWith(exe, "gh.exe"); }
    int start(const std::string& exe, const std::vector<std::string>& args, const std::string& cwd, int timeout) override {
        return startWithEnv(exe, args, cwd, timeout, {});
    }
    int startWithEnv(const std::string& exe, const std::vector<std::string>& args, const std::string& cwd, int timeout,
                     const std::vector<EnvOverride>& env) override {
        if (!isGh(exe)) return real.startWithEnv(exe, args, cwd, timeout, env);
        calls.push_back(args);
        fake[next] = answer;
        return next++;
    }
    bool poll(int id, CommandResult& out) override {
        if (id < 1000000) return real.poll(id, out);
        out = fake[id];
        return true;
    }
    void cancel(int id) override {
        if (id < 1000000) real.cancel(id);
    }
};

// Adresse GitHub dans la configuration, envoi détourné par git vers le dépôt « --bare » local.
void asGitHub(PubRepo& repo) {
    const std::string url = "https://github.com/exemple/projet.git";
    repo.git({"remote", "set-url", "origin", url});
    repo.git({"config", "url." + repo.bare.string() + ".insteadOf", url});
}

void startGh(PubRepo& repo, FakeHost& h, Orchestrator& o, GhRunner& gh, const std::string& answer) {
    h.git = &gh;
    h.projDir = repo.work.string();
    o.settings.objective = "x";
    o.settings.publish = kPublishAuto;
    REQUIRE(o.start(h));
    h.answer("brain", answer);
    o.tick(h);
    REQUIRE(settle(o, h));
}

size_t count(const std::string& text, const std::string& what) {
    size_t n = 0;
    for (size_t at = text.find(what); at != std::string::npos; at = text.find(what, at + 1)) ++n;
    return n;
}

const char* kRunsOk = R"([{"name":"Tests","status":"completed","conclusion":"success","url":"https://github.com/exemple/projet/actions/runs/1"}])";
const char* kRunsBusy = R"([{"name":"Tests","status":"in_progress","conclusion":"","url":"https://github.com/exemple/projet/actions/runs/1"}])";
const char* kRunsKo = R"([{"name":"Windows","status":"completed","conclusion":"failure","url":"https://github.com/exemple/projet/actions/runs/2"},
{"name":"macOS","status":"completed","conclusion":"success","url":"https://github.com/exemple/projet/actions/runs/3"}])";

// Relevés jusqu'à la conclusion, l'horloge factice avançant d'un intervalle à chaque fois.
bool watchCi(Orchestrator& o, FakeHost& h) {
    return tickUntil(o, h, [&] {
        if (o.publishRequest().ci.state != CiState::Watching) return true;
        h.t += 10;
        return false;
    });
}

}  // namespace

TEST_CASE("publication : le rappel suit la demande, même après une reprise ; la conclusion n'est dite qu'une fois") {
    PubRepo repo("rappel");
    repo.commit("a.txt", "a\n", "a");
    FakeHost h;
    Orchestrator o;
    startOn(repo, h, o);
    auto& got = h.convs["brain"].received;
    CHECK(got[0].find("Publication :") == std::string::npos);  // rien tant que rien n'est demandé
    const std::string prompt = h.brainPrompt;
    REQUIRE(tickUntil(o, h, [&] { return got.size() == 2; }));
    CHECK(got[1].find("Publication : en attente d'accord") != std::string::npos);

    o.pause("essai");
    o.resume(h);
    h.answer("brain", "@@ATTENDRE");
    o.tick(h);
    for (int i = 0; i < 20; ++i) o.tick(h);
    CHECK(count(got.back(), "Publication : en attente d'accord") == 1);
    CHECK(h.brainPrompt == prompt);

    REQUIRE(o.publishRefuse(h));
    h.answer("brain", "@@ATTENDRE");  // sa réponse au dernier message, après le refus
    REQUIRE(tickUntil(o, h, [&] { return got.back().find("Publication : refusée") != std::string::npos; }));
    const size_t n = got.size();
    h.answer("brain", "@@ATTENDRE");
    o.tick(h);
    REQUIRE(tickUntil(o, h, [&] { return got.size() > n || o.state != OrchState::Working; }));
    if (got.size() > n) CHECK(got.back().find("Publication :") == std::string::npos);
    CHECK(h.brainPrompt == prompt);
    CHECK(Orchestrator().toJson()["publishRequest"].value("state", -1) == 0);
}

TEST_CASE("publication : une conclusion non transmise survit à une nouvelle session") {
    PubRepo repo("session");
    repo.commit("a.txt", "a\n", "a");
    FakeHost h;
    Orchestrator o;
    startOn(repo, h, o, "@@POUSSER\nFini\n@@FIN\n@@TERMINE\nbilan\n@@FIN");
    REQUIRE(o.publishRefuse(h));
    CHECK(h.convs["brain"].received.size() == 1);
    h.convs["brain"].received.clear();
    h.convs["brain"].st.busy = false;
    REQUIRE(o.start(h));
    REQUIRE(h.convs["brain"].received.size() == 1);
    CHECK(h.convs["brain"].received[0].find("Publication : refusée") != std::string::npos);
}

TEST_CASE("publication : envoyée seulement si la branche en ligne porte le sha validé") {
    PubRepo repo("relecture");
    const std::string before = repo.remoteHead();
    repo.commit("a.txt", "a\n", "a");
    // Le dépôt distant accepte l'envoi puis revient en arrière.
    const fs::path hook = repo.bare / "hooks" / "post-receive";
    std::ofstream(hook, std::ios::binary) << "#!/bin/sh\ngit update-ref refs/heads/main " << before << "\n";
    fs::permissions(hook, fs::perms::owner_all);
    FakeHost h;
    Orchestrator o;
    o.settings.publish = kPublishAuto;
    startOn(repo, h, o);
    CHECK(o.publishRequest().state == PublishState::Failed);
    CHECK(o.publishRequest().message.find("version validée") != std::string::npos);
    CHECK(repo.remoteHead() == before);
    REQUIRE(tickUntil(o, h, [&] { return h.convs["brain"].received.size() == 2; }));
    CHECK(h.convs["brain"].received[1].find("Publication : échec : ") != std::string::npos);
}

TEST_CASE("publication : la fin des tests en ligne réveille l'orchestrateur") {
    for (bool ok : {true, false}) {
        CAPTURE(ok);
        PubRepo repo(ok ? "ci_ok" : "ci_ko");
        asGitHub(repo);
        const std::string sha = repo.commit("a.txt", "a\n", "a");
        GhRunner gh;
        gh.reply(kRunsBusy);
        FakeHost h;
        Orchestrator o;
        startGh(repo, h, o, gh, "@@POUSSER\nLe travail\n@@FIN");
        const PublishRequest& p = o.publishRequest();
        CHECK(p.state == PublishState::Published);
        CHECK(repo.remoteHead() == sha);
        CHECK(p.ci.state == CiState::Watching);
        auto& got = h.convs["brain"].received;
        REQUIRE(tickUntil(o, h, [&] { return got.size() == 2; }));
        CHECK(got[1].find("tests en ligne en cours") != std::string::npos);
        h.answer("brain", "@@ATTENDRE");
        for (int i = 0; i < 30; ++i) o.tick(h);
        CHECK(got.size() == 2);  // il attend le résultat, sans tourner à vide
        REQUIRE_FALSE(gh.calls.empty());
        const std::vector<std::string>& args = gh.calls.front();
        CHECK(std::find(args.begin(), args.end(), sha) != args.end());
        CHECK(std::find(args.begin(), args.end(), "exemple/projet") != args.end());
        const size_t polls = gh.calls.size();
        h.t += kCiPollSeconds - 5;
        for (int i = 0; i < 5; ++i) o.tick(h);
        CHECK(gh.calls.size() == polls);

        // Le suivi reprend après un redémarrage.
        Orchestrator back;
        back.fromJson(o.toJson());
        CHECK(back.publishRequest().ci.state == CiState::Watching);
        CHECK(back.state == OrchState::Paused);  // fermée en plein travail : l'application la reprend
        back.resume(h);
        gh.reply(ok ? kRunsOk : kRunsKo);
        REQUIRE(watchCi(back, h));
        CHECK(back.publishRequest().ci.state == (ok ? CiState::Success : CiState::Failure));
        REQUIRE(tickUntil(back, h, [&] { return got.size() == 3; }));
        if (ok)
            CHECK(got[2].find("tests en ligne réussis") != std::string::npos);
        else {
            CHECK(got[2].find("tests en ligne en échec") != std::string::npos);
            CHECK(got[2].find("Windows : https://github.com/exemple/projet/actions/runs/2") != std::string::npos);
            CHECK(got[2].find("macOS") == std::string::npos);
        }
    }
}

TEST_CASE("publication : tests en ligne après la fin, l'orchestration n'est pas relancée") {
    PubRepo repo("ci_fini");
    asGitHub(repo);
    repo.commit("a.txt", "a\n", "a");
    GhRunner gh;
    gh.reply(kRunsKo);
    FakeHost h;
    Orchestrator o;
    startGh(repo, h, o, gh, "@@POUSSER\nFini\n@@FIN\n@@TERMINE\nbilan\n@@FIN");
    REQUIRE(watchCi(o, h));
    for (int i = 0; i < 20; ++i) o.tick(h);
    CHECK(o.publishRequest().ci.state == CiState::Failure);
    CHECK(o.state == OrchState::Finished);
    CHECK(h.convs["brain"].received.size() == 1);
    bool logged = false;
    for (auto& e : o.log) logged = logged || e.text.find("Tests en ligne en échec") != std::string::npos;
    CHECK(logged);
}

TEST_CASE("publication : sans `gh`, sans exécution ou trop long, la publication reste faite") {
    struct Case {
        const char* name;
        const char* out;
        int code;
        const char* error;
        CiState state;
    };
    for (const Case& c : {Case{"ci_absent", "", -1, "lancement impossible", CiState::Unavailable},
                          Case{"ci_deconnecte", "To get started, run: gh auth login", 4, "", CiState::Unavailable},
                          Case{"ci_aucune", "[]", 0, "", CiState::NoRuns},
                          Case{"ci_longue", kRunsBusy, 0, "", CiState::Timeout}}) {
        CAPTURE(c.name);
        PubRepo repo(c.name);
        asGitHub(repo);
        repo.commit("a.txt", "a\n", "a");
        GhRunner gh;
        gh.reply(c.out, c.code, c.error);
        FakeHost h;
        Orchestrator o;
        startGh(repo, h, o, gh, "@@POUSSER\nFini\n@@FIN\n@@TERMINE\nbilan\n@@FIN");
        const int64_t sent = h.t;
        REQUIRE(tickUntil(o, h, [&] {
            if (o.publishRequest().ci.state != CiState::Watching) return true;
            h.t += 30;
            return false;
        }));
        CHECK(o.publishRequest().state == PublishState::Published);
        CHECK(o.publishRequest().ci.state == c.state);
        if (c.state == CiState::Unavailable) CHECK(gh.calls.size() == 1);
        if (c.state == CiState::NoRuns) CHECK(h.t - sent >= kCiNoRunSeconds);
        if (c.state == CiState::Timeout) CHECK(h.t - sent >= kCiTimeoutSeconds);
    }
}

TEST_CASE("publication : une erreur définitive de `gh` arrête le suivi et prévient le cerveau") {
    for (const char* error : {"unknown flag: --json", "failed to get runs: HTTP 404: Not Found"}) {
        CAPTURE(error);
        PubRepo repo("ci_404");
        asGitHub(repo);
        repo.commit("a.txt", "a\n", "a");
        GhRunner gh;
        gh.reply(error, 1);
        FakeHost h;
        Orchestrator o;
        startGh(repo, h, o, gh, "@@POUSSER\nLe travail\n@@FIN");
        REQUIRE(tickUntil(o, h, [&] { return h.convs["brain"].received.size() == 2; }));
        h.answer("brain", "@@ATTENDRE");
        for (int i = 0; i < 60; ++i) h.t += 10, o.tick(h);  // 10 minutes
        CHECK(o.publishRequest().ci.state == CiState::Unavailable);
        REQUIRE(h.convs["brain"].received.size() > 2);
        CHECK(h.convs["brain"].received.back().find(error) != std::string::npos);
    }
}

TEST_CASE("publication : une coupure réseau est réessayée, mais pas sans fin") {
    const char* cut = "error connecting to api.github.com\ncheck your internet connection";
    for (bool recovers : {true, false}) {
        CAPTURE(recovers);
        PubRepo repo("ci_reseau");
        asGitHub(repo);
        repo.commit("a.txt", "a\n", "a");
        GhRunner gh;
        gh.reply(cut, 1);
        FakeHost h;
        Orchestrator o;
        startGh(repo, h, o, gh, "@@POUSSER\nLe travail\n@@FIN");
        REQUIRE(tickUntil(o, h, [&] {
            if (recovers && gh.calls.size() >= 5) gh.reply(kRunsOk);
            if (o.publishRequest().ci.state != CiState::Watching) return true;
            h.t += 10;
            return false;
        }));
        CHECK(o.publishRequest().ci.state == (recovers ? CiState::Success : CiState::Unavailable));
        CHECK(gh.calls.size() > 4);
        CHECK(gh.calls.size() <= 20);
    }
}

// `gh` trop ancien pour `--commit` : il faut lister sans, et trier soi-même sur `headSha`.
struct OldGh : GhRunner {
    std::string list;
    int startWithEnv(const std::string& exe, const std::vector<std::string>& args, const std::string& cwd, int timeout,
                     const std::vector<EnvOverride>& env) override {
        if (isGh(exe)) {
            if (std::find(args.begin(), args.end(), "--commit") != args.end()) reply("unknown flag: --commit", 1);
            else reply(list);
        }
        return GhRunner::startWithEnv(exe, args, cwd, timeout, env);
    }
};

TEST_CASE("publication : sans `--commit`, les tests en ligne sont triés sur la version envoyée") {
    PubRepo repo("ci_ancien");
    asGitHub(repo);
    const std::string sha = repo.commit("a.txt", "a\n", "a");
    OldGh gh;
    gh.list = R"([{"name":"Ancien","status":"completed","conclusion":"failure","url":"u","headSha":"0000"},
{"name":"Tests","status":"completed","conclusion":"success","url":"u","headSha":")" + sha + R"("}])";
    FakeHost h;
    Orchestrator o;
    startGh(repo, h, o, gh, "@@POUSSER\nLe travail\n@@FIN");
    REQUIRE(watchCi(o, h));
    CHECK(o.publishRequest().ci.state == CiState::Success);
}

TEST_CASE("publication : des exécutions toutes ignorées ne sont pas des tests réussis") {
    PubRepo repo("ci_ignore");
    asGitHub(repo);
    repo.commit("a.txt", "a\n", "a");
    GhRunner gh;
    gh.reply(R"([{"name":"Tests","status":"completed","conclusion":"skipped","url":"u"}])");
    FakeHost h;
    Orchestrator o;
    startGh(repo, h, o, gh, "@@POUSSER\nLe travail\n@@FIN");
    REQUIRE(watchCi(o, h));
    CHECK(o.publishRequest().ci.state == CiState::NoRuns);
}

// Le réseau tombe entre l'envoi et la relecture de la branche en ligne ; `back` le rétablit.
struct CutAfterPush : GhRunner {
    bool back = false;
    int cuts = 0;
    int startWithEnv(const std::string& exe, const std::vector<std::string>& args, const std::string& cwd, int timeout,
                     const std::vector<EnvOverride>& env) override {
        if (!back && std::find(args.begin(), args.end(), "ls-remote") != args.end() &&
            util::startsWith(args.back(), "refs/heads/")) {
            ++cuts;
            fake[next].exitCode = 128;
            fake[next].output = "fatal: unable to access: Could not resolve host: github.com";
            return next++;
        }
        return GhRunner::startWithEnv(exe, args, cwd, timeout, env);
    }
};

TEST_CASE("publication : envoyée mais non confirmée, la branche en ligne est relue plus tard") {
    for (bool recovers : {true, false}) {
        CAPTURE(recovers);
        PubRepo repo("coupure");
        asGitHub(repo);
        const std::string sha = repo.commit("a.txt", "a\n", "a");
        CutAfterPush gh;
        FakeHost h;
        Orchestrator o;
        startGh(repo, h, o, gh, "@@POUSSER\nLe travail\n@@FIN");
        const PublishRequest& p = o.publishRequest();
        REQUIRE(repo.remoteHead() == sha);  // le commit est bien en ligne
        CHECK(p.state == PublishState::Published);
        CHECK(p.message.find("non confirmée") != std::string::npos);
        Orchestrator back;  // la relecture reste due après un redémarrage
        back.fromJson(o.toJson());
        gh.back = recovers;
        for (int i = 0; i < 400; ++i) {
            h.t += 30;
            back.tick(h);
            std::this_thread::sleep_for(std::chrono::milliseconds(3));
        }
        CHECK(back.publishRequest().state == PublishState::Published);
        CHECK((back.publishRequest().message.find("non confirmée") == std::string::npos) == recovers);
        if (!recovers) CHECK((gh.cuts > 1 && gh.cuts <= 8));
    }
}

TEST_CASE("publication : dépôt réglé, les consignes ne changent pas quand un distant apparaît") {
    PubRepo repo("distant_neuf", false);
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.repoDir = "projet";
    const std::string root = repo.root.generic_string();
    const std::string prompt = o.brainPrompt(root);
    const auto rules = o.brainAllowRules(root);
    repo.git({"remote", "add", "origin", "https://github.com/exemple/projet.git"});  // ce que fait la première publication
    CHECK((o.brainPrompt(root) == prompt));
    CHECK((o.brainAllowRules(root) == rules));
    Orchestrator back;  // la valeur du départ est enregistrée
    back.fromJson(o.toJson());
    CHECK((back.brainPrompt(root) == prompt));
    o.settings.repoDir.clear();  // réglage changé : relu
    o.brainPrompt(root);
    o.settings.repoDir = "projet";
    CHECK(o.brainPrompt(root).find("exemple/projet") != std::string::npos);
}

TEST_CASE("publication : dépôt réglé sur un worktree, le distant GitHub est reconnu") {
    PubRepo repo("worktree");
    asGitHub(repo);
    repo.git({"worktree", "add", "-b", "autre", (repo.root / "copie").string()});
    REQUIRE(fs::is_regular_file(repo.root / "copie" / ".git"));
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.repoDir = "copie";
    CHECK(o.brainPrompt(repo.root.generic_string()).find("exemple/projet") != std::string::npos);
}

// La suite de vrais tests n'est parfois inscrite qu'après une première exécution déjà réussie.
TEST_CASE("publication : un succès attend deux relevés identiques, un échec arrivé ensuite est vu") {
    PubRepo repo("ci_tot");
    asGitHub(repo);
    repo.commit("a.txt", "a\n", "a");
    GhRunner gh;
    gh.reply(R"([{"name":"Lint","status":"completed","conclusion":"success","url":"u"}])");
    FakeHost h;
    Orchestrator o;
    startGh(repo, h, o, gh, "@@POUSSER\nLe travail\n@@FIN");
    const int64_t sent = h.t;
    REQUIRE(tickUntil(o, h, [&] { return o.publishRequest().ci.state != CiState::Watching || h.t++ > sent + 90; }));
    CHECK(o.publishRequest().ci.state == CiState::Watching);
    gh.reply(kRunsKo);
    for (int i = 0; i < 50; ++i) h.t += 10, o.tick(h);
    CHECK(o.publishRequest().ci.state == CiState::Failure);
}

static void ciStep(Orchestrator& o, FakeHost& h) {  // un relevé
    h.t += kCiPollSeconds;
    for (int i = 0; i < 3; ++i) o.tick(h);
}

TEST_CASE("publication : le succès est conclu peu après l'envoi, sur une liste qui ne change plus") {
    PubRepo repo("ci_stable");
    asGitHub(repo);
    repo.commit("a.txt", "a\n", "a");
    GhRunner gh;
    gh.reply(kRunsOk);
    FakeHost h;
    Orchestrator o;
    startGh(repo, h, o, gh, "@@POUSSER\nLe travail\n@@FIN");
    const int64_t sent = h.t;
    const auto& ci = o.publishRequest().ci;
    ciStep(o, h);
    gh.reply(R"([{"name":"Lint","status":"completed","conclusion":"success","url":"l"},
{"name":"Tests","status":"completed","conclusion":"success","url":"t"}])");
    ciStep(o, h);
    CHECK(ci.state == CiState::Watching);  // la liste vient de changer
    ciStep(o, h);
    CHECK(ci.state == CiState::Success);
    CHECK(h.t - sent <= 3 * kCiPollSeconds);
}

TEST_CASE("publication : suivi des tests en ligne, secret masqué, erreurs non cumulées, exécutions ignorées attendues") {
    PubRepo repo("ci_releves");
    asGitHub(repo);
    repo.commit("a.txt", "a\n", "a");
    GhRunner gh;
    gh.reply(kRunsBusy);
    FakeHost h;
    Orchestrator o;
    startGh(repo, h, o, gh, "@@POUSSER\nLe travail\n@@FIN");
    const auto& ci = o.publishRequest().ci;
    ciStep(o, h);  // le relevé parti avec l'envoi
    SUBCASE("secret") {
        const std::string secret = "ghp_" + std::string(36, 'a');
        gh.reply(R"([{"name":"Clé )" + secret + R"(","status":"completed","conclusion":"failure","url":"u"}])");
        ciStep(o, h);
        CHECK(ci.state == CiState::Failure);
        CHECK(ci.detail.find(secret) == std::string::npos);
    }
    SUBCASE("deux erreurs, un relevé correct, deux erreurs") {
        for (int round = 0; round < 2; ++round) {
            gh.reply("HTTP 404: Not Found", 1);
            ciStep(o, h);
            ciStep(o, h);
            gh.reply(kRunsBusy);
            ciStep(o, h);
        }
        CHECK(ci.state == CiState::Watching);
    }
    SUBCASE("tout ignoré au premier relevé") {
        gh.reply(R"([{"name":"x","status":"completed","conclusion":"skipped","url":"u"}])");
        ciStep(o, h);
        CHECK(ci.state == CiState::Watching);
    }
}

TEST_CASE("publication : les erreurs d'un envoi ne comptent pas pour le suivant") {
    PubRepo repo("ci_suivant");
    asGitHub(repo);
    repo.commit("a.txt", "a\n", "a");
    GhRunner gh;
    gh.reply("HTTP 404: Not Found", 1);
    FakeHost h;
    Orchestrator o;
    startGh(repo, h, o, gh, "@@POUSSER\nLe travail\n@@FIN");
    ciStep(o, h);
    ciStep(o, h);  // deux erreurs : une de plus arrêterait le suivi
    REQUIRE(o.publishRequest().ci.state == CiState::Watching);
    const size_t polls = gh.calls.size();
    REQUIRE(polls == 2);
    const std::string sha = repo.commit("b.txt", "b\n", "b");
    h.answer("brain", "@@POUSSER\nLa suite\n@@FIN");
    o.tick(h);
    REQUIRE(settle(o, h));
    REQUIRE(o.publishRequest().ci.sha == sha);
    for (int i = 0; i < 3; ++i) o.tick(h);
    CHECK(gh.calls.size() > polls);
    CHECK(o.publishRequest().ci.state == CiState::Watching);
}

// Envoi non confirmé, puis la branche en ligne change avant la relecture.
static void confirmLater(Orchestrator& o, FakeHost& h) {
    // Jusqu'à la fin des relectures : sur une machine chargée, 400 tours ne suffisent pas à git.
    const auto reading = [&] { return o.publishRequest().unconfirmed && o.publishRequest().rechecks > 0; };
    for (int i = 0; i < 400 || (i < 20000 && reading()); ++i) {
        h.t += 30;
        o.tick(h);
        std::this_thread::sleep_for(std::chrono::milliseconds(3));
    }
}

TEST_CASE("publication : envoi non confirmé puis recouvert par un collègue, la version est bien en ligne") {
    PubRepo repo("collegue");
    asGitHub(repo);
    const std::string sha = repo.commit("a.txt", "a\n", "a");
    CutAfterPush gh;
    FakeHost h;
    Orchestrator o;
    startGh(repo, h, o, gh, "@@POUSSER\nLe travail\n@@FIN");
    REQUIRE(repo.remoteHead() == sha);
    const fs::path other = repo.root / "collegue";
    repo.git({"clone", "-q", repo.bare.string(), other.string()}, repo.root);
    repo.git({"config", "user.name", "Autre"}, other);
    repo.git({"config", "user.email", "autre@example.invalid"}, other);
    repo.git({"config", "commit.gpgsign", "false"}, other);
    repo.commit("b.txt", "b\n", "b", other);
    repo.git({"push", "-q", "origin", "main"}, other);
    repo.write("a.txt", "en cours\n");  // travail non validé de l'utilisateur
    const std::string refs = repo.git({"for-each-ref"});
    gh.back = true;
    confirmLater(o, h);
    INFO(o.publishRequest().message);
    CHECK(o.publishRequest().state == PublishState::Published);
    CHECK_FALSE(o.publishRequest().unconfirmed);
    CHECK(repo.git({"for-each-ref"}) == refs);  // ni branche ni référence déplacée
    CHECK(repo.git({"status", "--porcelain"}) == "M a.txt");
}

TEST_CASE("publication : envoi non confirmé, branche en ligne réécrite, reste non confirmée") {
    PubRepo repo("reecrite");
    asGitHub(repo);
    const std::string before = repo.remoteHead();
    repo.commit("a.txt", "a\n", "a");
    CutAfterPush gh;
    FakeHost h;
    Orchestrator o;
    startGh(repo, h, o, gh, "@@POUSSER\nLe travail\n@@FIN");
    repo.git({"update-ref", "refs/heads/main", before}, repo.bare);
    gh.back = true;
    confirmLater(o, h);
    const PublishRequest& p = o.publishRequest();
    CHECK(p.state == PublishState::Published);
    CHECK(p.unconfirmed);
    CHECK(p.message.find("ne contient pas") != std::string::npos);
    h.answer("brain", "@@ATTENDRE");  // il répond à son message en cours : la raison part avec le suivant
    for (int i = 0; i < 4; ++i) o.tick(h);
    CHECK(h.convs["brain"].received.back().find("ne contient pas") != std::string::npos);
}

TEST_CASE("publication : @@ATTENDRE admis tant que l'accord est attendu, sans appel, même après une reprise") {
    PubRepo repo("attente_accord");
    const std::string sha = repo.commit("a.txt", "a\n", "a");
    FakeHost h;
    Orchestrator o;
    startOn(repo, h, o);
    auto& got = h.convs["brain"].received;
    REQUIRE(tickUntil(o, h, [&] { return got.size() == 2; }));
    h.answer("brain", "J'attends votre accord.\n@@ATTENDRE\n@@FIN");
    for (int i = 0; i < 30; ++i) o.tick(h);
    CHECK(got.size() == 2);
    CHECK(o.state == OrchState::Working);
    CHECK(std::string(o.publishWaitLabel()) == "Attend votre accord de publication");

    Orchestrator back;
    back.fromJson(o.toJson());
    back.resume(h);
    for (int i = 0; i < 30; ++i) back.tick(h);
    CHECK(got.size() == 2);
    CHECK(back.state == OrchState::Working);

    REQUIRE(back.publishAccept(h));
    CHECK(std::string(back.publishWaitLabel()) == "Envoi en cours");
    REQUIRE(tickUntil(back, h, [&] { return got.size() == 3; }));
    CHECK(repo.remoteHead() == sha);
    CHECK(got[2].find("Publication faite") != std::string::npos);
    CHECK(std::string(back.publishWaitLabel()).empty());

    // État final transmis, équipe au repos : @@ATTENDRE ne fait plus rien avancer.
    h.answer("brain", "@@ATTENDRE\n@@FIN");
    REQUIRE(tickUntil(back, h, [&] { return got.size() == 4; }));
    CHECK(got[3].find("@@ATTENDRE n'attendrait rien") != std::string::npos);
    for (int i = 0; i < 2; ++i) {
        h.answer("brain", "@@ATTENDRE\n@@FIN");
        for (int t = 0; t < 5; ++t) back.tick(h);
    }
    CHECK(back.state == OrchState::WaitingHuman);
}

TEST_CASE("publication : un refus réveille l'orchestrateur qui attendait") {
    PubRepo repo("attente_refus");
    repo.commit("a.txt", "a\n", "a");
    FakeHost h;
    Orchestrator o;
    startOn(repo, h, o);
    auto& got = h.convs["brain"].received;
    REQUIRE(tickUntil(o, h, [&] { return got.size() == 2; }));
    h.answer("brain", "@@ATTENDRE\n@@FIN");
    for (int i = 0; i < 30; ++i) o.tick(h);
    REQUIRE(got.size() == 2);
    REQUIRE(o.publishRefuse(h));
    REQUIRE(tickUntil(o, h, [&] { return got.size() == 3; }));
    CHECK(got[2].find("refusé la publication") != std::string::npos);
}

TEST_CASE("publication : accord donné avant la réponse, le résultat part sans relance") {
    PubRepo repo("attente_course");
    repo.commit("a.txt", "a\n", "a");
    FakeHost h;
    Orchestrator o;
    startOn(repo, h, o);
    auto& got = h.convs["brain"].received;
    REQUIRE(tickUntil(o, h, [&] { return got.size() == 2; }));
    REQUIRE(o.publishAccept(h));
    REQUIRE(settle(o, h));
    CHECK(got.size() == 2);
    h.answer("brain", "@@ATTENDRE\n@@FIN");
    REQUIRE(tickUntil(o, h, [&] { return got.size() == 3; }));
    CHECK(got[2].find("Publication faite") != std::string::npos);
    CHECK(got[2].find("aucune directive") == std::string::npos);
}

TEST_CASE("publication : @@ATTENDRE pendant la relecture d'un envoi non confirmé, réveil à la confirmation") {
    PubRepo repo("attente_relecture");
    asGitHub(repo);
    repo.commit("a.txt", "a\n", "a");
    CutAfterPush gh;
    FakeHost h;
    Orchestrator o;
    startGh(repo, h, o, gh, "@@POUSSER\nLe travail\n@@FIN");
    auto& got = h.convs["brain"].received;
    REQUIRE(tickUntil(o, h, [&] { return got.size() == 2; }));
    h.answer("brain", "@@ATTENDRE\n@@FIN");
    for (int i = 0; i < 30; ++i) o.tick(h);
    CHECK(got.size() == 2);
    CHECK(o.state == OrchState::Working);
    gh.back = true;
    // L'heure n'avance qu'entre deux commandes git : lentes, elles laissaient expirer l'attente des tests en ligne.
    h.t += kConfirmSeconds;
    for (int i = 0; i < 20000 && got.size() == 2; ++i) {
        if (!o.publishRequest().unconfirmed) h.t += 30;
        o.tick(h);
        std::this_thread::sleep_for(std::chrono::milliseconds(3));
    }
    REQUIRE(got.size() == 3);
    CHECK(got[2].find("non confirmée") == std::string::npos);
    CHECK(got[2].find("aucune directive") == std::string::npos);
}

TEST_CASE("publication : plusieurs distants, le cerveau regarde le dépôt où la version part") {
    PubRepo repo("fork");
    const fs::path fork = repo.root / "fork.git";
    repo.git({"init", "-q", "--bare", "-b", "main", fork.string()}, repo.root);
    repo.git({"remote", "add", "fork", "https://github.com/moi/projet.git"});
    repo.git({"config", "url." + fork.string() + ".insteadOf", "https://github.com/moi/projet.git"});
    asGitHub(repo);
    repo.git({"push", "-q", "-u", "fork", "main"});
    repo.commit("a.txt", "a\n", "a");
    GhRunner gh;
    gh.reply(kRunsBusy);
    FakeHost h;
    h.git = &gh;
    h.projDir = repo.root.string();
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.repoDir = "projet";
    o.settings.publish = kPublishAuto;
    REQUIRE(o.start(h));
    h.answer("brain", "@@POUSSER\nLe travail\n@@FIN");
    o.tick(h);
    REQUIRE(settle(o, h));
    REQUIRE(o.publishRequest().state == PublishState::Published);
    CHECK(o.publishRequest().ci.repo == "moi/projet");
    CHECK(h.brainPrompt.find("-R " + o.publishRequest().ci.repo) != std::string::npos);
}

TEST_CASE("publication : reprise des anciens réglages") {
    auto load = [](bool push, bool isolation) {
        auto j = Orchestrator().toJson();
        j["settings"].erase("publish");
        j["settings"]["brainPush"] = push;
        j["settings"]["isolation"]["enabled"] = isolation;
        Orchestrator o;
        o.fromJson(j);
        return o.settings.publish;
    };
    CHECK(Orchestrator().settings.publish == kPublishAsk);
    CHECK(load(false, false) == kPublishNever);
    CHECK(load(false, true) == kPublishNever);
    CHECK(load(true, false) == kPublishAuto);
    CHECK(load(true, true) == kPublishAsk);
    Orchestrator a;
    a.settings.publish = kPublishNever;
    Orchestrator b;
    b.fromJson(a.toJson());
    CHECK(b.settings.publish == kPublishNever);
    b.applyPrepared(nlohmann::json::parse(R"({"settings":{"brainPush":true}})"));
    CHECK(b.settings.publish == kPublishAuto);
}

TEST_CASE("publication : dépôt GitHub privé créé seulement après l'accord") {
    // Faux exécutant : répond selon la commande (aucun appel à gh ni à GitHub).
    struct ByCommand : PushRunner {
        int start(const std::string& exe, const std::vector<std::string>& args, const std::string& cwd, int t) override {
            std::string c;
            for (auto& a : args) c += " " + a;
            CommandResult r{0, "", "", 0};
            const std::string sha(40, 'a');
            if (c.find("symbolic-ref") != std::string::npos) r.output = "main";
            else if (c.find("rev-parse") != std::string::npos) r.output = sha;
            else if (c.find("config --get") != std::string::npos) r.exitCode = 1;
            else if (c.find("rev-list") != std::string::npos) r.output = "1";
            else if (c.find("refs/heads/main") != std::string::npos && c.find("ls-remote") != std::string::npos)
                r.output = sha + "\trefs/heads/main";  // relecture après l'envoi
            answers = {r};
            return PushRunner::start(exe, args, cwd, t);
        }
        bool ran(const char* s) const {
            for (auto& c : commands)
                if (c.find(s) != std::string::npos) return true;
            return false;
        }
    } git;
    FakeHost h;
    Orchestrator o;
    h.git = &git;
    h.projDir = "C:/Dev/Ia Poker QUANTIQUE/Simulateur";
    o.settings.objective = "x";
    o.settings.createRemote = true;
    REQUIRE(o.start(h));
    CHECK(o.brainPrompt("").find("la première publication le crée") != std::string::npos);
    h.answer("brain", "@@POUSSER\nJalon 1\n@@FIN");
    o.tick(h);
    REQUIRE(settle(o, h));
    CHECK(o.publishRequest().createRepo);
    CHECK(o.publishRequest().repoName == "simulateur");
    CHECK_FALSE(git.ran("repo create"));
    REQUIRE(o.publishAccept(h));
    REQUIRE(settle(o, h));
    CHECK(git.ran("repo create simulateur --private --source"));
    CHECK_FALSE(git.ran("--public"));
    CHECK_FALSE(git.ran("force"));
    CHECK(git.ran(("push --porcelain --no-follow-tags origin " + std::string(40, 'a') + ":refs/heads/main").c_str()));
    CHECK(o.publishRequest().state == PublishState::Published);

    Orchestrator a;
    a.settings.createRemote = true;
    a.settings.remoteName = "poker-quantique";
    Orchestrator b;
    b.fromJson(a.toJson());
    CHECK(b.settings.createRemote);
    CHECK(b.settings.remoteName == "poker-quantique");
    CHECK_FALSE(Orchestrator().settings.createRemote);
}

TEST_CASE("orchestrateur : réglages et consigne préparés pour la session suivante") {
    Orchestrator o;
    o.settings.objective = "Objectif gardé";
    o.settings.agentGit = "";
    auto what = o.applyPrepared(nlohmann::json::parse(R"({"settings":{"agentGit":"commit","createRemote":true},
                                               "note":"Propose un agent 07 CI."})"));
    CHECK(what.find("agentGit") != std::string::npos);
    CHECK(o.settings.agentGit == "commit");
    CHECK(o.settings.createRemote);
    CHECK(o.settings.objective == "Objectif gardé");  // fusion : le reste ne bouge pas
    CHECK(o.preparedNote() == "Propose un agent 07 CI.");
    // La note survit à un enregistrement, puis part une seule fois avec le prochain message au cerveau.
    Orchestrator back;
    back.fromJson(o.toJson());
    CHECK(back.preparedNote() == "Propose un agent 07 CI.");
    FakeHost h;
    REQUIRE(back.start(h));
    REQUIRE(h.convs["brain"].received.size() == 1);
    CHECK(h.convs["brain"].received[0].find("Consigne de l'humain, préparée pour cette session") != std::string::npos);
    CHECK(h.convs["brain"].received[0].find("Propose un agent 07 CI.") != std::string::npos);
    CHECK(back.preparedNote().empty());
    CHECK(o.applyPrepared(nlohmann::json::parse("{}")).empty());
}

TEST_CASE("isolation : noms de branche d'expérience acceptés") {
    CHECK(validTaskBranch("exp/tuiles"));
    CHECK(validTaskBranch("exp/entree-16x9_v2"));
    CHECK_FALSE(validTaskBranch(""));
    CHECK_FALSE(validTaskBranch("orch/integration"));
    CHECK_FALSE(validTaskBranch("exp/../main"));
    CHECK_FALSE(validTaskBranch("exp/a b"));
    CHECK_FALSE(validTaskBranch("-f"));
    CHECK_FALSE(validTaskBranch("exp/"));
}

TEST_CASE("isolation : branche= fait travailler l'agent sur une expérience, committée sans fusion") {
    IsoRepo repo;
    FakeHost h;
    h.projDir = util::pathToUtf8(repo.dir);
    h.git = &repo.runner;
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.isolation.enabled = true;
    o.settings.isolation.verifyCommand = "exit 0";
    REQUIRE(o.start(h));
    CHECK(h.brainPrompt.find("### Branches d'expérience") != std::string::npos);
    h.answer("brain", "@@DELEGUER 01 Modèle | modele=haiku branche=exp/Tuiles-416\nessayer les tuiles\n@@FIN");
    REQUIRE(spin(o, h, [&] { return h.convs["conv:01 Modèle"].received.size() == 1; }));
    CHECK(o.tasks[0].branch == "exp/Tuiles-416");  // casse gardée
    const std::string& task = h.convs["conv:01 Modèle"].received[0];
    CHECK(task.find("`exp/Tuiles-416`") != std::string::npos);
    CHECK(task.find("PAS fusionné") != std::string::npos);
    util::writeFileAtomic(util::pathFromUtf8(h.lastAgentCwd) / "tuiles.txt", "t\n");
    h.answer("conv:01 Modèle", "**Fait** : tuiles");
    REQUIRE(spin(o, h, [&] { return h.convs["brain"].received.size() == 2; }));
    const std::string rep = h.convs["brain"].received[1];
    CHECK(rep.find("**Branche** : travail committé sur `exp/Tuiles-416`") != std::string::npos);
    CHECK(rep.find("NON fusionné") != std::string::npos);
    CHECK_FALSE(std::filesystem::exists(repo.dir / "tuiles.txt"));
    // Produit propre (défaut) : message de commit neutre, sans le nom de l'agent.
    const std::string subject = repo.git({"log", "-1", "--format=%s", "exp/Tuiles-416"}).output;
    CHECK(subject.find("tuiles") != std::string::npos);
    CHECK(subject.find("01 Modèle") == std::string::npos);

    // Nom réservé : refusé sans envoi.
    h.answer("brain", "@@DELEGUER 01 Modèle | branche=orch/integration\nx\n@@FIN");
    REQUIRE(spin(o, h, [&] {
        for (auto& t : o.tasks)
            if (t.branch == "orch/integration" && t.done) return true;
        return false;
    }));
}

// --- Interrompre un agent précis (humain : carte de l'agent ; cerveau : @@INTERROMPRE) -------------------------------

TEST_CASE("orchestrateur : @@INTERROMPRE analysé (raison en tête ou dans le bloc)") {
    Directives d = parseDirectives("Je coupe.\n@@INTERROMPRE 02 Build | piste abandonnée\n@@FIN\n"
                                   "@@INTERROMPRE `03 Check`\nfaite par 01 entre-temps\n@@FIN\n@@ATTENDRE\n@@FIN");
    REQUIRE(d.interrupts.size() == 2);
    CHECK(d.interrupts[0].agent == "02 Build");
    CHECK(d.interrupts[0].reason == "piste abandonnée");
    CHECK(d.interrupts[1].agent == "03 Check");
    CHECK(d.interrupts[1].reason == "faite par 01 entre-temps");
    CHECK(d.wait);
    CHECK_FALSE(d.empty());
}

TEST_CASE("orchestrateur : l'humain interrompt un agent, les autres continuent") {
    FakeHost h;
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.maxParallel = 3;
    REQUIRE(o.start(h));
    h.answer("brain", "@@DELEGUER 01\na\n@@FIN\n@@DELEGUER 02\nb\n@@FIN");
    o.tick(h);
    REQUIRE(o.tasks.size() == 2);
    CHECK(o.canInterrupt("02 Build"));
    CHECK_FALSE(o.canInterrupt("03 Check"));  // aucune tâche
    CHECK(o.interruptAgent(h, "03 Check", "", false) == "aucune tâche en cours ni en file");

    CHECK(o.interruptAgent(h, "02 Build", "fausse piste", false).empty());
    REQUIRE(h.interrupted.size() == 1);
    CHECK(h.interrupted[0] == "conv:02 Build");
    CHECK_FALSE(o.canInterrupt("02 Build"));  // interruption en cours
    CHECK(o.interruptAgent(h, "02 Build", "", false) == "son interruption est déjà en cours");
    o.tick(h);
    CHECK_FALSE(o.tasks[1].done);  // tant que le tour n'est pas coupé

    // Le tour s'arrête (texte partiel) ; 01 travaille encore : compte rendu intermédiaire au cerveau.
    size_t before = h.convs["brain"].received.size();
    h.answer("conv:02 Build", "Je commençais à installer…", 0.2);
    o.tick(h);
    REQUIRE(o.tasks[1].done);
    CHECK(o.tasks[1].failed);
    CHECK(o.tasks[1].stopBy == "humain");
    CHECK_FALSE(o.tasks[0].done);
    REQUIRE(h.convs["brain"].received.size() == before + 1);
    const std::string& rep = h.convs["brain"].received.back();
    CHECK(rep.find("02 Build — INTERROMPUE PAR L'HUMAIN") != std::string::npos);
    CHECK(rep.find("fausse piste") != std::string::npos);
    CHECK(rep.find("Je commençais à installer") != std::string::npos);
    CHECK(rep.find("01 Modèle** — au travail") != std::string::npos);
}

TEST_CASE("orchestrateur : @@INTERROMPRE puis nouvelle tâche pour le même agent") {
    FakeHost h;
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.maxParallel = 3;
    REQUIRE(o.start(h));
    CHECK(h.brainPrompt.find("@@INTERROMPRE") != std::string::npos);
    h.answer("brain", "@@DELEGUER 01\na\n@@FIN\n@@DELEGUER 02\nb\n@@FIN");
    o.tick(h);
    h.answer("conv:01 Modèle", "**Fait** : a");
    o.tick(h);  // compte rendu intermédiaire : 02 travaille encore
    REQUIRE(o.state == OrchState::Thinking);
    h.answer("brain", "b est caduque.\n@@INTERROMPRE 02 | rendue inutile par 01\n@@FIN\n@@DELEGUER 02\nc\n@@FIN");
    o.tick(h);
    REQUIRE(h.interrupted.size() == 1);
    REQUIRE(o.tasks.size() == 2);  // la tâche de 01, déjà rapportée, est purgée par la délégation
    CHECK(o.tasks[0].stopBy == "orchestrateur");
    CHECK_FALSE(o.tasks[1].sent);  // attend la fin de l'interruption
    CHECK(o.tasks[1].waitReason == "attend la fin de sa tâche précédente");
    CHECK(h.convs["conv:02 Build"].received.size() == 1);
    h.answer("conv:02 Build", "", 0.1);
    o.tick(h);
    CHECK(o.tasks[0].done);
    CHECK(o.tasks[1].sent);
    REQUIRE(h.convs["conv:02 Build"].received.size() == 2);
    CHECK(h.convs["conv:02 Build"].received[1].find("c") != std::string::npos);
    h.answer("conv:02 Build", "**Fait** : c");
    o.tick(h);
    const std::string& rep = h.convs["brain"].received.back();
    CHECK(rep.find("INTERROMPUE (à ta demande)") != std::string::npos);
    CHECK(rep.find("rendue inutile par 01") != std::string::npos);
}

TEST_CASE("orchestrateur : interrompre annule aussi les tâches en file") {
    FakeHost h;
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.maxParallel = 1;
    REQUIRE(o.start(h));
    h.answer("brain", "@@DELEGUER 01\na\n@@FIN\n@@DELEGUER 02\nb\n@@FIN");
    o.tick(h);
    REQUIRE_FALSE(o.tasks[1].sent);
    CHECK(o.interruptAgent(h, "02 Build", "plus besoin", false).empty());
    CHECK(o.tasks[1].done);
    CHECK_FALSE(o.tasks[1].reported);  // l'orchestrateur l'apprendra
    CHECK(h.interrupted.empty());
    h.answer("conv:01 Modèle", "**Fait** : a");
    o.tick(h);
    CHECK(h.convs.count("conv:02 Build") == 0);  // jamais partie
    const std::string& rep = h.convs["brain"].received.back();
    CHECK(rep.find("plus besoin") != std::string::npos);
    CHECK(rep.find("pas encore partie") != std::string::npos);
}

TEST_CASE("orchestrateur : tâche coupée depuis la conversation = interrompue par l'humain") {
    FakeHost h;
    Orchestrator o;
    o.settings.objective = "x";
    REQUIRE(o.start(h));
    h.answer("brain", "@@DELEGUER 01\na\n@@FIN");
    o.tick(h);
    auto& a = h.convs["conv:01 Modèle"];
    a.st.interrupts = 1;  // Échap dans sa conversation
    h.answer("conv:01 Modèle", "Début du travail", 0.1);
    o.tick(h);
    REQUIRE(o.tasks[0].done);
    CHECK(o.tasks[0].stopBy == "humain");
    CHECK(h.convs["brain"].received.back().find("INTERROMPUE PAR L'HUMAIN") != std::string::npos);
}

TEST_CASE("orchestrateur : interruption sans effet → processus arrêté au bout de 30 s") {
    FakeHost h;
    Orchestrator o;
    o.settings.objective = "x";
    REQUIRE(o.start(h));
    h.answer("brain", "@@DELEGUER 01\na\n@@FIN");
    o.tick(h);
    CHECK(o.interruptAgent(h, "01 Modèle", "", false).empty());
    h.t += 10;
    o.tick(h);
    CHECK(h.forced.empty());
    h.t += 25;
    o.tick(h);
    REQUIRE(h.forced.size() == 1);
    o.tick(h);  // processus arrêté : relevée au passage suivant
    CHECK(h.forced.size() == 1);
    CHECK(o.tasks[0].done);
    CHECK(o.tasks[0].forced);
}

TEST_CASE("orchestrateur : @@INTERROMPRE refusé si l'humain ne l'autorise pas") {
    FakeHost h;
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.maxParallel = 3;
    o.settings.brainInterrupts = false;
    REQUIRE(o.start(h));
    CHECK(h.brainPrompt.find("@@INTERROMPRE") == std::string::npos);
    h.answer("brain", "@@DELEGUER 01\na\n@@FIN\n@@DELEGUER 02\nb\n@@FIN");
    o.tick(h);
    h.answer("conv:01 Modèle", "**Fait** : a");
    o.tick(h);
    h.answer("brain", "@@INTERROMPRE 02\nstop\n@@FIN\n@@ATTENDRE\n@@FIN");
    o.tick(h);
    CHECK(h.interrupted.empty());
    CHECK(o.tasks[1].stopNote.empty());
    h.answer("conv:02 Build", "**Fait** : b");
    o.tick(h);
    CHECK(h.convs["brain"].received.back().find("n'autorise pas l'orchestrateur à interrompre") != std::string::npos);

    // Réglage persisté
    Orchestrator r;
    r.fromJson(o.toJson());
    CHECK_FALSE(r.settings.brainInterrupts);
}

TEST_CASE("orchestrateur : demandes d'autorisation des agents réglées d'office") {
    CHECK(agentApprovalFor("ask", "Edit") == AgentApproval::Ask);
    CHECK(agentApprovalFor("ask", "AskUserQuestion") == AgentApproval::Ask);
    CHECK(agentApprovalFor("edits", "Write") == AgentApproval::Allow);
    CHECK(agentApprovalFor("edits", "NotebookEdit") == AgentApproval::Allow);
    CHECK(agentApprovalFor("edits", "Bash") == AgentApproval::Ask);
    CHECK(agentApprovalFor("edits", "AskUserQuestion") == AgentApproval::AnswerAlone);
    CHECK(agentApprovalFor("all", "Bash") == AgentApproval::Allow);
    CHECK(agentApprovalFor("all", "WebFetch") == AgentApproval::Allow);
    CHECK(agentApprovalFor("all", "AskUserQuestion") == AgentApproval::AnswerAlone);
    CHECK(agentApprovalFor("", "Edit") == AgentApproval::Ask);  // valeur inconnue : l'humain décide

    Orchestrator o;
    CHECK(o.settings.agentApprovals == "all");  // défaut : tout accepter
    o.settings.agentApprovals = "all";
    Orchestrator r;
    r.fromJson(o.toJson());
    CHECK(r.settings.agentApprovals == "all");
}

// ---------------------------------------------------------------------------
// Bascule sur Claude après un refus de la passerelle des comptes d'IA (16/12, AIDGE MountAIn)
// ---------------------------------------------------------------------------

TEST_CASE("orchestrateur : tour refusé par la passerelle puis renvoyé sur Claude, la tâche attend le vrai compte rendu") {
    FakeHost h;
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.maxParallel = 1;
    REQUIRE(o.start(h));
    h.answer("brain", "@@DELEGUER 02\nPrépare la mesure.\n@@FIN");
    o.tick(h);
    REQUIRE(o.tasks.size() == 1);
    auto& c = h.convs["conv:02 Build"];
    REQUIRE(c.received.size() == 1);

    // La passerelle refuse le tour (« 400 Aucun compte disponible ») : aucun tour compté, renvoi sur Claude en
    // attente — l'hôte (AppOrchHost::status, App::fallbackPending) le présente comme toujours occupé.
    c.st.lastText = "API Error: 400 [ClaudeDesk] Aucun compte disponible pour cette conversation";
    c.st.busy = true;
    o.tick(h);
    CHECK_FALSE(o.tasks[0].done);
    CHECK_FALSE(o.tasks[0].failed);

    // Claude refait le tour et rend son compte rendu : c'est lui qui est relevé.
    h.answer("conv:02 Build", "**Fait** : mesure préparée.");
    o.tick(h);
    REQUIRE(o.tasks.size() >= 1);
    CHECK(o.tasks[0].done);
    CHECK_FALSE(o.tasks[0].failed);
    CHECK(o.tasks[0].report.find("mesure préparée") != std::string::npos);
    CHECK(o.tasks[0].report.find("Aucun compte disponible") == std::string::npos);
}

// ---------------------------------------------------------------------------
// Retours de l'orchestrateur d'AIDGE (17/12) : consultation, coûts, réservations, tâches de fond, comptes rendus
// ---------------------------------------------------------------------------

TEST_CASE("orchestrateur : fichiers lus, motifs de réservation") {
    Entry r;
    r.kind = EntryKind::ToolUse, r.toolName = "Read", r.time = 200;
    r.toolInput = "{\n  \"file_path\": \"C:\\\\Dev\\\\P\\\\docs\\\\FAITS.md\"\n}";
    Entry w = r;
    w.toolName = "Edit", w.toolInput = "{\n  \"file_path\": \"C:\\\\Dev\\\\P\\\\src\\\\a.cpp\"\n}";
    auto reads = fileReadsSince({r, w}, 0, "C:/Dev/P");
    REQUIRE(reads.size() == 1);
    CHECK(reads[0].path == "docs/FAITS.md");
    CHECK(fileEditsSince({r, w}, 0, "C:/Dev/P")[0].path == "src/a.cpp");

    CHECK(pathMatchesPattern("docs/FAITS.md", "docs\\faits.md"));
    CHECK(pathMatchesPattern("src/mine/**", "src/mine/a/b.cpp"));
    CHECK(pathMatchesPattern("src/*.cpp", "src/a.cpp"));
    CHECK_FALSE(pathMatchesPattern("src/*.cpp", "src/x/a.cpp"));
    CHECK(pathMatchesPattern("docs/rapport", "docs/rapport/sortie/x.pdf"));  // dossier sans joker
    CHECK(pathMatchesPattern("docs/", "docs/PLAN.md"));
    CHECK_FALSE(pathMatchesPattern("docs/PLAN.md", "docs/PLAN.md.bak"));
    CHECK(pathPatternsOverlap("docs/FAITS.md", "docs/**"));
    CHECK(pathPatternsOverlap("src/mine/**", "src/*/x.cpp"));
    CHECK_FALSE(pathPatternsOverlap("docs/FAITS.md", "docs/PISTES.md"));
    CHECK_FALSE(pathPatternsOverlap("src/a/**", "src/b/**"));
}

TEST_CASE("orchestrateur : fichiers= et @@TACHE_DE_FOND analysés") {
    Directives d = parseDirectives("@@DELEGUER 02 Build | modele=haiku fichiers=docs/FAITS.md,src/Mine/** effort=low\nX.\n@@FIN\n"
                                   "@@TACHE_DE_FOND 03 Check | delai=6h\n```bash\npython eval.py --full\n```\n@@FIN\n"
                                   "@@TÂCHE DE FOND\nmake bench\n@@FIN\n"
                                   "@@TACHE_LOCALE\n{\"id\":\"t1\"}\n@@FIN");
    REQUIRE(d.delegations.size() == 1);
    CHECK(d.delegations[0].model == "haiku");
    CHECK(d.delegations[0].effort == "low");
    REQUIRE(d.delegations[0].reserve.size() == 2);
    CHECK(d.delegations[0].reserve[1] == "src/Mine/**");
    REQUIRE(d.jobs.size() == 2);
    CHECK(d.jobs[0].agent == "03 Check");
    CHECK(d.jobs[0].timeoutMinutes == 360);
    CHECK(d.jobs[0].command == "python eval.py --full");
    CHECK(d.jobs[1].agent.empty());
    CHECK(d.jobs[1].command == "make bench");
    // @@TACHE_LOCALE reste une tâche typée (le mot-clé commence pareil).
    CHECK(d.localTasks.size() + d.localTaskErrors.size() == 1);
    CHECK_FALSE(d.empty());
}

TEST_CASE("orchestrateur : un fichier réservé met en file la tâche qui le réclame aussi") {
    FakeHost h;
    Orchestrator o;
    o.settings.objective = "x";
    REQUIRE(o.start(h));
    h.answer("brain", "@@DELEGUER 01 Modèle | fichiers=docs/FAITS.md\nA.\n@@FIN\n"
                      "@@DELEGUER 02 Build | fichiers=docs/**\nB.\n@@FIN\n"
                      "@@DELEGUER 03 Check | fichiers=src/check.py\nC.\n@@FIN");
    o.tick(h);
    REQUIRE(o.tasks.size() == 3);
    CHECK(o.tasks[0].sent);
    CHECK(h.convs["conv:01 Modèle"].received[0].find("Fichiers réservés pour cette tâche** : `docs/FAITS.md`") !=
          std::string::npos);
    CHECK_FALSE(o.tasks[1].sent);  // docs/** recoupe docs/FAITS.md
    CHECK(o.tasks[1].waitReason.find("réservé par 01 Modèle") != std::string::npos);
    CHECK(o.tasks[2].sent);
    h.answer("conv:01 Modèle", "**Fait** : A.");
    o.tick(h);
    CHECK(o.tasks[1].sent);  // la réservation est levée
    // Sauvegarde
    Orchestrator o2;
    o2.fromJson(o.toJson());
    CHECK(o2.tasks[1].reserve == std::vector<std::string>{"docs/**"});
}

TEST_CASE("orchestrateur : la file d'attente est annoncée avec sa position et sa raison") {
    FakeHost h;
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.maxParallel = 2;
    REQUIRE(o.start(h));
    h.answer("brain", "@@DELEGUER 01 Modèle | fichiers=docs/**\nA.\n@@FIN\n@@DELEGUER 02 Build | fichiers=docs/a.md\nB.\n@@FIN\n"
                      "@@DELEGUER 03 Check\nC.\n@@FIN\n@@DELEGUER 01 Modèle\nD.\n@@FIN");
    o.tick(h);
    h.answer("conv:03 Check", "**Fait** : C.");
    o.tick(h);
    const std::string& r = h.convs["brain"].received.back();
    CHECK(r.find("en file, position 1 : attend `docs/a.md` (réservé par 01 Modèle) : B.") != std::string::npos);
    CHECK(r.find("en file, position 2 : attend la fin de sa tâche précédente : D.") != std::string::npos);
}

TEST_CASE("orchestrateur : écart aux fichiers réservés signalé sous le compte rendu") {
    FakeHost h;
    Orchestrator o;
    o.settings.objective = "x";
    REQUIRE(o.start(h));
    h.answer("brain", "@@DELEGUER 01 Modèle | fichiers=src/a/**\nA.\n@@FIN");
    o.tick(h);
    h.edits["conv:01 Modèle"] = {{"src/a/ok.cpp", 1001}, {"_captures/x.png", 1001}, {"/tmp/essai.py", 1001}};
    for (int i = 1; i <= 7; ++i) h.edits["conv:01 Modèle"].push_back({"hors" + std::to_string(i) + ".txt", 1002});
    h.edits["conv:01 Modèle"].push_back({"hors1.txt", 1003});
    h.t = 1010;
    h.answer("conv:01 Modèle", "**Fait** : A.");
    o.tick(h);
    const std::string& r = h.convs["brain"].received.back();
    CHECK(r.find("**Fait** : A.\nHors des fichiers réservés : `hors1.txt`, `hors2.txt`, `hors3.txt`, `hors4.txt`, `hors5.txt` "
                 "et 2 autre(s)\n") != std::string::npos);
}

TEST_CASE("orchestrateur : alerte de concurrence limitée à ce que la tâche a lu, modifié ou réservé") {
    FakeHost h;
    Orchestrator o;
    o.settings.objective = "x";
    REQUIRE(o.start(h));
    h.answer("brain", "@@DELEGUER 01 Modèle\nA.\n@@FIN\n@@DELEGUER 02 Build\nB.\n@@FIN");
    o.tick(h);
    h.reads["conv:02 Build"] = {{"src/lire_dual.py", 1002}};
    h.edits["conv:01 Modèle"] = {{"docs/PISTES.md", 1005}, {"src/lire_dual.py", 1006}};
    h.t = 1010;
    h.answer("conv:02 Build", "**Fait** : B.");
    o.tick(h);
    const std::string& r = h.convs["brain"].received.back();
    CHECK(r.find("`src/lire_dual.py` (01 Modèle, lu par cette tâche)") != std::string::npos);
    CHECK(r.find("PISTES.md") == std::string::npos);  // document qu'elle n'a pas lu : tu
}

TEST_CASE("orchestrateur : les comptes gratuits sont hors des coûts observés") {
    FakeHost h;
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.maxParallel = 3;
    REQUIRE(o.start(h));
    h.answer("brain", "@@DELEGUER 01 Modèle\nA.\n@@FIN\n@@DELEGUER 02 Build\nB.\n@@FIN\n@@DELEGUER 03 Check\nC.\n@@FIN");
    o.tick(h);
    for (auto* a : {"conv:01 Modèle", "conv:02 Build"}) h.convs[a].st.apiCalls = 10;
    h.convs["conv:03 Check"].st.apiCalls = 10;
    h.convs["conv:03 Check"].st.freeAccount = true;
    h.answer("conv:01 Modèle", "Fait A.", 0.3);
    h.answer("conv:02 Build", "Fait B.", 0.3);
    h.answer("conv:03 Check", "Fait C.", 5.0);
    for (auto& t : o.tasks)
        if (t.agent == "03 Check") t.freeAccount = true;  // relevé à l'envoi dans l'appli
    o.tick(h);
    o.tick(h);
    const std::string& rep = h.convs["brain"].received.back();
    CHECK(rep.find("estimation incertaine (2 tâches)") != std::string::npos);
    CHECK(rep.find("Hors moyennes : 1 tâche(s) servie(s) par un compte gratuit") != std::string::npos);
}

TEST_CASE("orchestrateur : compte rendu sans doublon « [Erreur] » du même texte") {
    auto mk = [](EntryKind k, const std::string& t) {
        Entry e;
        e.kind = k, e.text = t;
        return e;
    };
    std::vector<Entry> e = {mk(EntryKind::User, "tâche"), mk(EntryKind::Assistant, "**Fait** : rapport."),
                            mk(EntryKind::Error, "**Fait** : rapport.")};
    CHECK(finalTurnText(e) == "**Fait** : rapport.");
    CHECK(lastTurnText(e) == "**Fait** : rapport.");
    e.back().text = "Délai dépassé";
    CHECK(lastTurnText(e).find("[Erreur] Délai dépassé") != std::string::npos);
}

TEST_CASE("orchestrateur : commandes de consultation listées, worktrees lisibles par le cerveau") {
    auto& rules = brainReadCommands();
    for (const char* c : {"Bash(git ls-tree:*)", "Bash(git show:*)", "Bash(git worktree list:*)", "Bash(tail:*)", "Bash(ls:*)"})
        CHECK(std::find(rules.begin(), rules.end(), c) != rules.end());
    FakeHost h;
    Orchestrator o;
    o.settings.objective = "x";
    REQUIRE(o.start(h));
    CHECK(h.brainPrompt.find("`git ls-tree`") != std::string::npos);
    CHECK(h.brainPrompt.find("UNE par appel") != std::string::npos);
    CHECK(h.brainDirs.empty());  // sans isolation, rien de plus
    o.settings.isolation.enabled = true;
    o.integ.repoDir = "C:/Dev/Projet";
    CHECK(o.brainDirs("") == std::vector<std::string>{"C:/Dev/Projet.agents"});
    CHECK(o.brainPrompt("").find("`_captures/`") != std::string::npos);
}

TEST_CASE("orchestrateur : tâche de fond suivie par ClaudeDesk, résultat au compte rendu") {
    namespace fs = std::filesystem;
    fs::path dir = fs::temp_directory_path() / ("claudedesk_test_fond_" + util::newUuid().substr(0, 8));
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir);
    PushRunner run;
    FakeHost h;
    h.git = &run;
    h.projDir = util::pathToUtf8(dir);
    Orchestrator o;
    o.settings.objective = "x";
    REQUIRE(o.start(h));
    h.answer("brain", "@@TACHE_DE_FOND 03 Check | delai=2h\npython eval.py\n@@FIN\n@@ATTENDRE\n@@FIN");
    run.pending.clear();
    // La commande ne se termine pas tout de suite : la réponse n'est donnée qu'au poll suivant.
    run.answers = {};
    o.tick(h);
    REQUIRE(o.jobs.size() == 1);
    CHECK(o.jobs[0].running());
    CHECK(o.jobs[0].agent == "03 Check");
    CHECK(o.jobs[0].timeoutMinutes == 120);
    CHECK(o.jobs[0].output == "_fond/1-03-check.log");
    REQUIRE(run.commands.size() == 1);
    CHECK(run.commands[0].find("python eval.py") != std::string::npos);
    CHECK(fs::exists(dir / "_fond" / ".gitignore"));
    CHECK(o.state == OrchState::Working);  // @@ATTENDRE attend la tâche de fond
    run.pending.clear();                    // toujours en cours
    o.tick(h);
    CHECK(h.convs["brain"].received.size() == 1);
    // Reprise après une pause : la tâche de fond est rappelée au cerveau.
    CHECK(o.jobsRunning() == 1);
    // Fin : sortie écrite par la commande, résultat transmis.
    util::writeFileAtomic(dir / "_fond" / "1-03-check.log", "époque 1\nprécision 0,91\n");
    run.pending[o.jobs[0].op] = CommandResult{0, "", "", 3600};
    o.tick(h);
    o.tick(h);
    REQUIRE(h.convs["brain"].received.size() == 2);
    const std::string& r = h.convs["brain"].received[1];
    CHECK(r.find("Tâche de fond n° 1 (03 Check) — terminée (code 0)") != std::string::npos);
    CHECK(r.find("précision 0,91") != std::string::npos);
    CHECK(o.jobs.empty());  // rapportée
    // Désactivées : refus expliqué au cerveau.
    o.settings.backgroundJobs = false;
    h.answer("brain", "@@TACHE_DE_FOND\nmake\n@@FIN\n@@ATTENDRE\n@@FIN");
    o.tick(h);
    CHECK(o.jobs.empty());
    fs::remove_all(dir, ec);
}

TEST_CASE("orchestrateur : compte rendu long enregistré en entier, extrait transmis") {
    namespace fs = std::filesystem;
    fs::path dir = fs::temp_directory_path() / ("claudedesk_test_cr_" + util::newUuid().substr(0, 8));
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir);
    FakeHost h;
    h.projDir = util::pathToUtf8(dir);
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.reportMaxChars = 1000;
    REQUIRE(o.start(h));
    h.answer("brain", "@@DELEGUER 01 Modèle\nA.\n@@FIN");
    o.tick(h);
    std::string longReport = "Préambule.\n" + std::string(3000, 'x') + "\n**Fait** : A fini.";
    h.answer("conv:01 Modèle", longReport);
    o.tick(h);
    const std::string& r = h.convs["brain"].received.back();
    REQUIRE(!o.tasks.empty());
    REQUIRE(!o.tasks[0].reportFile.empty());
    CHECK(r.find("Texte complet : `" + o.tasks[0].reportFile + "`") != std::string::npos);
    std::string saved;
    CHECK(util::readFile(dir / util::pathFromUtf8(o.tasks[0].reportFile), saved));
    CHECK(saved.find(longReport) != std::string::npos);
    // Le compte rendu précède la consigne ; la mesure reste dans les cinq premières lignes.
    CHECK(saved.find(longReport) < saved.find("**Tâche :**"));
    CHECK(saved.find("<!-- mesure ") < saved.find(longReport));
    CHECK(fs::exists(dir / ".claudedesk" / "comptes-rendus" / ".gitignore"));
    fs::remove_all(dir, ec);
}

TEST_CASE("orchestrateur : les comptes rendus de deux orchestrations se distinguent par leur nom") {
    namespace fs = std::filesystem;
    fs::path dir = fs::temp_directory_path() / ("claudedesk_test_noms_" + util::newUuid().substr(0, 8));
    fs::create_directories(dir);
    auto run = [&](int64_t at) {
        FakeHost h;
        h.t = at;
        h.projDir = util::pathToUtf8(dir);
        Orchestrator o;
        o.settings.objective = "x";
        REQUIRE(o.start(h));
        h.answer("brain", "@@DELEGUER 01 Modèle\nA.\n@@FIN");
        o.tick(h);
        h.answer("conv:01 Modèle", "Fait.");
        o.tick(h);
        REQUIRE(!o.tasks.empty());
        return o.tasks[0].reportFile;
    };
    CHECK(run(1000).find("comptes-rendus/o1000-c1-01-modele-1000.md") != std::string::npos);
    CHECK(run(2000).find("comptes-rendus/o2000-c1-01-modele-2000.md") != std::string::npos);
    std::error_code ec;
    fs::remove_all(dir, ec);
}

TEST_CASE("compte rendu : ligne de mesure en tête, valeurs inconnues omises") {
    namespace fs = std::filesystem;
    fs::path dir = fs::temp_directory_path() / ("claudedesk_test_mesure_" + util::newUuid().substr(0, 8));
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir);
    FakeHost h;
    h.projDir = util::pathToUtf8(dir);
    Orchestrator o;
    o.settings.objective = "x";
    REQUIRE(o.start(h));
    h.answer("brain", "@@DELEGUER 01 Modèle\nA.\n@@FIN");
    o.tick(h);
    h.answer("conv:01 Modèle", "Fait : modifié Orchestrator.cpp.");
    o.tick(h);
    REQUIRE(!o.tasks.empty());
    REQUIRE(!o.tasks[0].reportFile.empty());
    std::string txt;
    REQUIRE(util::readFile(dir / util::pathFromUtf8(o.tasks[0].reportFile), txt));
    const std::string debut = "<!-- mesure ";
    const auto p = txt.find(debut);
    REQUIRE(p != std::string::npos);
    CHECK(txt.find("**Tâche :**") > p);  // en tête, sous le titre
    const auto q = txt.find(" -->", p);
    REQUIRE(q != std::string::npos);
    const auto j = nlohmann::json::parse(txt.substr(p + debut.size(), q - p - debut.size()));
    const OrchTask& t = o.tasks[0];
    CHECK(j.value("etat", "") == "reussie");
    // Une valeur inconnue (nulle ou vide) est absente, jamais à 0.
    CHECK(j.contains("cout") == (t.cost > 0));
    CHECK(j.contains("appels") == (t.calls > 0));
    CHECK(j.contains("contexte") == (t.contextEnd > 0));
    CHECK(j.contains("modele") == !t.model.empty());
    CHECK(j.contains("effort") == !t.effort.empty());
    CHECK(j.contains("duree_s") == (t.sentAt > 0 && t.doneAt >= t.sentAt));
    fs::remove_all(dir, ec);
}

TEST_CASE("util : lien de dossier (jonction sous Windows)") {
    namespace fs = std::filesystem;
    fs::path root = fs::temp_directory_path() / ("claudedesk_test_lien_" + util::newUuid().substr(0, 8));
    std::error_code ec;
    fs::remove(root / "wt" / "_captures", ec);  // le lien d'abord : remove_all pourrait le traverser
    fs::remove_all(root, ec);
    fs::create_directories(root / "projet" / "_captures");
    fs::create_directories(root / "wt");
    std::string err;
    REQUIRE_MESSAGE(util::linkDirectory(root / "projet" / "_captures", root / "wt" / "_captures", &err), err);
    CHECK(util::isDirectoryLink(root / "wt" / "_captures"));
    CHECK_FALSE(util::isDirectoryLink(root / "projet" / "_captures"));
    CHECK(util::writeFileAtomic(root / "wt" / "_captures" / "a.png", "img"));
    std::string got;
    CHECK(util::readFile(root / "projet" / "_captures" / "a.png", got));
    CHECK(got == "img");
    fs::remove(root / "wt" / "_captures", ec);  // retire le lien seul
    CHECK(fs::exists(root / "projet" / "_captures" / "a.png"));
    fs::remove_all(root, ec);
}

// ---------------------------------------------------------------------------
// Super agents
// ---------------------------------------------------------------------------

TEST_CASE("super agents : directive @@NOUVEAU_SUPER_AGENT (variantes d'écriture)") {
    Directives d = parseDirectives(
        "@@NOUVEAU_SUPER_AGENT **10 Pilote ML** | equipe=01, 02 Build\nPourquoi : pipeline.\nFiche.\n@@FIN\n"
        "@@NOUVEAU SUPER AGENT 11 Rédaction\nPourquoi : rapport.\n- **Équipe** : 03 Check, 04 Docs\n@@FIN\n"
        "@@NOUVEL_AGENT Superviseur\nPourquoi : un agent ordinaire.\n@@FIN");
    REQUIRE(d.newAgents.size() == 3);
    CHECK(d.newAgents[0].super);
    CHECK(d.newAgents[0].name == "10 Pilote ML");
    CHECK(d.newAgents[0].team == std::vector<std::string>{"01", "02 Build"});
    CHECK(d.newAgents[1].super);
    CHECK(d.newAgents[1].name == "11 Rédaction");
    CHECK(d.newAgents[1].team == std::vector<std::string>{"03 Check", "04 Docs"});
    CHECK_FALSE(d.newAgents[2].super);  // « Superviseur » n'est pas un mot-clé
    CHECK(d.newAgents[2].name == "Superviseur");
    auto segs = splitDirectiveSegments("@@NOUVEAU_SUPER_AGENT 10 Pilote | equipe=01\nx\n@@FIN");
    REQUIRE(segs.size() == 1);
    CHECK(segs[0].kind == TextSegment::NewAgent);
}

namespace {
// Équipe de test : un super agent « 10 Pilote » qui dirige 01 et 02 ; 03 reste au cerveau.
void withPilot(FakeHost& h, Orchestrator& o) {
    h.agentList.push_back({"10 Pilote", "coordonne le pipeline"});
    o.settings.objective = "Livrer le pipeline";
    o.settings.maxParallel = 2;
    o.settings.superAgents = {{"10 Pilote", {"01 Modèle", "02 Build"}}};
}
}  // namespace

TEST_CASE("super agents : mission complète, la sous-équipe rend compte au super agent, pas au cerveau") {
    FakeHost h;
    Orchestrator o;
    withPilot(h, o);
    REQUIRE(o.start(h));
    CHECK(h.brainPrompt.find("## Super agents") != std::string::npos);
    CHECK(h.convs["brain"].received[0].find("**super agent** (dirige 01 Modèle, 02 Build)") != std::string::npos);
    CHECK(h.convs["brain"].received[0].find("(sous-équipe de 10 Pilote)") != std::string::npos);

    h.answer("brain", "@@DELEGUER 10 Pilote\nMission : chaîne complète, tests verts.\n@@FIN");
    o.tick(h);
    REQUIRE(o.tasks.size() == 1);
    CHECK(o.tasks[0].mission);
    auto& pilot = h.convs["conv:10 Pilote"];
    REQUIRE(pilot.received.size() == 1);
    CHECK(pilot.received[0].find("Tu es **super agent**") != std::string::npos);
    CHECK(pilot.received[0].find("chaîne complète, tests verts.") != std::string::npos);
    CHECK(pilot.received[0].find("- **01 Modèle**") != std::string::npos);
    CHECK(pilot.last.coordinator);
    CHECK(pilot.last.permissionMode == "dontAsk");  // lecture seule, comme le cerveau
    CHECK(pilot.last.model == "sonnet");            // défaut des super agents
    CHECK_FALSE(pilot.last.tools.empty());

    // Il délègue à sa sous-équipe (et tente un agent hors équipe).
    h.answer("conv:10 Pilote",
             "@@DELEGUER 01 | modele=haiku\nÉcris le modèle.\n@@FIN\n@@DELEGUER 02 Build\nCompile.\n@@FIN\n"
             "@@DELEGUER 03 Check\nVérifie.\n@@FIN");
    o.tick(h);
    CHECK(h.convs["conv:01 Modèle"].received.size() == 1);
    CHECK(h.convs["conv:02 Build"].received.size() == 1);
    CHECK(h.convs.count("conv:03 Check") == 0);
    CHECK(h.convs["conv:01 Modèle"].last.model == "haiku");
    CHECK(o.tasksInFlight() == 3);  // mission + 2 sous-tâches
    CHECK(h.convs["brain"].received.size() == 1);

    // 01 finit, 02 travaille : compte rendu intermédiaire au super agent (01 est libre).
    h.answer("conv:01 Modèle", "**Fait** : modèle écrit.");
    o.tick(h);
    REQUIRE(pilot.received.size() == 2);
    CHECK(pilot.received[1].find("modèle écrit") != std::string::npos);
    CHECK(pilot.received[1].find("ne fait pas partie de ta sous-équipe") != std::string::npos);
    CHECK(pilot.received[1].find("Toujours en cours") != std::string::npos);
    CHECK(h.convs["brain"].received.size() == 1);  // le cerveau n'en sait rien

    h.answer("conv:10 Pilote", "J'attends 02.\n@@ATTENDRE\n@@FIN");
    o.tick(h);
    CHECK(pilot.received.size() == 2);

    h.answer("conv:02 Build", "**Fait** : compilé, 12 tests verts.");
    o.tick(h);
    REQUIRE(pilot.received.size() == 3);
    CHECK(pilot.received[2].find("12 tests verts") != std::string::npos);
    CHECK(h.convs["brain"].received.size() == 1);

    h.answer("conv:10 Pilote", "@@TERMINE\n**Fait** : chaîne livrée.\n**Vérifié** : 12 tests verts.\n@@FIN");
    o.tick(h);
    CHECK(o.state == OrchState::Thinking);
    REQUIRE(h.convs["brain"].received.size() == 2);
    const std::string& rep = h.convs["brain"].received[1];
    CHECK(rep.find("10 Pilote (super agent) — MISSION") != std::string::npos);
    CHECK(rep.find("chaîne livrée") != std::string::npos);
    CHECK(rep.find("2 sous-tâche(s)") != std::string::npos);
    CHECK(rep.find("modèle écrit") == std::string::npos);  // les comptes rendus de la sous-équipe restent chez lui
    // Coût : cerveau 0,5 + super agent 3 tours × 0,5 + 2 sous-tâches × 0,5
    CHECK(o.spentUsd == doctest::Approx(3.0));
}

TEST_CASE("super agents : une mission ne prend pas de place, sa sous-équipe si") {
    FakeHost h;
    Orchestrator o;
    withPilot(h, o);
    o.settings.maxParallel = 1;
    REQUIRE(o.start(h));
    h.answer("brain", "@@DELEGUER 10 Pilote\nMission.\n@@FIN\n@@DELEGUER 03 Check\nVérifie.\n@@FIN");
    o.tick(h);
    CHECK(h.convs["conv:10 Pilote"].received.size() == 1);
    CHECK(h.convs["conv:03 Check"].received.size() == 1);  // la mission n'a pas pris la seule place
    h.answer("conv:10 Pilote", "@@DELEGUER 01\nÉcris.\n@@FIN");
    o.tick(h);
    CHECK(h.convs.count("conv:01 Modèle") == 0);  // 03 occupe la place
    h.answer("conv:03 Check", "**Fait** : vérifié.");
    o.tick(h);
    CHECK(h.convs["conv:01 Modèle"].received.size() == 1);
}

// Mission lancée, le chef d'équipe répond `reply`.
static void pilotAnswers(FakeHost& h, Orchestrator& o, const std::string& reply) {
    withPilot(h, o);
    REQUIRE(o.start(h));
    h.answer("brain", "@@DELEGUER 10 Pilote\nMission.\n@@FIN");
    o.tick(h);
    h.answer("conv:10 Pilote", reply);
    o.tick(h);
    o.tick(h);
}

TEST_CASE("super agents : apres= enchaîne la sous-équipe sans réveiller le chef d'équipe") {
    FakeHost h;
    Orchestrator o;
    pilotAnswers(h, o, "@@DELEGUER 01\nPrépare.\n@@FIN\n@@DELEGUER 02 | apres=01\nMesure.\n@@FIN");
    CHECK(h.convs.count("conv:02 Build") == 0);  // attend la fin de 01
    h.answer("conv:01 Modèle", "**Fait** : préparé\n**Vérifié** : `make` → 0 erreur");
    o.tick(h);
    o.tick(h);
    CHECK(h.convs["conv:02 Build"].received.size() == 1);
    CHECK(h.convs["conv:10 Pilote"].received.size() == 1);  // simple relais
    h.answer("conv:02 Build", "**Fait** : mesuré\n**Vérifié** : 12 tests verts");
    o.tick(h);
    REQUIRE(h.convs["conv:10 Pilote"].received.size() == 2);
    const std::string rep = h.convs["conv:10 Pilote"].received[1];
    CHECK(rep.find("## 01 Modèle") != std::string::npos);
    CHECK(rep.find("## 02 Build") != std::string::npos);
}

TEST_CASE("super agents : le protocole du chef d'équipe annonce apres= et ressource=") {
    FakeHost h;
    Orchestrator o;
    withPilot(h, o);
    REQUIRE(o.start(h));
    h.answer("brain", "@@DELEGUER 10 Pilote\nMission.\n@@FIN");
    o.tick(h);
    REQUIRE(h.convs["conv:10 Pilote"].received.size() == 1);
    const std::string& mission = h.convs["conv:10 Pilote"].received[0];
    CHECK(mission.find("apres=<membre>") != std::string::npos);
    CHECK(mission.find("ressource=<nom>") != std::string::npos);
}

TEST_CASE("super agents : apres= annulé si la tâche attendue échoue ou est interrompue") {
    FakeHost h;
    Orchestrator o;
    pilotAnswers(h, o, "@@DELEGUER 01\nPrépare.\n@@FIN\n@@DELEGUER 02 | apres=01\nMesure.\n@@FIN");
    SUBCASE("échec") { h.convs["conv:01 Modèle"].st.busy = false; }  // processus arrêté sans finir son tour
    SUBCASE("interruption") { REQUIRE(o.interruptAgent(h, "01 Modèle", "inutile", false).empty()); }
    for (int i = 0; i < 4; ++i) o.tick(h);
    if (h.convs["conv:01 Modèle"].st.busy) h.answer("conv:01 Modèle", "**Fait** : arrêté.");
    o.tick(h);
    o.tick(h);
    CHECK(h.convs.count("conv:02 Build") == 0);
    REQUIRE(h.convs["conv:10 Pilote"].received.size() >= 2);
    CHECK(h.convs["conv:10 Pilote"].received.back().find("Non lancée") != std::string::npos);
    CHECK(h.convs["brain"].received.size() == 1);
}

TEST_CASE("super agents : ressource=, fichiers= et tests= suivent la sous-tâche") {
    FakeHost h;
    Orchestrator o;
    pilotAnswers(h, o, "@@DELEGUER 01 | ressource=carte fichiers=src/a/** tests=make\na\n@@FIN\n"
                       "@@DELEGUER 02 | ressource=carte\nb\n@@FIN");
    CHECK(h.convs.count("conv:02 Build") == 0);
    REQUIRE(o.tasks.size() == 3);
    CHECK(o.tasks[1].resources == std::vector<std::string>{"carte"});
    CHECK(o.tasks[1].reserve == std::vector<std::string>{"src/a/**"});
    CHECK(o.tasks[1].tests == "make");
    CHECK(o.tasks[2].waitReason.find("carte") != std::string::npos);
}

TEST_CASE("super agents : rechargement en pleine mission") {
    FakeHost h;
    Orchestrator o;
    withPilot(h, o);
    REQUIRE(o.start(h));
    h.answer("brain", "@@DELEGUER 10 Pilote\nMission.\n@@FIN");
    o.tick(h);
    h.answer("conv:10 Pilote", "@@DELEGUER 02\nCompile.\n@@FIN");
    o.tick(h);
    Orchestrator o2;
    o2.fromJson(o.toJson());
    REQUIRE(o2.settings.superAgents.size() == 1);
    CHECK(o2.settings.superAgents[0].team == std::vector<std::string>{"01 Modèle", "02 Build"});
    REQUIRE(o2.tasks.size() == 2);
    CHECK(o2.tasks[0].mission);
    CHECK(o2.tasks[0].awaiting);
    CHECK(o2.tasks[1].parent == "10 Pilote");
    CHECK(o2.tasks[1].forParent);
    // Reprise : le super agent qui attend sa sous-équipe n'est pas relancé.
    o2.resume(h);
    size_t before = h.convs["conv:10 Pilote"].received.size();
    o2.tick(h);
    CHECK(h.convs["conv:10 Pilote"].received.size() == before);
}

TEST_CASE("super agents : interrompre le super agent rend sa sous-équipe au cerveau") {
    FakeHost h;
    Orchestrator o;
    withPilot(h, o);
    REQUIRE(o.start(h));
    h.answer("brain", "@@DELEGUER 10 Pilote\nMission.\n@@FIN");
    o.tick(h);
    h.answer("conv:10 Pilote", "@@DELEGUER 01\nÉcris.\n@@FIN\n@@DELEGUER 01\nPuis teste.\n@@FIN");
    o.tick(h);
    CHECK(o.interruptAgent(h, "10 Pilote", "changement de plan", false).empty());
    o.tick(h);
    for (auto& t : o.tasks) CHECK_FALSE(t.forParent);
    // La mission interrompue et la 2e sous-tâche annulée (elle attendait la 1re) partent au cerveau tout de suite.
    REQUIRE(h.convs["brain"].received.size() == 2);
    CHECK(h.convs["brain"].received[1].find("INTERROMPUE PAR L'HUMAIN") != std::string::npos);
    CHECK(h.convs["brain"].received[1].find("Annulée avant son départ") != std::string::npos);
    h.answer("brain", "@@ATTENDRE\n@@FIN");
    o.tick(h);
    // La 1re, déjà lancée, finit et revient au cerveau.
    h.answer("conv:01 Modèle", "**Fait** : écrit.");
    o.tick(h);
    REQUIRE(h.convs["brain"].received.size() == 3);
    const std::string& rep = h.convs["brain"].received[2];
    CHECK(rep.find("tâche lancée par 10 Pilote") != std::string::npos);
    CHECK(rep.find("écrit.") != std::string::npos);
}

TEST_CASE("super agents : plafond de séries, puis conclusion imposée") {
    FakeHost h;
    Orchestrator o;
    withPilot(h, o);
    o.settings.superMaxRounds = 1;
    REQUIRE(o.start(h));
    h.answer("brain", "@@DELEGUER 10 Pilote\nMission.\n@@FIN");
    o.tick(h);
    h.answer("conv:10 Pilote", "@@DELEGUER 01\nÉcris.\n@@FIN");
    o.tick(h);
    h.answer("conv:01 Modèle", "**Fait** : écrit.");
    o.tick(h);
    auto& pilot = h.convs["conv:10 Pilote"];
    REQUIRE(pilot.received.size() == 2);
    CHECK(pilot.received[1].find("Dernière série") != std::string::npos);
    // Il délègue quand même : refusé, et sa réponse sans conclusion clôt la mission.
    h.answer("conv:10 Pilote", "Encore une chose.\n@@DELEGUER 02\nCompile.\n@@FIN");
    o.tick(h);
    CHECK(h.convs.count("conv:02 Build") == 0);
    h.answer("conv:10 Pilote", "Je n'ai rien d'autre.");
    o.tick(h);  // le refus lui revient d'abord
    o.tick(h);
    REQUIRE_FALSE(o.tasks.empty());
    CHECK(o.activeMission("10 Pilote") == nullptr);
}

TEST_CASE("super agents : proposés par le cerveau, créés seulement avec l'accord de l'humain") {
    TeamHost h;
    Orchestrator o;
    o.settings.objective = "x";
    REQUIRE(o.start(h));
    CHECK(h.brainPrompt.find("@@NOUVEAU_SUPER_AGENT") != std::string::npos);
    h.answer("brain",
             "@@NOUVEAU_SUPER_AGENT 10 Pilote | equipe=01, 02\nPourquoi : pipeline.\nCoordonne 01 et 02.\n@@FIN\n"
             "@@NOUVEAU_SUPER_AGENT 11 Seul | equipe=03\nPourquoi : x.\nFiche.\n@@FIN\n"
             "@@NOUVEAU_SUPER_AGENT 12 Fantôme | equipe=03, 99 Inconnu\nPourquoi : x.\nFiche.\n@@FIN");
    o.tick(h);
    REQUIRE(o.state == OrchState::WaitingHuman);
    REQUIRE(o.pendingAgents.size() == 1);  // les deux autres sont écartés d'office
    CHECK(o.pendingAgents[0].super);
    CHECK(o.pendingAgents[0].team == std::vector<std::string>{"01 Modèle", "02 Build"});
    REQUIRE(o.questions.size() == 1);
    CHECK(o.questions[0].title.find("super agent « 10 Pilote »") != std::string::npos);
    CHECK(h.created.empty());
    REQUIRE(o.answerHuman(h, Orchestrator::agentAcceptLabel("10 Pilote")));
    REQUIRE(h.created.size() == 1);
    REQUIRE(o.settings.superAgents.size() == 1);
    CHECK(o.settings.superAgents[0].name == "10 Pilote");
    const std::string& msg = h.convs["brain"].received.back();
    CHECK(msg.find("super agent accepté et créé") != std::string::npos);
    CHECK(msg.find("trop petite") != std::string::npos);
    CHECK(msg.find("99 Inconnu") != std::string::npos);
    // 01 est désormais dirigé : un second super agent ne peut pas le prendre.
    h.answer("brain", "@@NOUVEAU_SUPER_AGENT 13 Autre | equipe=01, 03\nPourquoi : x.\nFiche.\n@@FIN");
    o.tick(h);
    CHECK(o.pendingAgents.empty());
}

TEST_CASE("super agents : désactivés par l'humain, et nettoyés quand un thème disparaît") {
    TeamHost h;
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.allowSuperAgents = false;
    REQUIRE(o.start(h));
    CHECK(h.brainPrompt.find("## Super agents") == std::string::npos);
    h.answer("brain", "@@NOUVEAU_SUPER_AGENT 10 Pilote | equipe=01, 02\nPourquoi : x.\nFiche.\n@@FIN");
    o.tick(h);
    CHECK(o.pendingAgents.empty());

    Orchestrator p;
    p.settings.superAgents = {{"10 Pilote", {"01 Modèle", "02 Build", "10 Pilote"}}, {"20 Absent", {"03 Check"}}};
    std::vector<AgentInfo> team = h.agentList;
    team.push_back({"10 Pilote", ""});
    CHECK(p.pruneSuperAgents(team));
    REQUIRE(p.settings.superAgents.size() == 1);
    CHECK(p.settings.superAgents[0].team == std::vector<std::string>{"01 Modèle", "02 Build"});
    CHECK(p.leaderOf("02 Build") == "10 Pilote");
    CHECK(p.leaderOf("03 Check").empty());
}

// --- Retours de l'audit d'AIDGE (176 cycles) ----------------------------------------------------------------------

TEST_CASE("@@ACCES a son propre segment d'affichage, sans directive brute") {
    const auto segs = splitDirectiveSegments("Bonjour.\n@@ACCES /tmp/x\nRaison.\n@@FIN\nSuite.");
    REQUIRE(segs.size() == 3);
    CHECK(segs[1].kind == TextSegment::Access);
    CHECK(segs[1].header == "/tmp/x");
    CHECK(segs[1].body == "Raison.");
    for (auto& s : segs) CHECK(s.body.find("@@") == std::string::npos);
}

TEST_CASE("audit : apres=, ressource= et @@CERVEAU sont lus") {
    Directives d = parseDirectives(
        "@@DELEGUER 03 Check | modele=sonnet apres=02 ressource=Carte,gpu\nMesure.\n@@FIN\n"
        "@@CERVEAU modele=sonnet effort=medium\nphase mécanique\n@@FIN");
    REQUIRE(d.delegations.size() == 1);
    CHECK(d.delegations[0].after == "02");
    CHECK(d.delegations[0].resources == std::vector<std::string>{"carte", "gpu"});
    CHECK(d.delegations[0].model == "sonnet");
    CHECK(d.brainSwitch);
    CHECK(d.brainModel == "sonnet");
    CHECK(d.brainEffort == "medium");
    CHECK(d.brainSwitchNote == "phase mécanique");
}

TEST_CASE("audit : une suite conditionnelle part sans réveiller le cerveau") {
    FakeHost h;
    Orchestrator o;
    o.settings.objective = "x";
    REQUIRE(o.start(h));
    h.answer("brain", "@@DELEGUER 02 Build\nPrépare.\n@@FIN\n@@DELEGUER 03 Check | apres=02\nMesure.\n@@FIN");
    o.tick(h);
    CHECK(h.convs["conv:02 Build"].received.size() == 1);
    CHECK(h.convs.count("conv:03 Check") == 0);  // attend la fin de 02
    h.answer("conv:02 Build", "**Fait** : préparé\n**Vérifié** : `make` → 0 erreur");
    o.tick(h);
    o.tick(h);
    CHECK(h.convs["conv:03 Check"].received.size() == 1);
    CHECK(h.convs["brain"].received.size() == 1);  // pas de compte rendu intermédiaire pour un simple relais
    h.answer("conv:03 Check", "**Fait** : mesuré\n**Vérifié** : top-1 = 91,2 % (bench.py)");
    o.tick(h);
    REQUIRE(h.convs["brain"].received.size() == 2);
    const std::string rep = h.convs["brain"].received[1];
    CHECK(rep.find("## 02 Build") != std::string::npos);
    CHECK(rep.find("## 03 Check") != std::string::npos);
}

TEST_CASE("audit : une suite conditionnelle est annulée si la tâche préalable échoue") {
    FakeHost h;
    Orchestrator o;
    o.settings.objective = "x";
    REQUIRE(o.start(h));
    h.answer("brain", "@@DELEGUER 02 Build\nPrépare.\n@@FIN\n@@DELEGUER 03 Check | apres=02\nMesure.\n@@FIN");
    o.tick(h);
    h.convs["conv:02 Build"].st.busy = false;  // processus arrêté sans finir son tour : échec
    o.tick(h);
    o.tick(h);
    CHECK(h.convs.count("conv:03 Check") == 0);
    REQUIRE(h.convs["brain"].received.size() == 2);
    CHECK(h.convs["brain"].received[1].find("Non lancée") != std::string::npos);
}

TEST_CASE("audit : une ressource réservée l'est pour toute la tâche") {
    FakeHost h;
    Orchestrator o;
    o.settings.objective = "x";
    REQUIRE(o.start(h));
    h.answer("brain", "@@DELEGUER 02 Build | ressource=carte\nFlashe.\n@@FIN\n@@DELEGUER 03 Check | ressource=carte\nMesure.\n@@FIN");
    o.tick(h);
    CHECK(h.convs["conv:02 Build"].received.size() == 1);
    CHECK(h.convs["conv:02 Build"].received[0].find("Ressource réservée") != std::string::npos);
    CHECK(h.convs.count("conv:03 Check") == 0);
    REQUIRE(o.tasks.size() == 2);
    CHECK(o.tasks[1].waitReason.find("carte") != std::string::npos);
    h.answer("conv:02 Build", "**Fait** : flashé\n**Vérifié** : sha256 identique");
    o.tick(h);
    o.tick(h);
    CHECK(h.convs["conv:03 Check"].received.size() == 1);
}

TEST_CASE("audit : l'orchestrateur change de modèle par @@CERVEAU") {
    FakeHost h;
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.brainModel = "opus";
    REQUIRE(o.start(h));
    CHECK(h.convs["brain"].last.model == "opus");
    CHECK(h.brainPrompt.find("@@CERVEAU") != std::string::npos);
    h.answer("brain", "@@CERVEAU modele=sonnet effort=medium\nsynchronisation\n@@FIN\n@@DELEGUER 02 Build\nx\n@@FIN");
    o.tick(h);
    CHECK(o.settings.brainModel == "sonnet");
    CHECK(o.settings.brainEffort == "medium");
    h.answer("conv:02 Build", "**Fait** : x");
    o.tick(h);
    REQUIRE(h.convs["brain"].received.size() == 2);
    CHECK(h.convs["brain"].last.model == "sonnet");

    // Désactivé : ignoré, et le cerveau en est prévenu.
    Orchestrator p;
    p.settings.objective = "x";
    p.settings.brainSelfModel = false;
    FakeHost h2;
    REQUIRE(p.start(h2));
    h2.answer("brain", "@@CERVEAU modele=haiku\n@@FIN\n@@DELEGUER 02 Build\nx\n@@FIN");
    p.tick(h2);
    CHECK(p.settings.brainModel.empty());
    CHECK(h2.brainPrompt.find("@@CERVEAU") == std::string::npos);
}

TEST_CASE("audit : compte rendu vide relancé une fois, puis compté en échec") {
    FakeHost h;
    Orchestrator o;
    o.settings.objective = "x";
    REQUIRE(o.start(h));
    h.answer("brain", "@@DELEGUER 02 Build\nCompile.\n@@FIN");
    o.tick(h);
    h.answer("conv:02 Build", "");
    o.tick(h);
    REQUIRE(h.convs["conv:02 Build"].received.size() == 2);
    CHECK(h.convs["conv:02 Build"].received[1].find("sans compte rendu") != std::string::npos);
    CHECK_FALSE(o.tasks[0].done);
    CHECK(h.convs["brain"].received.size() == 1);
    h.answer("conv:02 Build", "  ");
    o.tick(h);
    REQUIRE_FALSE(o.tasks.empty());
    CHECK(o.tasks[0].failed);
    REQUIRE(h.convs["brain"].received.size() == 2);
    CHECK(h.convs["brain"].received[1].find("compte rendu vide") != std::string::npos);
}

TEST_CASE("audit : compte gratuit muet → reprise sur Claude, puis écarté des tâches à commandes") {
    FakeHost h;
    Orchestrator o;
    o.settings.objective = "x";
    REQUIRE(o.start(h));
    h.answer("brain", "@@DELEGUER 02 Build\nLance `ctest` et rends le résultat.\n@@FIN");
    o.tick(h);
    auto& c = h.convs["conv:02 Build"];
    c.st.freeAccount = true;
    c.st.account = "NVIDIA NIM";
    c.st.accountId = "nim";
    h.answer("conv:02 Build", "");
    o.tick(h);
    REQUIRE(c.received.size() == 2);
    CHECK(c.last.lane == "claude");
    CHECK(c.received[1].find("reprise sur Claude") != std::string::npos);
    c.st.freeAccount = false;
    h.answer("conv:02 Build", "**Fait** : ctest\n**Vérifié** : 42/42 tests verts");
    o.tick(h);
    REQUIRE(h.convs["brain"].received.size() == 2);
    // Tâche suivante à commandes, routage automatique : le compte muet est écarté.
    h.answer("brain", "@@DELEGUER 01 Modèle\nCompile le projet avec cmake.\n@@FIN");
    o.tick(h);
    CHECK(h.convs["conv:01 Modèle"].last.avoidAccounts == std::vector<std::string>{"nim"});
    CHECK(h.convs["conv:01 Modèle"].last.noAttribution);
    // Une tâche sans commande peut toujours y aller.
    CHECK_FALSE(taskNeedsShell("Rédige la section 3 du rapport."));
    CHECK(taskNeedsShell("Lance pytest -q"));
}

TEST_CASE("audit : l'extrait garde entières les rubriques qui décident de la suite") {
    std::string rep = "Intro.\n**Fait** : " + std::string(3000, 'x') +
                      "\n**Vérifié** : top-1 = 91,27 % (rejeu 58/58, diff JSON vide)\n**Fichiers** : a, b\n"
                      "**Reste / bloquant** : le détecteur 512 doit être recopié depuis exp/tuiles.";
    std::string c = clipReport(rep, 1200);
    CHECK(c.size() < 1500);
    CHECK(c.find("top-1 = 91,27 %") != std::string::npos);
    CHECK(c.find("le détecteur 512 doit être recopié depuis exp/tuiles.") != std::string::npos);
    CHECK(c.find("**Fichiers** : a, b") != std::string::npos);
}

TEST_CASE("audit : preuve, traces de pilotage, message de commit") {
    CHECK(reportHasProof("**Fait** : x\n**Vérifié** : `ctest` → 42/42"));
    CHECK(reportHasProof("- **Vérifié** :\n  sha256 identique à la référence"));
    CHECK_FALSE(reportHasProof("**Fait** : x\n**Vérifié** : non"));
    CHECK_FALSE(reportHasProof("**Fait** : tout est bon"));
    CHECK(reportIsEmpty("  \n[Erreur] API Error"));
    CHECK_FALSE(reportIsEmpty("ok"));

    std::vector<std::string> names = {"07 Rapport", "Interface"};
    CHECK(steeringTraces("Mesuré au cycle 123 : 91 %", names).size() == 1);
    CHECK(steeringTraces("Voir le travail de l'agent 07.", names).size() == 1);
    CHECK(steeringTraces("Écrit par 07 Rapport", names).size() == 1);
    CHECK(steeringTraces("Branche orch/integration", names).size() == 1);
    CHECK(steeringTraces("Généré par ClaudeDesk", names).size() == 1);
    CHECK(steeringTraces("Le cycle de vie du capteur, version 6.7 du 2026-12-20.\nL'Interface graphique.", names).empty());

    CHECK(commitTitle("**Message de commit** : `feat(detecteur): seuil adaptatif`\n**Fait** : seuil", "t") ==
          "feat(detecteur): seuil adaptatif");
    CHECK(commitTitle("**Fait** : seuil adaptatif", "t") == "seuil adaptatif");
}

TEST_CASE("audit : traces de pilotage renvoyées une fois à l'agent avant le compte rendu") {
    namespace fs = std::filesystem;
    fs::path dir = fs::temp_directory_path() / ("cd_test_traces_" + util::newUuid().substr(0, 8));
    fs::remove_all(dir);
    fs::create_directories(dir / "docs");
    util::writeFileAtomic(dir / "docs" / "HISTORIQUE.md", "# Historique\nv6.7 mesurée au cycle 172 : 91 %\n");
    FakeHost h;
    h.projDir = util::pathToUtf8(dir);
    Orchestrator o;
    o.settings.objective = "x";
    REQUIRE(o.start(h));
    h.answer("brain", "@@DELEGUER 02 Build\nÉcris l'historique.\n@@FIN");
    o.tick(h);
    h.added["conv:02 Build"] = {{"docs/HISTORIQUE.md", "v6.7 mesurée au cycle 172 : 91 %"},
                                {"docs/agents/02.md", "Agent 02, cycle 4"}};  // fiche d'agent : permise
    h.answer("conv:02 Build", "**Fait** : historique\n**Vérifié** : relu");
    o.tick(h);
    auto& c = h.convs["conv:02 Build"];
    REQUIRE(c.received.size() == 2);
    CHECK(c.received[1].find("docs/HISTORIQUE.md") != std::string::npos);
    CHECK(c.received[1].find("docs/agents") == std::string::npos);
    CHECK(h.convs["brain"].received.size() == 1);
    // L'agent corrige : la ligne n'est plus dans le fichier, rien n'est signalé au cerveau.
    util::writeFileAtomic(dir / "docs" / "HISTORIQUE.md", "# Historique\nv6.7 (2026-12-20) : 91 %\n");
    h.answer("conv:02 Build", "**Fait** : historique corrigé\n**Vérifié** : relu");
    o.tick(h);
    REQUIRE(h.convs["brain"].received.size() == 2);
    CHECK(h.convs["brain"].received[1].find("Traces de pilotage") == std::string::npos);
    fs::remove_all(dir);
}

TEST_CASE("audit : le dépôt de ClaudeDesk parle d'agents et de cycles, rien n'est renvoyé") {
    namespace fs = std::filesystem;
    fs::path dir = fs::temp_directory_path() / ("cd_test_sujet_" + util::newUuid().substr(0, 8)) / "ClaudeDesk";
    fs::create_directories(dir / "docs");
    util::writeFileAtomic(dir / "docs" / "H.md", "mesurée au cycle 172\n");
    FakeHost h;
    h.projDir = util::pathToUtf8(dir);
    Orchestrator o;
    o.settings.objective = "x";
    REQUIRE(o.start(h));
    h.answer("brain", "@@DELEGUER 02 Build\nÉcris l'historique.\n@@FIN");
    o.tick(h);
    h.added["conv:02 Build"] = {{"docs/H.md", "mesurée au cycle 172"}};
    h.answer("conv:02 Build", "**Fait** : historique\n**Vérifié** : relu");
    o.tick(h);
    CHECK(h.convs["conv:02 Build"].received.size() == 1);
    CHECK(h.convs["brain"].received.size() == 2);
    fs::remove_all(dir.parent_path());
}

TEST_CASE("audit : le renvoi pour traces garde le premier compte rendu") {
    namespace fs = std::filesystem;
    fs::path dir = fs::temp_directory_path() / ("cd_test_retouche_" + util::newUuid().substr(0, 8));
    fs::create_directories(dir / "docs");
    const std::string first = "**Message de commit** : feat(mesure): banc de mesure\n**Fait** : mesure écrite\n"
                              "**Vérifié** : 521 tests, 0 échec";
    auto run = [&](const std::string& second, bool reload, bool dies) {
        util::writeFileAtomic(dir / "docs" / "H.md", "mesurée au cycle 172\n");
        FakeHost h;
        h.projDir = util::pathToUtf8(dir);
        Orchestrator o;
        o.settings.objective = "x";
        REQUIRE(o.start(h));
        h.answer("brain", "@@DELEGUER 02 Build\nMesure.\n@@FIN");
        o.tick(h);
        h.added["conv:02 Build"] = {{"docs/H.md", "mesurée au cycle 172"}};
        h.answer("conv:02 Build", first);
        o.tick(h);
        REQUIRE(h.convs["conv:02 Build"].received.size() == 2);
        Orchestrator back;
        if (reload) back.fromJson(o.toJson());
        Orchestrator& e = reload ? back : o;
        if (reload && e.state != o.state) e.resume(h);
        util::writeFileAtomic(dir / "docs" / "H.md", "mesurée le 2026-12-23\n");
        if (dies) {
            h.convs["conv:02 Build"].st.busy = false;
            h.convs["conv:02 Build"].st.stopped = true;
        } else
            h.answer("conv:02 Build", second);
        e.tick(h);
        REQUIRE(e.tasks.size() == 1);
        REQUIRE(e.tasks[0].done);
        return std::pair{e.tasks[0].report, commitTitle(e.tasks[0].titleReport(), e.tasks[0].task)};
    };
    auto count = [](const std::string& s, const std::string& what) {
        int n = 0;
        for (size_t at = s.find(what); at != std::string::npos; at = s.find(what, at + 1)) ++n;
        return n;
    };
    const std::string retouch = "**Message de commit** : docs: mentions retirées\n**Fait** : une ligne reformulée";
    for (bool reload : {false, true}) {
        CAPTURE(reload);
        const auto [report, title] = run(retouch, reload, false);
        CHECK(report.find("521 tests") != std::string::npos);
        CHECK(report.find("une ligne reformulée") != std::string::npos);
        CHECK(report.find("retrait de mentions") != std::string::npos);
        CHECK(report.find("correction demandée") == std::string::npos);
        CHECK(title == "feat(mesure): banc de mesure");
    }
    // Second compte rendu complet : il reprend chaque ligne du premier, qui n'est pas envoyé deux fois.
    const auto [full, title] = run(first + "\nMentions retirées.", false, false);
    CHECK(count(full, "521 tests") == 1);
    CHECK(full.find("retrait de mentions") == std::string::npos);
    CHECK(title == "feat(mesure): banc de mesure");
    // Processus arrêté pendant la retouche : le premier compte rendu reste.
    CHECK(run("", false, true).first.find("521 tests") != std::string::npos);
    fs::remove_all(dir);
}

TEST_CASE("orchestrateur : la coupe d'un compte rendu retouché traite le premier texte à part") {
    std::string first = "**Fait** : débit 1234 img/s, ";
    for (int i = 0; i < 20; ++i) first += "détail du travail numéro " + std::to_string(i) + ". ";
    first += "Latence 56 ms.\n**Vérifié** : 521 tests";
    std::string second = "**Fait** : ";
    for (int i = 0; i < 100; ++i) second += "retouche décrite longuement. ";
    second += "\n**Reste / bloquant** : rien";
    const size_t cap = first.size() + 100;
    const std::string shown = clipReport(first + kRetouchTitle + second, cap);
    CHECK(shown.find(first) == 0);  // entier : il tient seul sous le plafond
    CHECK(shown.find("**Reste / bloquant** : rien") != std::string::npos);
    CHECK(shown.size() < first.size() + second.size());
}

TEST_CASE("audit : fichiers de consignes trop lourds signalés au départ (imports @ compris)") {
    namespace fs = std::filesystem;
    fs::path dir = fs::temp_directory_path() / ("cd_test_ctxfiles_" + util::newUuid().substr(0, 8));
    fs::remove_all(dir);
    fs::create_directories(dir);
    util::writeFileAtomic(dir / "CLAUDE.md", "# Règles\n> voir @AGENTS.md.\n```\n@pas_un_import.md\n```\n");
    util::writeFileAtomic(dir / "AGENTS.md", std::string(40 * 1024, 'a'));
    auto files = autoLoadedFiles(util::pathToUtf8(dir));
    REQUIRE(files.size() == 2);
    CHECK(files[1].path == "AGENTS.md");
    FakeHost h;
    h.projDir = util::pathToUtf8(dir);
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.brainExtraDirs = {"C:/Dev/Autre"};
    REQUIRE(o.start(h));
    CHECK(h.convs["brain"].received[0].find("Contexte fixe trop lourd") != std::string::npos);
    CHECK(h.convs["brain"].received[0].find("`AGENTS.md` (40 Ko)") != std::string::npos);
    CHECK(h.brainDirs == std::vector<std::string>{"C:/Dev/Autre"});
    fs::remove_all(dir);
}

TEST_CASE("audit : réglages et état enregistrés") {
    Orchestrator o;
    o.settings.cleanProduct = false;
    o.settings.brainSelfModel = false;
    o.settings.brainExtraDirs = {"D:/x"};
    o.settings.contextFileWarnKb = 10;
    OrchTask t;
    t.agent = "02 Build";
    t.id = 7;
    t.afterId = 3;
    t.after = "01";
    t.resources = {"carte"};
    o.tasks.push_back(t);
    Orchestrator p;
    p.fromJson(o.toJson());
    CHECK_FALSE(p.settings.cleanProduct);
    CHECK_FALSE(p.settings.brainSelfModel);
    CHECK(p.settings.brainExtraDirs == std::vector<std::string>{"D:/x"});
    CHECK(p.settings.contextFileWarnKb == 10);
    REQUIRE(p.tasks.size() == 1);
    CHECK(p.tasks[0].id == 7);
    CHECK(p.tasks[0].afterId == 3);
    CHECK(p.tasks[0].resources == std::vector<std::string>{"carte"});
}

// --- Qualité « Excellence » -----------------------------------------------------------------------------------------

TEST_CASE("excellence : modèle effectif (relèvement, fable, opus bloqué)") {
    const std::vector<std::string> all = {"haiku", "sonnet", "opus", "fable"}, eco = {"haiku", "sonnet"};
    const std::string ex = kQualityExcellence;
    for (const char* asked : {"", "haiku", "sonnet", "opus", "inconnu"}) CHECK(qualityModel(asked, ex, eco, {}) == "opus");
    CHECK(qualityModel("claude-opus-5-6", ex, eco, {}) == "claude-opus-5-6");
    CHECK(qualityModel("fable", ex, all, {}) == "fable");        // permis
    CHECK(qualityModel("fable", ex, {}, {}) == "fable");         // liste vide = tous
    CHECK(qualityModel("fable", ex, eco, {}) == "opus");         // non permis
    CHECK(qualityModel("fable", ex, all, {"fable"}) == "opus");  // bloqué
    CHECK(qualityModel("sonnet", ex, all, {"opus"}) == "fable");  // au-dessus, jamais en dessous
    CHECK(qualityModel("opus", ex, eco, {"opus"}).empty());
    CHECK(qualityModel("haiku", ex, all, {"opus", "fable"}).empty());
}

TEST_CASE("excellence : en équilibré, le choix du modèle est inchangé") {
    const std::vector<std::vector<std::string>> lists = {{}, {"haiku"}, {"haiku", "sonnet"}, {"haiku", "sonnet", "opus", "fable"}};
    for (auto& allowed : lists)
        for (auto& blocked : lists)
            for (const char* m : {"", "haiku", "sonnet", "opus", "fable", "autre"})
                CHECK(qualityModel(m, kQualityBalanced, allowed, blocked) == clampModel(m, usableModels(allowed, blocked)));
}

TEST_CASE("excellence : réglage enregistré, valeur inconnue ignorée, indépendant du budget") {
    Orchestrator o;
    CHECK(o.settings.quality == kQualityBalanced);
    o.settings.setQuality(kQualityExcellence);
    Orchestrator p;
    p.fromJson(o.toJson());
    CHECK(p.settings.excellence());
    for (const nlohmann::json& bad : {nlohmann::json("turbo"), nlohmann::json(3), nlohmann::json(nullptr)}) {
        nlohmann::json j = o.toJson();
        j["settings"]["quality"] = bad;
        Orchestrator q;
        q.fromJson(j);
        CHECK(q.settings.quality == kQualityBalanced);
    }
    nlohmann::json j = o.toJson();
    j["settings"].erase("quality");
    Orchestrator q;
    q.fromJson(j);
    CHECK(q.settings.quality == kQualityBalanced);

    for (BudgetPreset b : kBudgetPresets) {
        OrchestratorSettings ref, s;
        applyBudgetPreset(ref, b);
        s.setQuality(kQualityExcellence);
        applyBudgetPreset(s, b);
        CHECK(s.excellence());
        CHECK(budgetPresetMatches(s, b));
        CHECK(s.allowedModels == ref.allowedModels);
        s.setQuality(kQualityBalanced);
        CHECK(s.brainModel == ref.brainModel);
        CHECK(s.defaultWorkerModel == ref.defaultWorkerModel);
    }
}

TEST_CASE("excellence : incompatible avec les modes d'économie") {
    OrchestratorSettings s;
    s.setEconomyMode(EconomyMode::UltraLow);
    s.setQuality(kQualityExcellence);
    CHECK(s.localModes.mode == EconomyMode::Standard);
    s.setEconomyMode(EconomyMode::Slow);
    CHECK(s.quality == kQualityBalanced);
    s.setEconomyMode(EconomyMode::Standard);
    CHECK(s.quality == kQualityBalanced);

    Orchestrator o;
    o.settings.setQuality(kQualityExcellence);
    o.applyPrepared({{"settings", {{"localModes", {{"mode", "slow"}}}}}});
    CHECK(o.settings.quality == kQualityBalanced);
    CHECK(o.settings.localModes.mode == EconomyMode::Slow);
}

TEST_CASE("excellence : tous les envois en opus, compte Claude, effort du cerveau plafonné") {
    FakeHost h;
    Orchestrator o;
    o.settings.objective = "x";
    applyBudgetPreset(o.settings, BudgetPreset::Low);  // haiku et sonnet seuls permis
    o.settings.maxEffort = "medium";
    o.settings.setQuality(kQualityExcellence);
    REQUIRE(o.start(h));
    CHECK(h.convs["brain"].last.model == "opus");
    CHECK(h.convs["brain"].last.claudeOnly);
    h.answer("brain", "@@DELEGUER 01 | modele=haiku effort=max voie=gratuit\na\n@@FIN\n@@DELEGUER 02 | modele=fable effort=low\nb\n@@FIN\n"
                      "@@CERVEAU modele=sonnet effort=low\nmécanique\n@@FIN");
    o.tick(h);
    const SendOptions& a = h.convs["conv:01 Modèle"].last;
    CHECK(a.model == "opus");
    CHECK(a.effort == "medium");
    CHECK(a.lane == "claude");
    CHECK(a.claudeOnly);
    CHECK(h.convs["conv:02 Build"].last.model == "opus");  // fable non permis
    CHECK(h.convs["conv:02 Build"].last.effort == "low");
    CHECK(o.settings.brainModel == "sonnet");  // réglage intact : revenir en équilibré le retrouve
    CHECK(o.settings.brainEffort == "medium");
    CHECK(o.brainModelNow() == "opus");
    CHECK(o.brainEffortNow() == "low");
}

TEST_CASE("excellence : opus bloqué, rien ne part et la raison est dite") {
    FakeHost h;
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.allowedModels = {"haiku", "sonnet", "opus"};
    o.settings.setQuality(kQualityExcellence);
    o.blockedModels = {"opus"};
    o.start(h);
    CHECK(o.state == OrchState::Paused);
    CHECK(o.pauseReason.find("Opus") != std::string::npos);
    CHECK(h.convs["brain"].received.empty());
    bool logged = false;
    for (auto& e : o.log) logged = logged || e.text.find("Excellence") != std::string::npos;
    CHECK(logged);

    o.blockedModels.clear();
    o.resume(h);
    REQUIRE(h.convs["brain"].received.size() == 1);
    CHECK(h.convs["brain"].last.model == "opus");

    // Bloqué après la réponse du cerveau : la tâche attend, aucun agent ne reçoit rien.
    h.answer("brain", "@@DELEGUER 01\na\n@@FIN");
    o.blockedModels = {"opus"};
    o.tick(h);
    CHECK(o.state == OrchState::Paused);
    CHECK(h.convs["conv:01 Modèle"].received.empty());
}

TEST_CASE("excellence : consignes du cerveau dans les deux modes, changement annoncé") {
    FakeHost h;
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.agentGit = "push";
    o.settings.allowSuperAgents = true;
    REQUIRE(o.start(h));
    const std::string balanced = h.brainPrompt;
    CHECK(balanced.find("haiku, effort medium : implémenter") != std::string::npos);
    CHECK(balanced.find("Excellence") == std::string::npos);

    o.settings.setQuality(kQualityExcellence);
    h.answer("brain", "@@DELEGUER 01\na\n@@FIN");
    o.tick(h);
    h.answer("conv:01 Modèle", "Fait.");
    o.tick(h);
    REQUIRE(h.convs["brain"].received.size() == 2);
    CHECK(h.convs["brain"].received[1].find("Qualité « Excellence » activée") != std::string::npos);
    for (const std::string& text : {h.brainPrompt, h.convs["brain"].received[1]}) {
        std::string low = util::toLower(text);
        CHECK(low.find("haiku") == std::string::npos);
        CHECK(low.find("sonnet") == std::string::npos);
    }
    CHECK(h.brainPrompt.find("opus par défaut") != std::string::npos);
    CHECK(h.brainPrompt.find("## Économie de contexte") != std::string::npos);

    o.settings.setQuality(kQualityBalanced);
    h.answer("brain", "@@DELEGUER 01\nb\n@@FIN");
    o.tick(h);
    h.answer("conv:01 Modèle", "Fait.");
    o.tick(h);
    CHECK(h.convs["brain"].received.back().find("« Équilibré » rétablie") != std::string::npos);
    CHECK(h.brainPrompt == balanced);  // revenir en équilibré rend les consignes à l'identique
}

TEST_CASE("demandes des agents : migration du réglage, une seule fois") {
    auto load = [](const char* approvals, int version) {
        nlohmann::json j = {{"version", version}, {"settings", nlohmann::json::object()}};
        if (approvals) j["settings"]["agentApprovals"] = approvals;
        Orchestrator o;
        o.fromJson(j);
        return o;
    };
    CHECK(load(nullptr, 4).settings.agentApprovals == "all");
    CHECK(load("edits", 4).settings.agentApprovals == "all");
    CHECK(load("ask", 4).settings.agentApprovals == "ask");  // choix explicite
    CHECK(load("all", 4).settings.agentApprovals == "all");

    // « edits » choisi après la migration : respecté aux relectures suivantes (et par les réglages préparés).
    Orchestrator o = load("edits", 4);
    o.settings.agentApprovals = "edits";
    Orchestrator r;
    r.fromJson(o.toJson());
    CHECK(r.settings.agentApprovals == "edits");
    r.applyPrepared({{"settings", {{"maxCycles", 7}}}});
    CHECK(r.settings.agentApprovals == "edits");
    for (const char* v : {"ask", "edits", "all"}) {
        Orchestrator a, b;
        a.settings.agentApprovals = v;
        b.fromJson(a.toJson());
        CHECK(b.settings.agentApprovals == v);
    }
}

TEST_CASE("demandes des agents : réponse pour chaque politique et chaque type de demande") {
    const char* tools[] = {"Bash", "PowerShell", "Read", "Edit", "Write", "MultiEdit", "NotebookEdit",
                           "WebFetch", "mcp__serveur__outil", "ExitPlanMode", "AskUserQuestion"};
    for (const std::string tool : tools) {
        CAPTURE(tool);
        const bool question = tool == "AskUserQuestion";
        CHECK(agentApprovalFor("ask", tool) == AgentApproval::Ask);
        CHECK(agentApprovalFor("all", tool) == (question ? AgentApproval::AnswerAlone : AgentApproval::Allow));
        CHECK(agentApprovalFor("edits", tool) == (question               ? AgentApproval::AnswerAlone
                                                  : isFileEditTool(tool) ? AgentApproval::Allow
                                                                         : AgentApproval::Ask));
    }
}

TEST_CASE("demandes des agents : agent au travail (envoyé, intégration, correction, sous-équipe)") {
    Orchestrator o;
    auto add = [&](const char* conv) -> OrchTask& {
        OrchTask t;
        t.agent = conv;
        t.convId = conv;
        o.tasks.push_back(t);
        return o.tasks.back();
    };
    add("envoyee").sent = true;
    add("integration").integrating = true;
    add("correction").fixRounds = 1;
    {
        OrchTask& t = add("sous-tache");
        t.sent = true;
        t.parent = "envoyee";
        t.forParent = true;
    }
    {
        OrchTask& t = add("mission");
        t.sent = t.mission = true;
    }
    add("en-file");
    {
        OrchTask& t = add("finie");
        t.sent = t.done = true;
    }
    for (const char* id : {"envoyee", "integration", "correction", "sous-tache", "mission"}) CHECK(o.agentAtWork(id));
    for (const char* id : {"en-file", "finie", "discussion", ""}) CHECK_FALSE(o.agentAtWork(id));
}

TEST_CASE("isolation : seul un fichier modifié des deux côtés est signalé, comme risque de conflit") {
    IsoRepo repo;
    FakeHost h;
    h.projDir = util::pathToUtf8(repo.dir);
    h.git = &repo.runner;
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.maxParallel = 2;
    o.settings.isolation.enabled = true;
    o.settings.isolation.verifyCommand = "exit 0";
    REQUIRE(o.start(h));
    h.answer("brain", "@@DELEGUER 01 Modèle\nA\n@@FIN\n@@DELEGUER 02 Build\nB\n@@FIN");
    REQUIRE(spin(o, h, [&] {
        return h.convs["conv:01 Modèle"].received.size() == 1 && h.convs["conv:02 Build"].received.size() == 1;
    }));
    const int64_t t0 = h.t;  // le temps du faux hôte avance à chaque envoi
    h.edits["conv:02 Build"] = {{"commun.cpp", t0 + 10}, {"autre.cpp", t0 + 11}, {"lu.cpp", t0 + 12}, {"/private/tmp/x/essai.py", t0 + 13}};
    h.edits["conv:01 Modèle"] = {{"commun.cpp", t0 + 5}, {"/private/tmp/x/essai.py", t0 + 6}};
    h.reads["conv:01 Modèle"] = {{"lu.cpp", t0 + 4}};
    o.tick(h);
    h.t = t0 + 20;
    h.answer("conv:01 Modèle", "**Fait** : A");
    REQUIRE(spin(o, h, [&] { return h.convs["brain"].received.size() == 2; }));
    const std::string r = h.convs["brain"].received[1];
    CHECK(r.find("Code modifié ailleurs") == std::string::npos);
    CHECK(r.find("Même fichier modifié") != std::string::npos);
    CHECK(r.find("`commun.cpp` (02 Build)") != std::string::npos);
    CHECK(r.find("risque de conflit à la fusion") != std::string::npos);
    CHECK(r.find("Ses tests et vérifications") == std::string::npos);
    CHECK(r.find("autre.cpp") == std::string::npos);
    CHECK(r.find("lu.cpp") == std::string::npos);
    CHECK(r.find("essai.py") == std::string::npos);
}

TEST_CASE("compte rendu : faible dépassement gardé entier, rubriques décisives jamais coupées en pleine phrase") {
    // 2 700 caractères pour un plafond de 2 000 : la coupe coûterait plus cher qu'elle n'économise.
    const std::string small = "**Fait** : " + std::string(2600, 'x') + "\n**Reste** : rien.";
    CHECK(clipReport(small, 2000) == small);

    std::string reste;
    for (int i = 0; i < 40; ++i) reste += "Il reste le point numéro " + std::to_string(i) + " à traiter. ";
    const std::string rep = "**Fait** : " + std::string(3000, 'x') + "\n## Vérifié\nctest → 12/12.\n**Décisions** : A.\n**Reste** : " +
                            reste;
    const std::string c = clipReport(rep, 1000);
    CHECK(c.find("omis") != std::string::npos);
    CHECK(c.find("ctest → 12/12.") != std::string::npos);
    CHECK(c.find("**Décisions** : A.") != std::string::npos);
    const size_t at = c.find("**Reste** : ");
    REQUIRE(at != std::string::npos);
    const std::string kept = util::trim(c.substr(at, c.find("(… omis", at) - at));
    CHECK(kept.back() == '.');  // fin de phrase
}

TEST_CASE("orchestrateur : les interdits du projet sont joints au contexte de l'orchestrateur") {
    namespace fs = std::filesystem;
    fs::path dir = fs::temp_directory_path() / ("claudedesk_test_deny_" + util::newUuid().substr(0, 8));
    fs::create_directories(dir / ".claude");
    auto prompt = [&] {
        FakeHost h;
        h.projDir = util::pathToUtf8(dir);
        Orchestrator o;
        o.settings.objective = "x";
        REQUIRE(o.start(h));
        return h.brainPrompt;
    };
    CHECK(prompt().find("## Interdits du projet") == std::string::npos);  // aucun fichier
    util::writeFileAtomic(dir / ".claude" / "settings.json", "{pas du json");
    CHECK(prompt().find("## Interdits du projet") == std::string::npos);
    util::writeFileAtomic(dir / ".claude" / "settings.json", R"x({"permissions":{"deny":[]}})x");
    CHECK(prompt().find("## Interdits du projet") == std::string::npos);
    util::writeFileAtomic(dir / ".claude" / "settings.json",
                          R"x({"permissions":{"allow":["Bash(ls:*)"],"deny":["Bash(git push:*)", 3]}})x");
    util::writeFileAtomic(dir / ".claude" / "settings.local.json",
                          R"x({"permissions":{"deny":["Bash(git push:*)","Read(.env)"]}})x");
    std::string p = prompt();
    CHECK(p.find("## Interdits du projet") != std::string::npos);
    CHECK(p.find("`Bash(git push:*)`, `Read(.env)`") != std::string::npos);
    CHECK(p.find("Ne confie à aucun agent") != std::string::npos);
    CHECK(p.find("Bash(ls:*)") == std::string::npos);
    // Longueur bornée.
    std::string many = R"x({"permissions":{"deny":[)x";
    for (int i = 0; i < 500; ++i) many += (i ? ",\"" : "\"") + std::string("Bash(commande-") + std::to_string(i) + ":*)\"";
    util::writeFileAtomic(dir / ".claude" / "settings.json", many + "]}}");
    p = prompt();
    const size_t at = p.find("## Interdits du projet");
    REQUIRE(at != std::string::npos);
    CHECK(p.find("autre(s)", at) != std::string::npos);
    CHECK(p.find("commande-499") == std::string::npos);
    std::error_code ec;
    fs::remove_all(dir, ec);
}

TEST_CASE("orchestrateur : les consignes restent identiques après une rotation du cerveau") {
    namespace fs = std::filesystem;
    fs::path dir = fs::temp_directory_path() / ("claudedesk_test_stable_" + util::newUuid().substr(0, 8));
    fs::create_directories(dir / ".claude");
    util::writeFileAtomic(dir / ".claude" / "settings.json", R"x({"permissions":{"deny":["Bash(git push:*)"]}})x");
    FakeHost h;
    h.projDir = util::pathToUtf8(dir);
    Orchestrator o;
    o.settings.objective = "x";
    REQUIRE(o.start(h));
    const std::string first = h.brainPrompt;
    CHECK(first.find("## Interdits du projet") != std::string::npos);
    CHECK(o.brainPrompt(h.projectDir()) == first);
    h.answer("brain", "@@DELEGUER 01\nÉcrire le module.\n@@FIN");
    o.tick(h);
    // Conversation neuve, puis message suivant : le moteur redonne les mêmes consignes.
    o.conversationReplaced("brain", "neuf");
    h.convs["neuf"].st.exists = true;
    h.brainPrompt.clear();
    h.answer("conv:01 Modèle", "Terminé.");
    o.tick(h);
    REQUIRE(h.convs["neuf"].received.size() == 1);
    CHECK(h.brainPrompt == first);
    std::error_code ec;
    fs::remove_all(dir, ec);
}

TEST_CASE("orchestrateur : les dossiers du cerveau ne s'accumulent pas d'un message à l'autre") {
    const std::vector<std::string> brain = {"/depot.agents", "/donnees"};
    const auto once = Orchestrator::mergeBrainDirs({"/a-moi", "/ancien.agents"}, brain);
    CHECK(once == std::vector<std::string>{"/a-moi", "/depot.agents", "/donnees"});
    CHECK(Orchestrator::mergeBrainDirs(once, brain) == once);
}

TEST_CASE("orchestrateur : la liste des tâches terminées dit ce qui a été livré") {
    const std::string task = "Deux points indépendants. 30 appels au plus.\n\nStabiliser le test des copies de travail, "
                             "puis harmoniser le vocabulaire des textes du moteur.";
    FakeHost h;
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.maxParallel = 3;
    REQUIRE(o.start(h));
    h.answer("brain", "@@DELEGUER 01\n" + task + "\n@@FIN\n@@DELEGUER 02\n" + task + "\n@@FIN\n@@DELEGUER 03\n" + task +
                          "\n@@FIN");
    o.tick(h);
    // En cours : le début creux de la consigne est sauté.
    o.conversationReplaced("brain", "neuf");
    h.convs["neuf"].st.exists = true;
    h.answer("conv:01 Modèle", "**Message de commit** : `fix(essais): test des copies de travail stabilisé`");
    o.tick(h);
    REQUIRE(h.convs["neuf"].received.size() == 1);
    CHECK(h.convs["neuf"].received[0].find("- 02 Build · Stabiliser le test des copies") != std::string::npos);
    h.answer("neuf", "@@ATTENDRE\nJ'attends les deux autres.\n@@FIN");
    o.tick(h);
    h.answer("conv:02 Build", "Terminé.");
    h.convs["conv:03 Check"].st.busy = false;  // arrêté avant la fin de son tour
    for (int i = 0; i < 5; ++i) o.tick(h);
    const auto log = o.toJson().at("doneLog").get<std::vector<std::string>>();
    REQUIRE(log.size() == 3);  // une ligne par tâche
    CHECK(log[0] == "cycle 1 · 01 Modèle · réussie · fix(essais): test des copies de travail stabilisé");
    CHECK(log[1].find("02 Build · réussie · Stabiliser le test") != std::string::npos);  // sans message
    CHECK(log[2].find("03 Check · échec · Stabiliser le test") != std::string::npos);
}

TEST_CASE("orchestrateur : résumés de la liste des tâches, et ancienne liste relue") {
    CHECK(taskSummary("Deux points indépendants. 30 appels au plus.") == "Deux points indépendants. 30 appels au plus.");
    std::string longue = "Vérifier";
    for (int i = 0; i < 40; ++i) longue += " réglages";
    const std::string s = taskSummary(longue);
    CHECK(s.substr(s.size() - std::string(" réglages…").size()) == " réglages…");  // coupé entre deux mots
    CHECK(deliveredSummary("**Fait** : panneau des limites", "consigne", "abc12345") == "panneau des limites (abc12345)");

    const std::string old = "cycle 11 · 02 · réussie · Deux points indépendants. 30 appels au plus.";
    Orchestrator o;
    o.fromJson(nlohmann::json{{"doneLog", {old}}});
    CHECK(o.toJson().at("doneLog") == nlohmann::json{old});
}

TEST_CASE("preuve : un premier mot négatif ne suffit pas, un « non lancé » sans chiffre n'en est pas une") {
    for (const char* body : {
             "aucun échec, ctest 502/502.",
             "non-régression passée, 45/45 cas.",
             "rien de cassé, `ctest` : 502 cas, 0 échec.",
             "aucun conflit ; `verif_windows.py` au vert",
             "`versions.py verifier` code 0, 0 avertissement ; `verif_windows.py` non lancé.",
             "balayage de 160 cas, aucun figé ni arrêt. `verif_windows.py` non lancé.",
             "`desk_tests` 503 réussis, 0 échec, 5 ignorés (7867 assertions)",
             "`git diff orch/integration -- CLAUDE.md docs` vide",
             "pas de régression : `python3 banc.py` → 0 scénario échoué",
             "captures examinées : `_captures/refonte/objectif-termine.png`.",
         }) {
        CAPTURE(body);
        CHECK(reportHasProof(std::string("**Fait** : x\n**Vérifié** : ") + body));
    }
    for (const char* body : {
             "tests non lancés, faute de temps.",
             "le build n'a pas été lancé.",
             "`ctest` non exécuté.",
             "`verif_windows.py` non relancé.",
             "build et tests pas lancés",
             "rien n'a été lancé",
             "aucun test (lecture seule)",
             "non, pas de compilation possible ici",
         }) {
        CAPTURE(body);
        CHECK_FALSE(reportHasProof(std::string("**Fait** : x\n**Vérifié** : ") + body));
    }
}

TEST_CASE("démonstrations : aucun appel au modèle, le vrai travail reste permis") {
    CHECK(app::isDemoPanel("orchestrator:encours", false));
    CHECK(app::isDemoPanel("dashboard:deleguer-commencer", false));
    CHECK(app::isDemoPanel("consigne", false));
    CHECK_FALSE(app::isDemoPanel("orchestrator", false));
    CHECK_FALSE(app::isDemoPanel("dashboard", false));
    CHECK_FALSE(app::isDemoPanel("", false));
    CHECK_FALSE(app::isDemoPanel("orchestrator:discussion", true));

    const std::string exe = "claude-absent-pour-l-essai";
    const std::string refus = "Démonstration : aucun appel au modèle.";
    claude::Process::blockCalls(exe);
    claude::Process p;
    CHECK_FALSE(p.start(exe, {"-p", "bonjour"}, ""));
    CHECK(p.error() == refus);
    p.start(exe, {"auth", "status", "--json"}, "");
    CHECK(p.error() != refus);
    claude::Process::blockCalls("");
    p.start(exe, {"-p", "bonjour"}, "");
    CHECK(p.error() != refus);
}

TEST_CASE("preuve : un titre en gras seul sur sa ligne ouvre la rubrique") {
    const std::string table = "| Contrôle (commande) | Chiffres | Verdict |\n|---|---|---|\n"
                              "| `cmake --build --preset mac-debug` | 160 fichiers, 0 avertissement | OK |\n"
                              "| `build/mac-debug/desk_tests` | 624 cas, 0 échec | OK |\n";
    for (const std::string& report : {
             "**Fait** : état vérifié.\n\n**Vérifié**\n\n" + table + "\nCaptures examinées.\n\n**Fichiers** : `a.cpp`.",
             "**Fait** : x\n**Vérifié** (mac-debug)\n" + table,
             std::string("**Fait** : x\n**Vérifié** — `ctest` → 42/42"),
             std::string("**Fait** : x\n**Vérifié** (mac-debug) : `ctest` → 42/42"),
             "- **Fait** : x\n- **Vérifié**\n\n" + table,
             std::string("**Vérifié**\n\n**Rejeu**\n\n58/58 identiques"),  // un mot en gras ne coupe pas les preuves
         }) {
        CAPTURE(report);
        CHECK(reportHasProof(report));
    }
    for (const char* report : {
             "**Vérifié**\n\n**Fichiers**\n\n- `src/a.cpp`",
             "**Vérifié**\n\nnon lancé\n\n**Reste / bloquant** : 2 points",
             "**Vérifié** (mac-debug)\n\n**Fichiers** : `a.cpp`",
             "**Vérifié** — non lancé\n**Fichiers** : `a.cpp`",
             "- **Vérifié**\n- **Fichiers** : `src/a.cpp`",
             "**Fait** : x\n\n**Vérifié**\n",
         }) {
        CAPTURE(report);
        CHECK_FALSE(reportHasProof(report));
    }
}

TEST_CASE("preuve : toute la rubrique compte, pas seulement la ligne qui suit") {
    CHECK(reportHasProof("**Fait** : x\n## Vérifié\n\n- `ctest` → 42/42"));
    CHECK(reportHasProof("**Fait** : x\n**Commandes lancées** : `ctest` → 42/42"));
    CHECK(reportHasProof("**Fait** : x\n**Résultats des tests** :\n- 42/42 verts"));
    CHECK(reportHasProof("**Fait** : x\n**Tests** : `pytest` → 3 passés"));
    CHECK(reportHasProof("**Fait** : x\n**Vérification** : build sans avertissement"));
    CHECK(reportHasProof("Preuve :\n- `ctest` → 42/42"));
    CHECK_FALSE(reportHasProof("**Fait** : x\n**Vérifié** : non\n\n**Fichiers** : src/a.cpp"));
    CHECK_FALSE(reportHasProof("**Fait** : x\n**Vérifié** :\n\n**Fichiers** : src/a.cpp"));
    CHECK_FALSE(reportHasProof("**Fait** : x\n**Vérifié** : rien"));
    CHECK_FALSE(reportHasProof("**Fait** : x\n**Vérifié** : aucun"));
    CHECK_FALSE(reportHasProof("**Fait** : x\n**Vérifié** : tout est bon"));
    CHECK_FALSE(reportHasProof("**Fait** : x\n**Vérifié** :\n- tout est bon"));
    CHECK_FALSE(reportHasProof("**Fait** : x\n## Non vérifié\n- `ctest` non lancé"));
    CHECK_FALSE(reportHasProof("**Fait** : x\n**Ce qui n'est pas vérifié** : la release"));
    CHECK_FALSE(reportHasProof("**Fait** : x\n**Tests** :\n\n**Fichiers** : a.cpp"));
    // Une ligne « Libellé : x » sans gras ne ferme la rubrique que si c'est une rubrique habituelle.
    CHECK(reportHasProof("**Fait** : x\n**Vérifié** :\nRésultat : 502/502, 0 échec"));
    CHECK(reportHasProof("**Fait** : x\n**Vérifié** :\ncmake --build build/mac-debug : 0 avertissement"));
    // Un sous-titre plus profond que la rubrique ouverte ne la ferme pas.
    CHECK(reportHasProof("**Fait** : x\n## Vérifié\n### Commandes\nctest --preset mac-debug → 502/502"));
    // Rubrique vide suivie d'une autre rubrique : toujours sans preuve.
    CHECK_FALSE(reportHasProof("**Fait** : x\nVérifié :\nReste : 3 tests à écrire"));
    CHECK_FALSE(reportHasProof("**Fait** : x\n**Vérifié** :\n**Fichiers** : src/a.cpp"));
    CHECK_FALSE(reportHasProof("**Fait** : x\n## Vérifié\n## Fichiers\nsrc/a.cpp"));
}

TEST_CASE("nom de fichier : accents français translittérés, forme composée ou décomposée") {
    CHECK(fileSlug("04 Écran principal") == "04-ecran-principal");
    CHECK(fileSlug("Amélioration") == "amelioration");
    CHECK(fileSlug("ÉTÉ à Ça, Noël œuvre") == "ete-a-ca-noel-oeuvre");
    CHECK(fileSlug("E\xcc\x81" "cran principal") == "ecran-principal");  // « É » décomposé (macOS)
    CHECK(fileSlug("Ça\xcc\xa7" "a") == "caa");                        // c cédille décomposé
    CHECK(fileSlug("!!") == "x");
}

TEST_CASE("titre de tâche : en-tête de contexte et préfixe sautés") {
    CHECK(taskSummary("Dépôt : /Users/mathieurouet/Dev/ClaudeDesk\nAjouter le tri des résultats dans la page Orchestrateur.") ==
          "Ajouter le tri des résultats dans la page Orchestrateur.");
    CHECK(taskSummary("Dossier : /Users/x/ClaudeDesk\n\nObjectif : Corriger la fausse alerte de preuve dans le moteur.") ==
          "Corriger la fausse alerte de preuve dans le moteur.");
    CHECK(taskSummary("Contexte : C:/Dev/ClaudeDesk\nTâche : Corriger le moteur d'orchestration pour les rubriques.") ==
          "Corriger le moteur d'orchestration pour les rubriques.");
    CHECK(taskSummary("Dépôt : /Users/x/ClaudeDesk") == "Dépôt : /Users/x/ClaudeDesk");  // rien d'autre : le début tel quel
}

TEST_CASE("orchestrateur : ligne de coût « appels API · outils », ancien fichier sans le nombre d'outils") {
    CHECK(callsSummary(1, 3) == "1 appel API · 3 outils");
    CHECK(callsSummary(18, 35) == "18 appels API · 35 outils");
    CHECK(callsSummary(18, 0) == "18 appels API · 0 outil");
    CHECK(callsSummary(18, -1) == "18 appels API");  // inconnu : jamais « 0 outil »

    FakeHost h;
    Orchestrator o;
    o.settings.objective = "x";
    REQUIRE(o.start(h));
    h.answer("brain", "@@DELEGUER 01\na\n@@FIN");
    o.tick(h);
    REQUIRE(o.tasks.size() == 1);
    auto j = o.toJson();
    REQUIRE(j["tasks"].size() == 1);
    CHECK(j["tasks"][0].contains("tools"));
    // Fichier d'une version précédente : le champ manque, la relecture ne plante pas et reste « inconnu ».
    j["tasks"][0].erase("tools");
    j["tasks"][0].erase("toolsAtSend");
    Orchestrator o2;
    o2.fromJson(j);
    REQUIRE(o2.tasks.size() == 1);
    CHECK(o2.tasks[0].tools == -1);
    CHECK(o2.tasks[0].toolsAtSend == -1);
    CHECK(callsSummary(o2.tasks[0].calls, o2.tasks[0].tools).find("outil") == std::string::npos);
}

TEST_CASE("tâche de fond : commandes enchaînées, le code n'est que celui de la dernière") {
    CHECK(chainsCommands("a; echo \"code $?\"; b"));
    CHECK(chainsCommands("python a.py\npython b.py"));
    CHECK(chainsCommands("for i in 1 2; do a; done; b"));
    CHECK(chainsCommands("a;b"));
    CHECK(chainsCommands("cd x && make; ./run"));
    CHECK_FALSE(chainsCommands("make"));
    CHECK_FALSE(chainsCommands("make;\n"));
    CHECK_FALSE(chainsCommands("a && b"));
    CHECK_FALSE(chainsCommands("a &&\n  b"));
    CHECK_FALSE(chainsCommands("a \\\n  --full"));
    CHECK_FALSE(chainsCommands("python -c 'a; b'"));
    CHECK_FALSE(chainsCommands("echo \"a; b\nc\""));
    CHECK_FALSE(chainsCommands("for i in 1 2; do echo $i; done"));
    CHECK_FALSE(chainsCommands("for i in 1 2\ndo\n  a; b\ndone"));
    CHECK_FALSE(chainsCommands("if x; then a; else b; fi"));
    CHECK_FALSE(chainsCommands("# préparation\nmake"));
    CHECK_FALSE(chainsCommands("set -e\nmake"));
    CHECK_FALSE(chainsCommands("python - <<'EOF'\na\nb\nEOF"));
}

TEST_CASE("tâche de fond : encadré de la discussion, toutes les écritures") {
    for (const char* key : {"@@TACHE_DE_FOND", "@@TÂCHE DE FOND", "@@Tache-de-fond", "@@FOND", "@@ARRIERE_PLAN"}) {
        CAPTURE(key);
        auto segs = splitDirectiveSegments("Je lance.\n" + std::string(key) + " 01 Code | delai=2h\n```bash\nmake\n```\n@@FIN\nSuite.");
        REQUIRE(segs.size() == 3);
        CHECK(segs[1].kind == TextSegment::Job);
        const JobRequest j = parseJobBlock(segs[1].header, segs[1].body);
        CHECK(j.agent == "01 Code");
        CHECK(j.command == "make");
        CHECK(j.timeoutMinutes == 120);
        CHECK(segs[2].body == "Suite.");
    }
    auto segs = splitDirectiveSegments("@@TACHE_DE_FOND\nmake\n@@FIN");
    REQUIRE(segs.size() == 1);
    CHECK(parseJobBlock(segs[0].header, segs[0].body).agent.empty());
}

// ---------------------------------------------------------------------------
// Lecture hors du projet (@@ACCES)
// ---------------------------------------------------------------------------

namespace {

// Un projet et un « dehors » réels : les chemins sont contrôlés sur le disque.
struct AccessDirs {
    std::filesystem::path base, project, outside;
    AccessDirs() {
        namespace fs = std::filesystem;
        static int n = 0;
        base = fs::temp_directory_path() / ("desk-acces-" + std::to_string(::time(nullptr)) + "-" + std::to_string(n++));
        fs::create_directories(base / "projet" / "src");
        fs::create_directories(base / "dehors (rapports)" / "annexes");
        base = fs::canonical(base);
        project = base / "projet";
        outside = base / "dehors (rapports)";
        util::writeFileAtomic(outside / "rapport.md", "mesures");
        util::writeFileAtomic(outside / "voisin.md", "autre");
        util::writeFileAtomic(project / "src" / "a.cpp", "x");
    }
    ~AccessDirs() {
        std::error_code ec;
        std::filesystem::remove_all(base, ec);
    }
    std::string str(const std::filesystem::path& p) const { return util::pathToUtf8(p); }
};

std::string ask(const std::string& path) { return "@@ACCES " + path + "\nLire le rapport.\n@@FIN\n"; }

}  // namespace

TEST_CASE("accès en lecture : analyse des blocs @@ACCES") {
    const Directives d = parseDirectives("@@ACCES `/tmp/un rapport.md`\nPour le bilan.\n@@FIN\n@@ACCÈS\n/tmp/dossier\n"
                                         "Comparer\nles mesures.\n@@FIN\n@@ATTENDRE\n@@FIN");
    REQUIRE(d.access.size() == 2);
    CHECK(d.access[0].path == "/tmp/un rapport.md");
    CHECK(d.access[0].reason == "Pour le bilan.");
    CHECK(d.access[1].path == "/tmp/dossier");
    CHECK(d.access[1].reason == "Comparer les mesures.");
    CHECK(d.wait);
}

TEST_CASE("accès en lecture : chemin relatif, inexistant ou déjà lisible, sans déranger l'humain") {
    AccessDirs f;
    AccessBook b;
    const std::vector<std::string> readable = {f.str(f.project)};
    CHECK_FALSE(b.request({"rapport.md", ""}, readable, ""));
    CHECK_FALSE(b.request({f.str(f.outside / "absent.md"), ""}, readable, ""));
    CHECK_FALSE(b.request({f.str(f.project / "src" / "a.cpp"), ""}, readable, ""));
    CHECK_FALSE(b.request({f.str(f.outside / ".." / "projet" / "src"), ""}, readable, ""));
    CHECK(b.entries.empty());
    const std::string r = b.takeReplies();
    CHECK(r.find("chemin relatif") != std::string::npos);
    CHECK(r.find("introuvable") != std::string::npos);
    CHECK(r.find("déjà lisible") != std::string::npos);
    CHECK(b.takeReplies().empty());
}

TEST_CASE("accès en lecture : « .. » et liens symboliques résolus avant l'affichage et l'accord") {
    AccessDirs f;
    AccessBook b;
    REQUIRE(b.request({f.str(f.outside / "annexes" / ".." / "rapport.md"), ""}, {}, ""));
    CHECK(b.entries.back().path == f.str(f.outside / "rapport.md"));
    std::error_code ec;
    std::filesystem::create_symlink(f.outside / "voisin.md", f.project / "lien.md", ec);
    if (ec) return;  // Windows sans le droit de créer des liens
    // Un lien rangé dans le projet ne rend pas sa cible « déjà lisible ».
    REQUIRE(b.request({f.str(f.project / "lien.md"), ""}, {f.str(f.project)}, ""));
    CHECK(b.entries.back().path == f.str(f.outside / "voisin.md"));
    // Cible remplacée après la demande : rien n'est accordé.
    std::filesystem::remove(f.outside / "voisin.md");
    std::filesystem::create_symlink(f.project / "src" / "a.cpp", f.outside / "voisin.md", ec);
    CHECK_FALSE(b.decide(b.entries.back().id, AccessState::Always));
    CHECK(b.readRules().empty());
}

TEST_CASE("accès en lecture : un fichier seul n'ouvre que lui, un dossier passe par les dossiers lisibles") {
    AccessDirs f;
    AccessBook b;
    REQUIRE(b.request({f.str(f.outside / "rapport.md"), ""}, {}, ""));
    REQUIRE(b.request({f.str(f.outside / "annexes"), ""}, {}, ""));
    CHECK(b.readRules().empty());  // rien avant la réponse de l'humain
    CHECK(b.dirs().empty());
    REQUIRE(b.decide(1, AccessState::Objective));
    REQUIRE(b.decide(2, AccessState::Objective));
    CHECK(b.readRules() == std::vector<std::string>{readRule(f.str(f.outside / "rapport.md"))});
    CHECK(b.dirs() == std::vector<std::string>{f.str(f.outside / "annexes")});
    CHECK(b.readRules()[0].rfind("Read(//", 0) == 0);
    CHECK(b.denyEditRules().size() == 2);
    CHECK_FALSE(fileRuleExpressible("/tmp/a, b.md"));
    CHECK_FALSE(fileRuleExpressible("/tmp/notes [1].md"));
    CHECK_FALSE(fileRuleExpressible("/tmp/x (1) bis.md"));
    CHECK(fileRuleExpressible("/tmp/mes rapports (mars)/a.md"));
}

TEST_CASE("accès en lecture : une commande qui cite un chemin accordé demande l'utilisateur") {
    AccessDirs f;
    AccessBook b;
    const std::string cwd = f.str(f.project), home = f.str(f.base), dir = f.str(f.outside / "annexes"),
                      file = f.str(f.outside / "rapport.md");
    auto cites = [&](const std::string& command, const char* tool = "Bash") {
        return b.commandCitesGrant(tool, {{"command", command}}, cwd, home);
    };
    REQUIRE(b.request({dir, ""}, {}, ""));
    REQUIRE(b.request({file, ""}, {}, ""));
    CHECK_FALSE(cites("python3 w.py \"" + dir + "/d.txt\""));  // rien d'accordé
    REQUIRE(b.decide(1, AccessState::Objective));
    REQUIRE(b.decide(2, AccessState::Always));
    CHECK(cites("python3 w.py \"" + dir + "/d.txt\""));
    CHECK(cites("python3 w.py '" + file + "'", "PowerShell"));
    CHECK(cites("python3 w.py ~/'dehors (rapports)'/rapport.md"));
    CHECK(cites("python3 w.py \"$HOME/dehors (rapports)/rapport.md\""));
    CHECK(cites("python3 w.py \"../dehors (rapports)/annexes\""));
#ifndef _WIN32
    CHECK(cites("python3 w.py " + f.str(f.base) + "/dehors\\ \\(rapports\\)/rapport.md"));
#endif
    CHECK_FALSE(cites("python3 w.py src/a.cpp"));
    CHECK_FALSE(cites("cat \"" + f.str(f.outside / "voisin.md") + "\""));  // seul l'autre fichier est accordé
    CHECK_FALSE(cites("python3 w.py \"" + dir + "\"", "Read"));           // les lectures ne sont pas concernées
    CHECK_FALSE(b.commandCitesGrant("Bash", nlohmann::json::object(), cwd, home));
}

TEST_CASE("accès en lecture : un lien de dossier montre sa cible, et son remplacement retire l'accord") {
    AccessDirs f;
    std::filesystem::create_directories(f.base / "prive");
    REQUIRE(util::linkDirectory(f.outside / "annexes", f.base / "raccourci"));
    AccessBook b;
    REQUIRE(b.request({f.str(f.base / "raccourci"), ""}, {}, ""));
    CHECK(b.entries.back().path == f.str(f.outside / "annexes"));
    REQUIRE(b.decide(b.entries.back().id, AccessState::Always));
    std::filesystem::remove(f.outside / "annexes");
    REQUIRE(util::linkDirectory(f.base / "prive", f.outside / "annexes"));
    CHECK(b.dirs().empty());
    CHECK(b.takeReplies().find("accord est retiré") != std::string::npos);
}

TEST_CASE("accès en lecture : emplacements sensibles signalés") {
    AccessDirs f;
    const std::string home = f.str(f.base);
    CHECK_FALSE(sensitiveWarning(f.str(f.outside / "rapport.md"), home).size());
    CHECK(sensitiveWarning(home, home).find("dossier personnel") != std::string::npos);
    CHECK(sensitiveWarning(f.str(f.base.root_path()), home).find("Racine") != std::string::npos);
    for (const char* p : {".ssh/id", ".aws/credentials", ".gnupg/x", "Library/Keychains/login", "app/.env",
                          ".claude/.credentials.json"})
        CHECK_MESSAGE(!sensitiveWarning(f.str(f.base / p), home).empty(), p);
    util::writeFileAtomic(f.outside / ".env", "CLE=1");
    CHECK(sensitiveWarning(f.str(f.outside), home).find(".env") != std::string::npos);
}

TEST_CASE("accès en lecture : objectif, toujours, refus, enregistrement et relecture") {
    AccessDirs f;
    FakeHost h;
    h.projDir = f.str(f.project);
    Orchestrator o;
    o.settings.objective = "Bilan";
    REQUIRE(o.start(h));
    const std::string prompt = h.brainPrompt;
    const std::vector<std::string> before = h.brainRules;
    CHECK(prompt.find("@@ACCES") != std::string::npos);

    h.answer("brain", ask(f.str(f.outside / "rapport.md")) + ask(f.str(f.outside / "annexes")) +
                          ask(f.str(f.outside / "voisin.md")) + "@@DELEGUER 02\nInstalle.\n@@FIN");
    o.tick(h);
    // Les délégations de la même réponse partent sans attendre l'humain.
    CHECK(h.convs["conv:02 Build"].received.size() == 1);
    REQUIRE(o.access.pending().size() == 3);
    CHECK(h.brainRules == before);

    CHECK(o.decideAccess(h, 1, AccessState::Always));
    CHECK(o.decideAccess(h, 2, AccessState::Objective));
    CHECK_FALSE(o.decideAccess(h, 2, AccessState::Refused));  // déjà tranchée
    o.tick(h);
    CHECK(h.convs["brain"].received.size() == 1);  // une demande attend encore : une seule réponse groupée

    // Enregistrement et relecture, demande en attente comprise.
    Orchestrator again;
    again.fromJson(o.toJson());
    REQUIRE(again.access.entries.size() == 3);
    CHECK(again.access.pending().size() == 1);
    CHECK(again.access.entries[0].state == AccessState::Always);
    CHECK(again.access.entries[1].state == AccessState::Objective);
    CHECK(again.access.replies.size() == 2);

    CHECK(o.decideAccess(h, 3, AccessState::Refused));
    o.tick(h);
    REQUIRE(h.convs["brain"].received.size() == 2);
    const std::string reply = h.convs["brain"].received[1];
    CHECK(reply.find("pour ce projet") != std::string::npos);
    CHECK(reply.find("pour cet objectif") != std::string::npos);
    CHECK(reply.find("REFUSÉ") != std::string::npos);
    CHECK(h.brainPrompt == prompt);  // texte stable : les accords n'y figurent pas
    CHECK(std::count(h.brainRules.begin(), h.brainRules.end(), readRule(f.str(f.outside / "rapport.md"))) == 1);
    CHECK(std::count(h.brainDirs.begin(), h.brainDirs.end(), f.str(f.outside / "annexes")) == 1);
    CHECK(std::count(h.brainDirs.begin(), h.brainDirs.end(), f.str(f.outside)) == 0);

    // Un refus n'est pas redemandé.
    h.answer("brain", ask(f.str(f.outside / "voisin.md")) + "@@ATTENDRE\n@@FIN");
    o.tick(h);
    CHECK(o.access.pending().empty());
    REQUIRE(o.access.replies.size() == 1);
    CHECK(o.access.replies[0].find("déjà refusé") != std::string::npos);

    // Fin de l'objectif : l'accord « pour cet objectif » tombe, « toujours » reste.
    o.tick(h);  // la réponse part
    h.answer("conv:02 Build", "**Fait** : installé. **Vérifié** : 3/3.");
    h.answer("brain", "@@ATTENDRE\n@@FIN");
    for (int i = 0; i < 4; ++i) o.tick(h);
    h.answer("brain", "@@TERMINE\nBilan.\n@@FIN");
    for (int i = 0; i < 3; ++i) o.tick(h);
    REQUIRE(o.state == OrchState::Finished);
    REQUIRE(o.access.entries.size() == 1);
    CHECK(o.access.entries[0].state == AccessState::Always);
    CHECK(o.brainDirs(h.projDir).empty());
    CHECK(o.access.revoke(o.access.entries[0].id));
    CHECK(o.brainAllowRules(h.projDir) == before);
}

TEST_CASE("accès en lecture : demande seule, l'orchestration attend puis reprend ; pas de boucle") {
    AccessDirs f;
    FakeHost h;
    h.projDir = f.str(f.project);
    Orchestrator o;
    o.settings.objective = "Bilan";
    REQUIRE(o.start(h));
    h.answer("brain", ask(f.str(f.outside / "rapport.md")) + "@@TERMINE\nPresque.\n@@FIN");
    o.tick(h);
    CHECK(o.state == OrchState::Working);
    for (int i = 0; i < 3; ++i) o.tick(h);
    CHECK(h.convs["brain"].received.size() == 1);  // ni relance ni compte rendu vide
    REQUIRE(o.decideAccess(h, 1, AccessState::Refused));
    o.tick(h);
    CHECK(h.convs["brain"].received.size() == 2);
    CHECK(o.state == OrchState::Thinking);
    for (int i = 0; i < 3; ++i) {
        h.answer("brain", ask("relatif.md"));
        o.tick(h);
        o.tick(h);
    }
    CHECK(o.state == OrchState::WaitingHuman);
}

TEST_CASE("accès en lecture : demande impossible redite pendant qu'un agent travaille, réponse gardée") {
    AccessDirs f;
    FakeHost h;
    h.projDir = f.str(f.project);
    Orchestrator o;
    o.settings.objective = "Bilan";
    o.settings.maxCycles = 3;
    REQUIRE(o.start(h));
    h.answer("brain", "@@DELEGUER 02\nInstalle.\n@@FIN");
    o.tick(h);
    auto& got = h.convs["brain"].received;
    h.answer("brain", ask("relatif.md"));
    for (int i = 0; i < 25; ++i) {
        o.tick(h);
        o.tick(h);
        if (h.convs["brain"].st.busy) h.answer("brain", ask("relatif.md"));
    }
    CHECK(got.size() == 1);
    h.answer("conv:02 Build", "**Fait** : installé. **Vérifié** : 3/3.");
    o.tick(h);
    REQUIRE(got.size() == 2);
    CHECK(got.back().find("chemin relatif") != std::string::npos);  // la réponse part avec le compte rendu
}

TEST_CASE("accès en lecture : réponse d'office non envoyée quand il ne reste plus d'étape") {
    AccessDirs f;
    FakeHost h;
    h.projDir = f.str(f.project);
    Orchestrator o;
    o.settings.objective = "Bilan";
    REQUIRE(o.start(h));
    h.answer("brain", "@@DELEGUER 02\nInstalle.\n@@FIN");
    o.tick(h);
    h.answer("conv:02 Build", "**Fait** : installé. **Vérifié** : 3/3.");
    o.tick(h);
    REQUIRE(h.convs["brain"].received.size() == 2);
    o.settings.maxCycles = 1;  // l'étape en cours était la dernière
    h.answer("brain", ask("relatif.md"));
    for (int i = 0; i < 5; ++i) o.tick(h);
    CHECK(h.convs["brain"].received.size() == 2);
    CHECK(o.state == OrchState::Paused);
}

TEST_CASE("accès en lecture : @@ATTENDRE admis tant qu'une demande attend l'utilisateur") {
    AccessDirs f;
    FakeHost h;
    h.projDir = f.str(f.project);
    Orchestrator o;
    o.settings.objective = "Bilan";
    REQUIRE(o.start(h));
    h.answer("brain", ask(f.str(f.outside / "rapport.md")) + "@@DELEGUER 02\nInstalle.\n@@FIN");
    o.tick(h);
    h.answer("conv:02 Build", "**Fait** : installé. **Vérifié** : 3/3.");
    o.tick(h);
    REQUIRE(h.convs["brain"].received.size() == 2);
    REQUIRE(o.access.hasPending());
    for (int i = 0; i < 4 && h.convs["brain"].st.busy; ++i) {
        h.answer("brain", "J'attends votre accord de lecture.\n@@ATTENDRE\n@@FIN");
        o.tick(h);
        o.tick(h);
    }
    CHECK(h.convs["brain"].received.size() == 2);
    CHECK(o.state == OrchState::Working);
}

// Répond toujours la même chose tant qu'un message arrive, sans jamais faire finir d'agent.
static int repeatAnswer(Orchestrator& o, FakeHost& h, const std::string& reply) {
    for (int i = 0; i < 25; ++i) {
        if (h.convs["brain"].st.busy) h.answer("brain", reply);
        o.tick(h);
        o.tick(h);
    }
    return h.convs["brain"].st.turns;
}

TEST_CASE("directives sans effet répétées : l'utilisateur est consulté au lieu d'une boucle") {
    std::string reply;
    bool busy = false;
    SUBCASE("agent inconnu") { reply = "@@DELEGUER 09 Absent\nA\n@@FIN"; }
    SUBCASE("agent inconnu, un autre au travail") { reply = "@@DELEGUER 09 Absent\nA\n@@FIN", busy = true; }
    SUBCASE("tâche locale mal formée") { reply = "@@TACHE_LOCALE\nn'importe quoi\n@@FIN"; }
    SUBCASE("interruption d'un agent inconnu") { reply = "@@INTERROMPRE 09 Absent"; }
    SUBCASE("publication non autorisée") { reply = "@@POUSSER\nLe travail\n@@FIN"; }
    SUBCASE("nouvel agent refusé d'office") { reply = "@@NOUVEL_AGENT 02 Build\nPourquoi : x.\n@@FIN"; }
    SUBCASE("consigne seule") { reply = "@@CONSIGNE Réponds court.\n@@FIN"; }
    FakeHost h;
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.publish = kPublishNever;
    o.settings.maxCycles = 0;
    REQUIRE(o.start(h));
    if (busy) {
        h.answer("brain", "@@DELEGUER 01\nA\n@@FIN");
        o.tick(h);
        h.answer("conv:01 Modèle", "**Fait** : A. **Vérifié** : 3/3.");
        o.tick(h);
        h.answer("brain", "@@DELEGUER 02\nB\n@@FIN");
        o.tick(h);
        o.tick(h);
        REQUIRE(o.tasksInFlight() == 1);
        h.convs["brain"].st.busy = true;
    }
    const int start = h.convs["brain"].st.turns;
    CHECK(repeatAnswer(o, h, reply) - start <= 4);
    CHECK(o.state == OrchState::WaitingHuman);
}

TEST_CASE("accès en lecture : chemin remplacé par un lien, l'accord est retiré et signalé") {
#ifndef _WIN32
    namespace fs = std::filesystem;
    AccessDirs f;
    fs::create_directories(f.base / "prive");
    util::writeFileAtomic(f.base / "prive" / "secret.md", "x");
    AccessBook b;
    REQUIRE(b.request({f.str(f.outside / "annexes"), "x"}, {}, "/nulle/part"));
    REQUIRE(b.request({f.str(f.outside / "rapport.md"), "x"}, {}, "/nulle/part"));
    REQUIRE(b.decide(1, AccessState::Always));
    REQUIRE(b.decide(2, AccessState::Always));
    REQUIRE(b.dirs().size() == 1);
    REQUIRE(b.readRules().size() == 1);
    b.takeReplies();
    fs::remove_all(f.outside / "annexes");
    fs::create_directory_symlink(f.base / "prive", f.outside / "annexes");
    fs::remove(f.outside / "rapport.md");
    fs::create_symlink(f.base / "prive" / "secret.md", f.outside / "rapport.md");
    AccessBook again;
    again.fromJson(b.toJson());
    CHECK(b.dirs().empty());
    CHECK(b.readRules().empty());
    CHECK(again.dirs().empty());
    CHECK(again.readRules().empty());
    CHECK(b.takeReplies().find("accord est retiré") != std::string::npos);
    CHECK(b.entries.empty());
#endif
}

TEST_CASE("accès en lecture : cible remplacée par un lien cassé, l'accord est retiré") {
    AccessDirs f;
    AccessBook b;
    const std::filesystem::path file = f.outside / "rapport.md";
    REQUIRE(b.request({f.str(file), ""}, {}, "/nulle"));
    REQUIRE(b.decide(1, AccessState::Always));
    std::filesystem::remove(file);
    std::error_code ec;
    std::filesystem::create_symlink(f.outside / "absent", file, ec);
    if (ec) return;  // liens non permis sur cette machine
    b.recheck();
    CHECK(b.entries.empty());
}

TEST_CASE("accès en lecture : chemin momentanément absent, non transmis mais accord gardé") {
    namespace fs = std::filesystem;
    AccessDirs f;
    AccessBook b;
    REQUIRE(b.request({f.str(f.outside / "annexes"), "x"}, {}, "/nulle/part"));
    REQUIRE(b.decide(1, AccessState::Always));
    b.takeReplies();
    fs::rename(f.outside, f.base / "debranche");
    CHECK(b.dirs().empty());
    CHECK(b.takeReplies().empty());
    CHECK(b.entries.size() == 1);
    fs::rename(f.base / "debranche", f.outside);
    CHECK(b.dirs().size() == 1);
}

TEST_CASE("accès en lecture : le retrait d'un accord devenu un lien apparaît au journal") {
#ifndef _WIN32
    namespace fs = std::filesystem;
    AccessDirs f;
    fs::create_directories(f.base / "prive");
    FakeHost h;
    h.projDir = f.str(f.project);
    Orchestrator o;
    o.settings.objective = "Bilan";
    REQUIRE(o.start(h));
    h.answer("brain", ask(f.str(f.outside / "annexes")) + "@@TERMINE\nPresque.\n@@FIN");
    o.tick(h);
    REQUIRE(o.decideAccess(h, 1, AccessState::Always));
    fs::remove_all(f.outside / "annexes");
    fs::create_directory_symlink(f.base / "prive", f.outside / "annexes");
    o.tick(h);
    o.tick(h);
    CHECK(o.access.entries.empty());
    CHECK(h.brainDirs.empty());
    CHECK(std::any_of(o.log.begin(), o.log.end(),
                      [](const auto& l) { return l.text.find("accord est retiré") != std::string::npos; }));
#endif
}

TEST_CASE("accès en lecture : orchestration terminée et rechargée, la conversation du cerveau n'est pas rouverte") {
    struct Counting : FakeHost {
        int opened = 0;
        bool exists = true;
        bool ensureOpen(const std::string& id) override { return ++opened, exists && FakeHost::ensureOpen(id); }
    };
    AccessDirs f;
    Counting h;
    h.projDir = f.str(f.project);
    Orchestrator o;
    o.settings.objective = "x";
    REQUIRE(o.start(h));
    o.access.noteIssued({"Bash(git status:*)"});  // l'hôte mémorise toujours les règles posées
    REQUIRE(o.access.request({f.str(f.outside / "annexes"), "x"}, {}, "/nulle/part"));
    REQUIRE(o.decideAccess(h, 1, AccessState::Always));
    h.answer("brain", "@@TERMINE\nFait.\n@@FIN");
    o.tick(h);
    o.tick(h);
    REQUIRE(o.state == OrchState::Finished);
    for (bool exists : {true, false}) {
        CAPTURE(exists);
        Orchestrator back;
        back.fromJson(o.toJson());
        h.opened = 0;
        h.exists = exists;
        for (int i = 0; i < 50; ++i) back.tick(h);
        CHECK(h.opened == 0);
    }
    // Réglages encore à remettre à jour et conversation disparue : un seul essai.
    Orchestrator gone;
    nlohmann::json j = o.toJson();
    j["access"]["dirty"] = true;
    gone.fromJson(j);
    h.opened = 0;
    h.exists = false;
    for (int i = 0; i < 50; ++i) gone.tick(h);
    CHECK(h.opened == 1);
}

// ---------------------------------------------------------------------------
// Dossier du dépôt réglé : projet ouvert sur un dossier parent non versionné
// ---------------------------------------------------------------------------

TEST_CASE("compte rendu intermédiaire : une tâche qui attend le changement de dépôt ne le retient pas") {
    PubRepo repo("change");
    FakeHost h;
    h.git = &repo.runner;
    h.projDir = repo.root.generic_string();
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.repoDir = "projet";
    o.settings.maxParallel = 3;
    o.settings.isolation.enabled = true;
    o.settings.isolation.verifyCommand = "exit 0";
    REQUIRE(o.start(h));
    h.answer("brain", "@@DELEGUER 01\na\n@@FIN\n@@DELEGUER 02\nb\n@@FIN\n@@DELEGUER 03 | apres=01\nc\n@@FIN");
    REQUIRE(spin(o, h, [&] {
        return h.convs["conv:01 Modèle"].received.size() == 1 && h.convs["conv:02 Build"].received.size() == 1;
    }));
    o.settings.repoDir = "autre";
    h.answer("conv:01 Modèle", "**Fait** : A. **Vérifié** : 3/3.");
    REQUIRE(spin(o, h, [&] { return o.tasks[0].done; }));
    for (int i = 0; i < 100; ++i) h.t += 1, o.tick(h);
    CHECK(h.convs["brain"].received.size() == 2);
}

TEST_CASE("dossier du dépôt : résolution, chemin introuvable, enregistrement") {
    PubRepo repo("resolution", false);
    const std::string parent = repo.root.generic_string();
    std::string error;
    CHECK(resolveRepoDir(parent, "", error) == parent);
    CHECK(resolveRepoDir(parent, "projet/", error) == repo.work.generic_string());
    CHECK(resolveRepoDir(parent, repo.work.string(), error) == repo.work.generic_string());
    CHECK(error.empty());
    CHECK(resolveRepoDir(parent, "absent", error).empty());
    CHECK(error.find("introuvable") != std::string::npos);
    CHECK(error.find("absent") != std::string::npos);
    CHECK_FALSE(insideGitRepo(parent));
    CHECK(insideGitRepo(repo.work.string()));
    CHECK(repoSubfolders(parent) == std::vector<std::string>{"projet"});

    Orchestrator o;
    o.settings.repoDir = "projet";
    Orchestrator back;
    back.fromJson(o.toJson());
    CHECK(back.settings.repoDir == "projet");

    // L'état de chaque dépôt est mis de côté, pas effacé, et survit à l'enregistrement.
    o.integ.target = "main";
    o.integ.verifiedHead = "abc";
    o.integ.switchRepo("projet");
    CHECK(o.integ.target.empty());
    back.integ.fromJson(o.integ.toJson());
    CHECK(back.integ.repoSetting == "projet");
    back.integ.switchRepo("");
    CHECK(back.integ.target == "main");
    CHECK(back.integ.verifiedHead == "abc");
}

TEST_CASE("dossier du dépôt : consignes inchangées s'il est vide, commandes en « git -C » sinon") {
    PubRepo repo("consignes", false);
    repo.git({"remote", "add", "origin", "git@github.com:compte/produit.git"});
    const std::string parent = repo.root.generic_string();
    Orchestrator o;
    o.settings.isolation.enabled = true;
    const std::string plain = o.brainPrompt(parent);
    CHECK(plain.find("## Dépôt git") == std::string::npos);
    CHECK(plain.find("ni sous la forme `git -C <dossier>`") != std::string::npos);
    CHECK(plain.find("Tu es DÉJÀ à la racine du dépôt") != std::string::npos);
    CHECK(o.brainAllowRules(parent).front() == "Bash(git status:*)");

    o.settings.repoDir = "projet";
    const std::string set = o.brainPrompt(parent);
    CHECK(set == o.brainPrompt(parent));  // stable d'un message à l'autre
    CHECK(set.find("`git -C projet status`") != std::string::npos);
    CHECK(set.find("`git -C projet log --oneline -n 5 orch/integration`") != std::string::npos);
    CHECK(set.find("`gh run list -R compte/produit`") != std::string::npos);
    CHECK(set.find("Tu es DÉJÀ") == std::string::npos);
    const std::vector<std::string> rules = o.brainAllowRules(parent);
    CHECK(rules.front() == "Bash(git -C projet status:*)");
    for (const std::string& r : rules) {
        if (r.rfind("Bash(git", 0) == 0) CHECK(r.rfind("Bash(git -C projet ", 0) == 0);
        if (r.rfind("Bash(gh", 0) == 0) CHECK(r.find(" -R compte/produit:*)") != std::string::npos);
    }
    CHECK(rules.size() == 14);
    CHECK(o.brainDirs(parent).empty());  // dépôt sous le projet : déjà lisible
    o.settings.repoDir = "Mon dépôt";
    CHECK(o.brainAllowRules(parent).front() == "Bash(git -C \"Mon dépôt\" status:*)");
}

// Réplique le calcul de OrchestratorPanel::openBrain : règles gardées, puis celles de ClaudeDesk, mémorisées.
static std::vector<std::string> applyBrainRules(const std::vector<std::string>& config, std::vector<std::string>& issued,
                                                const std::vector<std::string>& allowRules) {
    std::vector<std::string> next = claude::withoutBrainRules(config, issued);
    next.insert(next.end(), allowRules.begin(), allowRules.end());
    for (const std::string& r : allowRules)
        if (std::find(issued.begin(), issued.end(), r) == issued.end()) issued.push_back(r);
    return next;
}

TEST_CASE("règles de consultation : reconnaissance de la forme posée par ClaudeDesk") {
    CHECK(claude::isBrainReadRule("Bash(git status:*)"));
    CHECK(claude::isBrainReadRule("Bash(git -C /depots/a status:*)"));
    CHECK(claude::isBrainReadRule("Bash(git -C \"Mon dépôt\" log:*)"));
    CHECK(claude::isBrainReadRule("Bash(gh run list -R compte/produit:*)"));
    CHECK(claude::isBrainReadRule("Edit(docs/**)"));
    CHECK(!claude::isBrainReadRule("Bash(git -C /autre push:*)"));
    CHECK(!claude::isBrainReadRule("Bash(npm test:*)"));
    CHECK(!claude::isBrainReadRule("Bash(gh pr create -R compte/produit:*)"));
}

TEST_CASE("règles de consultation : passer du dépôt A au dépôt B retire les règles de A") {
    Orchestrator o;
    o.settings.brainReadOnly = true;
    const std::string proj = "/tmp/claudedesk-proj-consultation";
    const std::vector<std::string> userRules = {"Bash(git -C /autre push:*)", "Bash(npm test:*)"};
    o.settings.repoDir = "depot-a";
    const std::vector<std::string> rulesA = o.brainAllowRules(proj);
    o.settings.repoDir = "depot-b";
    const std::vector<std::string> rulesB = o.brainAllowRules(proj);

    std::vector<std::string> issued;
    std::vector<std::string> conv = applyBrainRules(userRules, issued, rulesA);
    conv = applyBrainRules(conv, issued, rulesB);
    for (const std::string& r : conv) CHECK(r.find("depot-a") == std::string::npos);
    std::vector<std::string> expected = userRules;
    expected.insert(expected.end(), rulesB.begin(), rulesB.end());
    CHECK(conv == expected);
}

TEST_CASE("règles de consultation : conversation enregistrée sans mémoire, dépôt A puis B") {
    Orchestrator o;
    o.settings.brainReadOnly = true;
    const std::string proj = "/tmp/claudedesk-proj-consultation";
    const std::vector<std::string> userRules = {"Bash(npm test:*)"};
    o.settings.repoDir = "depot-a";
    const std::vector<std::string> rulesA = o.brainAllowRules(proj);
    o.settings.repoDir = "depot-b";
    const std::vector<std::string> rulesB = o.brainAllowRules(proj);

    std::vector<std::string> noMemory;  // ancienne sauvegarde : rien n'a été mémorisé
    std::vector<std::string> conv = userRules;
    conv.insert(conv.end(), rulesA.begin(), rulesA.end());
    conv = claude::withoutBrainRules(conv, noMemory);
    CHECK(conv == userRules);
    conv.insert(conv.end(), rulesB.begin(), rulesB.end());
    for (const std::string& r : conv) CHECK(r.find("depot-a") == std::string::npos);
    CHECK(conv.size() == userRules.size() + rulesB.size());
}

TEST_CASE("règles de consultation : retour à « aucun dépôt » ne laisse plus de « git -C »") {
    Orchestrator o;
    o.settings.brainReadOnly = true;
    const std::string proj = "/tmp/claudedesk-proj-consultation";
    const std::vector<std::string> userRules = {"Bash(git -C /autre push:*)"};
    o.settings.repoDir = "depot-a";
    const std::vector<std::string> rulesA = o.brainAllowRules(proj);
    o.settings.repoDir = "";
    const std::vector<std::string> rulesVide = o.brainAllowRules(proj);

    std::vector<std::string> issued;
    std::vector<std::string> conv = applyBrainRules(userRules, issued, rulesA);
    conv = applyBrainRules(conv, issued, rulesVide);
    for (const std::string& r : conv) CHECK(r.find(" -C depot-a") == std::string::npos);
    for (const std::string& r : rulesVide) CHECK(r.find(" -C ") == std::string::npos);
    std::vector<std::string> expected = userRules;
    expected.insert(expected.end(), rulesVide.begin(), rulesVide.end());
    CHECK(conv == expected);
}

TEST_CASE("règles de consultation : chemin avec espaces retiré, sans mémoire et avec") {
    Orchestrator o;
    o.settings.brainReadOnly = true;
    const std::string proj = "/tmp/claudedesk-proj-consultation";
    o.settings.repoDir = "Mon dépôt";
    const std::vector<std::string> rulesEspaces = o.brainAllowRules(proj);
    o.settings.repoDir = "depot-b";
    const std::vector<std::string> rulesB = o.brainAllowRules(proj);
    CHECK(rulesEspaces.front() == "Bash(git -C \"Mon dépôt\" status:*)");

    std::vector<std::string> noMemory;
    CHECK(claude::withoutBrainRules(rulesEspaces, noMemory).empty());
    std::vector<std::string> issued;
    std::vector<std::string> conv = applyBrainRules({}, issued, rulesEspaces);
    conv = applyBrainRules(conv, issued, rulesB);
    for (const std::string& r : conv) CHECK(r.find("Mon dépôt") == std::string::npos);
    CHECK(conv == rulesB);
}

TEST_CASE("règles de consultation : deux passages sans changement donnent la même liste") {
    Orchestrator o;
    o.settings.brainReadOnly = true;
    const std::string proj = "/tmp/claudedesk-proj-consultation";
    const std::vector<std::string> userRules = {"Bash(git -C /autre push:*)", "Bash(npm test:*)"};
    o.settings.repoDir = "depot-a";
    const std::vector<std::string> rulesA = o.brainAllowRules(proj);

    std::vector<std::string> issued;
    const std::vector<std::string> premier = applyBrainRules(userRules, issued, rulesA);
    const std::vector<std::string> second = applyBrainRules(premier, issued, rulesA);
    CHECK(second == premier);
    std::vector<std::string> noMemory;
    CHECK(applyBrainRules(premier, noMemory, rulesA) == premier);
}

TEST_CASE("dossier du dépôt : isolation et publication depuis un dossier parent non versionné") {
    PubRepo repo("parent");
    const std::string before = repo.remoteHead();
    FakeHost h;
    h.git = &repo.runner;
    h.projDir = repo.root.generic_string();
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.repoDir = "projet";
    o.settings.isolation.enabled = true;
    o.settings.isolation.verifyCommand = "exit 0";
    REQUIRE(o.start(h));
    h.answer("brain", "@@DELEGUER 01 Modèle | modele=haiku\nfaire A\n@@FIN");
    REQUIRE(spin(o, h, [&] { return h.convs["conv:01 Modèle"].received.size() == 1; }));
    CHECK(o.integ.ready());
    CHECK(h.lastAgentCwd.find("projet.agents/01-modele") != std::string::npos);
    CHECK(h.convs["conv:01 Modèle"].received[0].find("copie du dépôt") != std::string::npos);

    // Un changement de réglage attend la fin de l'agent.
    o.settings.repoDir = "autre";
    o.tick(h);
    CHECK(o.integ.repoSetting == "projet");
    o.settings.repoDir = "projet";

    util::writeFileAtomic(util::pathFromUtf8(h.lastAgentCwd) / "zones.txt", "zones\n");
    h.answer("conv:01 Modèle", "**Fait** : zones");
    REQUIRE(spin(o, h, [&] { return fs::exists(repo.work / "zones.txt") && h.convs["brain"].received.size() == 2; }));
    h.answer("brain", "@@POUSSER\nLes zones\n@@FIN");
    o.tick(h);
    REQUIRE(settle(o, h));
    INFO(o.publishRequest().message);
    CHECK(o.publishRequest().state == PublishState::Pending);
    REQUIRE(o.publishAccept(h));
    REQUIRE(settle(o, h));
    CHECK(o.publishRequest().state == PublishState::Published);
    CHECK(repo.remoteHead() != before);
    CHECK(repo.remoteHead() == repo.git({"rev-parse", "main"}));
}

TEST_CASE("dossier du dépôt : introuvable ou non versionné, l'erreur dit où le régler") {
    PubRepo repo("erreur");
    for (const char* setting : {"absent", ""}) {
        FakeHost h;
        h.git = &repo.runner;
        h.projDir = repo.root.generic_string();
        Orchestrator o;
        o.settings.objective = "x";
        o.settings.repoDir = setting;
        REQUIRE(o.start(h));
        h.answer("brain", "@@POUSSER\nx\n@@FIN");
        o.tick(h);
        REQUIRE(settle(o, h));
        CHECK(o.publishRequest().state == PublishState::Failed);
        CHECK(o.publishRequest().message.find("Dossier du dépôt") != std::string::npos);
    }
}

// ---------------------------------------------------------------------------
// Heure dans les messages automatiques et consignes permanentes
// ---------------------------------------------------------------------------

static int64_t localStamp(int year, int month, int day, int hour, int minute) {
    std::tm tm{};
    tm.tm_year = year - 1900;
    tm.tm_mon = month - 1;
    tm.tm_mday = day;
    tm.tm_hour = hour;
    tm.tm_min = minute;
    tm.tm_isdst = -1;
    return (int64_t)std::mktime(&tm);
}

static const char* kClock = "Nous sommes le samedi 26 décembre 2026, 14 h 05.";
static const char* kRulesTitle = "# Consignes permanentes de l'utilisateur";

static bool has(const std::string& s, const std::string& part) { return s.find(part) != std::string::npos; }

static FakeHost clockHost() {
    FakeHost h;
    h.t = localStamp(2026, 12, 26, 14, 5);
    return h;
}

TEST_CASE("heure : phrase en français, indépendante de la langue du système") {
    CHECK(clockLine(localStamp(2026, 12, 26, 14, 5)) == kClock);
    CHECK(clockLine(localStamp(2027, 8, 1, 9, 0)) == "Nous sommes le dimanche 1er août 2027, 9 h 00.");
}

TEST_CASE("heure : dans chaque message automatique, jamais dans celui de l'humain") {
    FakeHost h = clockHost();
    Orchestrator o;
    o.settings.objective = "x";
    REQUIRE(o.start(h));
    auto& got = h.convs["brain"].received;
    CHECK(has(got.back(), kClock));  // objectif
    h.answer("brain", "@@DELEGUER 01 Modèle\nA\n@@FIN\n@@DELEGUER 02 Build\nB\n@@FIN");
    o.tick(h);
    h.answer("conv:01 Modèle", "**Fait** : A");
    o.tick(h);
    REQUIRE(got.size() == 2);
    CHECK(has(got.back(), "# Compte rendu intermédiaire"));
    CHECK(has(got.back(), kClock));
    h.answer("brain", "@@ATTENDRE\n@@FIN");
    o.tick(h);
    h.answer("conv:02 Build", "**Fait** : B");
    o.tick(h);
    REQUIRE(got.size() == 3);
    CHECK(has(got.back(), "# Comptes rendus"));
    CHECK(has(got.back(), kClock));
    h.answer("brain", "rien");  // relance
    o.tick(h);
    REQUIRE(got.size() == 4);
    CHECK(has(got.back(), kClock));
    h.answer("brain", "@@HUMAIN\nQuelle couleur ?\n@@FIN");
    o.tick(h);
    REQUIRE(o.answerHuman(h, "Bleu"));
    CHECK(has(got.back(), "# Réponse de l'humain"));
    CHECK(has(got.back(), kClock));
    h.answer("brain", "@@PAUSE\nplan\n@@FIN");
    o.tick(h);
    h.t = localStamp(2026, 12, 26, 19, 30);
    o.resume(h);
    CHECK(has(got.back(), "# Reprise après ta pause"));
    CHECK(has(got.back(), "Nous sommes le samedi 26 décembre 2026, 19 h 30."));
    CHECK_FALSE(has(got.back(), kClock));
    const size_t n = got.size();
    h.send("brain", "Bonjour", {});  // l'humain écrit dans la discussion
    CHECK(got.size() == n + 1);
    CHECK(got.back() == "Bonjour");
}

TEST_CASE("consignes : au départ, puis une seule fois après un changement, puis levées") {
    FakeHost h = clockHost();
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.standingRules = "Pas de calcul avant 19 h.";
    REQUIRE(o.start(h));
    auto& got = h.convs["brain"].received;
    CHECK(has(got.back(), std::string(kRulesTitle)));
    CHECK(has(got.back(), "Pas de calcul avant 19 h."));
    auto nudge = [&] {
        const size_t n = got.size();
        h.answer("brain", "@@DELEGUER 01 Modèle\nA\n@@FIN");
        o.tick(h);
        h.answer("conv:01 Modèle", "**Fait** : A");
        o.tick(h);
        REQUIRE(got.size() == n + 1);
    };
    nudge();
    CHECK_FALSE(has(got.back(), kRulesTitle));  // inchangées
    o.settings.standingRules = "Pas de calcul avant 20 h.";
    nudge();
    CHECK(has(got.back(), "Pas de calcul avant 20 h."));
    nudge();
    CHECK_FALSE(has(got.back(), kRulesTitle));
    o.settings.standingRules = "";
    nudge();
    CHECK(has(got.back(), kRulesTitle));
    CHECK(has(got.back(), "levées"));
    nudge();
    CHECK_FALSE(has(got.back(), kRulesTitle));
}

TEST_CASE("consignes : sans réglage, rien n'est ajouté") {
    FakeHost h = clockHost();
    Orchestrator o;
    o.settings.objective = "x";
    REQUIRE(o.start(h));
    CHECK_FALSE(has(h.convs["brain"].received.back(), "Consignes permanentes"));
}

TEST_CASE("consignes : jointes à une conversation résumée et à la reprise après pause") {
    FakeHost h = clockHost();
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.standingRules = "Répondre en français.";
    REQUIRE(o.start(h));
    h.answer("brain", "@@DELEGUER 01 Modèle\nA\n@@FIN");
    o.tick(h);
    o.conversationReplaced("brain", "brain#neuf");
    h.convs["brain#neuf"].st.exists = true;
    h.answer("conv:01 Modèle", "**Fait** : A");
    o.tick(h);
    auto& got = h.convs["brain#neuf"].received;
    REQUIRE(got.size() == 1);
    CHECK(has(got.back(), "# Rappel de l'objectif"));
    CHECK(has(got.back(), "Répondre en français."));
    h.answer("brain#neuf", "@@PAUSE\nplan\n@@FIN");
    o.tick(h);
    o.resume(h);
    REQUIRE(got.size() == 2);
    CHECK(has(got.back(), "Répondre en français."));
}

TEST_CASE("consignes : @@CONSIGNE ajoute sans doublon") {
    FakeHost h = clockHost();
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.standingRules = "Répondre en français.";
    REQUIRE(o.start(h));
    h.answer("brain", "Noté.\n@@CONSIGNE\nPas de calcul avant 19 h.\n@@FIN\n@@DELEGUER 01 Modèle\nA\n@@FIN");
    o.tick(h);
    CHECK(o.settings.standingRules == "Répondre en français.\nPas de calcul avant 19 h.");
    h.answer("conv:01 Modèle", "**Fait** : A");
    o.tick(h);
    CHECK(has(h.convs["brain"].received.back(), "Pas de calcul avant 19 h."));
    h.answer("brain", "@@CONSIGNE\nPas de calcul avant 19 h.\n@@FIN\n@@ATTENDRE\n@@FIN");
    o.tick(h);
    CHECK(o.settings.standingRules == "Répondre en français.\nPas de calcul avant 19 h.");
}

TEST_CASE("consignes : la saisie en cours et la ligne notée entre-temps sont gardées") {
    CHECK(mergeStandingRules("alpha", "alphaZ", "alpha\nbeta") == "alphaZ\nbeta");
    CHECK(mergeStandingRules("alpha", "alphaZ", "alpha") == "alphaZ");
    CHECK(mergeStandingRules("alpha", "", "alpha\nbeta") == "beta");
    CHECK(mergeStandingRules("", "gamma\n", "beta") == "gamma\nbeta");
    CHECK(mergeStandingRules("alpha", "alpha\nbeta", "alpha\nbeta") == "alpha\nbeta");  // jamais en double
}

TEST_CASE("consignes : @@CONSIGNE seule ne fait rien avancer") {
    CHECK(parseDirectives("@@CONSIGNE\nA\n@@FIN").empty());

    SUBCASE("réponse à ClaudeDesk : relancée comme sans directive") {
        FakeHost h = clockHost();
        Orchestrator o;
        o.settings.objective = "x";
        REQUIRE(o.start(h));
        h.answer("brain", "@@CONSIGNE\nA\n@@FIN");
        o.tick(h);
        CHECK(o.settings.standingRules == "A");
        REQUIRE(h.convs["brain"].received.size() == 2);
        CHECK(has(h.convs["brain"].received.back(), "Ta réponse ne contient aucune directive"));
        CHECK(o.tasks.empty());
    }
    SUBCASE("discussion : une orchestration terminée le reste, et une consigne retirée ne revient pas") {
        FakeHost h = clockHost();
        Orchestrator o;
        o.settings.objective = "x";
        REQUIRE(o.start(h));
        h.answer("brain", "@@TERMINE\nfini\n@@FIN");
        o.tick(h);
        h.answer("brain", "Noté.\n@@CONSIGNE\nA\n@@FIN");
        o.tick(h);
        CHECK(o.state == OrchState::Finished);
        CHECK(o.settings.standingRules == "A");
        CHECK(h.convs["brain"].received.size() == 1);
        o.settings.standingRules = "";
        o.tick(h);
        CHECK(o.settings.standingRules == "");
    }
    SUBCASE("question en attente : elle reste posée") {
        FakeHost h = clockHost();
        Orchestrator o;
        o.settings.objective = "x";
        REQUIRE(o.start(h));
        h.answer("brain", "@@HUMAIN\nQuelle couleur ?\n@@FIN");
        o.tick(h);
        h.answer("brain", "@@CONSIGNE\nA\n@@FIN");
        o.tick(h);
        CHECK(o.state == OrchState::WaitingHuman);
        CHECK(o.settings.standingRules == "A");
    }
}

TEST_CASE("consignes : affichées comme une directive") {
    auto segs = splitDirectiveSegments("Noté.\n@@CONSIGNE\nPas avant 19 h.\n@@FIN");
    REQUIRE(segs.size() == 2);
    CHECK(segs[1].kind == TextSegment::Standing);
    CHECK(segs[1].body == "Pas avant 19 h.");
}

TEST_CASE("consignes : réglage enregistré puis relu") {
    Orchestrator o;
    o.settings.standingRules = "Ligne 1\nLigne 2";
    Orchestrator o2;
    o2.fromJson(o.toJson());
    CHECK(o2.settings.standingRules == "Ligne 1\nLigne 2");
}

TEST_CASE("consignes : après relecture et reprise, jointes une fois, sans passer pour un changement") {
    FakeHost h = clockHost();
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.standingRules = "A";
    REQUIRE(o.start(h));
    h.answer("brain", "@@DELEGUER 01 Modèle\nfaire\n@@FIN");
    o.tick(h);
    Orchestrator o2;
    o2.fromJson(o.toJson());
    o2.resume(h);
    auto& got = h.convs["brain"].received;
    h.answer("conv:01 Modèle", "**Fait** : A");
    o2.tick(h);
    REQUIRE(got.size() == 2);
    CHECK(has(got.back(), kRulesTitle));
    CHECK_FALSE(has(got.back(), "remplace"));
    h.answer("brain", "@@DELEGUER 01 Modèle\nencore\n@@FIN");
    o2.tick(h);
    h.answer("conv:01 Modèle", "**Fait** : B");
    o2.tick(h);
    REQUIRE(got.size() == 3);
    CHECK_FALSE(has(got.back(), kRulesTitle));
}

TEST_CASE("consignes du cerveau : identiques quels que soient l'heure et les consignes permanentes") {
    FakeHost h = clockHost();
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.standingRules = "Consigne alpha";
    REQUIRE(o.start(h));
    const std::string first = h.brainPrompt;
    const auto rules = h.brainRules;
    CHECK(has(first, "@@CONSIGNE"));
    CHECK_FALSE(has(first, "Consigne alpha"));
    CHECK_FALSE(has(first, "Nous sommes le"));
    h.t = localStamp(2027, 1, 3, 8, 0);
    o.settings.standingRules = "Consigne bêta";
    h.answer("brain", "@@DELEGUER 01 Modèle\nA\n@@FIN");
    o.tick(h);
    h.answer("conv:01 Modèle", "**Fait** : A");
    o.tick(h);
    CHECK(h.brainPrompt == first);
    CHECK(h.brainRules == rules);
}

// ---------------------------------------------------------------------------
// « Ne pas déranger jusqu'à… »
// ---------------------------------------------------------------------------

static const char* kQuietLine =
    "L'utilisateur ne veut pas être dérangé jusqu'à 08 h 00 : ne pose pas de question, tranche avec l'option prudente "
    "et réversible et note ton choix pour le bilan ; ce qui est irréversible ou externe attend.";
static const char* kNudge = "# Ne pas déranger";

static int countOf(const std::vector<std::string>& got, const std::string& part) {
    int n = 0;
    for (auto& m : got) n += has(m, part) ? 1 : 0;
    return n;
}

// Lancée à 14 h 05, « ne pas déranger » jusqu'au lendemain 8 h.
static void startQuiet(FakeHost& h, Orchestrator& o) {
    o.settings.objective = "x";
    o.settings.quietUntil = localStamp(2026, 12, 27, 8, 0);
    REQUIRE(o.start(h));
}

TEST_CASE("ne pas déranger : prochaine occurrence de l'heure choisie") {
    const int64_t now = localStamp(2026, 12, 26, 23, 30);
    CHECK(nextTimeOfDay(now, 8, 0) == localStamp(2026, 12, 27, 8, 0));
    CHECK(nextTimeOfDay(now, 23, 45) == localStamp(2026, 12, 26, 23, 45));
    CHECK(nextTimeOfDay(now, 23, 30) == localStamp(2026, 12, 27, 23, 30));
    CHECK(hourLabel(localStamp(2026, 12, 27, 8, 0)) == "08 h 00");
}

TEST_CASE("chef d'équipe : heure et consignes au départ, une fois après un changement, sur une conversation neuve") {
    FakeHost h = clockHost();
    Orchestrator o;
    h.agentList.push_back({"10 Pilote", "coordonne"});
    o.settings.objective = "x";
    o.settings.superAgents = {{"10 Pilote", {"01 Modèle", "02 Build"}}};
    o.settings.standingRules = "Pas de calcul avant 19 h.";
    REQUIRE(o.start(h));
    h.answer("brain", "@@DELEGUER 10 Pilote\nMission.\n@@FIN");
    o.tick(h);
    auto& got = h.convs["conv:10 Pilote"].received;
    REQUIRE(got.size() == 1);
    CHECK(has(got[0], clockLine(h.now())));
    CHECK(has(got[0], std::string(kRulesTitle)));
    CHECK(has(got[0], "Pas de calcul avant 19 h."));
    auto round = [&] {
        const size_t n = got.size();
        h.answer("conv:10 Pilote", "@@DELEGUER 01\nA\n@@FIN");
        o.tick(h);
        h.answer("conv:01 Modèle", "**Fait** : A");
        o.tick(h);
        REQUIRE(got.size() == n + 1);
        CHECK(has(got.back(), clockLine(h.now())));
    };
    round();
    CHECK_FALSE(has(got.back(), std::string(kRulesTitle)));
    o.settings.standingRules = "Pas de calcul avant 20 h.";
    round();
    CHECK(has(got.back(), "Pas de calcul avant 20 h."));
    round();
    CHECK_FALSE(has(got.back(), std::string(kRulesTitle)));
    // La mission survit au rechargement : les consignes déjà données sont connues.
    Orchestrator o2;
    o2.fromJson(o.toJson());
    CHECK(o2.toJson()["tasks"] == o.toJson()["tasks"]);
}

TEST_CASE("chef d'équipe : « ne pas déranger » rappelé, sa question va toujours à l'orchestrateur") {
    FakeHost h = clockHost();
    Orchestrator o;
    h.agentList.push_back({"10 Pilote", "coordonne"});
    o.settings.superAgents = {{"10 Pilote", {"01 Modèle", "02 Build"}}};
    startQuiet(h, o);
    h.answer("brain", "@@DELEGUER 10 Pilote\nMission.\n@@FIN");
    o.tick(h);
    auto& got = h.convs["conv:10 Pilote"].received;
    REQUIRE(got.size() == 1);
    CHECK(has(got[0], "ne veut pas être dérangé jusqu'à 08 h 00"));
    h.answer("conv:10 Pilote", "@@HUMAIN\nQuel format ?\n@@FIN");
    o.tick(h);
    o.tick(h);
    CHECK(o.humanQuestion.empty());
    CHECK(has(h.convs["brain"].received.back(), "Quel format ?"));
}

TEST_CASE("ne pas déranger : réglage enregistré puis relu, vide par défaut") {
    Orchestrator o;
    CHECK(o.settings.quietUntil == 0);
    o.settings.quietUntil = localStamp(2026, 12, 27, 8, 0);
    Orchestrator o2;
    o2.fromJson(o.toJson());
    CHECK(o2.settings.quietUntil == localStamp(2026, 12, 27, 8, 0));
}

TEST_CASE("ne pas déranger : le cerveau est prévenu par ses messages, ses consignes système ne changent pas") {
    FakeHost ref = clockHost();
    Orchestrator plain;
    plain.settings.objective = "x";
    REQUIRE(plain.start(ref));
    CHECK_FALSE(has(ref.convs["brain"].received.back(), "dérangé"));
    FakeHost h = clockHost();
    Orchestrator o;
    startQuiet(h, o);
    CHECK(has(h.convs["brain"].received.back(), kQuietLine));
    CHECK(h.brainPrompt == ref.brainPrompt);
    CHECK(h.brainRules == ref.brainRules);
    h.t = localStamp(2026, 12, 27, 9, 0);  // passé l'heure : la ligne disparaît
    h.answer("brain", "@@DELEGUER 01\nA\n@@FIN");
    o.tick(h);
    h.answer("conv:01 Modèle", "Fait : A.");
    o.tick(h);
    CHECK_FALSE(has(h.convs["brain"].received.back(), "dérangé"));
}

TEST_CASE("ne pas déranger : question renvoyée une seule fois, puis elle attend") {
    FakeHost h = clockHost();
    Orchestrator o;
    startQuiet(h, o);
    auto& got = h.convs["brain"].received;
    h.answer("brain", "@@HUMAIN\nQuelle couleur ?\n@@FIN");
    o.tick(h);
    CHECK(o.state == OrchState::WaitingHuman);
    o.tick(h);
    REQUIRE(got.size() == 2);
    CHECK(has(got.back(), kNudge));
    CHECK(has(got.back(), "Quelle couleur ?"));
    CHECK(has(got.back(), kQuietLine));
    h.answer("brain", "@@HUMAIN\nQuelle couleur, vraiment ?\n@@FIN");  // il insiste
    for (int i = 0; i < 5; ++i) o.tick(h);
    CHECK(got.size() == 2);
    CHECK(o.state == OrchState::WaitingHuman);
    CHECK(has(o.humanQuestion, "vraiment"));  // visible dans l'application
    CHECK(h.notified.empty());
}

TEST_CASE("ne pas déranger : une autre question, après du travail fini, a droit à sa relance ; la même, non") {
    FakeHost h = clockHost();
    Orchestrator o;
    startQuiet(h, o);
    auto& got = h.convs["brain"].received;
    h.answer("brain", "@@HUMAIN\nQuelle couleur ?\n@@FIN");
    o.tick(h);
    o.tick(h);
    h.answer("brain", "@@DELEGUER 01\nA\n@@FIN");  // il tranche et avance
    o.tick(h);
    h.answer("conv:01 Modèle", "Fait : A.");
    o.tick(h);
    REQUIRE(got.size() == 3);  // compte rendu
    std::string next;
    int expected = 0;
    SUBCASE("autre question") { next = "Quelle taille ?", expected = 2; }
    SUBCASE("même question") { next = "Quelle couleur ?", expected = 1; }
    h.answer("brain", "@@HUMAIN\n" + next + "\n@@FIN");
    o.tick(h);
    o.tick(h);
    CHECK(countOf(got, kNudge) == expected);
}

TEST_CASE("ne pas déranger : pas de relance tant qu'un agent travaille") {
    FakeHost h = clockHost();
    Orchestrator o;
    startQuiet(h, o);
    auto& got = h.convs["brain"].received;
    h.answer("brain", "@@DELEGUER 01\nA\n@@FIN\n@@HUMAIN\nQuelle couleur ?\n@@FIN");
    o.tick(h);
    o.tick(h);
    CHECK(countOf(got, kNudge) == 0);
    h.answer("conv:01 Modèle", "Fait : A.");
    o.tick(h);
    o.tick(h);
    REQUIRE(countOf(got, kNudge) == 1);
    CHECK(has(got.back(), "Fait : A."));  // l'avancement est joint
}

TEST_CASE("ne pas déranger : rien n'est accordé à la place de l'utilisateur") {
    FakeHost h = clockHost();
    Orchestrator o;
    startQuiet(h, o);
    h.answer("brain", "@@NOUVEL_AGENT 04 Docs\nPourquoi : documenter.\n@@FIN");
    o.tick(h);
    for (int i = 0; i < 3; ++i) o.tick(h);
    CHECK(o.state == OrchState::WaitingHuman);
    CHECK(o.pendingAgents.size() == 1);
    CHECK(h.convs["brain"].received.size() == 1);
    h.t = localStamp(2026, 12, 27, 8, 0);
    o.tick(h);
    CHECK(o.pendingAgents.size() == 1);
    CHECK(o.state == OrchState::WaitingHuman);
}

TEST_CASE("ne pas déranger : s'éteint à l'heure dite, une seule notification de ce qui attend") {
    FakeHost h = clockHost();
    Orchestrator o;
    startQuiet(h, o);
    h.answer("brain", "@@HUMAIN\nQuelle couleur ?\n@@FIN");
    o.tick(h);
    o.tick(h);
    h.answer("brain", "@@HUMAIN\nQuelle couleur ?\n@@FIN");
    o.tick(h);
    h.permissions = 2;
    h.t = localStamp(2026, 12, 27, 7, 59);
    o.tick(h);
    CHECK(h.notified.empty());
    CHECK(o.quiet(h.t));
    h.t = localStamp(2026, 12, 27, 8, 0);
    for (int i = 0; i < 3; ++i) o.tick(h);
    CHECK(o.settings.quietUntil == 0);
    REQUIRE(h.notified.size() == 1);
    CHECK(has(h.notified[0], "Quelle couleur ?"));
    CHECK(has(h.notified[0], "2 autorisation"));
}

namespace {
struct QuotaHost : FakeHost {
    int64_t reset = 0;
    int64_t resetsAt(const std::string& w) override { return w == "five_hour" ? reset : 0; }
};
}  // namespace

TEST_CASE("ne pas déranger : quota atteint, la question reste ouverte, est annoncée à la fin et accepte une réponse") {
    for (bool quietMode : {false, true}) {
        CAPTURE(quietMode);
        QuotaHost h;
        h.t = localStamp(2026, 12, 26, 14, 5);
        h.reset = localStamp(2026, 12, 27, 9, 0);
        Orchestrator o;
        o.settings.objective = "x";
        if (quietMode) o.settings.quietUntil = localStamp(2026, 12, 27, 8, 0);
        REQUIRE(o.start(h));
        h.answer("brain", "@@HUMAIN\nQuelle couleur ?\n@@FIN");
        h.usage = 0.99;
        o.tick(h);
        o.tick(h);
        CHECK(o.state == OrchState::WaitingHuman);
        h.t = localStamp(2026, 12, 27, 8, 0);
        for (int i = 0; i < 3; ++i) o.tick(h);
        if (quietMode) {
            CHECK(h.notified.size() == 1);
            CHECK((!h.notified.empty() && has(h.notified[0], "Quelle couleur ?")));
        }
        CHECK(o.answerHuman(h, "Bleu"));
    }
}

TEST_CASE("ne pas déranger : après la réinitialisation du quota, la question revient sans nouvelle notification") {
    QuotaHost h;
    h.t = localStamp(2026, 12, 26, 14, 5);
    h.reset = localStamp(2026, 12, 27, 9, 0);
    Orchestrator o;
    startQuiet(h, o);
    h.answer("brain", "@@HUMAIN\nQuelle couleur ?\n@@FIN");
    h.usage = 0.99;
    o.tick(h);
    const int seq = o.questionSeq;
    o.tick(h);
    h.t = localStamp(2026, 12, 27, 8, 0);
    o.tick(h);
    h.t = localStamp(2026, 12, 27, 9, 1);
    h.usage = 0.0;
    for (int i = 0; i < 3; ++i) o.tick(h);
    CHECK(o.state == OrchState::WaitingHuman);
    CHECK(o.questionSeq == seq);
    CHECK(h.notified.size() == 1);
}

TEST_CASE("ne pas déranger : arrêté avant l'heure, le cerveau l'apprend une seule fois, même après relecture") {
    FakeHost h = clockHost();
    Orchestrator o;
    startQuiet(h, o);
    h.answer("brain", "@@DELEGUER 01\nA\n@@FIN\n@@DELEGUER 02\nB\n@@FIN");
    o.tick(h);
    o.settings.quietUntil = 0;  // bouton « Arrêter »
    Orchestrator back;
    back.fromJson(o.toJson());
    CHECK(back.toJson().value("quietTold", int64_t(0)) == localStamp(2026, 12, 27, 8, 0));
    h.answer("conv:01 Modèle", "Fait : A.");
    o.tick(h);
    REQUIRE(h.convs["brain"].received.size() == 2);
    CHECK(has(h.convs["brain"].received.back(), "de nouveau disponible"));
    h.answer("brain", "@@ATTENDRE\n@@FIN");
    o.tick(h);
    h.answer("conv:02 Build", "Fait : B.");
    o.tick(h);
    REQUIRE(h.convs["brain"].received.size() == 3);
    CHECK_FALSE(has(h.convs["brain"].received.back(), "de nouveau disponible"));
}

TEST_CASE("ne pas déranger : terminé à l'heure dite, aucun avis de retour au cerveau") {
    FakeHost h = clockHost();
    Orchestrator o;
    startQuiet(h, o);
    h.answer("brain", "@@DELEGUER 01\nA\n@@FIN");
    o.tick(h);
    h.t = localStamp(2026, 12, 27, 8, 0);
    h.answer("conv:01 Modèle", "Fait : A.");
    o.tick(h);
    REQUIRE(h.convs["brain"].received.size() == 2);
    CHECK_FALSE(has(h.convs["brain"].received.back(), "de nouveau disponible"));
}

TEST_CASE("chef d'équipe : « ne pas déranger » arrêté avant l'heure, appris une seule fois") {
    FakeHost h = clockHost();
    Orchestrator o;
    h.agentList.push_back({"10 Pilote", "coordonne"});
    o.settings.superAgents = {{"10 Pilote", {"01 Modèle", "02 Build"}}};
    startQuiet(h, o);
    h.answer("brain", "@@DELEGUER 10 Pilote\nMission.\n@@FIN");
    o.tick(h);
    h.answer("conv:10 Pilote", "@@DELEGUER 01\nA\n@@FIN\n@@DELEGUER 02\nB\n@@FIN");
    o.tick(h);
    o.settings.quietUntil = 0;
    h.answer("conv:01 Modèle", "Fait : A.");
    for (int i = 0; i < 3; ++i) o.tick(h);
    auto& got = h.convs["conv:10 Pilote"].received;
    REQUIRE(got.size() == 2);
    CHECK(has(got[1], "de nouveau disponible"));
    h.answer("conv:10 Pilote", "@@ATTENDRE\n@@FIN");
    o.tick(h);
    h.answer("conv:02 Build", "Fait : B.");
    for (int i = 0; i < 3; ++i) o.tick(h);
    REQUIRE(got.size() == 3);
    CHECK_FALSE(has(got[2], "de nouveau disponible"));
}

TEST_CASE("ne pas déranger : question et nouvel agent ensemble, rien n'est renvoyé") {
    FakeHost h = clockHost();
    Orchestrator o;
    startQuiet(h, o);
    h.answer("brain", "@@NOUVEL_AGENT 04 Docs\nPourquoi : documenter.\n@@FIN\n@@HUMAIN\nQuelle couleur ?\n@@FIN");
    for (int i = 0; i < 4; ++i) o.tick(h);
    CHECK(o.pendingAgents.size() == 1);
    CHECK(h.convs["brain"].received.size() == 1);
}

TEST_CASE("ne pas déranger : la fin du mode cite l'accès, l'envoi et le nouvel agent en attente") {
    FakeHost h = clockHost();
    Orchestrator o;
    startQuiet(h, o);
    h.answer("brain", "@@NOUVEL_AGENT 04 Docs\nPourquoi : documenter.\n@@FIN");
    o.tick(h);
    REQUIRE(o.access.request({"/etc/hosts", "x"}, {}, "/nulle"));
    auto j = o.toJson();
    j["publishRequest"]["state"] = (int)PublishState::Pending;
    Orchestrator back;
    back.fromJson(j);
    h.t = localStamp(2026, 12, 27, 8, 0);
    back.tick(h);
    REQUIRE(h.notified.size() == 1);
    CHECK(has(h.notified[0], "nouvel agent"));
    CHECK(has(h.notified[0], "accès hors du projet"));
    CHECK(has(h.notified[0], "envoi en ligne"));
}

TEST_CASE("ne pas déranger : la fin du mode cite la question d'une orchestration en pause") {
    FakeHost h = clockHost();
    Orchestrator o;
    startQuiet(h, o);
    h.answer("brain", "@@DELEGUER 01\nA\n@@FIN\n@@HUMAIN\nQuelle couleur ?\n@@FIN");
    o.tick(h);
    o.pause("vous");
    h.t = localStamp(2026, 12, 27, 8, 0);
    o.tick(h);
    REQUIRE(h.notified.size() == 1);
    CHECK(has(h.notified[0], "Quelle couleur ?"));
}

TEST_CASE("ne pas déranger : rien en attente, aucune notification à la fin") {
    FakeHost h = clockHost();
    Orchestrator o;
    startQuiet(h, o);
    h.t = localStamp(2026, 12, 27, 8, 0);
    o.tick(h);
    CHECK(o.settings.quietUntil == 0);
    CHECK(h.notified.empty());
}

TEST_CASE("super agents : un membre qui a une tâche en file n'est pas libre") {
    FakeHost h;
    Orchestrator o;
    withPilot(h, o);
    REQUIRE(o.start(h));
    h.answer("brain", "@@DELEGUER 10 Pilote\nMission.\n@@FIN");
    o.tick(h);
    auto& pilot = h.convs["conv:10 Pilote"];
    // 02 sert à l'utilisateur : sa tâche reste en file. Le refus de « 03 Check » est à rendre, mais personne à relancer.
    h.convs["conv:02 Build"].st.exists = true;
    h.convs["conv:02 Build"].st.busy = true;
    h.answer("conv:10 Pilote", "@@DELEGUER 01\na\n@@FIN\n@@DELEGUER 02\nb\n@@FIN\n@@DELEGUER 03 Check\nc\n@@FIN");
    o.tick(h);
    o.tick(h);
    REQUIRE(h.convs["conv:02 Build"].received.empty());
    CHECK(pilot.received.size() == 1);
}

TEST_CASE("publication : un envoi seul mais valable ne compte pas comme une directive sans effet") {
    PubRepo repo("relance");
    repo.commit("a.txt", "a\n", "a");
    FakeHost h;
    h.git = &repo.runner;
    h.projDir = repo.work.string();
    Orchestrator o;
    o.settings.objective = "x";
    REQUIRE(o.start(h));
    for (int i = 0; i < 2; ++i) {
        h.answer("brain", "@@DELEGUER 09 Absent\nA\n@@FIN");
        o.tick(h);
        o.tick(h);
    }
    h.answer("brain", "@@POUSSER\nLa page d'accueil\n@@FIN");
    o.tick(h);
    REQUIRE(settle(o, h));
    REQUIRE(o.publishRequest().state == PublishState::Pending);
    CHECK(o.humanQuestion == "");
    CHECK(o.state != OrchState::WaitingHuman);
    REQUIRE(o.publishAccept(h));
    REQUIRE(tickUntil(o, h, [&] { return !o.publishBusy() && o.publishRequest().state == PublishState::Published; }));
    h.answer("brain", "@@ATTENDRE\n@@FIN");  // réponse au compte rendu qui annonçait l'envoi en attente
    CHECK(tickUntil(o, h, [&] { return h.convs["brain"].received.back().find("Publication faite") != std::string::npos; }));
    CHECK(o.humanQuestion == "");
}

TEST_CASE("prévision : tâches encore possibles comptées jusqu'au plafond commun") {
    struct CeilingHost : FakeHost {
        double commonCeiling(const std::string& w) override { return w == "five_hour" ? 0.60 : 0; }
    } h;
    h.sub = true;
    h.usage = 0.59;
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.usagePause = 0.95;
    REQUIRE(o.start(h));
    for (int i = 0; i < 4; ++i) o.ratioSamples.push_back({0.07, 2.0});
    o.costHistory["sonnet/medium"] = kCosts;
    h.answer("brain", "@@DELEGUER 01 Modèle | modele=opus effort=high\nfaire\n@@FIN");
    o.tick(h);
    h.answer("conv:01 Modèle", "**Fait** : A");
    o.tick(h);
    const std::string m = h.convs["brain"].received.back();
    const size_t at = m.find("Encore environ");
    REQUIRE(at != std::string::npos);
    CHECK(m.substr(at, 60).find("Encore environ 0 tâches") == 0);  // reste 1 %, une tâche en prend 2 à 5
}

TEST_CASE("directives sans effet : le compte repart de zéro après la réponse de l'utilisateur") {
    FakeHost h;
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.maxCycles = 0;
    REQUIRE(o.start(h));
    repeatAnswer(o, h, "@@DELEGUER 09 Absent\nA\n@@FIN");
    REQUIRE(o.state == OrchState::WaitingHuman);
    REQUIRE(o.answerHuman(h, "Utilise l'agent 02."));
    h.answer("brain", "@@DELEGUER 08 Absent\nA\n@@FIN");
    o.tick(h);
    o.tick(h);
    CHECK(o.state == OrchState::Thinking);
}

TEST_CASE("quota atteint avec une tâche en file : la question ouverte accepte toujours une réponse") {
    QuotaHost h;
    h.reset = 90000;
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.maxParallel = 1;
    REQUIRE(o.start(h));
    h.answer("brain", "@@DELEGUER 01 Modèle\nA\n@@FIN\n@@DELEGUER 02 Build\nB\n@@FIN\n@@HUMAIN\nQuelle couleur ?\n@@FIN");
    o.tick(h);
    REQUIRE(o.state == OrchState::WaitingHuman);
    h.usage = 0.99;
    o.tick(h);
    CHECK(o.state == OrchState::WaitingHuman);
    CHECK(o.answerHuman(h, "Bleu"));
}

TEST_CASE("accès en lecture : décision prise avant un rechargement, transmise sans attendre l'équipe") {
    AccessDirs f;
    FakeHost h;
    h.projDir = f.str(f.project);
    Orchestrator o;
    o.settings.objective = "x";
    REQUIRE(o.start(h));
    h.answer("brain", "@@DELEGUER 02\nInstalle.\n@@FIN\n" + ask(f.str(f.outside / "rapport.md")));
    o.tick(h);
    REQUIRE(o.access.hasPending());
    REQUIRE(o.decideAccess(h, 1, AccessState::Refused));
    Orchestrator back;
    back.fromJson(o.toJson());
    back.resume(h);
    for (int i = 0; i < 5; ++i) back.tick(h);
    CHECK(h.convs["brain"].received.back().find("rapport.md") != std::string::npos);
}

TEST_CASE("isolation : un fichier accentué réservé n'est pas annoncé hors des fichiers réservés") {
    IsoRepo repo;
    FakeHost h;
    h.projDir = util::pathToUtf8(repo.dir);
    h.git = &repo.runner;
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.isolation.enabled = true;
    o.settings.isolation.verifyCommand = "exit 0";
    REQUIRE(o.start(h));
    h.answer("brain", "@@DELEGUER 01 Modèle | fichiers=docs/**\nfaire A\n@@FIN");
    REQUIRE(spin(o, h, [&] { return h.convs["conv:01 Modèle"].received.size() == 1; }));
    const auto dir = util::pathFromUtf8(h.lastAgentCwd) / "docs";
    std::filesystem::create_directories(dir);
    util::writeFileAtomic(dir / util::pathFromUtf8("résumé.md"), "a\n");
    h.answer("conv:01 Modèle", "**Fait** : résumé");
    REQUIRE(spin(o, h, [&] { return h.convs["brain"].received.size() == 2; }));
    const std::string rep = h.convs["brain"].received[1];
    const size_t at = rep.find("Hors des fichiers réservés");
    CHECK((at == std::string::npos ? std::string() : rep.substr(at, rep.find('\n', at) - at)) == "");
}

TEST_CASE("dossier du dépôt : fichier réservé par son chemin depuis le projet, aucun écart annoncé") {
    PubRepo repo("reserve");
    FakeHost h;
    h.git = &repo.runner;
    h.projDir = repo.root.generic_string();
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.repoDir = "projet";
    o.settings.isolation.enabled = true;
    o.settings.isolation.verifyCommand = "exit 0";
    REQUIRE(o.start(h));
    h.answer("brain", "@@DELEGUER 01 Modèle | fichiers=projet/zones.txt\nfaire A\n@@FIN");
    REQUIRE(spin(o, h, [&] { return h.convs["conv:01 Modèle"].received.size() == 1; }));
    util::writeFileAtomic(util::pathFromUtf8(h.lastAgentCwd) / "zones.txt", "zones\n");
    h.answer("conv:01 Modèle", "**Fait** : zones");
    REQUIRE(spin(o, h, [&] { return h.convs["brain"].received.size() == 2; }));
    CHECK(h.convs["brain"].received[1].find("Hors des fichiers réservés") == std::string::npos);
}

TEST_CASE("publication : trois envois refusés par l'utilisateur ne comptent pas comme des directives sans effet") {
    PubRepo repo("refus_repetes");
    repo.commit("a.txt", "a\n", "a");
    FakeHost h;
    h.git = &repo.runner;
    h.projDir = repo.work.string();
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.maxCycles = 0;
    REQUIRE(o.start(h));
    for (int i = 0; i < 3; ++i) {
        CAPTURE(i);
        h.answer("brain", "@@POUSSER\nLa page d'accueil\n@@FIN");
        o.tick(h);
        REQUIRE(settle(o, h));
        REQUIRE(o.publishRequest().state == PublishState::Pending);
        CHECK(o.humanQuestion == "");
        REQUIRE(o.publishRefuse(h));
        REQUIRE(tickUntil(o, h, [&] { return h.convs["brain"].st.busy; }));
    }
}

TEST_CASE("publication : redemandée sans rien à envoyer, l'utilisateur est consulté au lieu d'une boucle") {
    PubRepo repo("rien_a_envoyer");
    FakeHost h;
    h.git = &repo.runner;
    h.projDir = repo.work.string();
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.maxCycles = 0;
    REQUIRE(o.start(h));
    int asked = 0;
    for (; asked < 8 && o.state != OrchState::WaitingHuman; ++asked) {
        h.answer("brain", "@@POUSSER\nLe travail\n@@FIN");
        o.tick(h);
        REQUIRE(settle(o, h));
        tickUntil(o, h, [&] { return h.convs["brain"].st.busy || o.state == OrchState::WaitingHuman; });
    }
    CHECK(o.state == OrchState::WaitingHuman);
    CHECK(asked <= 4);
}

TEST_CASE("prévision : mode ultra low, tâches et marge comptées jusqu'à son plafond") {
    FakeHost h;
    h.sub = true;
    h.usage = 0.30;
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.usagePause = 0.95;
    o.settings.localModes.mode = EconomyMode::UltraLow;
    o.settings.localModes.ultraLow.pacing.targetUsagePct = 70;
    o.settings.localModes.ultraLow.pacing.safetyMarginPct = 5;
    REQUIRE(o.start(h));
    for (int i = 0; i < 4; ++i) o.ratioSamples.push_back({0.07, 2.0});
    o.costHistory["sonnet/medium"] = kCosts;
    h.answer("brain", "@@DELEGUER 01 Modèle | modele=opus effort=high\nfaire\n@@FIN");
    o.tick(h);
    REQUIRE(h.convs["conv:01 Modèle"].received.size() == 1);
    h.usage = 0.64;  // consommé par la tâche
    h.answer("conv:01 Modèle", "**Fait** : A");
    o.tick(h);
    const std::string m = h.convs["brain"].received.back();
    CHECK(m.find("Encore environ 0 tâches") != std::string::npos);
    CHECK(m.find("(pause automatique à 65") != std::string::npos);
    CHECK(m.find("**Marge faible** : il reste 1") != std::string::npos);
}

TEST_CASE("accès en lecture : enregistrement sans décision en attente, relu sans erreur") {
    Orchestrator o;
    auto j = o.toJson();
    CHECK_FALSE(j.contains("accessDecided"));
    Orchestrator back;
    back.fromJson(j);
    CHECK_FALSE(back.toJson().contains("accessDecided"));
}

// `git fetch` ne démarre pas (plus de processus disponible, exécutable retiré).
struct NoFetch : CutAfterPush {
    int fetches = 0;
    int startWithEnv(const std::string& exe, const std::vector<std::string>& args, const std::string& cwd, int timeout,
                     const std::vector<EnvOverride>& env) override {
        if (!args.empty() && args.front() == "fetch") {
            ++fetches;
            return -1;
        }
        return CutAfterPush::startWithEnv(exe, args, cwd, timeout, env);
    }
};

TEST_CASE("publication : relecture impossible à lancer, essais espacés et en nombre limité") {
    PubRepo repo("fetch_muet");
    asGitHub(repo);
    const std::string before = repo.remoteHead();
    repo.commit("a.txt", "a\n", "a");
    NoFetch gh;
    FakeHost h;
    Orchestrator o;
    startGh(repo, h, o, gh, "@@POUSSER\nLe travail\n@@FIN");
    repo.git({"update-ref", "refs/heads/main", before}, repo.bare);
    gh.back = true;
    h.t += kConfirmSeconds;
    for (int i = 0; i < 100; ++i) {  // le temps n'avance pas : un seul essai
        o.tick(h);
        std::this_thread::sleep_for(std::chrono::milliseconds(3));
    }
    CHECK(gh.fetches == 1);
    for (int i = 0; i < 300; ++i) {
        h.t += 30;
        o.tick(h);
        std::this_thread::sleep_for(std::chrono::milliseconds(3));
    }
    CHECK(gh.fetches == kConfirmTries);
    CHECK(o.publishRequest().unconfirmed);
    CHECK(o.publishRequest().message.find("n'a pas pu être relue") != std::string::npos);
}
