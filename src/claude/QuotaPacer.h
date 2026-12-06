#pragma once
// Pilotage du forfait en mode ultra low (docs/local-modes/01-plan.md, lot B10).
//
// Une seule question : « Claude est-il autorisé pour cette décision, et jusqu'à quel modèle ? ». La consommation de la
// fenêtre de 5 h (lue par le suivi d'usage existant, UsageTracker) doit suivre une droite entre l'activation et la fin
// de l'horizon (réinitialisation de la session, ou une durée), sans dépasser le plafond visé :
//
//   plafond   = cible − marge                        (le cerveau peut aller jusque-là)
//   tâches    = plafond − réserve du cerveau          (les tâches s'arrêtent là ; la moitié de la réserve leur est
//                                                     rendue sur les derniers 10 % de l'horizon)
//   courbe(t) = u0 + (plafond − réserve/2 − u0) · (t − t0) / (fin − t0), bornée par le plafond des tâches
//
// Sous la courbe : Claude autorisé, jusqu'au modèle dont le coût estimé tient dans l'écart. Au-dessus : local
// seulement. Mesure absente ou périmée : mode prudent (local seulement, réserve du cerveau). Hystérésis d'un point
// pour éviter d'osciller ; une mesure plus ancienne que la dernière reçue est ignorée.
#include <cstdint>
#include <map>
#include <string>

#include <nlohmann/json.hpp>

#include "claude/LocalModes.h"

namespace claude {

struct PacerSample {
    double fiveHour = -1;   // 0..1, < 0 inconnu
    int64_t measuredAt = 0; // secondes Unix de la mesure
    int64_t resetsAt = 0;   // réinitialisation de la fenêtre de 5 h, 0 inconnu
    double weekly = -1;     // 0..1, < 0 inconnu
};

enum class PacerState {
    Prudent,      // mesure absente ou périmée
    Below,        // sous la courbe : Claude autorisé
    Above,        // au-dessus : local seulement
    NearCeiling,  // plafond des ouvriers atteint : local seulement, le cerveau garde sa réserve
    Exhausted,    // plafond atteint : local seulement, puis attente de la réinitialisation
    HorizonEnd,   // horizon atteint avant la réinitialisation
    WeeklyGuard,  // garde hebdomadaire atteinte
};
const char* pacerStateId(PacerState s);
const char* pacerStateLabel(PacerState s);

struct PacerDecision {
    PacerState state = PacerState::Prudent;
    bool cloudForWorkers = false;
    std::string maxModel;      // modèle le plus cher autorisé (« haiku », « sonnet »…), vide = aucun
    bool brainAllowed = false; // le cerveau peut-il encore consommer ?
    double usage = -1;         // en points (0..100)
    double curve = -1;         // valeur de la courbe maintenant (points)
    double workerCeiling = 0, ceiling = 0;
    int64_t horizonEnd = 0;
    std::string reason;
};

class QuotaPacer {
public:
    PacingSettings settings;
    int staleSeconds = 900;    // au-delà : mode prudent
    int refreshSeconds = 300;  // au-delà : demander une mesure /usage

    // Activation (départ d'un run ultra low) : point de départ de la courbe.
    void activate(const PacerSample& s, int64_t now);
    bool active() const { return t0_ > 0; }
    // Nouvelle mesure (ignorée si plus ancienne que la dernière).
    void observe(const PacerSample& s);
    const PacerSample& last() const { return last_; }
    // Une mesure fraîche serait utile (dernière trop ancienne, ou réinitialisation passée).
    bool needsRefresh(int64_t now) const;

    PacerDecision decide(int64_t now);
    double curveAt(int64_t now) const;  // points, -1 si inactif
    double workerCeilingAt(int64_t now) const;  // plafond des tâches (points)
    double progress(int64_t now) const;         // avancement dans l'horizon (0..1)
    int64_t horizonEnd() const;         // secondes Unix (0 si inconnu)

    // Coût estimé d'une tentative, en points de la fenêtre de 5 h, appris des mesures (usage avant/après).
    double estimatedCost(const std::string& model) const;
    void learnCost(const std::string& model, double deltaPoints);

    nlohmann::json toJson() const;
    void fromJson(const nlohmann::json& j);

private:
    int64_t t0_ = 0;
    double u0_ = 0;            // points
    bool haveStart_ = false;   // u0_ vient d'une vraie mesure
    int64_t resetAtStart_ = 0;
    PacerSample last_;
    bool holdingLocal_ = false;  // hystérésis : au-dessus de la courbe jusqu'à repasser 1 point dessous
    std::map<std::string, std::pair<double, int>> cost_;  // modèle → (somme, n)
};

}  // namespace claude
