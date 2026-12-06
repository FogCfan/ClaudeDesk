#pragma once
// Assemblage de la voie locale pour l'application (docs/local-modes/01-plan.md) : client HTTP 127.0.0.1, serveur
// llama-server (santé, script de démarrage détaché), file GPU, exécutant de commandes (vérification), relecteur
// Claude (OneShot), statistiques (journal JSONL calibré par le benchmark) et la voie elle-même.
#include <memory>
#include <string>

#include "claude/LocalLane.h"

namespace claude {

// Dossier qui contient cmake ET ninja (PATH, puis emplacements habituels : MSYS2 UCRT64, Homebrew), "" sinon.
std::string findBuildToolsDir();

struct LocalRuntime {
    LocalRuntime(const LocalLlmSettings& llm, const VerificationSettings& verification, const std::string& claudeExe,
                 const std::string& dataDir);
    ~LocalRuntime();

    void tick(int64_t now) { lane->tick(now); }
    bool idle() const { return lane->active() == 0; }

    LocalLlmSettings llm;
    VerificationSettings verification;
    std::string toolsDir;  // cmake / ninja / compilateur (ajouté en tête du PATH des vérifications)

    std::unique_ptr<ThreadHttpTransport> http;
    std::unique_ptr<ProcessRunner> runner;
    std::unique_ptr<OneShotCaller> reviewer;
    std::unique_ptr<LocalScheduler> scheduler;
    std::unique_ptr<LocalServer> server;
    std::unique_ptr<RoutingStats> stats;
    std::unique_ptr<LocalLane> lane;
    int calibrated = 0;  // couples (exécutant, type) calibrés par le benchmark
};

}  // namespace claude
