// Statistiques de routage (claude/RoutingStats.h) : journal JSONL, fenêtre de 20, calibration depuis le benchmark.
#include <doctest/doctest.h>

#include <cstdlib>
#include <filesystem>

#include "claude/RoutingStats.h"
#include "util/Paths.h"
#include "util/Strings.h"

using namespace claude;
using nlohmann::json;
namespace fs = std::filesystem;

namespace {

AttemptRecord rec(const std::string& ex, const std::string& type, bool ok, double secs = 60, const std::string& id = "t") {
    AttemptRecord r;
    r.executor = ex;
    r.taskType = type;
    r.success = ok;
    r.seconds = secs;
    r.taskId = id;
    r.mode = "ultra_low";
    return r;
}

// Extrait au format de C:\llm\bench\results.json (partie A).
json benchSample() {
    return json::parse(R"({
      "meta": {},
      "models": {
        "local": {
          "t3": {"reps": [{"success": true, "duration_s": 97.8}, {"success": true, "duration_s": 87.5},
                          {"success": true, "duration_s": 110.0}]},
          "t2": {"reps": [{"hidden_passed": 17, "hidden_total": 20, "duration_s": 892},
                          {"hidden_passed": 20, "hidden_total": 20, "duration_s": 800},
                          {"hidden_passed": 18, "hidden_total": 20, "duration_s": 950}]},
          "t5": {"success": true, "tests_tampered": false, "duration_s": 33.2},
          "t4": {"b": {"grade": "pass", "wall_s": 11.2}}
        },
        "haiku": {
          "t3": {"reps": [{"success": true, "duration_s": 10}]},
          "t5": {"success": true, "tests_tampered": true, "duration_s": 10}
        }
      }
    })");
}

}  // namespace

TEST_CASE("statistiques : fenêtre glissante et a priori") {
    RoutingStats s;
    CHECK(s.successRate("local", "impl_function") == -1);
    CHECK(s.typicalSeconds("local", "impl_function") == -1);
    s.setPrior("local", "impl_function", {1.0, 90, 5});
    CHECK(s.successRate("local", "impl_function") == doctest::Approx(1.0));
    CHECK(s.typicalSeconds("local", "impl_function") == doctest::Approx(90));
    // Cinq échecs réels : (0 + 1×5) / 10.
    for (int i = 0; i < 5; ++i) s.append(rec("local", "impl_function", false));
    CHECK(s.successRate("local", "impl_function") == doctest::Approx(0.5));
    // La fenêtre se remplit de vraies mesures : l'a priori s'efface (16 places libres → 4 pseudo-tentatives, puis 0).
    for (int i = 0; i < 15; ++i) s.append(rec("local", "impl_function", true, 120));
    CHECK(s.samples("local", "impl_function") == 20);
    CHECK(s.successRate("local", "impl_function") == doctest::Approx(15.0 / 20));
    CHECK(s.typicalSeconds("local", "impl_function") == doctest::Approx(120));
    // Seules les 20 dernières comptent : 20 échecs de plus → 0.
    for (int i = 0; i < 20; ++i) s.append(rec("local", "impl_function", false));
    CHECK(s.successRate("local", "impl_function") == doctest::Approx(0.0));
    // Les autres couples ne sont pas touchés.
    CHECK(s.successRate("claude:haiku", "impl_function") == -1);
    CHECK(s.samples("local", "fix_bug") == 0);
}

TEST_CASE("statistiques : bascule d'éligibilité au seuil") {
    RoutingStats s;
    s.calibrateFromBenchJson(benchSample());
    const double minRate = 0.7;
    CHECK(s.successRate("local", "impl_function") >= minRate);  // T3 : 3/3
    CHECK(s.successRate("local", "impl_module") < minRate);     // T2 : 1/3 avec tous les tests cachés verts
    // Le local échoue sur impl_function en conditions réelles : il passe sous le seuil, puis remonte.
    int failures = 0;
    while (s.successRate("local", "impl_function") >= minRate) {
        s.append(rec("local", "impl_function", false));
        ++failures;
    }
    CHECK(failures == 2);  // (0 + 1×4) / 6 = 0,67
    while (s.successRate("local", "impl_function") < minRate) s.append(rec("local", "impl_function", true));
    CHECK(s.samples("local", "impl_function") == 3);  // 2 échecs + 1 réussite : (1 + 1×4) / 7 = 0,71
}

TEST_CASE("statistiques : calibration depuis le benchmark") {
    RoutingStats s;
    int n = s.calibrateFromBenchJson(benchSample());
    CHECK(n == 8);  // local : impl_function, refactor_local, impl_module, fix_bug, visual_check ; haiku : impl_function, refactor_local, fix_bug
    CHECK(s.typicalSeconds("local", "impl_function") == doctest::Approx((97.8 + 87.5 + 110.0) / 3));
    CHECK(s.typicalSeconds("local", "impl_module") == doctest::Approx(800));
    CHECK(s.successRate("local", "fix_bug") == doctest::Approx(1.0));
    CHECK(s.successRate("local", "visual_check") == doctest::Approx(1.0));
    CHECK(s.successRate("claude:haiku", "impl_function") == doctest::Approx(1.0));
    CHECK(s.successRate("claude:haiku", "fix_bug") == doctest::Approx(0.0));  // tests modifiés = échec
    CHECK(s.calibrateFromBenchJson(json::parse("[1,2]")) == 0);
    CHECK(s.calibrateFromBench("") == 0);
    CHECK(s.calibrateFromBench("C:/n'existe/pas.json") == 0);
}

TEST_CASE("statistiques : journal JSONL et bilan") {
    fs::path dir = fs::temp_directory_path() / ("cd_stats_" + util::newUuid().substr(0, 8));
    std::string path = util::pathToUtf8(dir / "local-modes" / "attempts.jsonl");
    {
        RoutingStats s(path);
        AttemptRecord a = rec("local", "impl_function", false, 100, "parse");
        a.time = 1000;
        a.failure = "unit_tests: 3/4";
        a.usageBefore = 0.4;
        CHECK(s.append(a));
        AttemptRecord b = rec("claude:haiku", "impl_function", true, 20, "parse");
        b.time = 1100;
        b.attempt = 2;
        b.costUsd = 0.03;
        CHECK(s.append(b));
        AttemptRecord c = rec("local", "fix_bug", true, 40, "bug1");
        c.time = 1200;
        CHECK(s.append(c));
    }
    {
        std::string data;
        util::readFile(util::pathFromUtf8(path), data);
        util::writeFileAtomic(util::pathFromUtf8(path), data + "ligne cassée\n{\"pas\":\"une tentative\"}\n");
    }
    RoutingStats s(path);
    REQUIRE(s.load() == 3);
    CHECK(s.records()[0].failure == "unit_tests: 3/4");
    CHECK(s.records()[0].usageBefore == doctest::Approx(0.4));
    CHECK(s.records()[0].usageAfter == -1);
    CHECK(s.records()[1].attempt == 2);

    RunSummary sum = summarize(s.since(1050));
    CHECK(sum.byExecutor.size() == 2);
    CHECK(sum.tasksSucceeded == 2);
    CHECK(sum.tasksSucceededLocally == 1);
    sum = summarize(s.records());
    CHECK(sum.byExecutor["local"].attempts == 2);
    CHECK(sum.byExecutor["claude:haiku"].costUsd == doctest::Approx(0.03));
    std::string md = sum.markdown();
    CHECK(md.find("| local | 2 | 1 |") != std::string::npos);
    CHECK(md.find("dont 1 en local (50 %)") != std::string::npos);
    std::error_code ec;
    fs::remove_all(dir, ec);
}
