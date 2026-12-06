#pragma once
// Statistiques de routage des modes d'économie (docs/local-modes/01-plan.md, lot B11).
//
// Chaque tentative (locale ou Claude) est ajoutée à un journal JSONL (<data>/local-modes/attempts.jsonl). Les taux de
// réussite par (exécutant, type de tâche) portent sur les 20 dernières tentatives ; tant qu'il y en a moins, des
// pseudo-tentatives tirées du benchmark de la partie A (C:\llm\bench\results.json) complètent la fenêtre.
#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

namespace claude {

struct AttemptRecord {
    int64_t time = 0;          // fin de la tentative (secondes Unix)
    std::string mode;          // slow | ultra_low
    std::string taskId, taskType;
    std::string executor;      // « local » ou « claude:haiku »…
    int attempt = 1;           // rang de la tentative pour cette tâche (toutes escalades confondues)
    bool success = false;
    double seconds = 0;
    int64_t inTokens = 0, outTokens = 0;
    double costUsd = 0;        // estimation (équivalent API) ; 0 pour le local
    double usageBefore = -1, usageAfter = -1;  // fenêtre de 5 h (0..1), -1 = inconnu
    std::string failure;       // motif court si échec

    nlohmann::json toJson() const;
    static AttemptRecord fromJson(const nlohmann::json& j);
};

struct StatsPrior {
    double successRate = -1;  // -1 = inconnu
    double seconds = -1;      // durée typique d'une tentative réussie
    int weight = 5;           // nombre de pseudo-tentatives
};

// Bilan d'un run (ou de toute liste de tentatives).
struct RunSummary {
    struct Row {
        int attempts = 0, successes = 0;
        double seconds = 0, costUsd = 0;
    };
    std::map<std::string, Row> byExecutor;
    int tasksSucceeded = 0, tasksSucceededLocally = 0;  // par tâche (dernière tentative réussie)
    double localShare() const { return tasksSucceeded ? (double)tasksSucceededLocally / tasksSucceeded : 0; }
    std::string markdown() const;
};
RunSummary summarize(const std::vector<AttemptRecord>& records);

class RoutingStats {
public:
    static constexpr int kWindow = 20;

    explicit RoutingStats(std::string journalPath = {});  // vide = en mémoire seulement (tests)
    // Relit le journal (lignes illisibles ignorées). Renvoie le nombre de tentatives lues.
    int load();
    // Ajoute une tentative (mémoire + journal). false si l'écriture du journal a échoué.
    bool append(const AttemptRecord& r);
    const std::vector<AttemptRecord>& records() const { return records_; }

    void setPrior(const std::string& executor, const std::string& type, const StatsPrior& p);
    // Calibration depuis le benchmark de la partie A. Renvoie le nombre de couples (exécutant, type) calibrés.
    int calibrateFromBench(const std::string& resultsJsonPath);
    int calibrateFromBenchJson(const nlohmann::json& bench);

    // Taux de réussite (0..1), -1 si ni mesure ni a priori.
    double successRate(const std::string& executor, const std::string& type) const;
    int samples(const std::string& executor, const std::string& type) const;  // tentatives réelles dans la fenêtre
    // Durée typique d'une tentative réussie (moyenne des réussites de la fenêtre, sinon a priori), -1 si inconnue.
    double typicalSeconds(const std::string& executor, const std::string& type) const;

    // Tentatives depuis `since` (secondes Unix) : bilan de fin de run.
    std::vector<AttemptRecord> since(int64_t t) const;

private:
    std::vector<const AttemptRecord*> window(const std::string& executor, const std::string& type) const;
    std::string path_;
    std::vector<AttemptRecord> records_;
    std::map<std::pair<std::string, std::string>, StatsPrior> priors_;
};

}  // namespace claude
