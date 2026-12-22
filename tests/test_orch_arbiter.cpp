// Arbitre commun : places, dossiers, voie locale, une vérification à la fois. Deux moteurs, deux hôtes, un arbitre.
#include <doctest/doctest.h>

#include <chrono>
#include <filesystem>
#include <thread>

#include "claude/OrchArbiter.h"
#include "claude/Orchestrator.h"
#include "util/Paths.h"
#include "util/Strings.h"

using namespace claude;
namespace fs = std::filesystem;

namespace {

struct Host : OrchestratorHost {
    OrchArbiter* arbiter = nullptr;  // nul : défauts neutres de l'interface
    std::string project, dir;
    std::map<std::string, ParticipantStatus> convs;
    int64_t t = 1000;

    std::vector<AgentInfo> agents() override {
        return {{"01 A", "rôle"}, {"02 B", "rôle"}, {"03 C", "rôle"}, {"10 Pilote", "coordonne"}};
    }
    std::string openBrain(const std::string& hint, const std::string&, const std::vector<std::string>&,
                          const std::vector<std::string>&, const std::vector<std::string>&) override {
        std::string id = hint.empty() ? "brain" : hint;
        convs[id].exists = true;
        return id;
    }
    std::string openAgent(const std::string& agent, const std::string& hint, const std::string&) override {
        std::string id = hint.empty() ? "conv:" + agent : hint;
        convs[id].exists = true;
        return id;
    }
    bool ensureOpen(const std::string& id) override { return convs.count(id) > 0; }
    bool send(const std::string& id, const std::string&, const SendOptions&) override {
        convs[id].busy = true;
        return true;
    }
    ParticipantStatus status(const std::string& id) override {
        auto it = convs.find(id);
        return it == convs.end() ? ParticipantStatus{} : it->second;
    }
    double utilization(const std::string&) override { return 0.1; }
    int64_t resetsAt(const std::string& w) override { return w == "five_hour" ? 5000 : 900000; }
    bool isSubscription() override { return false; }
    int64_t now() override { return t; }
    std::string projectDir() override { return dir; }

    bool agentSlot(bool wanted) override { return !arbiter || arbiter->agentSlot(project, wanted); }
    std::string slotReason() override { return arbiter ? arbiter->slotReason(project) : std::string(); }
    std::string launchRefusal() override { return arbiter ? arbiter->launchRefusal(project) : std::string(); }

    void answer(const std::string& id, const std::string& text) {
        ParticipantStatus& s = convs[id];
        s.busy = false;
        s.turns++;
        s.costUsd += 0.5;
        s.lastText = text;
        s.lastTurnAt = t;
    }
    std::vector<std::string> busyAgents() const {
        std::vector<std::string> out;
        for (auto& [id, s] : convs)
            if (s.busy && id != "brain") out.push_back(id);
        return out;
    }
};

struct Side {
    Host h;
    Orchestrator o;
    int served = 0;  // tâches parties
    explicit Side(const std::string& name, int maxParallel = 3) {
        h.project = name;
        o.settings.objective = "Objectif " + name;
        o.settings.maxParallel = maxParallel;
    }
    int held() const {
        int n = 0;
        for (auto& t : o.tasks)
            if (t.sent && !t.done && !t.mission) ++n;
        return n;
    }
    bool sent(const std::string& agent) const {
        for (auto& t : o.tasks)
            if (t.agent == agent && t.sent && !t.done) return true;
        return false;
    }
};

void link(OrchArbiter& arb, std::vector<Side*> sides) {
    for (Side* s : sides) s->h.arbiter = &arb;
    arb.members = [sides] {
        std::vector<ArbiterMember> out;
        for (Side* s : sides) out.push_back({s->h.project, "Projet " + s->h.project, s->h.dir, &s->o});
        return out;
    };
}

const char* kThree = "@@DELEGUER 01\nUn.\n@@FIN\n@@DELEGUER 02\nDeux.\n@@FIN\n@@DELEGUER 03\nTrois.\n@@FIN";

void launch(Side& s, const std::string& delegations = kThree) {
    REQUIRE(s.o.start(s.h));
    s.h.answer("brain", delegations);
}

// Une image : les deux moteurs avancent, puis (au choix) un seul agent au travail de chacun finit.
void frame(OrchArbiter* arb, std::vector<Side*> sides) {
    if (arb) arb->beginFrame();
    for (Side* s : sides) s->o.tick(s->h);
}

void finishOne(Side& s) {
    s.h.t += 10;
    if (auto busy = s.h.busyAgents(); !busy.empty()) s.h.answer(busy.front(), "**Fait** : fini.");
    else if (s.h.convs["brain"].busy) s.h.answer("brain", "@@TERMINE\nTout est fait.\n@@FIN");
}

SlotRun run(int held, bool wants, uint64_t servedAt = 0, int maxParallel = 3) {
    return {true, maxParallel, held, wants, servedAt};
}

struct Tmp {
    fs::path base = fs::temp_directory_path() / ("cd_arb_" + util::newUuid().substr(0, 8));
    Tmp() { fs::create_directories(base); }
    ~Tmp() {
        std::error_code ec;
        fs::remove_all(base, ec);
    }
    std::string dir(const std::string& rel) {
        fs::create_directories(base / rel);
        return util::pathToUtf8(base / rel);
    }
    void file(const std::string& rel, const std::string& text) {
        fs::create_directories((base / rel).parent_path());
        util::writeFileAtomic(base / rel, text);
    }
};

}  // namespace

TEST_CASE("arbitre : plafond commun, réglé ou automatique") {
    CHECK(slotCeiling({run(0, true)}, 0) == 0);  // une seule active : neutre
    CHECK(slotCeiling({run(0, true), run(0, true)}, 0) == 3);
    CHECK(slotCeiling({run(0, true, 0, 1), run(0, true, 0, 1)}, 0) == 2);  // au moins une place par active
    CHECK(slotCeiling({run(0, true)}, 5) == 5);
    SlotRun idle;
    idle.maxParallel = 6;
    CHECK(slotCeiling({run(0, true), run(0, true), idle}, 0) == 3);
    // La place libre va à qui en a le moins, à égalité au plus anciennement servi.
    CHECK_FALSE(slotFree({run(2, true), run(0, true)}, 3, 0));
    CHECK(slotFree({run(2, true), run(0, true)}, 3, 1));
    CHECK_FALSE(slotFree({run(1, true, 9), run(1, true, 4)}, 3, 0));
    CHECK(slotFree({run(1, true, 9), run(1, true, 4)}, 3, 1));
    CHECK(slotFree({run(2, true), run(0, false)}, 3, 0));  // l'autre ne demande rien
}

TEST_CASE("arbitre : jamais plus que le plafond, et les deux projets finissent") {
    for (int cap : {1, 2}) {
        CAPTURE(cap);
        OrchArbiter arb;
        arb.maxAgents = cap;
        Side a("a"), b("b");
        link(arb, {&a, &b});
        launch(a);
        launch(b);
        for (int i = 0; i < 80 && !(a.o.state == OrchState::Finished && b.o.state == OrchState::Finished); ++i) {
            frame(&arb, {&a, &b});
            CHECK(a.held() + b.held() <= cap);
            finishOne(a);
            finishOne(b);
        }
        CHECK(a.o.state == OrchState::Finished);
        CHECK(b.o.state == OrchState::Finished);
    }
}

TEST_CASE("arbitre : alternance équitable d'une place unique") {
    OrchArbiter arb;
    arb.maxAgents = 1;
    Side a("a"), b("b");
    link(arb, {&a, &b});
    launch(a);
    launch(b);
    std::string order;
    for (int i = 0; i < 40 && order.size() < 6; ++i) {
        frame(&arb, {&a, &b});
        frame(&arb, {&a, &b});
        Side& s = a.held() ? a : b;
        REQUIRE(a.held() + b.held() == 1);
        order += s.h.project;
        finishOne(s);
    }
    CHECK(order == "ababab");
}

TEST_CASE("arbitre : raison de l'attente, et un seul demandeur prend tout") {
    OrchArbiter arb;
    Side a("a"), b("b");
    link(arb, {&a, &b});
    launch(a);
    frame(&arb, {&a});
    CHECK(a.held() == 3);  // b n'a rien demandé
    launch(b);
    frame(&arb, {&a, &b});
    CHECK(b.held() == 0);
    REQUIRE(b.o.tasks.size() == 3);
    CHECK(b.o.tasks[0].waitReason == "attend une place (3 agents au travail, dont 3 pour Projet a)");
}

TEST_CASE("arbitre : une demande non renouvelée est oubliée") {
    OrchArbiter arb;
    arb.maxAgents = 1;
    Side a("a"), b("b");
    a.o.state = b.o.state = OrchState::Working;
    link(arb, {&a, &b});
    OrchTask t;
    t.agent = "01 A";
    t.sent = true;
    CHECK(arb.agentSlot("a", true));  // a est servi : à places égales, b passera devant
    a.o.tasks = {t};
    CHECK_FALSE(arb.agentSlot("b", true));
    a.o.tasks.clear();
    CHECK_FALSE(arb.agentSlot("a", false));  // b attend et a la priorité
    arb.beginFrame();
    CHECK_FALSE(arb.agentSlot("a", false));
    arb.beginFrame();
    CHECK(arb.agentSlot("a", false));  // deux images sans renouvellement
}

TEST_CASE("arbitre : une mission ne prend pas de place") {
    OrchArbiter arb;
    arb.maxAgents = 1;
    Side a("a"), b("b");
    b.o.settings.superAgents = {{"10 Pilote", {"01 A"}}};
    link(arb, {&a, &b});
    launch(a, "@@DELEGUER 01\nUn.\n@@FIN");
    launch(b, "@@DELEGUER 10 Pilote\nMission.\n@@FIN");
    frame(&arb, {&a, &b});
    CHECK(a.held() == 1);
    REQUIRE(b.o.tasks.size() == 1);
    CHECK(b.o.tasks[0].mission);
    CHECK(b.o.tasks[0].sent);
    CHECK(b.held() == 0);
}

TEST_CASE("arbitre : un projet seul joue le même scénario avec et sans arbitre") {
    auto play = [](bool arbitrated) {
        OrchArbiter arb;
        Side a("a", 2);
        if (arbitrated) link(arb, {&a});
        launch(a);
        for (int i = 0; i < 40 && a.o.state != OrchState::Finished; ++i) {
            frame(arbitrated ? &arb : nullptr, {&a});
            finishOne(a);
        }
        CHECK(a.o.state == OrchState::Finished);
        return a.o.toJson().dump(1);
    };
    const std::string without = play(false), with = play(true);
    CHECK(without == with);
}

TEST_CASE("arbitre : dossiers égaux, imbriqués, worktrees d'un même dépôt, clones séparés, liens") {
    Tmp tmp;
    const std::string one = tmp.dir("un"), sub = tmp.dir("un/sous"), two = tmp.dir("deux");
    CHECK(workspacesConflict(one, one));
    CHECK(workspacesConflict(one, sub));
    CHECK(workspacesConflict(sub, one));
    CHECK_FALSE(workspacesConflict(one, two));
    CHECK_FALSE(workspacesConflict(one, ""));
    CHECK_FALSE(workspacesConflict(one, one + "-absent"));

    // Dépôt et worktree, reconnus par leurs fichiers (sans lancer git).
    tmp.dir("depot/.git/worktrees/wt");
    tmp.file("depot/.git/worktrees/wt/commondir", "../..\n");
    const std::string repo = tmp.dir("depot"), inRepo = tmp.dir("depot/a"), inRepo2 = tmp.dir("depot/b"),
                      wt = tmp.dir("wt"), clone = tmp.dir("clone");
    tmp.file("wt/.git", "gitdir: " + util::pathToUtf8(tmp.base / "depot/.git/worktrees/wt") + "\n");
    tmp.dir("clone/.git");
    CHECK(workspacesConflict(repo, wt));
    CHECK(workspacesConflict(inRepo, inRepo2));  // deux dossiers frères du même dépôt
    CHECK(workspacesConflict(wt, inRepo));
    CHECK_FALSE(workspacesConflict(repo, clone));

    std::error_code ec;
    fs::create_directory_symlink(tmp.base / "un", tmp.base / "lien", ec);
    if (!ec) CHECK(workspacesConflict(util::pathToUtf8(tmp.base / "lien"), sub));
}

TEST_CASE("arbitre : même dossier refusé au lancement et à la reprise, libéré par une pause sans travail") {
    Tmp tmp;
    OrchArbiter arb;
    Side a("a"), b("b");
    a.h.dir = b.h.dir = tmp.dir("commun");
    link(arb, {&a, &b});
    launch(a);
    CHECK_FALSE(b.o.start(b.h));
    CHECK(b.o.state == OrchState::Idle);
    CHECK(b.o.log.back().text.find("Projet a travaille déjà dans ce dépôt") == 0);

    a.o.pause("à la main");
    REQUIRE(b.o.start(b.h));
    a.o.resume(a.h);
    CHECK(a.o.state == OrchState::Paused);
    CHECK(a.o.pauseReason.find("Projet b travaille déjà") == 0);
    b.o.pause("à la main");
    a.o.resume(a.h);
    CHECK(a.o.running());
}

TEST_CASE("arbitre : la voie locale n'a qu'un locataire") {
    OrchArbiter arb;
    Side a("a"), b("b");
    a.o.settings.localModes.mode = b.o.settings.localModes.mode = EconomyMode::Slow;
    link(arb, {&a, &b});
    a.o.state = OrchState::Working;
    CHECK(arb.launchRefusal("b").find("Projet a utilise déjà le modèle local") == 0);
    b.o.settings.localModes.mode = EconomyMode::Standard;
    CHECK(arb.launchRefusal("b").empty());  // sans mode d'économie : permis
    b.o.settings.localModes.mode = EconomyMode::Slow;
    a.o.state = OrchState::Paused;
    CHECK(arb.launchRefusal("b").empty());  // inactive, voie vide : bail rendu
    OrchTask t;
    t.viaLocal = t.sent = true;
    a.o.tasks = {t};
    CHECK_FALSE(arb.launchRefusal("b").empty());
}

TEST_CASE("arbitre : une vérification à la fois entre deux dépôts") {
    Tmp tmp;
    ProcessRunner runner;
    int64_t now = 1000;
    OrchArbiter arb;
    Side a("a"), b("b");
    a.o.state = b.o.state = OrchState::Working;
    link(arb, {&a, &b});

    auto tick = [&](Side& s) {
        s.o.integ.tick(runner, now += 20, [&] {
            std::string who = arb.verifyHolder(s.h.project);
            return who.empty() ? who : "attend la vérification de " + who;
        });
    };
    auto until = [&](Side& s, auto cond) {
        auto t0 = std::chrono::steady_clock::now();
        while (std::chrono::steady_clock::now() - t0 < std::chrono::seconds(30)) {
            if (cond()) return true;
            tick(s);
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return false;
    };
    auto git = [&](const std::string& dir, const std::vector<std::string>& args) {
        int id = runner.start("git", args, dir, 60);
        CommandResult r;
        while (!runner.poll(id, r)) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        REQUIRE(r.ok());
    };
    for (Side* s : {&a, &b}) {
        const std::string dir = tmp.dir(s->h.project);
        git(dir, {"init", "-q", "-b", "main"});
        git(dir, {"config", "user.name", "Test"});
        git(dir, {"config", "user.email", "test@example.invalid"});
        tmp.file(s->h.project + "/f.txt", "x\n");
        git(dir, {"add", "-A"});
        git(dir, {"commit", "-q", "-m", "départ"});
        Integrator& in = s->o.integ;
        in.settings.enabled = true;
        in.settings.verifyCommand = "exit 0";
        in.begin(dir);
        REQUIRE(until(*s, [&] { return in.ready() && in.prepare("01 A"); }));
        util::writeFileAtomic(util::pathFromUtf8(in.agentWorkDir("01 A")) / "g.txt", "y\n");
        in.submit("01 A", "Ajout", "");
    }
    REQUIRE(until(a, [&] { return a.o.integ.verifying(); }));  // a n'avance plus : elle garde la place
    REQUIRE(until(b, [&] { return b.o.integ.lane("01 A").stage == AgentStage::Verifying; }));
    for (int i = 0; i < 5; ++i) tick(b);
    CHECK_FALSE(b.o.integ.verifying());
    CHECK(b.o.integ.lane("01 A").detail == "attend la vérification de Projet a");
    REQUIRE(until(a, [&] { return a.o.integ.lane("01 A").stage == AgentStage::Integrated; }));
    REQUIRE(until(b, [&] { return b.o.integ.lane("01 A").stage == AgentStage::Integrated; }));
}
