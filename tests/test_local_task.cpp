// Tâches typées des modes d'économie (claude/LocalTask.h) : directive @@TACHE_LOCALE, validation, prompt du cerveau.
#include <doctest/doctest.h>

#include <cstdlib>
#include <filesystem>

#include "claude/LocalTask.h"
#include "claude/Orchestrator.h"
#include "util/Paths.h"
#include "util/Strings.h"

using namespace claude;
namespace fs = std::filesystem;

namespace {
bool has(const std::string& s, const std::string& w) { return s.find(w) != std::string::npos; }
bool anyHas(const std::vector<std::string>& v, const std::string& w) {
    for (auto& s : v)
        if (has(s, w)) return true;
    return false;
}

LocalModesSettings ultra() {
    LocalModesSettings m;
    m.mode = EconomyMode::UltraLow;
    return m;
}

LocalTask implTask() {
    LocalTask t;
    t.id = "parse";
    t.type = "impl_function";
    t.agent = "02 Parser";
    t.goal = "Implémenter parse()";
    t.write = {"src/parser.cpp"};
    t.criterion = "tests/test_parser.cpp vert";
    t.dependsOn = {"tests_parser"};
    return t;
}

LocalTaskContext ctxWithTests() {
    LocalTaskContext c;
    c.taskTypes = {{"tests_parser", "write_tests"}};
    c.agents = {"01 Tests", "02 Parser"};
    return c;
}
}  // namespace

TEST_CASE("tâches typées : directive @@TACHE_LOCALE") {
    std::string text =
        "Je découpe.\n"
        "@@TACHE_LOCALE\n"
        "```json\n"
        "{\"id\": \"tests_parser\", \"type\": \"write_tests\", \"agent\": \"01 Tests\", \"goal\": \"Tests du parser\",\n"
        " \"write\": [\"tests/test_parser.cpp\", \".claudedesk/acceptance/CMakeLists.txt\"], \"criterion\": \"compile\"}\n"
        "```\n"
        "@@FIN\n"
        "@@TÂCHE LOCALE\n"
        "{\"id\": \"parse\", \"type\": \"impl_function\", \"goal\": \"parse()\", \"files\": \"src\\\\parser.cpp\",\n"
        " \"context\": [\"./src/parser.hpp\"], \"criterion\": \"tests verts\", \"depends_on\": [\"tests_parser\"],\n"
        " \"interface\": \"int parse(const std::string&);\"}\n"
        "@@FIN\n"
        "@@TACHE_LOCALE\npas du json\n@@FIN\n"
        "@@DELEGUER 03 Doc\nÉcris le README.\n@@FIN\n";
    Directives d = parseDirectives(text);
    REQUIRE(d.localTasks.size() == 2);
    CHECK(d.localTaskErrors.size() == 1);
    CHECK(d.delegations.size() == 1);
    CHECK_FALSE(d.empty());
    const LocalTask& a = d.localTasks[0];
    CHECK(a.id == "tests_parser");
    CHECK(a.isTestWriting());
    CHECK(a.write.size() == 2);
    const LocalTask& b = d.localTasks[1];
    CHECK(b.write == std::vector<std::string>{"src/parser.cpp"});  // chaîne seule, antislash normalisé
    CHECK(b.read == std::vector<std::string>{"src/parser.hpp"});
    CHECK(b.interfaceText == "int parse(const std::string&);");
    CHECK(b.dependsOn == std::vector<std::string>{"tests_parser"});

    auto seg = splitDirectiveSegments(text);
    int local = 0;
    for (auto& s : seg)
        if (s.kind == TextSegment::LocalTask) ++local;
    CHECK(local == 3);

    LocalTask back = LocalTask::fromJson(b.toJson());
    CHECK(back.id == b.id);
    CHECK(back.interfaceText == b.interfaceText);
    CHECK(back.read == b.read);
}

TEST_CASE("tâches typées : validation") {
    LocalModesSettings m = ultra();
    SUBCASE("tâche correcte : chemins figés par défaut") {
        LocalTask t = implTask();
        CHECK(validateLocalTask(t, m, ctxWithTests()).empty());
        CHECK(t.frozen == std::vector<std::string>{"tests/"});
    }
    SUBCASE("sans critère objectif : refusée") {
        LocalTask t = implTask();
        t.criterion.clear();
        auto e = validateLocalTask(t, m, ctxWithTests());
        CHECK(anyHas(e, "critère de fin OBJECTIF"));
    }
    SUBCASE("implémentation sans tests préalables : refusée") {
        LocalTask t = implTask();
        t.dependsOn.clear();
        LocalTaskContext c = ctxWithTests();
        CHECK(anyHas(validateLocalTask(t, m, c), "émets d'abord une tâche write_tests"));
        c.frozenTestsExist = true;  // des tests figés existent déjà dans le dépôt
        t = implTask();
        t.dependsOn.clear();
        CHECK(validateLocalTask(t, m, c).empty());
    }
    SUBCASE("écrire un test figé, un test caché, hors du dépôt : refusé") {
        LocalTask t = implTask();
        t.write = {"tests/test_parser.cpp", ".claudedesk/acceptance/h.cpp", "../x.cpp", "C:/x.cpp"};
        auto e = validateLocalTask(t, m, ctxWithTests());
        CHECK(anyHas(e, "est figé"));
        CHECK(anyHas(e, "tests cachés"));
        CHECK(anyHas(e, "chemin refusé (absolu ou « .. ») : ../x.cpp"));
        CHECK(anyHas(e, "C:/x.cpp"));
    }
    SUBCASE("write_tests : écrit les tests, agent obligatoire") {
        LocalTask t;
        t.id = "tests_parser";
        t.type = "write_tests";
        t.goal = "Tests";
        t.write = {"tests/test_parser.cpp", ".claudedesk/acceptance/CMakeLists.txt"};
        t.criterion = "compile";
        LocalTaskContext c;
        c.agents = {"01 Tests"};
        CHECK(anyHas(validateLocalTask(t, m, c), "« agent » manquant"));
        t.agent = "01 tests";
        CHECK(validateLocalTask(t, m, c).empty());
        t.agent = "07 Fantôme";
        CHECK(anyHas(validateLocalTask(t, m, c), "agent inconnu"));
    }
    SUBCASE("id réutilisé, type et dépendance inconnus") {
        LocalTask t = implTask();
        t.id = "tests_parser";
        t.type = "magic";
        t.dependsOn = {"nope"};
        auto e = validateLocalTask(t, m, ctxWithTests());
        CHECK(anyHas(e, "déjà utilisé"));
        CHECK(anyHas(e, "type inconnu"));
        CHECK(anyHas(e, "dépendance inconnue"));
    }
}

TEST_CASE("tâches typées : prompt du cerveau et message d'agent") {
    LocalModesSettings std;
    CHECK(localModesBrainRules(std).empty());  // mode standard : prompt inchangé
    std::string r = localModesBrainRules(ultra());
    CHECK(has(r, "ULTRA LOW"));
    CHECK(has(r, "@@TACHE_LOCALE"));
    CHECK(has(r, "write_tests"));
    CHECK(has(r, ".claudedesk/acceptance/"));
    LocalModesSettings slow;
    slow.mode = EconomyMode::Slow;
    CHECK(has(localModesBrainRules(slow), "SLOW"));

    LocalTask t = implTask();
    t.frozen = {"tests/"};
    std::string msg = localTaskAgentMessage(t, ultra());
    CHECK(has(msg, "**Tâche parse** (impl_function)"));
    CHECK(has(msg, "`src/parser.cpp`"));
    CHECK(has(msg, "Tests figés"));
    CHECK(has(msg, "tests/test_parser.cpp vert"));
    t.type = "write_tests";
    msg = localTaskAgentMessage(t, ultra());
    CHECK(has(msg, "CACHÉS"));
    CHECK(has(msg, "PROJECT_DIR"));
    CHECK_FALSE(has(msg, "Tests figés"));

    fs::path dir = fs::temp_directory_path() / ("cd_task_" + util::newUuid().substr(0, 8));
    fs::create_directories(dir / "tests");
    CHECK_FALSE(frozenTestsExist(util::pathToUtf8(dir), {"tests/"}));
    util::writeFileAtomic(dir / "tests" / "t.cpp", "x");
    CHECK(frozenTestsExist(util::pathToUtf8(dir), {"tests/"}));
    CHECK_FALSE(frozenTestsExist("", {"tests/"}));
    std::error_code ec;
    fs::remove_all(dir, ec);
}

TEST_CASE("tâches typées : tests de la tâche (« tests »)") {
    LocalTask t = LocalTask::fromJson(nlohmann::json::parse(
        R"({"id":"fx","type":"impl_module","goal":"g","write":["src/fixed.cpp"],"criterion":"c","tests":"fixed|H0[4-9]"})"));
    CHECK(t.tests == "fixed|H0[4-9]");
    CHECK(t.toJson()["tests"] == "fixed|H0[4-9]");
    CHECK(LocalTask::fromJson(nlohmann::json::parse(R"({"test_filter":"ring"})")).tests == "ring");
    LocalModesSettings m = ultra();
    LocalTask bad = implTask();
    bad.tests = "fixed(";
    CHECK(anyHas(validateLocalTask(bad, m, ctxWithTests()), "expression régulière"));
    CHECK(localModesBrainRules(m).find("\"tests\"") != std::string::npos);
}
