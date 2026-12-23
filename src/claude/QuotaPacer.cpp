#include "claude/QuotaPacer.h"

#include <algorithm>
#include <cstdio>

namespace claude {

namespace {

std::string pts(double v) {
    char b[32];
    std::snprintf(b, sizeof b, "%.1f", v);
    return b;
}

// Coûts par défaut d'une tentative, en points de la fenêtre de 5 h (avant tout apprentissage). Ordres de grandeur
// prudents pour une tâche de quelques fichiers ; remplacés par les mesures dès qu'il y en a.
double defaultCost(const std::string& model) {
    if (model == "haiku") return 0.5;
    if (model == "sonnet") return 2.0;
    if (model == "opus") return 5.0;
    if (model == "fable") return 8.0;
    return 2.0;
}

}  // namespace

const char* pacerStateId(PacerState s) {
    switch (s) {
        case PacerState::Prudent: return "prudent";
        case PacerState::Below: return "below_curve";
        case PacerState::Above: return "above_curve";
        case PacerState::NearCeiling: return "near_ceiling";
        case PacerState::Exhausted: return "exhausted";
        case PacerState::HorizonEnd: return "horizon_end";
        case PacerState::WeeklyGuard: return "weekly_guard";
    }
    return "prudent";
}

const char* pacerStateLabel(PacerState s) {
    switch (s) {
        case PacerState::Prudent: return "Mode prudent (mesure indisponible)";
        case PacerState::Below: return "Sous la courbe";
        case PacerState::Above: return "Au-dessus de la courbe";
        case PacerState::NearCeiling: return "Près de la limite";
        case PacerState::Exhausted: return "Limite atteinte";
        case PacerState::HorizonEnd: return "Fin de l'horizon";
        case PacerState::WeeklyGuard: return "Garde hebdomadaire";
    }
    return "";
}

void QuotaPacer::activate(const PacerSample& s, int64_t now) {
    t0_ = now;
    last_ = s;
    u0_ = s.fiveHour >= 0 ? s.fiveHour * 100 : 0;
    haveStart_ = s.fiveHour >= 0;
    resetAtStart_ = s.resetsAt;
    holdingLocal_ = false;
}

void QuotaPacer::observe(const PacerSample& s) {
    if (s.fiveHour < 0) return;
    if (s.measuredAt < last_.measuredAt) return;  // mesure dans le désordre
    last_ = s;
    if (active() && !haveStart_) {  // activé sans mesure : la première fixe le départ de la courbe
        u0_ = s.fiveHour * 100;
        resetAtStart_ = s.resetsAt;
        haveStart_ = true;
    }
}

bool QuotaPacer::needsRefresh(int64_t now) const {
    if (last_.fiveHour < 0 || last_.measuredAt <= 0) return true;
    if (last_.resetsAt > 0 && now >= last_.resetsAt) return true;
    return now - last_.measuredAt >= refreshSeconds;
}

int64_t QuotaPacer::horizonEnd() const {
    if (!active()) return 0;
    int64_t reset = last_.resetsAt > 0 ? last_.resetsAt : resetAtStart_;
    int64_t h = horizonSeconds(settings.horizon);
    if (h > 0) return reset > 0 ? std::min(reset, t0_ + h) : t0_ + h;
    return reset;  // « until_session_reset »
}

double QuotaPacer::progress(int64_t now) const {
    int64_t end = horizonEnd();
    if (!active() || end <= t0_) return 1.0;
    return std::clamp((double)(now - t0_) / (double)(end - t0_), 0.0, 1.0);
}

double QuotaPacer::workerCeilingAt(int64_t now) const {
    // La réserve protège le cerveau pendant le run ; sur les derniers 10 % de l'horizon, la moitié est rendue aux
    // tâches (l'autre moitié reste pour intégrer et conclure). Sans cela, l'arrivée plafonnait à ~93 % pour 100 % visés.
    const double ceiling = settings.targetUsagePct - settings.safetyMarginPct;
    const double q = std::clamp((progress(now) - 0.9) / 0.1, 0.0, 1.0);
    return ceiling - settings.orchestratorReservePct * (1.0 - 0.5 * q);
}

double QuotaPacer::curveAt(int64_t now) const {
    if (!active()) return -1;
    const double ceiling = settings.targetUsagePct - settings.safetyMarginPct;
    const double end = ceiling - settings.orchestratorReservePct * 0.5;  // plafond des tâches à la fin de l'horizon
    const double start = std::min(u0_, ceiling - settings.orchestratorReservePct);
    return std::min(start + (end - start) * progress(now), workerCeilingAt(now));
}

double QuotaPacer::estimatedCost(const std::string& model) const {
    auto it = cost_.find(model);
    if (it != cost_.end() && it->second.second > 0) return it->second.first / it->second.second;
    return defaultCost(model);
}

void QuotaPacer::learnCost(const std::string& model, double deltaPoints) {
    if (deltaPoints < 0 || deltaPoints > 50) return;  // réinitialisation au milieu, mesure aberrante
    auto& c = cost_[model];
    c.first += deltaPoints;
    c.second += 1;
}

PacerDecision QuotaPacer::decide(int64_t now) {
    PacerDecision d;
    d.ceiling = settings.targetUsagePct - settings.safetyMarginPct;
    d.workerCeiling = workerCeilingAt(now);
    d.horizonEnd = horizonEnd();
    d.curve = curveAt(now);
    const bool reset = last_.resetsAt > 0 && now >= last_.resetsAt;
    const bool stale = last_.fiveHour < 0 || last_.measuredAt <= 0 || now - last_.measuredAt > staleSeconds || reset;
    if (stale) {
        d.state = PacerState::Prudent;
        d.brainAllowed = true;  // le cerveau garde sa réserve pour intégrer et conclure
        d.reason = reset ? "fenêtre réinitialisée, nouvelle mesure attendue" : "mesure d'usage absente ou périmée";
        return d;
    }
    d.usage = last_.fiveHour * 100;
    if (settings.weeklyLimitGuardPct >= 0 && last_.weekly >= 0 && last_.weekly * 100 >= settings.weeklyLimitGuardPct) {
        d.state = PacerState::WeeklyGuard;
        d.brainAllowed = d.usage < d.ceiling;
        d.reason = "limite hebdomadaire à " + pts(last_.weekly * 100) + " % (garde " + pts(settings.weeklyLimitGuardPct) + " %)";
        return d;
    }
    if (d.usage >= d.ceiling) {
        d.state = PacerState::Exhausted;
        d.reason = "limite atteinte (" + pts(d.usage) + " / " + pts(d.ceiling) + " %) : local seulement, puis attente de la réinitialisation";
        return d;
    }
    d.brainAllowed = true;
    int64_t resetAt = last_.resetsAt > 0 ? last_.resetsAt : resetAtStart_;
    if (d.horizonEnd > 0 && now >= d.horizonEnd && (resetAt <= 0 || d.horizonEnd < resetAt)) {
        d.state = PacerState::HorizonEnd;
        d.reason = "horizon atteint : plus de Claude pour les tâches jusqu'à la réinitialisation";
        return d;
    }
    if (d.usage >= d.workerCeiling) {
        d.state = PacerState::NearCeiling;
        d.reason = "limite des tâches atteinte (" + pts(d.usage) + " / " + pts(d.workerCeiling) + " %) : réserve de l'orchestrateur";
        return d;
    }
    // Hystérésis d'un point : au-dessus de la courbe, on reste en local jusqu'à repasser franchement dessous.
    double gap = d.curve - d.usage;
    if (holdingLocal_ ? gap < 1.0 : gap < 0) {
        holdingLocal_ = true;
        d.state = PacerState::Above;
        d.reason = "au-dessus de la courbe (" + pts(d.usage) + " % > " + pts(d.curve) + " %) : local seulement";
        return d;
    }
    holdingLocal_ = false;
    d.state = PacerState::Below;
    // Le modèle le plus cher dont le coût estimé tient dans l'écart (et sous le plafond des tâches).
    double room = std::min(gap, d.workerCeiling - d.usage);
    for (const char* m : {"sonnet", "haiku"})
        if (estimatedCost(m) <= room + 0.5) {  // une demi-tentative de tolérance : la courbe avance pendant la tâche
            d.maxModel = m;
            break;
        }
    d.cloudForWorkers = !d.maxModel.empty();
    d.reason = "sous la courbe (" + pts(d.usage) + " % ≤ " + pts(d.curve) + " %)" +
               (d.cloudForWorkers ? " : Claude jusqu'à " + d.maxModel : " : écart trop faible pour une tentative Claude");
    return d;
}

nlohmann::json QuotaPacer::toJson() const {
    nlohmann::json c = nlohmann::json::object();
    for (auto& [m, v] : cost_) c[m] = {v.first, v.second};
    return {{"t0", t0_},
            {"u0", u0_},
            {"resetAtStart", resetAtStart_},
            {"haveStart", haveStart_},
            {"last", {{"fiveHour", last_.fiveHour}, {"measuredAt", last_.measuredAt}, {"resetsAt", last_.resetsAt}, {"weekly", last_.weekly}}},
            {"holdingLocal", holdingLocal_},
            {"cost", c}};
}

void QuotaPacer::fromJson(const nlohmann::json& j) {
    if (!j.is_object()) return;
    t0_ = j.value("t0", (int64_t)0);
    u0_ = j.value("u0", 0.0);
    resetAtStart_ = j.value("resetAtStart", (int64_t)0);
    haveStart_ = j.value("haveStart", true);
    if (j.contains("last") && j["last"].is_object()) {
        const auto& l = j["last"];
        last_.fiveHour = l.value("fiveHour", -1.0);
        last_.measuredAt = l.value("measuredAt", (int64_t)0);
        last_.resetsAt = l.value("resetsAt", (int64_t)0);
        last_.weekly = l.value("weekly", -1.0);
    }
    holdingLocal_ = j.value("holdingLocal", false);
    cost_.clear();
    if (j.contains("cost") && j["cost"].is_object())
        for (auto& [m, v] : j["cost"].items())
            if (v.is_array() && v.size() == 2 && v[0].is_number() && v[1].is_number_integer()) cost_[m] = {v[0].get<double>(), v[1].get<int>()};
}

}  // namespace claude
