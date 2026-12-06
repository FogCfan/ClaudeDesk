#pragma once
// Worker local léger des modes d'économie (docs/local-modes/01-plan.md, lot B5).
//
// Pas de Claude Code : son prompt système occuperait une grande partie des 32–64K jetons du modèle local. Une boucle
// minimale parle à llama-server (/v1/chat/completions, appels d'outils au format OpenAI) avec quatre outils :
//   read_file / list_dir  — limités au périmètre de la tâche (jamais les tests cachés ni .claudedesk/) ;
//   write_file            — fichiers assignés seulement, refusé sur les chemins figés ;
//   run_checks            — la vérification de B6 (sans les tests cachés), résultat résumé.
// Aucune commande arbitraire. Le moteur avance pas à pas (tick) : requêtes HTTP et builds sont asynchrones.
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "claude/LocalHttp.h"
#include "claude/Verifier.h"

namespace claude {

// Une tâche confiée à un exécutant de la voie locale (aussi utilisée pour les escalades vers Claude).
struct LocalTaskSpec {
    std::string id;
    std::string type;                   // impl_function, fix_bug… (statistiques)
    std::string goal;                   // ce qu'il faut faire, critère de fin compris
    std::string interfaceText;          // interface / contrat écrit par Claude (peut être vide)
    std::string projectDir;             // racine du dépôt (UTF-8)
    std::vector<std::string> writable;  // fichiers que l'exécutant peut écrire (relatifs)
    std::vector<std::string> readable;  // fichiers ou dossiers lisibles en plus (contexte : voisins, tests figés…)
    std::vector<std::string> frozen;    // chemins figés : jamais écrits
    std::string hiddenDir;              // tests cachés : ni lus ni listés
    std::string testFilter;             // regex ctest des tests de la tâche (vide = tous)
    std::string previousFailure;        // résumé de l'échec de la tentative précédente (vide = première)
};

struct LocalWorkerConfig {
    std::string baseUrl = "http://127.0.0.1:8080";
    std::string model = "qwen3.8-27b";
    int contextTokens = 32768;           // fenêtre du serveur (n_ctx de /props)
    int maxTaskContextTokens = 20000;    // paquet de contexte initial
    int thinkingBudget = 8000;           // plafond de réflexion par requête
    int maxTurns = 30;                   // requêtes au modèle par tentative
    int maxChecks = 5;                   // run_checks par tentative
    int requestTimeoutSeconds = 900;
    VerifyRequest verify;                // modèle de vérification (outils, générateur, chemins figés…)
};

struct LocalAttemptResult {
    bool success = false;                 // dernière vérification verte, après la dernière écriture
    std::string failure;                  // pourquoi ce n'est pas un succès
    bool serverError = false;             // le serveur local a fait défaut (pas la faute du modèle)
    std::vector<std::string> filesChanged;
    std::string diffStat;                 // « +142 -18 »
    bool checked = false;                 // au moins une vérification
    VerifyResult lastCheck;
    std::string modelSummary;             // dernier message du modèle (≤ 150 mots)
    int turns = 0, checks = 0;
    int64_t promptTokens = 0, completionTokens = 0;  // cumulés sur la tentative
    double seconds = 0;
};

// Prompt système du worker (court : chaque jeton compte dans 32K).
std::string localWorkerSystemPrompt();
// Paquet de contexte de la tâche : but, interface, fichiers à écrire (contenu), fichiers de contexte tant que le
// budget le permet (estimation : 1 jeton ≈ 3,5 octets), le reste seulement listé.
std::string buildTaskPacket(const LocalTaskSpec& spec, int maxTokens);
int estimateTokens(const std::string& text);
// Définition JSON des quatre outils (format OpenAI).
nlohmann::json localWorkerTools();
// « +a -b » entre deux versions d'un fichier (lignes ajoutées / supprimées).
void lineDiff(const std::string& before, const std::string& after, int& added, int& removed);
// Coupe un texte à `maxWords` mots.
std::string limitWords(const std::string& text, size_t maxWords);

class LocalWorker {
public:
    LocalWorker(HttpTransport& http, CommandRunner& runner, LocalWorkerConfig cfg, LocalTaskSpec spec);
    ~LocalWorker();
    void start(int64_t nowSeconds);
    void tick(int64_t nowSeconds);
    void cancel();
    bool done() const { return done_; }
    const LocalAttemptResult& result() const { return result_; }
    const std::string& activity() const { return activity_; }  // « écrit src/a.cpp », « vérifie »…

    // Exécution directe d'un outil (tests) : renvoie le texte rendu au modèle.
    std::string runTool(const std::string& name, const nlohmann::json& args);

private:
    void sendRequest();
    void onResponse(const HttpResponse& r);
    void startChecks();
    void finishChecks();
    void finish(bool success, const std::string& failure);
    void compactHistory();
    bool canRead(const std::string& rel, std::string& why) const;
    bool canWrite(const std::string& rel, std::string& why) const;
    std::string absPath(const std::string& rel) const;

    HttpTransport& http_;
    CommandRunner& runner_;
    LocalWorkerConfig cfg_;
    LocalTaskSpec spec_;
    nlohmann::json messages_ = nlohmann::json::array();
    std::string checksCallId_;
    int request_ = 0;
    std::unique_ptr<Verifier> verifier_;
    bool done_ = false, started_ = false;
    bool dirtySinceCheck_ = false;   // écrit depuis la dernière vérification
    bool finalCheck_ = false;        // vérification de fin (le modèle a terminé)
    int64_t t0_ = 0, now_ = 0;
    std::vector<std::pair<std::string, std::string>> originals_;  // contenu initial des fichiers écrits
    LocalAttemptResult result_;
    std::string activity_;
};

// --- Rapport compact renvoyé à l'orchestrateur (schéma de la mission) ---------------------------------------------
struct TaskReport {
    std::string taskId;
    std::string status;  // success | failed | escalated
    std::string model;
    int attempts = 0;
    std::vector<std::string> filesChanged;
    std::string diffStat;
    std::vector<std::string> failingChecks;
    std::string summary;  // ≤ 150 mots
    nlohmann::json toJson() const;
};
// Erreurs de schéma d'un rapport (vide = conforme).
std::vector<std::string> validateTaskReport(const nlohmann::json& j);

}  // namespace claude
