// Voie locale (claude/LocalLane.h) : tentative → tests cachés → relecture, nouvelles tentatives, serveur absent,
// rejet d'un test figé modifié, journal des tentatives ; décision du mode slow.
#include <doctest/doctest.h>

#include <cstdlib>
#include <deque>
#include <filesystem>

#include "claude/LocalLane.h"
#include "claude/LocalRuntime.h"
#include "fake_local.h"
#include "util/Paths.h"
#include "util/Strings.h"

using namespace claude;
using nlohmann::json;
namespace fs = std::filesystem;

namespace {

bool has(const std::string& s, const std::string& w) { return s.find(w) != std::string::npos; }

struct Repo {
    fs::path path;
    Repo() {
        path = fs::temp_directory_path() / ("cd_lane_" + util::newUuid().substr(0, 8));
        write("src/twice.cpp", "int twice(int x) { return x; }\n");
        write("tests/test_twice.cpp", "int main() { return 0; }\n");
        write(".claudedesk/acceptance/CMakeLists.txt", "# caché\n");
    }
    ~Repo() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
    std::string str() const { return util::pathToUtf8(path); }
    void write(const std::string& rel, const std::string& c) const {
        fs::create_directories((path / rel).parent_path());
        util::writeFileAtomic(path / rel, c);
    }
};

HttpResponse writeAndCheck(const std::string& content) {
    json args = {{"path", "src/twice.cpp"}, {"content", content}};
    json tc = json::array({{{"id", "c1"}, {"type", "function"}, {"function", {{"name", "write_file"}, {"arguments", args.dump()}}}},
                           {{"id", "c2"}, {"type", "function"}, {"function", {{"name", "run_checks"}, {"arguments", "{}"}}}}});
    json body = {{"choices", {{{"message", {{"role", "assistant"}, {"content", ""}, {"tool_calls", tc}}}, {"finish_reason", "tool_calls"}}}},
                 {"usage", {{"prompt_tokens", 900}, {"completion_tokens", 100}}}};
    return FakeHttp::ok(body.dump());
}
HttpResponse done(const std::string& text) {
    json body = {{"choices", {{{"message", {{"role", "assistant"}, {"content", text}}}, {"finish_reason", "stop"}}}},
                 {"usage", {{"prompt_tokens", 1200}, {"completion_tokens", 40}}}};
    return FakeHttp::ok(body.dump());
}

const char* kOk1 = "100% tests passed, 0 tests failed out of 1\n";
const char* kHiddenKo = "50% tests passed, 1 tests failed out of 2\n\nThe following tests FAILED:\n\t  2 - H02 (Failed)\n";

class FakeCaller : public ClaudeCaller {
public:
    std::deque<ClaudeCallResult> answers;
    std::vector<std::pair<std::string, std::string>> calls;  // (modèle, prompt)
    int start(const std::string& model, const std::string& prompt, const std::string&) override {
        calls.push_back({model, prompt});
        return (int)calls.size();
    }
    bool poll(int, ClaudeCallResult& out) override {
        if (answers.empty()) out = {false, "", "pas de réponse prévue", 0};
        else {
            out = answers.front();
            answers.pop_front();
        }
        return true;
    }
    void cancel(int) override {}
};
ClaudeCallResult approve() { return {true, R"({"verdict":"approve","issues":[]})", "", 0.004}; }
ClaudeCallResult changes(const std::string& issue) {
    return {true, json({{"verdict", "request_changes"}, {"issues", {issue}}}).dump(), "", 0.005};
}

// Banc d'essai : faux serveur (santé + chat scripté), fausses commandes, faux relecteur.
struct Bench {
    Repo repo;
    FakeHttp http;
    std::deque<HttpResponse> chat;
    bool healthy = true;
    FakeCommands cmds;
    std::function<CommandResult(const std::string&)> hiddenAnswer = [](const std::string&) { return CommandResult{0, kOk1, "", 0}; };
    FakeCaller caller;
    LocalScheduler sched{1};
    int launches = 0;
    LocalServer server{http, [this](const std::string&, std::string&) { ++launches; return true; }};
    RoutingStats stats;
    std::unique_ptr<LocalLane> lane;
    int64_t t = 100;

    Bench() {
        http.responder = [this](const FakeRequest& r) {
            if (has(r.url, "/health")) return healthy ? FakeHttp::ok(R"({"status":"ok"})") : FakeHttp::refused();
            if (chat.empty()) return done("Fait.");
            HttpResponse x = chat.front();
            chat.pop_front();
            return x;
        };
        cmds.answer = [this](const std::string& c) {
            if (has(c, "ctest") && has(c, "hidden")) return hiddenAnswer(c);
            if (has(c, "ctest")) return CommandResult{0, kOk1, "", 0};
            return CommandResult{0, "", "", 0};
        };
        server.settings.startScript = "";
        LaneDeps d;
        d.http = &http;
        d.runner = &cmds;
        d.reviewer = &caller;
        d.scheduler = &sched;
        d.server = &server;
        d.stats = &stats;
        d.usage = [] { return 0.42; };
        lane = std::make_unique<LocalLane>(d, LocalLlmSettings{}, VerificationSettings{});
    }
    LaneTask task(int attempts = 2) {
        LaneTask lt;
        lt.spec.id = "twice";
        lt.spec.type = "fix_bug";
        lt.spec.goal = "twice(x) = 2x";
        lt.spec.write = {"src/twice.cpp"};
        lt.spec.criterion = "tests verts";
        lt.projectDir = repo.str();
        lt.mode = "slow";
        lt.maxAttempts = attempts;
        return lt;
    }
    LaneOutcome run(LaneTask lt) {
        lane->submit("t1", lt, t);
        LaneOutcome out;
        for (int i = 0; i < 400; ++i) {
            lane->tick(++t);
            if (lane->poll("t1", out)) return out;
        }
        FAIL("la voie locale n'a pas terminé");
        return out;
    }
};

}  // namespace

TEST_CASE("voie locale : réussite (tentative, tests cachés, relecture)") {
    Bench b;
    b.chat = {writeAndCheck("int twice(int x) { return 2 * x; }\n"), done("Corrigé.")};
    b.caller.answers = {approve()};
    LaneOutcome o = b.run(b.task());
    CHECK(o.success);
    CHECK(o.attempts == 1);
    CHECK(o.reviewCostUsd == doctest::Approx(0.004));
    REQUIRE(o.changes.size() == 1);
    CHECK(o.changes[0].path == "src/twice.cpp");
    CHECK(validateTaskReport(o.report.toJson()).empty());
    CHECK(o.report.status == "success");
    CHECK(o.report.diffStat == "+1 -1");
    CHECK(o.report.summary == "Corrigé.");
    // La relecture : Haiku, avec le diff de la tâche.
    REQUIRE(b.caller.calls.size() == 1);
    CHECK(b.caller.calls[0].first == "haiku");
    CHECK(has(b.caller.calls[0].second, "+int twice(int x) { return 2 * x; }"));
    // Les tests cachés n'ont tourné qu'à la vérification finale.
    int hidden = 0;
    for (auto& c : b.cmds.commands) hidden += has(c, "ctest") && has(c, "hidden");
    CHECK(hidden == 1);
    REQUIRE(b.stats.records().size() == 1);
    CHECK(b.stats.records()[0].success);
    CHECK(b.stats.records()[0].executor == "local");
    CHECK(b.stats.records()[0].usageBefore == doctest::Approx(0.42));
    CHECK(b.sched.running() == 0);
}

TEST_CASE("voie locale : tests cachés en échec, puis seconde tentative réussie") {
    Bench b;
    b.chat = {writeAndCheck("int twice(int x) { return x + x; }\n"), done("Fait."),
              writeAndCheck("int twice(int x) { return 2 * x; }\n"), done("Corrigé pour H02.")};
    int hiddenRuns = 0;
    b.hiddenAnswer = [&](const std::string&) {
        return ++hiddenRuns == 1 ? CommandResult{8, kHiddenKo, "", 0} : CommandResult{0, kOk1, "", 0};
    };
    b.caller.answers = {approve()};
    LaneOutcome o = b.run(b.task());
    CHECK(o.success);
    CHECK(o.attempts == 2);
    CHECK(o.report.attempts == 2);
    REQUIRE(b.stats.records().size() == 2);
    CHECK_FALSE(b.stats.records()[0].success);
    CHECK(has(b.stats.records()[0].failure, "vérification finale"));
    CHECK(b.stats.records()[1].attempt == 2);
    // La seconde tentative connaît l'échec de la première (noms des tests cachés seulement).
    bool told = false;
    for (auto& r : b.http.requests)
        if (has(r.body, "Échec de la tentative précédente") && has(r.body, "H02")) told = true;
    CHECK(told);
}

TEST_CASE("voie locale : relecture refusée deux fois = échec") {
    Bench b;
    b.chat = {writeAndCheck("int twice(int x) { return 2 * x; }\n"), done("Fait."),
              writeAndCheck("int twice(int x) { return x << 1; }\n"), done("Fait.")};
    b.caller.answers = {changes("twice.cpp:1 — débordement non géré"), changes("twice.cpp:1 — décalage d'un négatif")};
    LaneOutcome o = b.run(b.task());
    CHECK_FALSE(o.success);
    CHECK_FALSE(o.serverDown);
    CHECK(o.attempts == 2);
    CHECK(has(o.failure, "décalage d'un négatif"));
    CHECK(o.report.status == "failed");
    CHECK(validateTaskReport(o.report.toJson()).empty());
    CHECK(o.reviewCostUsd == doctest::Approx(0.01));
}

TEST_CASE("voie locale : relecteur indisponible ou local") {
    SUBCASE("appel en échec : accepté, signalé") {
        Bench b;
        b.chat = {writeAndCheck("int twice(int x) { return 2 * x; }\n"), done("Fait.")};
        b.caller.answers = {{false, "", "You've hit your 5-hour limit", 0}};
        LaneOutcome o = b.run(b.task());
        CHECK(o.success);
        CHECK(has(o.report.summary, "Relecture non faite"));
    }
    SUBCASE("le local ne relit jamais") {
        Bench b;
        b.chat = {writeAndCheck("int twice(int x) { return 2 * x; }\n"), done("Fait.")};
        LaneTask lt = b.task();
        lt.reviewer = "local";
        LaneOutcome o = b.run(lt);
        CHECK(o.success);
        CHECK(b.caller.calls.empty());
        CHECK(has(o.reviewNote, "ne relit jamais"));
    }
}

TEST_CASE("voie locale : serveur indisponible") {
    Bench b;
    b.healthy = false;  // pas de script de démarrage : indisponible
    LaneOutcome o = b.run(b.task());
    CHECK_FALSE(o.success);
    CHECK(o.serverDown);
    CHECK(o.attempts == 0);
    CHECK(b.stats.records().empty());
    CHECK(b.sched.queued() == 0);
}

TEST_CASE("voie locale : test figé modifié pendant la voie = rejet") {
    Bench b;
    b.chat = {writeAndCheck("int twice(int x) { return 2 * x; }\n"), done("Fait.")};
    // Un processus (le build, un script…) affaiblit un test pendant la tentative : la vérification finale le voit.
    b.cmds.answer = [&](const std::string& c) {
        if (has(c, "--build")) b.repo.write("tests/test_twice.cpp", "int main() { return 0; } // affaibli\n");
        return CommandResult{0, has(c, "ctest") ? kOk1 : "", "", 0};
    };
    LaneOutcome o = b.run(b.task(1));
    CHECK_FALSE(o.success);
    CHECK(has(o.failure, "REJET"));
    CHECK(o.report.failingChecks.front().rfind("frozen_paths", 0) == 0);
}

TEST_CASE("mode slow : éligibilité") {
    SlowSettings s;
    LocalLlmSettings llm;
    LocalTask t;
    t.type = "impl_function";
    t.criterion = "tests verts";
    SlowInputs in;
    in.localRate = 0.9;
    in.localSeconds = 90;
    in.queueWaitSeconds = 0;
    in.cloudSeconds = 120;
    in.packetTokens = 8000;
    CHECK(slowEligibility(t, s, llm, in).local);
    CHECK(has(slowEligibility(t, s, llm, in).reason, "réussite 90 %"));

    SlowInputs x = in;
    x.queueWaitSeconds = 100;  // 190 s > 1,5 × 120 s
    CHECK(has(slowEligibility(t, s, llm, x).reason, "trop lent"));
    x = in;
    x.localRate = 0.6;
    CHECK(has(slowEligibility(t, s, llm, x).reason, "60 % < 70 %"));
    x = in;
    x.localRate = -1;
    CHECK_FALSE(slowEligibility(t, s, llm, x).local);
    x = in;
    x.packetTokens = 25000;
    CHECK(has(slowEligibility(t, s, llm, x).reason, "contexte"));
    x = in;
    x.criticalPath = true;
    CHECK(has(slowEligibility(t, s, llm, x).reason, "chemin critique"));
    x = in;
    x.cloudSeconds = -1;
    CHECK(has(slowEligibility(t, s, llm, x).reason, "durées inconnues"));
    x = in;
    x.serverDown = true;
    CHECK_FALSE(slowEligibility(t, s, llm, x).local);

    LocalTask w = t;
    w.type = "write_tests";
    CHECK(has(slowEligibility(w, s, llm, in).reason, "toujours écrits par Claude"));
    SlowSettings listed = s;
    listed.eligibleAuto = false;
    listed.eligibleTypes = {"fix_bug"};
    CHECK(has(slowEligibility(t, listed, llm, in).reason, "non retenu"));
    t.type = "fix_bug";
    CHECK(slowEligibility(t, listed, llm, in).local);
}

// --- Mode slow dans l'orchestrateur -------------------------------------------------------------------------------
#include "claude/Orchestrator.h"

namespace {

struct SlowHost : OrchestratorHost {
    Bench& b;
    std::map<std::string, ParticipantStatus> st;
    std::map<std::string, std::vector<std::string>> received;
    explicit SlowHost(Bench& bench) : b(bench) {}
    std::vector<AgentInfo> agents() override { return {{"01 Tests", ""}, {"02 Code", ""}}; }
    std::string openBrain(const std::string&, const std::string&, const std::vector<std::string>&,
                          const std::vector<std::string>&, const std::vector<std::string>&) override {
        st["brain"].exists = true;
        return "brain";
    }
    std::string openAgent(const std::string& a, const std::string&, const std::string& = {}) override {
        st["conv:" + a].exists = true;
        return "conv:" + a;
    }
    bool ensureOpen(const std::string& id) override { return st.count(id) > 0; }
    bool send(const std::string& id, const std::string& text, const SendOptions&) override {
        received[id].push_back(text);
        st[id].busy = true;
        return true;
    }
    ParticipantStatus status(const std::string& id) override { return st.count(id) ? st[id] : ParticipantStatus{}; }
    double five = 0.2;
    int refreshes = 0;
    double utilization(const std::string& w) override { return w == "five_hour" ? five : 0.1; }
    int64_t resetsAt(const std::string&) override { return 0; }
    void refreshUsage() override { ++refreshes; }
    bool isSubscription() override { return false; }
    int64_t now() override { return b.t; }
    std::string projectDir() override { return b.repo.str(); }
    LocalLane* localLane() override { return b.lane.get(); }
    void answer(const std::string& id, const std::string& text) {
        st[id].busy = false;
        st[id].turns++;
        st[id].lastText = text;
    }
};

const char* kImplTask =
    "@@TACHE_LOCALE\n{\"id\":\"twice\",\"type\":\"fix_bug\",\"agent\":\"02 Code\",\"goal\":\"twice(x) = 2x\","
    "\"write\":[\"src/twice.cpp\"],\"criterion\":\"tests verts\"}\n@@FIN\n";

void runOrch(Orchestrator& o, SlowHost& h, int ticks) {
    for (int i = 0; i < ticks; ++i) {
        ++h.b.t;
        h.b.lane->tick(h.b.t);
        o.tick(h);
    }
}

}  // namespace

TEST_CASE("mode slow : tâche réussie en local, compte rendu JSON au cerveau") {
    Bench b;
    b.stats.setPrior("local", "fix_bug", {0.9, 60, 5});
    b.stats.setPrior("claude:sonnet", "fix_bug", {1.0, 60, 5});
    b.chat = {writeAndCheck("int twice(int x) { return 2 * x; }\n"), done("Corrigé.")};
    b.caller.answers = {approve()};
    SlowHost h(b);
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.localModes.mode = EconomyMode::Slow;
    REQUIRE(o.start(h));
    h.answer("brain", kImplTask);  // des tests figés existent déjà : pas de write_tests préalable
    runOrch(o, h, 1);
    REQUIRE(o.tasks.size() == 1);
    CHECK(o.tasks[0].viaLocal);
    CHECK(o.tasks[0].localRouting.find("réussite 90 %") != std::string::npos);
    CHECK(h.received.count("conv:02 Code") == 0);
    runOrch(o, h, 60);
    CHECK(o.tasks[0].done);
    CHECK_FALSE(o.tasks[0].failed);
    CHECK(o.localTaskDone["twice"]);
    CHECK(o.tasks[0].report.find("\"status\": \"success\"") != std::string::npos);
    CHECK(h.received.count("conv:02 Code") == 0);  // Claude n'a jamais travaillé
    // Le compte rendu est parti au cerveau.
    bool reported = false;
    for (auto& m : h.received["brain"])
        if (m.find("voie locale") != std::string::npos) reported = true;
    CHECK(reported);
    std::string rep = o.economyReport(h);
    CHECK(rep.find("| local | 1 | 1 |") != std::string::npos);
    CHECK(rep.find("dont 1 en local (100 %)") != std::string::npos);
    CHECK(rep.find("- twice : local : réussite 90 %") != std::string::npos);
}

TEST_CASE("mode slow : échecs locaux, retour à Claude avec le résumé ; taux trop bas : Claude d'emblée") {
    SUBCASE("deux échecs") {
        Bench b;
        b.stats.setPrior("local", "fix_bug", {0.9, 60, 5});
        b.stats.setPrior("claude:sonnet", "fix_bug", {1.0, 60, 5});
        b.hiddenAnswer = [](const std::string&) { return CommandResult{8, kHiddenKo, "", 0}; };
        b.chat = {writeAndCheck("int twice(int x) { return x + x; }\n"), done("Fait."),
                  writeAndCheck("int twice(int x) { return x * 2; }\n"), done("Fait.")};
        SlowHost h(b);
        Orchestrator o;
        o.settings.objective = "x";
        o.settings.localModes.mode = EconomyMode::Slow;
        REQUIRE(o.start(h));
        h.answer("brain", kImplTask);
        runOrch(o, h, 80);
        REQUIRE(o.tasks.size() == 1);
        CHECK_FALSE(o.tasks[0].viaLocal);
        CHECK(o.tasks[0].localAttempts == 2);
        REQUIRE(h.received["conv:02 Code"].size() == 1);
        const std::string& msg = h.received["conv:02 Code"][0];
        CHECK(msg.find("Tentative précédente (modèle local) en échec") != std::string::npos);
        CHECK(msg.find("H02") != std::string::npos);
        h.answer("conv:02 Code", "Fait : corrigé.");
        runOrch(o, h, 2);
        CHECK(o.localTaskDone["twice"]);
        // Journal : 2 tentatives locales + 1 tentative Claude.
        REQUIRE(b.stats.records().size() == 3);
        CHECK(b.stats.records()[2].executor.rfind("claude:", 0) == 0);
        CHECK(b.stats.records()[2].attempt == 3);
    }
    SUBCASE("taux local insuffisant") {
        Bench b;
        b.stats.setPrior("local", "fix_bug", {0.3, 60, 5});
        b.stats.setPrior("claude:sonnet", "fix_bug", {1.0, 60, 5});
        SlowHost h(b);
        Orchestrator o;
        o.settings.objective = "x";
        o.settings.localModes.mode = EconomyMode::Slow;
        REQUIRE(o.start(h));
        h.answer("brain", kImplTask);
        runOrch(o, h, 1);
        REQUIRE(h.received["conv:02 Code"].size() == 1);
        CHECK(o.tasks[0].localRouting.find("30 % < 70 %") != std::string::npos);
        CHECK(b.http.requests.empty());  // le serveur local n'a même pas été sollicité
    }
}

// --- Ultra low : chaîne d'escalade ----------------------------------------------------------------------------------
namespace {

int countLog(const Orchestrator& o, const std::string& what) {
    int n = 0;
    for (auto& e : o.log) n += e.text.find(what) != std::string::npos;
    return n;
}

// Réponses du faux serveur pour n tentatives locales (une écriture + vérification, puis fin).
std::deque<HttpResponse> localAttempts(int n) {
    std::deque<HttpResponse> q;
    for (int i = 0; i < n; ++i) {
        q.push_back(writeAndCheck("int twice(int x) { return x + " + std::to_string(i) + "; }\n"));
        q.push_back(done("Essai " + std::to_string(i + 1) + "."));
    }
    return q;
}

}  // namespace

TEST_CASE("ultra low : local ×3 en échec, puis haiku vérifié") {
    Bench b;
    b.chat = localAttempts(3);
    int hiddenRuns = 0;
    b.hiddenAnswer = [&](const std::string&) {
        return ++hiddenRuns <= 3 ? CommandResult{8, kHiddenKo, "", 0} : CommandResult{0, kOk1, "", 0};
    };
    SlowHost h(b);
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.localModes.mode = EconomyMode::UltraLow;
    REQUIRE(o.start(h));
    CHECK(o.pacer.active());
    h.answer("brain", kImplTask);
    runOrch(o, h, 300);
    REQUIRE(o.tasks.size() == 1);
    OrchTask& t = o.tasks[0];
    CHECK(t.localAttempts == 3);
    REQUIRE(h.received["conv:02 Code"].size() == 1);  // escalade vers l'agent Claude
    CHECK(t.model == "haiku");
    CHECK(h.received["conv:02 Code"][0].find("Tentatives précédentes en échec") != std::string::npos);
    CHECK(t.frozenAtSend.size() == 1);  // tests/test_twice.cpp
    h.answer("conv:02 Code", "Fait : corrigé.");
    runOrch(o, h, 40);
    CHECK(t.done);
    CHECK_FALSE(t.failed);
    CHECK(o.localTaskDone["twice"]);
    CHECK(t.report.find("escalade vers haiku") != std::string::npos);
    CHECK(t.report.find("\"attempts\": 4") != std::string::npos);
    // Journal : 3 tentatives locales, 1 tentative haiku réussie.
    REQUIRE(b.stats.records().size() == 4);
    CHECK(b.stats.records()[3].executor == "claude:haiku");
    CHECK(b.stats.records()[3].success);
    CHECK(b.stats.records()[3].attempt == 4);
}

TEST_CASE("ultra low : chaîne épuisée → redécoupage par le cerveau") {
    Bench b;
    b.chat = localAttempts(3);
    b.hiddenAnswer = [](const std::string&) { return CommandResult{8, kHiddenKo, "", 0}; };
    SlowHost h(b);
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.localModes.mode = EconomyMode::UltraLow;
    REQUIRE(o.start(h));
    h.answer("brain", kImplTask);
    runOrch(o, h, 300);
    std::vector<std::string> models;
    for (int k = 0; k < 3; ++k) {  // haiku, haiku, sonnet
        REQUIRE(h.received["conv:02 Code"].size() == (size_t)k + 1);
        models.push_back(o.tasks[0].model);
        h.answer("conv:02 Code", "Fait.");
        runOrch(o, h, 40);
    }
    CHECK(models == std::vector<std::string>{"haiku", "haiku", "sonnet"});
    OrchTask& t = o.tasks[0];
    CHECK(t.done);
    CHECK(t.failed);
    CHECK(t.report.find("replan_by_orchestrator") != std::string::npos);
    CHECK(t.report.find("\"status\": \"escalated\"") != std::string::npos);
    CHECK(t.report.find("\"attempts\": 6") != std::string::npos);
    CHECK_FALSE(o.localTaskDone["twice"]);
    CHECK(countLog(o, "escalade épuisée") == 1);
    // Le cerveau a reçu le compte rendu.
    bool reported = false;
    for (auto& m : h.received["brain"]) reported |= m.find("replan_by_orchestrator") != std::string::npos;
    CHECK(reported);
}

TEST_CASE("ultra low : pilote près du plafond → local seulement, puis attente ; quota rétabli → haiku") {
    Bench b;
    b.chat = localAttempts(5);
    b.hiddenAnswer = [](const std::string&) { return CommandResult{8, kHiddenKo, "", 0}; };
    SlowHost h(b);
    h.five = 0.95;  // ≥ plafond des tâches (94,5 %), < plafond du cerveau (97 %)
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.localModes.mode = EconomyMode::UltraLow;
    REQUIRE(o.start(h));
    CHECK(o.lastPacer.state == PacerState::NearCeiling);
    h.answer("brain", kImplTask);
    runOrch(o, h, 400);
    OrchTask& t = o.tasks[0];
    CHECK(t.localAttempts == 5);  // 3 de la chaîne + 2 tours de plus
    CHECK(t.waitingQuota);
    CHECK(h.received.count("conv:02 Code") == 0);  // Claude jamais sollicité
    CHECK(countLog(o, "en attente du forfait") == 1);
    CHECK(o.state == OrchState::Working);

    h.five = 0.30;  // nouvelle session : sous la courbe
    runOrch(o, h, 3);
    REQUIRE(h.received["conv:02 Code"].size() == 1);
    CHECK(t.model == "haiku");
    CHECK_FALSE(t.waitingQuota);
}

TEST_CASE("ultra low : serveur local absent → marche locale sautée") {
    Bench b;
    b.healthy = false;
    SlowHost h(b);
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.localModes.mode = EconomyMode::UltraLow;
    REQUIRE(o.start(h));
    h.answer("brain", kImplTask);
    runOrch(o, h, 20);
    REQUIRE(h.received["conv:02 Code"].size() == 1);
    CHECK(o.tasks[0].model == "haiku");
    CHECK(o.tasks[0].localAttempts == 0);
    CHECK(countLog(o, "indisponible") >= 1);
}

TEST_CASE("ultra low : sauvegarde de l'escalade et du pilote") {
    Bench b;
    SlowHost h(b);
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.localModes.mode = EconomyMode::UltraLow;
    REQUIRE(o.start(h));
    o.pacer.learnCost("haiku", 0.3);
    OrchTask t;
    t.localId = "a";
    t.escStep = 2;
    t.escAttempt = 1;
    t.claudeAttempts = 3;
    t.lastFailure = "unit_tests: 1/2";
    t.frozenAtSend = {{"tests/t.cpp", "abc"}};
    o.tasks.push_back(t);
    Orchestrator back;
    back.fromJson(o.toJson());
    REQUIRE(back.tasks.size() == 1);
    CHECK(back.tasks[0].escStep == 2);
    CHECK(back.tasks[0].escAttempt == 1);
    CHECK(back.tasks[0].claudeAttempts == 3);
    CHECK(back.tasks[0].lastFailure == "unit_tests: 1/2");
    CHECK(back.tasks[0].frozenAtSend["tests/t.cpp"] == "abc");
    CHECK(back.pacer.active());
    CHECK(back.pacer.estimatedCost("haiku") == doctest::Approx(0.3));
}

TEST_CASE("LocalRuntime : assemblage de la voie locale de l'application") {
    LocalLlmSettings llm;
    llm.benchResults = "C:/llm/bench/results.json";  // calibration réelle si le benchmark est présent (partie A)
    VerificationSettings v;
    LocalRuntime rt(llm, v, "claude", "");
    REQUIRE(rt.lane);
    CHECK(rt.idle());
    CHECK(rt.lane->llm().baseUrl == llm.baseUrl);
    std::error_code ec;
    if (std::filesystem::exists("C:/llm/bench/results.json", ec)) {
        CHECK(rt.calibrated >= 8);
        CHECK(rt.stats->successRate("local", "impl_function") >= 0);
    }
    if (!rt.toolsDir.empty()) CHECK(rt.lane->verifyTemplate.cmake.find("cmake") != std::string::npos);
}

TEST_CASE("ultra low : une délégation ordinaire passe aussi par le pilote (run Harvest)") {
    Bench b;
    SlowHost h(b);
    h.five = 0.95;  // plafond des tâches atteint : « local seulement »
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.localModes.mode = EconomyMode::UltraLow;
    REQUIRE(o.start(h));
    REQUIRE_FALSE(o.lastPacer.cloudForWorkers);
    h.answer("brain", "Plan.\n@@DELEGUER 02 Code | modele=opus effort=high\nPose l'architecture.\n@@FIN");
    runOrch(o, h, 20);
    REQUIRE(o.tasks.size() == 1);
    CHECK(h.received.count("conv:02 Code") == 0);  // opus n'est pas parti malgré la demande du cerveau
    CHECK(o.tasks[0].waitingQuota);
    CHECK(countLog(o, "tâche en attente du forfait (ultra low)") == 1);  // journal une seule fois

    h.five = 0.30;  // nouvelle session : sous la courbe
    runOrch(o, h, 3);
    REQUIRE(h.received["conv:02 Code"].size() == 1);
    CHECK(o.tasks[0].model == "opus");  // les consignes gardent le modèle choisi par le cerveau
    CHECK_FALSE(o.tasks[0].waitingQuota);
    CHECK(countLog(o, "forfait disponible, la tâche part") == 1);
}

TEST_CASE("mode standard : délégation ordinaire non touchée par le pilote") {
    Bench b;
    SlowHost h(b);
    h.five = 0.30;
    Orchestrator o;
    o.settings.objective = "x";
    REQUIRE(o.start(h));
    h.answer("brain", "Plan.\n@@DELEGUER 02 Code | modele=opus effort=high\nPose l'architecture.\n@@FIN");
    runOrch(o, h, 5);
    REQUIRE(h.received["conv:02 Code"].size() == 1);
    CHECK(o.tasks[0].model == "opus");
}

TEST_CASE("ultra low : pause au plafond sans boucle pause / reprise (démo B14)") {
    Bench b;
    SlowHost h(b);
    h.five = 0.78;  // entre le plafond des tâches (80 - 3 = 77 %) et usagePause (80 %)
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.localModes.mode = EconomyMode::UltraLow;
    o.settings.localModes.ultraLow.pacing.targetUsagePct = 80;
    o.settings.usagePause = 0.80;
    REQUIRE(o.start(h));
    runOrch(o, h, 30);
    CHECK(o.state == OrchState::UsagePause);
    CHECK(countLog(o, "Pause :") == 1);
    CHECK(countLog(o, "Limite d'usage levée") == 0);
    h.five = 0.50;
    runOrch(o, h, 3);
    CHECK(o.state != OrchState::UsagePause);
    CHECK(countLog(o, "Limite d'usage levée") == 1);
}
