// Vérification déterministe des modes locaux (claude/Verifier.h) : empreintes, chemins figés, analyse des sorties
// de cmake/ctest, enchaînement des étapes avec un faux exécutant de commandes, et un vrai build si CMake est là.
#include <doctest/doctest.h>

#include <cstdlib>
#include <filesystem>
#include <functional>
#include <map>

#include "claude/Designer.h"
#include "claude/Verifier.h"
#include "util/Paths.h"

using namespace claude;
namespace fs = std::filesystem;

namespace {

struct TempDir {
    fs::path path;
    TempDir() {
        path = fs::temp_directory_path() / ("cd_verif_" + std::to_string(std::rand()) + std::to_string(std::rand()));
        fs::create_directories(path);
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
    std::string str() const { return util::pathToUtf8(path); }
    void write(const std::string& rel, const std::string& content) const {
        fs::path p = path / util::pathFromUtf8(rel);
        fs::create_directories(p.parent_path());
        util::writeFileAtomic(p, content);
    }
};

// Faux exécutant : `answer` reçoit la commande (« cmake --build … ») et renvoie le résultat.
class FakeRunner : public CommandRunner {
public:
    std::function<CommandResult(const std::string&)> answer;
    std::vector<std::string> commands;
    int start(const std::string& exe, const std::vector<std::string>& args, const std::string&, int) override {
        std::string c = exe;
        for (auto& a : args) c += " " + a;
        commands.push_back(c);
        pending_[next_] = c;
        return next_++;
    }
    bool poll(int id, CommandResult& out) override {
        auto it = pending_.find(id);
        if (it == pending_.end()) return false;
        out = answer ? answer(it->second) : CommandResult{0, "", "", 0};
        pending_.erase(it);
        return true;
    }
    void cancel(int) override {}

private:
    std::map<int, std::string> pending_;
    int next_ = 1;
};

CommandResult ok(const std::string& out = "") { return {0, out, "", 0}; }
CommandResult fail(const std::string& out, int code = 1) { return {code, out, "", 0}; }

bool has(const std::string& s, const std::string& what) { return s.find(what) != std::string::npos; }

VerifyResult runAll(Verifier& v) {
    for (int i = 0; i < 100 && !v.done(); ++i) v.tick();
    REQUIRE(v.done());
    return v.result();
}

const char* kCtestOk = "Test project X\n    Start 1: a\n1/2 Test #1: a ....   Passed\n100% tests passed, 0 tests failed out of 2\n";
const char* kCtestFail =
    "1/3 Test #1: FixedTest.Mul ....***Failed\n"
    "tests/test_a.cpp:12: Failure\nExpected equality of these values:\n  r\n    Which is: 4\n"
    "67% tests passed, 1 tests failed out of 3\n\nThe following tests FAILED:\n\t  1 - FixedTest.Mul (Failed)\n";

}  // namespace

TEST_CASE("vérification : SHA-256") {
    CHECK(sha256Hex("") == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    CHECK(sha256Hex("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK(sha256Hex("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq") ==
          "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    CHECK(sha256Hex(std::string(1000, 'a')) == "41edece42d63e8d9bf515a9ba6932e1c20cbc9f5a5d134645adb5db1b9737ea3");
}

TEST_CASE("vérification : chemins figés") {
    CHECK(isUnderFrozen("tests/test_a.cpp", {"tests/"}));
    CHECK(isUnderFrozen("tests\\sub\\b.cpp", {"tests/"}));
    CHECK(isUnderFrozen("./tests/x", {"tests"}));
    CHECK(isUnderFrozen("CMakeLists.txt", {"tests/", "CMakeLists.txt"}));
    CHECK_FALSE(isUnderFrozen("tests_old/a.cpp", {"tests/"}));
    CHECK_FALSE(isUnderFrozen("testsuite.cpp", {"tests"}));
    CHECK_FALSE(isUnderFrozen("src/a.cpp", {"tests/"}));

    TempDir d;
    d.write("tests/test_a.cpp", "TEST(a)");
    d.write("tests/data/in.txt", "1 2 3");
    d.write("src/a.cpp", "int a;");
    auto before = hashFrozen(d.str(), {"tests/", "absent/"});
    CHECK(before.size() == 2);
    CHECK(before.count("tests/test_a.cpp"));
    CHECK(before.count("tests/data/in.txt"));
    CHECK(frozenDiff(before, hashFrozen(d.str(), {"tests/"})).empty());
    d.write("src/a.cpp", "int b;");  // hors des chemins figés
    CHECK(frozenDiff(before, hashFrozen(d.str(), {"tests/"})).empty());
    d.write("tests/test_a.cpp", "TEST(a) // affaibli");
    d.write("tests/test_new.cpp", "x");
    fs::remove(d.path / "tests/data/in.txt");
    auto diff = frozenDiff(before, hashFrozen(d.str(), {"tests/"}));
    CHECK(diff == std::vector<std::string>{"D tests/data/in.txt", "M tests/test_a.cpp", "A tests/test_new.cpp"});
}

TEST_CASE("vérification : analyse des sorties") {
    CtestSummary s = parseCtest(kCtestFail);
    CHECK(s.parsed);
    CHECK(s.total == 3);
    CHECK(s.passed == 2);
    CHECK(s.failed == std::vector<std::string>{"FixedTest.Mul"});
    s = parseCtest(kCtestOk);
    CHECK(s.passed == 2);
    CHECK(s.failed.empty());
    s = parseCtest("No tests were found!!!");
    CHECK(s.parsed);
    CHECK(s.total == 0);
    CHECK_FALSE(parseCtest("bla").parsed);

    std::string build =
        "[1/3] Building CXX object x.o\nFAILED: x.o\n/p/src/a.cpp:3:5: error: 'q' was not declared in this scope\n"
        "/p/src/a.cpp:3:5: error: 'q' was not declared in this scope\n"
        "/p/src/b.cpp:9: warning: unused [-Wunused]\n"
        "ld.exe: a.o: undefined reference to `f()'\ncollect2.exe: error: ld returned 1 exit status\n";
    auto errs = compilerErrors(build);
    REQUIRE(errs.size() == 3);  // doublon retiré, avertissement simple ignoré
    CHECK(has(errs[0], "'q' was not declared"));
    CHECK(has(errs[1], "undefined reference"));
    CHECK(compilerErrors(build, 1).size() == 1);
    auto lines = testFailureLines(kCtestFail);
    CHECK(has(lines.front(), "Failure"));
}

TEST_CASE("vérification : enchaînement complet réussi") {
    TempDir d;
    d.write("tests/t.cpp", "x");
    d.write(".claudedesk/acceptance/CMakeLists.txt", "# caché");
    VerifyRequest req;
    req.projectDir = d.str();
    req.frozenPaths = {"tests/"};
    req.frozenBefore = hashFrozen(d.str(), req.frozenPaths);
    req.hiddenTestsDir = ".claudedesk/acceptance/";
    FakeRunner run;
    run.answer = [](const std::string& c) {
        if (has(c, "ctest")) return ok(kCtestOk);
        return ok();
    };
    Verifier v(run, req);
    VerifyResult r = runAll(v);
    CHECK(r.success());
    CHECK(r.unitPassed == 2);
    CHECK(r.hiddenPassed == 2);
    REQUIRE(run.commands.size() == 6);  // configure, build, ctest, configure caché, build caché, ctest caché
    CHECK(has(run.commands[0], "-DCMAKE_COMPILE_WARNING_AS_ERROR=ON"));
    CHECK(has(run.commands[0], "-G Ninja"));
    CHECK(has(run.commands[3], "-DPROJECT_DIR=" + d.str()));
    CHECK(has(run.commands[4], "-k 0"));
    CHECK(has(r.summary, "Vérification : OK"));
    CHECK(r.failingChecks().empty());
}

TEST_CASE("vérification : test figé modifié = rejet immédiat") {
    TempDir d;
    d.write("tests/t.cpp", "EXPECT_EQ(f(), 4);");
    VerifyRequest req;
    req.projectDir = d.str();
    req.frozenPaths = {"tests/"};
    req.frozenBefore = hashFrozen(d.str(), req.frozenPaths);
    d.write("tests/t.cpp", "// EXPECT_EQ(f(), 4);");  // le worker « corrige » le test
    FakeRunner run;
    Verifier v(run, req);
    VerifyResult r = runAll(v);
    CHECK_FALSE(r.success());
    CHECK(run.commands.empty());  // aucune commande lancée
    CHECK(r.frozenChanged == std::vector<std::string>{"M tests/t.cpp"});
    CHECK(has(r.summary, "REJET"));
    CHECK(r.failingChecks().front().rfind("frozen_paths", 0) == 0);
}

TEST_CASE("vérification : compilation en échec, résumé compact") {
    TempDir d;
    VerifyRequest req;
    req.projectDir = d.str();
    FakeRunner run;
    run.answer = [&](const std::string& c) {
        if (has(c, "--build"))
            return fail("FAILED: a.o\n" + d.str() + "/src/a.cpp:3:5: error: 'q' was not declared in this scope\n");
        return ok();
    };
    Verifier v(run, req);
    VerifyResult r = runAll(v);
    CHECK_FALSE(r.success());
    CHECK(run.commands.size() == 2);  // pas de tests après un build en échec
    CHECK(has(r.summary, "src/a.cpp:3:5: error"));
    CHECK_FALSE(has(r.summary, d.str()));  // chemins raccourcis
    CHECK(r.failingChecks() == std::vector<std::string>{"build_werror: 1 erreur"});
}

TEST_CASE("vérification : tests unitaires en échec, puis tests cachés") {
    TempDir d;
    d.write(".claudedesk/acceptance/CMakeLists.txt", "# caché");
    VerifyRequest req;
    req.projectDir = d.str();
    req.hiddenTestsDir = ".claudedesk/acceptance/";
    SUBCASE("unitaires en échec : pas de tests cachés") {
        FakeRunner run;
        run.answer = [](const std::string& c) { return has(c, "ctest") ? fail(kCtestFail, 8) : ok(); };
        Verifier v(run, req);
        VerifyResult r = runAll(v);
        CHECK_FALSE(r.success());
        CHECK(run.commands.size() == 3);
        CHECK(r.unitPassed == 2);
        CHECK(r.unitTotal == 3);
        CHECK(has(r.summary, "en échec : FixedTest.Mul"));
        CHECK(has(r.summary, "Which is: 4"));
    }
    SUBCASE("cachés en échec : seulement les noms") {
        FakeRunner run;
        run.answer = [&](const std::string& c) {
            if (has(c, "ctest") && has(c, "hidden"))
                return fail("1/3 Test #1: H11 ***Failed\nsecret_assertion_detail\n67% tests passed, 1 tests failed out of 3\n"
                            "The following tests FAILED:\n\t  1 - H11 (Failed)\n",
                            8);
            if (has(c, "ctest")) return ok(kCtestOk);
            return ok();
        };
        Verifier v(run, req);
        VerifyResult r = runAll(v);
        CHECK_FALSE(r.success());
        CHECK(r.hiddenPassed == 2);
        CHECK(r.hiddenTotal == 3);
        CHECK(has(r.summary, "H11"));
        CHECK_FALSE(has(r.summary, "secret_assertion_detail"));
    }
    SUBCASE("tentative du worker : pas de tests cachés") {
        req.runHidden = false;
        FakeRunner run;
        run.answer = [](const std::string& c) { return has(c, "ctest") ? ok(kCtestOk) : ok(); };
        Verifier v(run, req);
        VerifyResult r = runAll(v);
        CHECK(r.success());
        CHECK(run.commands.size() == 3);
    }
}

TEST_CASE("vérification : sanitizers indisponibles = ignorés et signalés") {
    TempDir d;
    VerifyRequest req;
    req.projectDir = d.str();
    req.sanitizers = true;
    FakeRunner run;
    run.answer = [](const std::string& c) {
        if (has(c, "-fsanitize") && has(c, "probe.cpp")) return fail("clang++: error: unsupported option '-fsanitize=address'");
        return has(c, "ctest") ? ok(kCtestOk) : ok();
    };
    Verifier v(run, req);
    VerifyResult r = runAll(v);
    CHECK(r.success());
    bool flagged = false;
    for (auto& c : r.checks)
        if (c.name == "sanitizers") flagged = c.status == CheckStatus::Skipped && has(c.detail, "ignoré");
    CHECK(flagged);
    CHECK(has(r.summary, "sanitizers : skipped"));
}

// Vrai build (CMake + Ninja + compilateur dans le PATH) : seulement si CLAUDEDESK_REAL_BUILD=1, car lent.
TEST_CASE("vérification : vrai projet CMake" * doctest::skip(std::getenv("CLAUDEDESK_REAL_BUILD") == nullptr)) {
    TempDir d;
    d.write("CMakeLists.txt",
            "cmake_minimum_required(VERSION 3.20)\nproject(p CXX)\nenable_testing()\nadd_library(lib src/lib.cpp)\n"
            "add_executable(t tests/t.cpp)\ntarget_link_libraries(t lib)\nadd_test(NAME t COMMAND t)\n");
    d.write("src/lib.cpp", "int twice(int x) { return 2 * x; }\n");
    d.write("tests/t.cpp", "int twice(int);\nint main() { return twice(2) == 4 ? 0 : 1; }\n");
    VerifyRequest req;
    req.projectDir = d.str();
    req.frozenPaths = {"tests/"};
    req.frozenBefore = hashFrozen(d.str(), req.frozenPaths);
    ProcessRunner run;
    {
        Verifier v(run, req);
        while (!v.done()) v.tick();
        CHECK(v.result().success());
        CHECK(v.result().unitPassed == 1);
    }
    d.write("src/lib.cpp", "int twice(int x) { int unused; return 2 * x; }\n");  // avertissement → erreur
    {
        Verifier v(run, req);
        while (!v.done()) v.tick();
        CHECK_FALSE(v.result().success());
        MESSAGE(v.result().summary);
    }
}

// Gabarit d'acceptation du Designer (modes d'économie) compilé pour de vrai contre les sources d'un projet.
TEST_CASE("vérification : tests cachés du gabarit Designer" * doctest::skip(std::getenv("CLAUDEDESK_REAL_BUILD") == nullptr)) {
    TempDir d;
    ProjectDesign design = demoDesign(ProjectKind::Software);
    design.economyMode = "ultra_low";
    for (auto& f : scaffoldFiles(design, false, false, false)) d.write(f.path, f.content);
    d.write("CMakeLists.txt",
            "cmake_minimum_required(VERSION 3.20)\nproject(p CXX)\nenable_testing()\nadd_library(lib src/lib.cpp)\n"
            "add_executable(app src/main.cpp)\ntarget_link_libraries(app lib)\n"
            "add_executable(t tests/t.cpp)\ntarget_link_libraries(t lib)\nadd_test(NAME t COMMAND t)\n");
    d.write("tests/t.cpp", "int twice(int);\nint main() { return twice(2) == 4 ? 0 : 1; }\n");
    d.write("src/lib.h", "int twice(int x);\n");
    d.write("src/lib.cpp", "#include \"lib.h\"\nint twice(int x) { return 2 * x; }\n");
    d.write("src/main.cpp", "#include \"lib.h\"\nint main() { return twice(0); }\n");  // exclu des tests cachés
    d.write(".claudedesk/acceptance/acc_twice.cpp", "#include \"lib.h\"\nint main() { return twice(21) == 42 ? 0 : 1; }\n");
    d.write(".claudedesk/acceptance/acc_neg.cpp", "#include \"lib.h\"\nint main() { return twice(-3) == -6 ? 0 : 1; }\n");
    VerifyRequest req;
    req.projectDir = d.str();
    req.frozenPaths = {"tests/"};
    req.frozenBefore = hashFrozen(d.str(), req.frozenPaths);
    req.hiddenTestsDir = ".claudedesk/acceptance/";
    req.runHidden = true;
    ProcessRunner run;
    {
        Verifier v(run, req);
        while (!v.done()) v.tick();
        MESSAGE(v.result().summary);
        CHECK(v.result().success());
        CHECK(v.result().hiddenTotal == 2);
        CHECK(v.result().hiddenPassed == 2);
    }
    d.write("src/lib.cpp", "#include \"lib.h\"\nint twice(int x) { return x < 0 ? x : 2 * x; }\n");
    {
        Verifier v(run, req);
        while (!v.done()) v.tick();
        CHECK_FALSE(v.result().success());
        CHECK(v.result().hiddenPassed == 1);
        CHECK(v.result().summary.find("acc_neg") != std::string::npos);
        CHECK(v.result().summary.find("twice(-3)") == std::string::npos);  // le contenu du test ne fuit pas
    }
}

TEST_CASE("vérification : tests de la tâche seulement (ctest -R)") {
    TempDir d;
    d.write(".claudedesk/acceptance/CMakeLists.txt", "# caché");
    VerifyRequest req;
    req.projectDir = d.str();
    req.hiddenTestsDir = ".claudedesk/acceptance/";
    req.unitFilter = req.hiddenFilter = "fixed";
    FakeRunner run;
    run.answer = [](const std::string& c) {
        if (has(c, "ctest")) return ok(kCtestOk);
        return ok();
    };
    Verifier v(run, req);
    VerifyResult r = runAll(v);
    CHECK(r.success());
    REQUIRE(run.commands.size() == 6);
    CHECK(has(run.commands[2], "-R fixed"));
    CHECK(has(run.commands[5], "-R fixed"));
    // Filtre qui ne trouve rien : échec explicite (pas de faux succès).
    VerifyRequest req2 = req;
    req2.hiddenTestsDir.clear();
    FakeRunner run2;
    run2.answer = [](const std::string& c) {
        if (has(c, "ctest")) return ok("Test project X\nNo tests were found!!!\n");
        return ok();
    };
    Verifier v2(run2, req2);
    VerifyResult r2 = runAll(v2);
    CHECK_FALSE(r2.success());
    CHECK(has(r2.summary, "aucun test"));
}
