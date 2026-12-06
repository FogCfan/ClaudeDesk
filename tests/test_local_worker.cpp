// Worker local léger (claude/LocalWorker.h) : périmètre des outils, paquet de contexte, session scriptée avec un faux
// serveur et de fausses vérifications, erreurs, rapport compact. Un essai réel sur llama-server est possible avec
// CLAUDEDESK_REAL_LLM=1 (serveur local démarré, CMake et compilateur dans le PATH).
#include <doctest/doctest.h>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <thread>

#include "claude/LocalWorker.h"
#include "fake_local.h"
#include "util/Paths.h"

using namespace claude;
using nlohmann::json;
namespace fs = std::filesystem;

namespace {

struct Repo {
    fs::path path;
    Repo() {
        path = fs::temp_directory_path() / ("cd_worker_" + std::to_string(std::rand()) + std::to_string(std::rand()));
        fs::create_directories(path);
        write("src/twice.cpp", "int twice(int x) { return x; }\n");
        write("src/twice.hpp", "int twice(int x);\n");
        write("src/other.cpp", "int other() { return 0; }\n");
        write("tests/test_twice.cpp", "#include \"twice.hpp\"\nint main() { return twice(2) == 4 ? 0 : 1; }\n");
        write(".claudedesk/acceptance/hidden.cpp", "secret");
        write("notes.txt", "hors périmètre");
    }
    ~Repo() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
    std::string str() const { return util::pathToUtf8(path); }
    void write(const std::string& rel, const std::string& c) const {
        fs::path p = path / rel;
        fs::create_directories(p.parent_path());
        util::writeFileAtomic(p, c);
    }
    std::string read(const std::string& rel) const {
        std::string c;
        util::readFile(path / rel, c);
        return c;
    }
};

LocalTaskSpec spec(const Repo& r) {
    LocalTaskSpec s;
    s.id = "t1";
    s.type = "fix_bug";
    s.goal = "twice(x) doit renvoyer 2*x.";
    s.projectDir = r.str();
    s.writable = {"src/twice.cpp"};
    s.readable = {"src/twice.hpp"};
    s.frozen = {"tests/"};
    s.hiddenDir = ".claudedesk/acceptance/";
    return s;
}

// Réponse du serveur : appels d'outils (nom, arguments) ou message final.
HttpResponse toolCalls(const std::vector<std::pair<std::string, json>>& calls, int promptTokens = 1000) {
    json tc = json::array();
    int i = 0;
    for (auto& [name, args] : calls)
        tc.push_back({{"id", "call_" + std::to_string(i++)}, {"type", "function"}, {"function", {{"name", name}, {"arguments", args.dump()}}}});
    json body = {{"choices", {{{"message", {{"role", "assistant"}, {"content", ""}, {"tool_calls", tc}}}, {"finish_reason", "tool_calls"}}}},
                 {"usage", {{"prompt_tokens", promptTokens}, {"completion_tokens", 200}}}};
    return FakeHttp::ok(body.dump());
}
HttpResponse finalMessage(const std::string& text, const std::string& reason = "stop") {
    json body = {{"choices", {{{"message", {{"role", "assistant"}, {"content", text}}}, {"finish_reason", reason}}}},
                 {"usage", {{"prompt_tokens", 1500}, {"completion_tokens", 50}}}};
    return FakeHttp::ok(body.dump());
}

const char* kCtestOk = "100% tests passed, 0 tests failed out of 1\n";
const char* kCtestKo = "0% tests passed, 1 tests failed out of 1\n\nThe following tests FAILED:\n\t  1 - t (Failed)\n";

LocalAttemptResult runToEnd(LocalWorker& w) {
    int64_t t = 0;
    w.start(t);
    for (int i = 0; i < 500 && !w.done(); ++i) w.tick(++t);
    REQUIRE(w.done());
    return w.result();
}

bool has(const std::string& s, const std::string& w) { return s.find(w) != std::string::npos; }

}  // namespace

TEST_CASE("worker local : périmètre des outils") {
    Repo r;
    FakeHttp http;
    FakeCommands cmds;
    LocalWorker w(http, cmds, LocalWorkerConfig{}, spec(r));
    CHECK(has(w.runTool("read_file", {{"path", "src/twice.cpp"}}), "return x"));
    CHECK(has(w.runTool("read_file", {{"path", "src/twice.hpp"}}), "int twice"));
    CHECK(has(w.runTool("read_file", {{"path", "tests/test_twice.cpp"}}), "twice(2)"));  // tests figés : lisibles
    CHECK(has(w.runTool("read_file", {{"path", "src/other.cpp"}}), "hors du périmètre"));
    CHECK(has(w.runTool("read_file", {{"path", "notes.txt"}}), "hors du périmètre"));
    CHECK(has(w.runTool("read_file", {{"path", ".claudedesk/acceptance/hidden.cpp"}}), "hors du périmètre"));
    CHECK(has(w.runTool("read_file", {{"path", "../secret.txt"}}), "refusé"));
    CHECK(has(w.runTool("read_file", {{"path", "C:/Windows/win.ini"}}), "refusé"));

    std::string ls = w.runTool("list_dir", {{"path", ""}});
    CHECK(has(ls, "src/"));
    CHECK(has(ls, "tests/"));
    CHECK_FALSE(has(ls, ".claudedesk"));
    CHECK_FALSE(has(ls, "notes.txt"));
    std::string lsSrc = w.runTool("list_dir", {{"path", "src"}});
    CHECK(has(lsSrc, "src/twice.cpp"));
    CHECK_FALSE(has(lsSrc, "other.cpp"));

    CHECK(has(w.runTool("write_file", {{"path", "tests/test_twice.cpp"}, {"content", "int main(){return 0;}"}}), "figé"));
    CHECK(r.read("tests/test_twice.cpp").find("twice(2)") != std::string::npos);  // intact
    CHECK(has(w.runTool("write_file", {{"path", "src/other.cpp"}, {"content", "x"}}), "pas assigné"));
    CHECK(has(w.runTool("write_file", {{"path", ".claudedesk/acceptance/hidden.cpp"}, {"content", "x"}}), "REFUSÉ"));
    CHECK(has(w.runTool("write_file", {{"path", "src/twice.cpp"}}), "manquant"));
    CHECK(has(w.runTool("write_file", {{"path", "src/twice.cpp"}, {"content", "int twice(int x) { return 2 * x; }\n"}}), "écrit"));
    CHECK(r.read("src/twice.cpp") == "int twice(int x) { return 2 * x; }\n");
    CHECK(has(w.runTool("rm_rf", {}), "inconnu"));
}

TEST_CASE("worker local : paquet de contexte") {
    Repo r;
    std::string p = buildTaskPacket(spec(r), 20000);
    CHECK(has(p, "twice(x) doit renvoyer 2*x."));
    CHECK(has(p, "- src/twice.cpp (existe)"));
    CHECK(has(p, "### src/twice.cpp"));
    CHECK(has(p, "### tests/test_twice.cpp"));
    CHECK_FALSE(has(p, "secret"));
    CHECK_FALSE(has(p, "other.cpp"));
    // Budget minuscule : les fichiers sont seulement listés.
    std::string small = buildTaskPacket(spec(r), 120);
    CHECK(has(small, "Aussi lisibles"));
    CHECK_FALSE(has(small, "### tests/test_twice.cpp"));
    LocalTaskSpec s2 = spec(r);
    s2.previousFailure = "build_werror: 1 erreur";
    CHECK(has(buildTaskPacket(s2, 20000), "Échec de la tentative précédente"));
}

TEST_CASE("worker local : session complète (lecture, écriture, vérification, résumé)") {
    Repo r;
    FakeHttp http;
    http.queue = {toolCalls({{"read_file", {{"path", "src/twice.cpp"}}}}),
                  toolCalls({{"write_file", {{"path", "src/twice.cpp"}, {"content", "int twice(int x) { return 2 * x; }\n"}}},
                             {"run_checks", json::object()}}),
                  finalMessage("Corrigé : twice renvoie 2*x. Tests verts.")};
    FakeCommands cmds;
    cmds.answer = [](const std::string& c) { return CommandResult{0, has(c, "ctest") ? kCtestOk : "", "", 0}; };
    LocalWorkerConfig cfg;
    cfg.thinkingBudget = 6000;
    LocalWorker w(http, cmds, cfg, spec(r));
    LocalAttemptResult res = runToEnd(w);
    CHECK(res.success);
    CHECK(res.failure.empty());
    CHECK(res.turns == 3);
    CHECK(res.checks == 1);
    CHECK(res.filesChanged == std::vector<std::string>{"src/twice.cpp"});
    CHECK(res.diffStat == "+1 -1");
    CHECK(res.modelSummary == "Corrigé : twice renvoie 2*x. Tests verts.");
    CHECK(res.promptTokens == 3500);
    REQUIRE(http.requests.size() == 3);
    json first = json::parse(http.requests[0].body);
    CHECK(http.requests[0].url == "http://127.0.0.1:8080/v1/chat/completions");
    CHECK(first["model"] == "qwen3.8-27b");
    CHECK(first["tools"].size() == 4);
    CHECK(first["thinking_budget_tokens"] == 6000);
    CHECK(first["messages"][0]["role"] == "system");
    json third = json::parse(http.requests[2].body);
    const json& last = third["messages"].back();
    CHECK(last["role"] == "tool");
    CHECK(has(last["content"].get<std::string>(), "Vérification : OK"));
    // Les vérifications du worker n'exécutent jamais les tests cachés.
    for (auto& c : cmds.commands) CHECK_FALSE(has(c, "acceptance"));
}

TEST_CASE("worker local : fin sans vérification → vérification automatique") {
    Repo r;
    FakeHttp http;
    http.queue = {toolCalls({{"write_file", {{"path", "src/twice.cpp"}, {"content", "int twice(int x) { return x + x; }\n"}}}}),
                  finalMessage("Fait.")};
    FakeCommands cmds;
    cmds.answer = [](const std::string& c) { return CommandResult{has(c, "ctest") ? 8 : 0, has(c, "ctest") ? kCtestKo : "", "", 0}; };
    LocalWorker w(http, cmds, LocalWorkerConfig{}, spec(r));
    LocalAttemptResult res = runToEnd(w);
    CHECK_FALSE(res.success);
    CHECK(res.checks == 1);
    CHECK(res.failure == "vérification en échec");
    CHECK(res.lastCheck.failingChecks() == std::vector<std::string>{"unit_tests: 0/1"});
}

TEST_CASE("worker local : erreurs et limites") {
    SUBCASE("serveur injoignable") {
        Repo r;
        FakeHttp http;  // file vide : refus de connexion
        FakeCommands cmds;
        LocalWorker w(http, cmds, LocalWorkerConfig{}, spec(r));
        LocalAttemptResult res = runToEnd(w);
        CHECK_FALSE(res.success);
        CHECK(res.serverError);
        CHECK(has(res.failure, "serveur local"));
    }
    SUBCASE("arguments invalides, puis limite d'échanges") {
        Repo r;
        FakeHttp http;
        json bad = {{"choices", {{{"message", {{"role", "assistant"}, {"content", ""},
                                               {"tool_calls", {{{"id", "c0"}, {"type", "function"},
                                                                {"function", {{"name", "read_file"}, {"arguments", "{pas du json"}}}}}}}},
                                  {"finish_reason", "tool_calls"}}}}};
        http.responder = [&](const FakeRequest&) { return FakeHttp::ok(bad.dump()); };
        FakeCommands cmds;
        cmds.answer = [](const std::string& c) { return CommandResult{has(c, "ctest") ? 8 : 0, has(c, "ctest") ? kCtestKo : "", "", 0}; };
        LocalWorkerConfig cfg;
        cfg.maxTurns = 3;
        LocalWorker w(http, cmds, cfg, spec(r));
        LocalAttemptResult res = runToEnd(w);
        CHECK_FALSE(res.success);
        CHECK(res.turns == 3);
        CHECK(http.requests.size() == 3);
        json last = json::parse(http.requests[2].body)["messages"].back();
        CHECK(has(last["content"].get<std::string>(), "arguments JSON invalides"));
    }
    SUBCASE("réponse coupée : relance") {
        Repo r;
        FakeHttp http;
        http.queue = {finalMessage("Voici le code : ...", "length"), finalMessage("Rien à changer.")};
        FakeCommands cmds;
        cmds.answer = [](const std::string& c) { return CommandResult{0, has(c, "ctest") ? kCtestOk : "", "", 0}; };
        LocalWorker w(http, cmds, LocalWorkerConfig{}, spec(r));
        LocalAttemptResult res = runToEnd(w);
        CHECK(res.turns == 2);
        json second = json::parse(http.requests[1].body);
        CHECK(has(second["messages"].back()["content"].get<std::string>(), "coupée"));
        CHECK(res.success);  // le code existant passe les tests
    }
    SUBCASE("limite de vérifications") {
        Repo r;
        FakeHttp http;
        http.responder = [](const FakeRequest&) { return toolCalls({{"run_checks", json::object()}}); };
        FakeCommands cmds;
        cmds.answer = [](const std::string& c) { return CommandResult{has(c, "ctest") ? 8 : 0, has(c, "ctest") ? kCtestKo : "", "", 0}; };
        LocalWorkerConfig cfg;
        cfg.maxChecks = 2;
        cfg.maxTurns = 5;
        LocalWorker w(http, cmds, cfg, spec(r));
        LocalAttemptResult res = runToEnd(w);
        CHECK(res.checks == 2);
        CHECK_FALSE(res.success);
    }
}

TEST_CASE("worker local : contexte compacté quand il enfle") {
    Repo r;
    r.write("src/big.hpp", std::string(60000, 'x'));
    LocalTaskSpec s = spec(r);
    s.readable.push_back("src/big.hpp");
    FakeHttp http;
    int n = 0;
    http.responder = [&](const FakeRequest&) {
        ++n;
        if (n <= 3) return toolCalls({{"read_file", {{"path", "src/big.hpp"}}}});
        return finalMessage("ok");
    };
    FakeCommands cmds;
    cmds.answer = [](const std::string& c) { return CommandResult{0, has(c, "ctest") ? kCtestOk : "", "", 0}; };
    LocalWorkerConfig cfg;
    cfg.contextTokens = 32768;
    cfg.maxTaskContextTokens = 2000;
    LocalWorker w(http, cmds, cfg, s);
    LocalAttemptResult res = runToEnd(w);
    CHECK(res.success);
    // Le 4e envoi ne contient plus qu'une seule lecture complète du gros fichier.
    std::string body = http.requests.back().body;
    size_t full = 0;
    for (size_t pos = 0; (pos = body.find(std::string(1000, 'x'), pos)) != std::string::npos; pos += 40000) ++full;
    CHECK(full == 1);
    CHECK(has(body, "retiré pour libérer du contexte"));
}

TEST_CASE("worker local : utilitaires et rapport compact") {
    int a = 0, d = 0;
    lineDiff("a\nb\nc\n", "a\nB\nc\nd\n", a, d);
    CHECK(a == 2);
    CHECK(d == 1);
    lineDiff("", "x\ny\n", a, d);
    CHECK(a == 2);
    CHECK(d == 0);
    CHECK(limitWords("un deux trois quatre", 2) == "un deux …");
    CHECK(limitWords("un  deux", 5) == "un deux");

    TaskReport rep;
    rep.taskId = "t1";
    rep.status = "success";
    rep.model = "qwen3.8-27b";
    rep.attempts = 2;
    rep.filesChanged = {"src/parser.cpp"};
    rep.diffStat = "+142 -18";
    rep.summary = "Parser implémenté.";
    json j = rep.toJson();
    CHECK(validateTaskReport(j).empty());
    CHECK(j["failing_checks"].is_array());
    json bad = j;
    bad["status"] = "ok";
    bad["attempts"] = 0;
    bad["diff_stat"] = "142";
    bad.erase("files_changed");
    CHECK(validateTaskReport(bad).size() == 4);
    std::string longText;
    for (int i = 0; i < 300; ++i) longText += "mot ";
    rep.summary = longText;
    CHECK(validateTaskReport(rep.toJson()).empty());  // toJson coupe à 150 mots
    json tooLong = j;
    tooLong["summary"] = longText;
    CHECK(validateTaskReport(tooLong).size() == 1);
}

// Essai réel : Qwen corrige twice() avec les vrais outils (serveur local, CMake, compilateur).
TEST_CASE("worker local : essai réel sur llama-server" * doctest::skip(std::getenv("CLAUDEDESK_REAL_LLM") == nullptr)) {
    Repo r;
    r.write("CMakeLists.txt",
            "cmake_minimum_required(VERSION 3.20)\nproject(p CXX)\nenable_testing()\n"
            "add_library(twice src/twice.cpp)\ntarget_include_directories(twice PUBLIC src)\n"
            "add_executable(test_twice tests/test_twice.cpp)\ntarget_link_libraries(test_twice twice)\n"
            "add_test(NAME test_twice COMMAND test_twice)\n");
    ThreadHttpTransport http;
    ProcessRunner run;
    LocalWorkerConfig cfg;
    cfg.thinkingBudget = 4000;
    LocalWorker w(http, run, cfg, spec(r));
    auto t0 = std::chrono::steady_clock::now();
    auto now = [&] { return (int64_t)std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); };
    w.start(now());
    while (!w.done() && now() < 900) {
        w.tick(now());
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    const LocalAttemptResult& res = w.result();
    MESSAGE("succès=", res.success, " tours=", res.turns, " vérifs=", res.checks, " diff=", res.diffStat,
            " jetons=", res.promptTokens, "/", res.completionTokens, " durée=", res.seconds, " s\nrésumé : ", res.modelSummary,
            "\néchec : ", res.failure);
    CHECK(res.success);
    CHECK(r.read("tests/test_twice.cpp").find("twice(2) == 4") != std::string::npos);
}
