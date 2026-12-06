#pragma once
// Modes d'économie de l'orchestrateur : « standard » (comportement historique), « slow » (une voie locale en plus,
// sur le modèle servi par llama-server) et « ultra_low » (local par défaut, escalade vers Claude sous le contrôle d'un
// pilote de quota). Ce fichier ne contient que les réglages, leurs valeurs par défaut et leur lecture / écriture JSON ;
// la logique est dans LocalLane, QuotaPacer, Verifier… (docs/local-modes/01-plan.md).
#include <cstdint>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace claude {

enum class EconomyMode { Standard, Slow, UltraLow };
const char* economyModeId(EconomyMode m);         // "standard", "slow", "ultra_low"
EconomyMode economyModeFromId(const std::string& id);  // inconnu -> Standard
const char* economyModeLabel(EconomyMode m);      // « Standard », « Lent (voie locale) », « Ultra économe »

// Types de tâches confiables à la voie locale (statistiques de routage, docs/local-modes/01-plan.md §4).
const std::vector<std::string>& localTaskTypes();  // impl_function, impl_module, fix_bug, write_tests, refactor_local, visual_check
bool isLocalTaskType(const std::string& type);

// Alias ClaudeDesk d'un modèle Claude : « claude-haiku-5-5 » -> « haiku » ; « local » et les alias restent tels quels.
std::string normalizeModelAlias(const std::string& model);

// Horizon du pilote : « until_session_reset » -> -1 ; « 4h », « 90m », « 2h30 », « 2h30m » -> secondes ; invalide -> 0.
int64_t horizonSeconds(const std::string& horizon);

// --- Serveur local (réglage global, settings.json → "localLlm") -------------------------------------------------
struct LocalLlmSettings {
    std::string model = "qwen3.8-27b";              // alias servi par llama-server (--alias)
    std::string baseUrl = "http://127.0.0.1:8080";  // jamais autre chose que 127.0.0.1 / localhost (LocalHttp refuse)
    std::string healthUrl = "http://127.0.0.1:8080/health";
    std::string startScript;                        // script de démarrage du serveur (vide = démarrage manuel)
    int maxConcurrency = 1;                         // test T6 : 1 slot pour un worker (2 slots = 16K de contexte chacun)
    int maxTaskContextTokens = 20000;               // paquet de contexte d'une tâche locale
    int thinkingBudget = 8000;                      // plafond de réflexion par requête (sinon Qwen remplit le contexte)
    std::string benchResults;                       // results.json du benchmark (calibration initiale des statistiques)

    LocalLlmSettings();  // valeurs par défaut propres à la plateforme (C:\llm sous Windows)
    nlohmann::json toJson() const;
    void fromJson(const nlohmann::json& j);
};

// --- Réglages par projet (_orchestrateur.json → settings.localModes) ---------------------------------------------
struct VerificationSettings {
    std::vector<std::string> frozenPaths = {"tests/"};       // aucun worker ne peut les modifier (empreintes)
    std::string hiddenTestsDir = ".claudedesk/acceptance/";   // tests d'acceptation cachés, hors de portée des workers
    std::vector<std::string> checks = {"build_werror", "unit_tests", "sanitizers_if_available"};
};

struct SlowSettings {
    bool eligibleAuto = true;                 // types éligibles déduits des statistiques
    std::vector<std::string> eligibleTypes;   // sinon : cette liste
    double minLocalSuccessRate = 0.7;
    double maxSlowdown = 1.5;                 // durée locale estimée (file GPU comprise) ≤ 1,5 × durée cloud mesurée
    int localAttempts = 2;                    // puis retour au modèle du routage habituel
    std::string reviewer = "haiku";
    std::string fallbackIfLocalDown = "default_routing";
};

// Une marche de l'escalade : le serveur local, un modèle Claude, ou une action (« replan_by_orchestrator »).
struct EscalationStep {
    std::string provider;  // "local" ou "" (modèle Claude)
    std::string model;     // alias Claude (haiku, sonnet…) quand provider est vide
    int attempts = 1;
    std::string action;    // "replan_by_orchestrator" : la tâche revient au cerveau, qui la redécoupe
    bool isLocal() const { return provider == "local"; }
    bool isReplan() const { return !action.empty(); }
    bool operator==(const EscalationStep&) const = default;
};

struct PacingSettings {
    std::string source = "usage_monitor";            // le suivi d'usage de ClaudeDesk (UsageTracker)
    double targetUsagePct = 100;                     // plafond visé dans la fenêtre de 5 h
    std::string horizon = "until_session_reset";     // ou une durée (« 4h »)
    double safetyMarginPct = 3;
    double orchestratorReservePct = 5;               // réservé au cerveau pour intégrer et conclure
    std::string onBudgetExhausted = "local_only_then_wait_for_reset";
    double weeklyLimitGuardPct = -1;                 // < 0 : pas de garde sur la limite hebdomadaire
};

struct UltraLowSettings {
    std::string orchestrator = "opus";
    std::string workerDefault = "local";
    std::string reviewer = "haiku";
    std::vector<EscalationStep> escalation = defaultEscalation();
    PacingSettings pacing;
    std::string fallbackIfLocalDown = "haiku";

    static std::vector<EscalationStep> defaultEscalation();  // local ×3 → haiku ×2 → sonnet ×1 → redécoupage
};

struct LocalModesSettings {
    EconomyMode mode = EconomyMode::Standard;
    VerificationSettings verification;
    SlowSettings slow;
    UltraLowSettings ultraLow;

    bool active() const { return mode != EconomyMode::Standard; }
    nlohmann::json toJson() const;
    // Valeurs hors bornes ramenées dans leurs limites, alias Claude normalisés ; un JSON absent ou invalide = défauts.
    void fromJson(const nlohmann::json& j);
};

// Incohérences qui empêchent de lancer un mode (vide = rien à redire).
std::vector<std::string> validateLocalModes(const LocalModesSettings& s);

}  // namespace claude
