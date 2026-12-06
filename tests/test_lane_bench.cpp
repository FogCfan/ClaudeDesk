// Banc de la voie locale (vrai serveur llama-server, vrai CMake) : seulement si CLAUDEDESK_LANE_BENCH=<modèle de projet>.
// Chaque tâche de module est confiée au modèle local par le vrai assemblage de l'application (LocalRuntime), sans
// relecture Claude (aucun quota consommé). Résultats : <LANE_OUT>/results.jsonl, journal : <LANE_OUT>/local-modes/.
//   LANE_OUT (dossier), LANE_TAG, LANE_REPS (1), LANE_MODULES (ring,fixed,framer,checksum), LANE_ATTEMPTS (3),
//   LANE_CTX (32768), LANE_THINK (8000), LANE_TASKCTX (20000)
#include <doctest/doctest.h>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <thread>

#include "claude/LocalRuntime.h"
#include "util/Paths.h"
#include "util/Strings.h"

using namespace claude;
namespace fs = std::filesystem;

namespace {

std::string envOr(const char* name, const std::string& def) {
    const char* v = std::getenv(name);
    return v && *v ? v : def;
}

LocalTask moduleTask(const std::string& m) {
    LocalTask t;
    t.id = m;
    t.type = "impl_module";
    t.read = {"spec.md", "src/embkit.hpp"};
    t.tests = "_" + m;  // « ring » seul attraperait H10_fixed_to_string
    t.criterion = "test_" + m + " vert (ctest), compilation sans avertissement (-Wall -Wextra, avertissements = erreurs)";
    if (m == "ring") {
        t.goal = "Implémente RingBuffer selon la section 1 de spec.md dans src/ring_buffer.hpp (actuellement une coquille "
                 "qui compile mais ne fait rien) : stockage std::array<T, N>, aucune allocation dynamique.";
        t.write = {"src/ring_buffer.hpp"};
    } else if (m == "fixed") {
        t.type = "impl_module";
        t.goal = "Implémente la classe Fixed (Q16.16) selon la section 2 de spec.md dans src/fixed.cpp (actuellement des "
                 "stubs faux). L'interface src/fixed.hpp est figée par l'architecte : ne la change pas.";
        t.write = {"src/fixed.cpp"};
        t.read.push_back("src/fixed.hpp");
    } else if (m == "framer") {
        t.goal = "Implémente LineFramer selon la section 3 de spec.md : ajoute les membres privés dans src/framer.hpp "
                 "et le code dans src/framer.cpp. Tampon de taille fixe (std::array<char, 256> par exemple) : n'utilise "
                 "PAS RingBuffer, qui est implémenté en parallèle par une autre tâche.";
        t.write = {"src/framer.hpp", "src/framer.cpp"};
    } else {
        t.type = "impl_function";
        t.goal = "Implémente checksum8 selon la section 4 de spec.md dans src/checksum.cpp (actuellement un stub faux).";
        t.write = {"src/checksum.cpp"};
        t.read.push_back("src/checksum.hpp");
    }
    return t;
}

}  // namespace

TEST_CASE("banc de la voie locale (llama-server + CMake réels)" * doctest::skip(std::getenv("CLAUDEDESK_LANE_BENCH") == nullptr)) {
    const fs::path tpl = util::pathFromUtf8(envOr("CLAUDEDESK_LANE_BENCH", ""));
    const fs::path out = util::pathFromUtf8(envOr("LANE_OUT", util::pathToUtf8(tpl.parent_path() / "results")));
    const std::string tag = envOr("LANE_TAG", "run");
    const int reps = std::atoi(envOr("LANE_REPS", "1").c_str());
    const int attempts = std::atoi(envOr("LANE_ATTEMPTS", "3").c_str());
    std::vector<std::string> modules;
    for (auto& m : util::split(envOr("LANE_MODULES", "ring,fixed,framer,checksum"), ','))
        if (!util::trim(m).empty()) modules.push_back(util::trim(m));
    fs::create_directories(out);

    LocalLlmSettings llm;
    llm.thinkingBudget = std::atoi(envOr("LANE_THINK", "8000").c_str());
    llm.maxTaskContextTokens = std::atoi(envOr("LANE_TASKCTX", "20000").c_str());
    VerificationSettings ver;
    ver.checks = {"build_werror", "unit_tests"};
    LocalRuntime rt(llm, ver, "claude", util::pathToUtf8(out));
    rt.lane->contextTokens = std::atoi(envOr("LANE_CTX", "32768").c_str());
    REQUIRE_FALSE(rt.toolsDir.empty());

    for (int rep = 1; rep <= reps; ++rep)
        for (auto& m : modules) {
            fs::path dir = out / (tag + "_" + m + "_" + std::to_string(rep));
            std::error_code ec;
            fs::remove_all(dir, ec);
            fs::copy(tpl, dir, fs::copy_options::recursive, ec);
            REQUIRE_FALSE(ec);
            LaneTask task;
            task.spec = moduleTask(m);
            task.projectDir = util::pathToUtf8(dir);
            task.mode = "bench_" + tag;
            task.maxAttempts = attempts;
            task.reviewer.clear();
            auto t0 = std::chrono::steady_clock::now();
            int64_t now = util::nowUnix();
            rt.lane->submit(m, task, now);
            LaneOutcome o;
            while (!rt.lane->poll(m, o)) {
                rt.tick(util::nowUnix());
                std::this_thread::sleep_for(std::chrono::milliseconds(200));
            }
            double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            nlohmann::json line = {{"tag", tag},
                                   {"module", m},
                                   {"rep", rep},
                                   {"ctx", rt.lane->contextTokens},
                                   {"think", llm.thinkingBudget},
                                   {"success", o.success},
                                   {"serverDown", o.serverDown},
                                   {"attempts", o.attempts},
                                   {"seconds", secs},
                                   {"failure", util::truncateUtf8(o.failure, 1500)},
                                   {"report", o.report.toJson()}};
            std::ofstream(out / "results.jsonl", std::ios::app) << line.dump() << "\n";
            MESSAGE(tag << " " << m << " #" << rep << " : " << (o.success ? "OK" : "ÉCHEC") << " en " << o.attempts
                        << " tentative(s), " << (int)secs << " s");
            CHECK_FALSE(o.serverDown);
        }
}
