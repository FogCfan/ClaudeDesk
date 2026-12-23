// Arbitre commun : places, dossiers, voie locale, une vérification à la fois. Deux moteurs, deux hôtes, un arbitre.
#include <doctest/doctest.h>

#include <chrono>
#include <filesystem>
#include <thread>

#include "app/Settings.h"
#include "claude/OrchRuns.h"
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
    std::vector<std::string> models;  // modèle demandé à chaque envoi
    bool send(const std::string& id, const std::string&, const SendOptions& opt) override {
        models.push_back(opt.model);
        convs[id].busy = true;
        return true;
    }
    ParticipantStatus status(const std::string& id) override {
        auto it = convs.find(id);
        return it == convs.end() ? ParticipantStatus{} : it->second;
    }
    const double* usage = nullptr;  // fenêtre de 5 h du compte, commune aux deux hôtes
    int64_t reset = 5000;
    bool subscribed = false;
    double common = 0;
    double utilization(const std::string& w) override { return w == "five_hour" && usage ? *usage : 0.1; }
    int64_t resetsAt(const std::string& w) override { return w == "five_hour" ? reset : 900000; }
    bool isSubscription() override { return subscribed; }
    double usageShare() override { return arbiter ? arbiter->usageShare(project, t) : 1.0; }
    double sessionGrant() override { return arbiter ? arbiter->sessionGrant(project) : -1.0; }
    double commonCeiling(const std::string& w) override { return w == "five_hour" ? common : 0.0; }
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
        for (Side* s : sides)
            out.push_back({s->h.project, "Projet " + s->h.project, s->h.dir, &s->o,
                           [s](const std::string& id) { return s->h.status(id); }});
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

// Deux orchestrations abonnées sur le même compte : usage à 30 %, plafond à 90 %.
struct Shared {
    double usage = 0.30;
    OrchArbiter arb;
    Side a{"a"}, b{"b"};
    Shared(double shareA, double shareB) {
        a.o.settings.sessionShare = shareA;
        b.o.settings.sessionShare = shareB;
        for (Side* s : {&a, &b}) {
            s->h.subscribed = true;
            s->h.usage = &usage;
            s->o.settings.usagePause = 0.90;
        }
        arb.maxAgents = 8;  // les places ne gênent pas ces scénarios
        link(arb, {&a, &b});
    }
    void step() { frame(&arb, {&a, &b}); }
    // Les deux invariants : base + dépensé = usage mesuré.
    void checkInvariant() const {
        CHECK(a.o.windowBase + a.o.windowSpent == doctest::Approx(usage));
        CHECK(b.o.windowBase + b.o.windowSpent == doctest::Approx(usage));
    }
};

bool logged(const Orchestrator& o, const std::string& text) {
    for (auto& l : o.log)
        if (l.text.find(text) != std::string::npos) return true;
    return false;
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
        double usage = 0.20;
        a.h.subscribed = true;
        a.h.usage = &usage;
        if (arbitrated) link(arb, {&a});
        launch(a);
        for (int i = 0; i < 40 && a.o.state != OrchState::Finished; ++i) {
            frame(arbitrated ? &arb : nullptr, {&a});
            usage += 0.01;
            frame(arbitrated ? &arb : nullptr, {&a});
            finishOne(a);
        }
        CHECK(a.o.state == OrchState::Finished);
        CHECK(a.o.windowBase >= 0.20);
        CHECK(a.o.windowSpent > 0);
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

TEST_CASE("session : les deux exemples chiffrés du partage") {
    {
        Shared x(0.5, 0.5);  // chacun demande la moitié du reste (60 %)
        launch(x.a);
        launch(x.b);
        x.step();
        CHECK(x.a.o.sessionAllowance() == doctest::Approx(0.30));
        CHECK(x.b.o.sessionAllowance() == doctest::Approx(0.30));
    }
    {
        Shared x(1.0, 0.5);  // A demande tout (60 %), B la moitié (30 %)
        launch(x.a);
        x.step();
        CHECK(x.a.o.sessionAllowance() == doctest::Approx(0.60));  // seule : calcul normal
        launch(x.b);
        x.step();
        CHECK(x.a.o.sessionAllowance() == doctest::Approx(0.40));
        CHECK(x.b.o.sessionAllowance() == doctest::Approx(0.20));
        CHECK(logged(x.a.o, "Part de la session de 5 h : 40"));
    }
}

TEST_CASE("session : parts de somme 1, base + dépensé = usage") {
    Shared x(0.5, 0.5);
    launch(x.a, "@@DELEGUER 01\nUn.\n@@FIN");
    launch(x.b);
    x.step();
    x.step();
    const double pa = x.arb.usageShare("a", x.a.h.t), pb = x.arb.usageShare("b", x.b.h.t);
    CHECK(pa + pb == doctest::Approx(1.0));
    CHECK(pa > 0);
    CHECK(pa < pb);  // un agent contre trois
    x.usage = 0.40;
    x.step();
    CHECK(x.a.o.windowSpent == doctest::Approx(0.10 * pa));
    CHECK(x.b.o.windowSpent == doctest::Approx(0.10 * pb));
    CHECK(x.a.o.windowSpent + x.b.o.windowSpent == doctest::Approx(0.10));
    x.checkInvariant();
    // Comptes gratuits : hors coût ; si tout est nul, parts égales.
    for (auto& [id, st] : x.a.h.convs) st.freeAccount = true;
    x.arb.beginFrame();
    CHECK(x.arb.usageShare("a", x.a.h.t) == 0.0);
    CHECK(x.arb.usageShare("b", x.a.h.t) == 1.0);
    for (auto& [id, st] : x.b.h.convs) st.freeAccount = true;
    x.arb.beginFrame();
    CHECK(x.arb.usageShare("a", x.a.h.t) == doctest::Approx(0.5));
    // Une équipe qui ne travaille plus depuis longtemps ne prend plus rien.
    for (auto& [id, st] : x.a.h.convs) st.busy = false;
    x.arb.beginFrame();
    CHECK(x.arb.usageShare("a", x.a.h.t + 1000) == 0.0);
}

TEST_CASE("session : la consommation extérieure réduit les accords, qui ne remontent pas") {
    Shared x(1.0, 0.5);
    launch(x.a);
    launch(x.b);
    x.step();
    // Personne ne travaille : toute la hausse est extérieure.
    for (Side* s : {&x.a, &x.b}) {
        for (auto& [id, st] : s->h.convs) st.busy = false;
        s->h.t += 100;
        s->o.settings.maxParallel = 0;
    }
    const double a0 = x.a.o.sessionAllowance(), b0 = x.b.o.sessionAllowance();
    CHECK(a0 == doctest::Approx(0.40));
    x.usage = 0.60;
    x.step();
    x.step();
    CHECK(x.a.o.windowSpent == doctest::Approx(0.0));
    CHECK(x.a.o.sessionAllowance() == doctest::Approx(0.20));  // 30 % restants, partagés 2 pour 1
    CHECK(x.b.o.sessionAllowance() == doctest::Approx(0.10));
    CHECK(x.a.o.sessionAllowance() + x.b.o.sessionAllowance() <= 0.90 - x.usage + 1e-9);
    CHECK(x.a.o.sessionAllowance() < a0);
    CHECK(x.b.o.sessionAllowance() < b0);
    x.checkInvariant();
}

TEST_CASE("session : réserve libérée à la pause et à la fin, gardée en question ou pause d'usage") {
    Shared x(1.0, 0.5);
    launch(x.a);
    launch(x.b);
    x.step();
    x.b.o.state = OrchState::WaitingHuman;
    x.step();
    CHECK(x.a.o.sessionAllowance() == doctest::Approx(0.40));
    x.b.o.state = OrchState::UsagePause;
    x.step();
    CHECK(x.a.o.sessionAllowance() == doctest::Approx(0.40));
    x.b.o.state = OrchState::Working;
    x.b.o.pause("à la main");
    x.step();
    CHECK(x.a.o.sessionAllowance() == doctest::Approx(0.60));
    x.b.o.resume(x.b.h);
    x.step();
    CHECK(x.a.o.sessionAllowance() == doctest::Approx(0.40));
    x.b.o.state = OrchState::Finished;
    x.step();
    CHECK(x.a.o.sessionAllowance() == doctest::Approx(0.60));
}

TEST_CASE("session : nouvelle session de 5 h, réglage de budget changé") {
    Shared x(1.0, 0.5);
    launch(x.a);
    launch(x.b);
    x.step();
    x.usage = 0.50;
    x.step();
    x.checkInvariant();
    x.usage = 0.0;
    for (Side* s : {&x.a, &x.b}) s->h.reset = 50000;
    x.step();
    x.step();
    CHECK(x.a.o.windowSpent == 0.0);
    CHECK(x.a.o.windowBase == 0.0);
    CHECK(x.a.o.sessionAllowance() == doctest::Approx(0.60));  // 90 et 45 demandés sur 90
    CHECK(x.b.o.sessionAllowance() == doctest::Approx(0.30));
    x.a.o.settings.sessionShare = 0.5;
    x.step();
    CHECK(x.a.o.sessionAllowance() == doctest::Approx(0.45));
    CHECK(x.b.o.sessionAllowance() == doctest::Approx(0.45));
}

TEST_CASE("session : repères ancrés, budgets en dollars et qualité Excellence intacts") {
    Shared x(1.0, 0.5);
    x.a.o.settings.budgetEnd = 0.75;  // 45 % demandés
    x.a.o.settings.toleranceEnd = 0.80;
    x.b.o.settings.quality = "excellence";
    launch(x.a);
    launch(x.b, "@@DELEGUER 01 modele=haiku\nUn.\n@@FIN");
    x.step();
    x.step();
    CHECK(x.a.o.sessionAllowance() == doctest::Approx(0.36));  // 45 et 30 demandés sur 60
    CHECK(x.b.o.sessionAllowance() == doctest::Approx(0.24));
    CHECK(x.a.o.settings.budgetEnd == 0.75);
    CHECK(x.a.o.settings.toleranceEnd == 0.80);
    CHECK(x.b.o.settings.quality == "excellence");
    REQUIRE(x.b.h.models.size() >= 2);
    for (const std::string& m : x.b.h.models) CHECK((m == "opus" || m == "fable"));

    Shared y(1.0, 0.5);
    y.b.o.settings.budgetMode = "api";
    y.b.o.settings.maxCostUsd = 7;
    launch(y.a);
    launch(y.b);
    y.step();
    CHECK(y.a.o.sessionAllowance() == doctest::Approx(0.60));  // seule à réserver : neutre
    CHECK(y.b.o.settings.maxCostUsd == 7);
    CHECK_FALSE(y.b.o.reservesSession());
}

TEST_CASE("session : plafond commun, le plus bas des deux s'applique") {
    Shared x(1.0, 1.0);
    for (Side* s : {&x.a, &x.b}) s->h.common = 0.50;
    x.arb.usageCeiling = 0.50;
    launch(x.a);
    launch(x.b);
    x.step();
    CHECK(x.a.o.sessionAllowance() == doctest::Approx(0.10));  // 20 % sous le plafond commun
    CHECK(x.b.o.sessionAllowance() == doctest::Approx(0.10));
    x.usage = 0.50;
    // Le plafond se vérifie avant chaque envoi : les agents finissent, le compte rendu ne part pas.
    for (int i = 0; i < 3; ++i) finishOne(x.a);
    x.step();
    CHECK(x.a.o.state == OrchState::UsagePause);
    CHECK(x.a.o.pauseReason.find("plafond 50") != std::string::npos);
}

TEST_CASE("session : une mesure demandée par un pilote toutes les 60 s au plus") {
    OrchArbiter arb;
    CHECK(arb.refreshAllowed(1000));
    CHECK_FALSE(arb.refreshAllowed(1059));
    CHECK(arb.refreshAllowed(1060));
}

TEST_CASE("réglages : plafond d'usage commun relu sans perte") {
    Tmp tmp;
    const fs::path file = tmp.base / "settings.json";
    util::writeFileAtomic(file, R"({"orchMaxAgents": 2, "uiScale": 1.25})");
    app::Settings s;
    s.load(util::pathToUtf8(file));
    CHECK(s.orchUsageCeiling == 0.0);
    CHECK(s.orchMaxAgents == 2);
    s.orchUsageCeiling = 0.8;
    s.save(util::pathToUtf8(file));
    app::Settings back;
    back.load(util::pathToUtf8(file));
    CHECK(back.orchUsageCeiling == 0.8);
    CHECK(back.orchMaxAgents == 2);
    CHECK(back.uiScale == s.uiScale);
}

TEST_CASE("fermeture : « sauvegarder » avec une active et une en pause ne marque que l'active") {
    Side a("a", 2), b("b", 2);
    OrchRuns runs;
    OrchRun& active = runs.add("a");
    OrchRun& paused = runs.add("b");
    launch(a);
    launch(b);
    b.o.pause("à votre demande");
    active.engine.fromJson(a.o.toJson());
    active.engine.state = a.o.state;
    paused.engine.fromJson(b.o.toJson());
    const auto targets = runs.stopTargets();
    REQUIRE(targets == std::vector<OrchRun*>{&active});
    for (OrchRun* r : targets) r->engine.suspend(a.h, true);
    CHECK(active.engine.resumeOnLaunch);
    CHECK_FALSE(paused.engine.resumeOnLaunch);
    CHECK(paused.engine.pauseReason == "à votre demande");
}

TEST_CASE("plusieurs : l'une en pause ou en erreur, l'autre finit sous le plafond commun") {
    for (const bool error : {false, true}) {
        CAPTURE(error);
        OrchArbiter arb;
        arb.maxAgents = 1;
        Side a("a"), b("b");
        link(arb, {&a, &b});
        launch(a);
        launch(b);
        frame(&arb, {&a, &b});
        CHECK(a.held() + b.held() == 1);
        auto busy = [&] { return a.h.busyAgents().size() + b.h.busyAgents().size(); };
        if (error) {  // le cerveau de « a » plante : elle seule en souffre
            a.h.convs["brain"].stopped = true;
            a.h.convs["brain"].busy = false;
            a.o.pause("erreur interne : panne simulée");
        } else {
            a.o.pause("à votre demande");
        }
        for (int i = 0; i < 80 && b.o.state != OrchState::Finished; ++i) {
            frame(&arb, {&a, &b});
            CHECK(busy() <= 1);
            finishOne(a);  // ce qui était parti se termine
            finishOne(b);
        }
        CHECK(b.o.state == OrchState::Finished);
        CHECK(a.o.state == OrchState::Paused);
    }
}

TEST_CASE("plusieurs : répondre ou cliquer pour l'une n'envoie rien à l'autre") {
    OrchRuns runs;
    Host ha, hb;
    OrchRun& a = runs.add("a");
    OrchRun& b = runs.add("b");
    for (auto [run, h] : {std::pair<OrchRun*, Host*>{&a, &ha}, {&b, &hb}}) {
        run->engine.settings.objective = "Objectif";
        REQUIRE(run->engine.start(*h));
        h->answer("brain", "@@HUMAIN\nQuelle base ?\n@@FIN");
        run->engine.tick(*h);
        REQUIRE(run->engine.state == OrchState::WaitingHuman);
    }
    // Même numéro de question dans les deux : la réponse suit le projet, pas l'affichage.
    REQUIRE(a.engine.questionSeq == b.engine.questionSeq);
    const size_t sentA = ha.models.size(), sentB = hb.models.size();
    CHECK(runs.answerVerdict("a", a.engine.questionSeq, "SQLite").ok);
    REQUIRE(runs.find("a")->engine.answerHuman(ha, "SQLite"));
    CHECK(ha.models.size() == sentA + 1);
    CHECK(hb.models.size() == sentB);
    CHECK(b.engine.state == OrchState::WaitingHuman);
    CHECK(b.form.seq == -1);
}

TEST_CASE("plusieurs : une reprise d'usage refusée par le dépôt est retentée quand il se libère") {
    Tmp tmp;
    OrchRuns runs;
    Host ha, hb;
    OrchRun& a = runs.add("a");
    OrchRun& b = runs.add("b");
    ha.project = "a", hb.project = "b";
    ha.dir = hb.dir = tmp.dir("commun");
    ha.arbiter = hb.arbiter = &runs.arbiter;
    runs.arbiter.members = [&] {
        return std::vector<ArbiterMember>{{"a", "Projet a", ha.dir, &a.engine, {}},
                                          {"b", "Projet b", hb.dir, &b.engine, {}}};
    };
    a.engine.settings.objective = b.engine.settings.objective = "Objectif";
    REQUIRE(a.engine.start(ha));
    a.engine.limitReached(ha, "five_hour");  // en pause d'usage : le dossier est libéré
    REQUIRE(a.engine.state == OrchState::UsagePause);
    REQUIRE(b.engine.start(hb));
    a.engine.resume(ha);  // la fin de la pause, comme dans la boucle
    runs.retryRefused(a, OrchState::UsagePause, "repris");
    CHECK(a.engine.state == OrchState::Paused);
    CHECK(a.resumeWanted);
    CHECK(runs.nextResume("") == nullptr);
    CHECK(a.engine.pauseReason.find("Projet b travaille déjà") != std::string::npos);
    b.engine.pause("à la main");
    CHECK(runs.nextResume("") == &a);
    // Une pause qui ne vient pas de l'arbitre n'est pas retentée.
    runs.retryRefused(b, OrchState::Working, "repris");
    CHECK_FALSE(b.resumeWanted);
}

TEST_CASE("plusieurs : en pause, une fois ses agents finis, le dépôt et la place sont rendus") {
    Tmp tmp;
    OrchArbiter arb;
    Side a("a"), b("b");
    a.h.dir = b.h.dir = tmp.dir("commun");
    link(arb, {&a, &b});
    launch(a);
    frame(&arb, {&a, &b});
    REQUIRE(a.held() > 0);
    a.o.pause("à votre demande");
    CHECK_FALSE(b.o.start(b.h));  // ses agents travaillent encore
    for (const std::string& id : a.h.busyAgents()) a.h.answer(id, "**Fait** : fini.");
    CHECK(a.held() > 0);  // compte rendu relevé à la reprise seulement
    CHECK(b.o.start(b.h));
}
