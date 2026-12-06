#pragma once
// Voie locale (docs/local-modes/01-plan.md, lots B7, B9, B10) : cycle de vie d'une tâche typée confiée au modèle local.
//
//   file GPU (LocalScheduler) → serveur prêt (LocalServer) → tentative (LocalWorker, vérification sans tests cachés)
//     → tests cachés (Verifier) → relecture Claude (Reviewer) → réussite
//   un échec à n'importe quelle étape = tentative échouée ; son résumé nourrit la tentative suivante ;
//   après `maxAttempts`, la tâche sort de la voie locale (l'orchestrateur décide : routage habituel ou escalade).
// Les chemins figés sont hachés à l'entrée dans la voie : une modification, quelle que soit la tentative, est un rejet.
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "claude/LocalScheduler.h"
#include "claude/LocalTask.h"
#include "claude/LocalWorker.h"
#include "claude/Reviewer.h"
#include "claude/RoutingStats.h"

namespace claude {

struct LaneTask {
    LocalTask spec;
    std::string projectDir;
    std::string mode;              // slow | ultra_low (journal)
    int maxAttempts = 2;
    int attemptOffset = 0;         // tentatives déjà faites sur cette tâche (rang dans le journal)
    std::string reviewer = "haiku";  // vide = pas de relecture
    std::string previousFailure;   // échec d'une étape précédente
    std::map<std::string, std::string> frozenBefore;  // empreintes des chemins figés à prendre pour référence (vide = à l'entrée)
};

struct LaneOutcome {
    bool success = false;
    bool serverDown = false;       // la voie locale n'a pas pu travailler (serveur indisponible)
    int attempts = 0;
    std::string failure;           // résumé du dernier échec (pour l'étape suivante)
    TaskReport report;             // compte rendu compact pour le cerveau
    std::vector<FileChange> changes;
    double seconds = 0;
    double reviewCostUsd = 0;
    std::string reviewNote;        // relecture non faite / sans verdict : signalé, la tentative n'est pas rejetée
};

struct LaneDeps {
    HttpTransport* http = nullptr;
    CommandRunner* runner = nullptr;
    ClaudeCaller* reviewer = nullptr;
    LocalScheduler* scheduler = nullptr;
    LocalServer* server = nullptr;
    RoutingStats* stats = nullptr;            // facultatif
    std::function<double()> usage;            // fenêtre de 5 h (0..1, < 0 inconnu), facultatif
};

class LocalLane {
public:
    LocalLane(LaneDeps deps, LocalLlmSettings llm, VerificationSettings verification);
    ~LocalLane();

    // Modèle de vérification (outils cmake/ctest/clang, générateur) ; les chemins viennent de la tâche.
    VerifyRequest verifyTemplate;
    int workerMaxTurns = 30;
    int contextTokens = 32768;

    void submit(const std::string& id, LaneTask task, int64_t now);
    // Vérification seule (après une tentative d'un agent Claude) : chemins figés depuis `task.frozenBefore`, build,
    // tests, tests cachés. Pas de GPU, pas de relecture, pas d'entrée au journal (l'orchestrateur la consigne).
    void submitVerify(const std::string& id, LaneTask task, int64_t now);
    void tick(int64_t now);
    // Tâche terminée : son issue (une seule fois).
    bool poll(const std::string& id, LaneOutcome& out);
    void cancel(const std::string& id);
    bool has(const std::string& id) const { return jobs_.count(id) > 0; }
    std::string status(const std::string& id) const;  // « en file (2e) », « tentative 1/2 : écrit src/a.cpp »…
    int active() const { return (int)jobs_.size(); }
    const LocalScheduler& scheduler() const { return *d_.scheduler; }
    const LocalServer& server() const { return *d_.server; }
    RoutingStats* stats() const { return d_.stats; }
    const LocalLlmSettings& llm() const { return llm_; }

private:
    enum class Phase { Queued, Working, Hidden, Review, Done };
    struct Job {
        LaneTask task;
        Phase phase = Phase::Queued;
        std::map<std::string, std::string> frozenBefore;
        std::vector<std::pair<std::string, std::string>> originals;  // fichiers à écrire, avant la voie
        std::unique_ptr<LocalWorker> worker;
        std::unique_ptr<Verifier> verifier;
        int reviewCall = 0;
        int attempt = 0;                // tentatives commencées
        int serverErrors = 0;           // pannes du serveur pendant une tentative
        int64_t start = 0, attemptStart = 0;
        double usageBefore = -1;
        LocalAttemptResult last;
        LaneOutcome out;
        bool reported = false;
        bool verifyOnly = false;
    };
    void startVerification(Job& j);
    void startAttempt(Job& j, const std::string& id, int64_t now);
    void attemptFailed(Job& j, const std::string& id, const std::string& summary, int64_t now);
    void attemptSucceeded(Job& j, int64_t now);
    void record(const Job& j, bool success, int64_t now, const std::string& failure);
    void finish(Job& j, bool success, int64_t now);
    std::vector<FileChange> currentChanges(const Job& j) const;

    LaneDeps d_;
    LocalLlmSettings llm_;
    VerificationSettings verification_;
    std::map<std::string, Job> jobs_;
};

// --- Mode slow : la tâche part-elle en local ? (B9) ----------------------------------------------------------------
struct SlowInputs {
    double localRate = -1;         // RoutingStats::successRate("local", type)
    double localSeconds = -1;      // durée locale estimée d'une tentative
    double queueWaitSeconds = 0;   // file GPU
    double cloudSeconds = -1;      // durée mesurée des tâches d'agents (référence de max_slowdown)
    int packetTokens = 0;          // paquet de contexte de la tâche
    bool criticalPath = false;     // d'autres tâches attendent celle-ci
    bool serverDown = false;
};
struct SlowDecision {
    bool local = false;
    std::string reason;            // pourquoi (journal, bilan)
};
SlowDecision slowEligibility(const LocalTask& t, const SlowSettings& s, const LocalLlmSettings& llm, const SlowInputs& in);

}  // namespace claude
