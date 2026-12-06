#include "claude/LocalModes.h"

#include <algorithm>
#include <cctype>

#include "claude/Models.h"

namespace claude {

using nlohmann::json;

const char* economyModeId(EconomyMode m) {
    switch (m) {
        case EconomyMode::Slow: return "slow";
        case EconomyMode::UltraLow: return "ultra_low";
        default: return "standard";
    }
}

EconomyMode economyModeFromId(const std::string& id) {
    if (id == "slow") return EconomyMode::Slow;
    if (id == "ultra_low" || id == "ultra-low" || id == "ultralow") return EconomyMode::UltraLow;
    return EconomyMode::Standard;
}

const char* economyModeLabel(EconomyMode m) {
    switch (m) {
        case EconomyMode::Slow: return "Lent (voie locale)";
        case EconomyMode::UltraLow: return "Ultra économe";
        default: return "Standard";
    }
}

const std::vector<std::string>& localTaskTypes() {
    static const std::vector<std::string> t = {"impl_function", "impl_module",    "fix_bug",
                                               "write_tests",   "refactor_local", "visual_check"};
    return t;
}

bool isLocalTaskType(const std::string& type) {
    const auto& t = localTaskTypes();
    return std::find(t.begin(), t.end(), type) != t.end();
}

std::string normalizeModelAlias(const std::string& model) {
    if (model.empty() || model == "local") return model;
    if (const ModelFamily* f = findModelFamily(model)) return f->alias;
    return model;
}

int64_t horizonSeconds(const std::string& horizonIn) {
    std::string h;
    for (char c : horizonIn)
        if (!std::isspace((unsigned char)c)) h += (char)std::tolower((unsigned char)c);
    if (h == "until_session_reset" || h == "reset") return -1;
    // Suite de « <nombre><unité> » (h, m) ; un nombre final sans unité après des heures = minutes (« 2h30 »).
    int64_t total = 0;
    size_t i = 0;
    bool any = false, afterHours = false;
    while (i < h.size()) {
        if (!std::isdigit((unsigned char)h[i])) return 0;
        int64_t n = 0;
        while (i < h.size() && std::isdigit((unsigned char)h[i])) {
            n = n * 10 + (h[i] - '0');
            if (n > 1000000) return 0;
            ++i;
        }
        if (i == h.size()) {
            if (!afterHours) return 0;  // « 90 » seul : unité inconnue
            total += n * 60;
            any = true;
            break;
        }
        char u = h[i++];
        if (u == 'h') {
            total += n * 3600;
            afterHours = true;
        } else if (u == 'm') {
            if (i < h.size() && h[i] == 'i') {  // « min »
                if (h.compare(i, 2, "in") != 0) return 0;
                i += 2;
            }
            total += n * 60;
            afterHours = false;
        } else {
            return 0;
        }
        any = true;
    }
    return any && total > 0 ? total : 0;
}

// --- Serveur local ------------------------------------------------------------------------------------------------
LocalLlmSettings::LocalLlmSettings() {
#ifdef _WIN32
    startScript = "C:\\llm\\start-llm.ps1";
    benchResults = "C:\\llm\\bench\\results.json";
#endif
}

json LocalLlmSettings::toJson() const {
    return {{"model", model},
            {"baseUrl", baseUrl},
            {"healthUrl", healthUrl},
            {"startScript", startScript},
            {"maxConcurrency", maxConcurrency},
            {"maxTaskContextTokens", maxTaskContextTokens},
            {"thinkingBudget", thinkingBudget},
            {"benchResults", benchResults}};
}

void LocalLlmSettings::fromJson(const json& j) {
    if (!j.is_object()) return;
    model = j.value("model", model);
    baseUrl = j.value("baseUrl", baseUrl);
    healthUrl = j.value("healthUrl", healthUrl);
    startScript = j.value("startScript", startScript);
    maxConcurrency = std::clamp(j.value("maxConcurrency", maxConcurrency), 1, 8);
    maxTaskContextTokens = std::clamp(j.value("maxTaskContextTokens", maxTaskContextTokens), 2000, 200000);
    thinkingBudget = std::clamp(j.value("thinkingBudget", thinkingBudget), 0, 100000);
    benchResults = j.value("benchResults", benchResults);
}

// --- Réglages par projet ------------------------------------------------------------------------------------------
std::vector<EscalationStep> UltraLowSettings::defaultEscalation() {
    return {{"local", "", 3, ""}, {"", "haiku", 2, ""}, {"", "sonnet", 1, ""}, {"", "", 1, "replan_by_orchestrator"}};
}

namespace {

std::vector<std::string> stringList(const json& j, const char* key, std::vector<std::string> def) {
    if (!j.contains(key) || !j[key].is_array()) return def;
    std::vector<std::string> out;
    for (auto& v : j[key])
        if (v.is_string() && !v.get<std::string>().empty()) out.push_back(v.get<std::string>());
    return out;
}

double number(const json& j, const char* key, double def, double lo, double hi) {
    if (!j.contains(key) || !j[key].is_number()) return def;
    return std::clamp(j[key].get<double>(), lo, hi);
}

json stepToJson(const EscalationStep& s) {
    json o = json::object();
    if (s.isReplan()) {
        o["action"] = s.action;
        return o;
    }
    if (s.isLocal()) o["provider"] = "local";
    else o["model"] = s.model;
    o["attempts"] = s.attempts;
    return o;
}

bool stepFromJson(const json& o, EscalationStep& s) {
    if (!o.is_object()) return false;
    s = {};
    if (o.contains("action") && o["action"].is_string()) {
        s.action = o["action"].get<std::string>();
        return !s.action.empty();
    }
    s.provider = o.value("provider", "");
    s.model = normalizeModelAlias(o.value("model", ""));
    if (s.model == "local") {  // { model: local } accepté comme { provider: local }
        s.provider = "local";
        s.model.clear();
    }
    if (s.provider != "local" && !s.provider.empty() && s.provider != "anthropic") return false;
    if (s.provider == "anthropic") s.provider.clear();
    if (!s.isLocal() && s.model.empty()) return false;
    s.attempts = std::clamp(o.value("attempts", 1), 1, 10);
    return true;
}

}  // namespace

json LocalModesSettings::toJson() const {
    json esc = json::array();
    for (auto& s : ultraLow.escalation) esc.push_back(stepToJson(s));
    const PacingSettings& p = ultraLow.pacing;
    return {{"mode", economyModeId(mode)},
            {"verification",
             {{"frozenPaths", verification.frozenPaths},
              {"hiddenTestsDir", verification.hiddenTestsDir},
              {"checks", verification.checks}}},
            {"slow",
             {{"eligibleTaskTypes", slow.eligibleAuto ? json("auto") : json(slow.eligibleTypes)},
              {"minLocalSuccessRate", slow.minLocalSuccessRate},
              {"maxSlowdown", slow.maxSlowdown},
              {"localAttempts", slow.localAttempts},
              {"reviewer", slow.reviewer},
              {"fallbackIfLocalDown", slow.fallbackIfLocalDown}}},
            {"ultraLow",
             {{"orchestrator", ultraLow.orchestrator},
              {"workerDefault", ultraLow.workerDefault},
              {"reviewer", ultraLow.reviewer},
              {"escalation", esc},
              {"pacing",
               {{"source", p.source},
                {"targetUsagePct", p.targetUsagePct},
                {"horizon", p.horizon},
                {"safetyMarginPct", p.safetyMarginPct},
                {"orchestratorReservePct", p.orchestratorReservePct},
                {"onBudgetExhausted", p.onBudgetExhausted},
                {"weeklyLimitGuardPct", p.weeklyLimitGuardPct < 0 ? json(nullptr) : json(p.weeklyLimitGuardPct)}}},
              {"fallbackIfLocalDown", ultraLow.fallbackIfLocalDown}}}};
}

void LocalModesSettings::fromJson(const json& j) {
    *this = LocalModesSettings{};
    if (!j.is_object()) return;
    mode = economyModeFromId(j.value("mode", "standard"));

    if (j.contains("verification") && j["verification"].is_object()) {
        const json& v = j["verification"];
        verification.frozenPaths = stringList(v, "frozenPaths", verification.frozenPaths);
        verification.hiddenTestsDir = v.value("hiddenTestsDir", verification.hiddenTestsDir);
        verification.checks = stringList(v, "checks", verification.checks);
    }

    if (j.contains("slow") && j["slow"].is_object()) {
        const json& s = j["slow"];
        if (s.contains("eligibleTaskTypes")) {
            const json& e = s["eligibleTaskTypes"];
            if (e.is_array()) {
                slow.eligibleAuto = false;
                slow.eligibleTypes.clear();
                for (auto& t : e)
                    if (t.is_string() && isLocalTaskType(t.get<std::string>())) slow.eligibleTypes.push_back(t.get<std::string>());
            } else {
                slow.eligibleAuto = true;
            }
        }
        slow.minLocalSuccessRate = number(s, "minLocalSuccessRate", slow.minLocalSuccessRate, 0.0, 1.0);
        slow.maxSlowdown = number(s, "maxSlowdown", slow.maxSlowdown, 1.0, 20.0);
        slow.localAttempts = std::clamp(s.value("localAttempts", slow.localAttempts), 1, 10);
        slow.reviewer = normalizeModelAlias(s.value("reviewer", slow.reviewer));
        slow.fallbackIfLocalDown = s.value("fallbackIfLocalDown", slow.fallbackIfLocalDown);
    }

    if (j.contains("ultraLow") && j["ultraLow"].is_object()) {
        const json& u = j["ultraLow"];
        ultraLow.orchestrator = normalizeModelAlias(u.value("orchestrator", ultraLow.orchestrator));
        ultraLow.workerDefault = normalizeModelAlias(u.value("workerDefault", ultraLow.workerDefault));
        ultraLow.reviewer = normalizeModelAlias(u.value("reviewer", ultraLow.reviewer));
        ultraLow.fallbackIfLocalDown = normalizeModelAlias(u.value("fallbackIfLocalDown", ultraLow.fallbackIfLocalDown));
        if (u.contains("escalation") && u["escalation"].is_array()) {
            std::vector<EscalationStep> esc;
            for (auto& o : u["escalation"]) {
                EscalationStep s;
                if (stepFromJson(o, s)) esc.push_back(s);
            }
            if (!esc.empty()) ultraLow.escalation = esc;
        }
        if (u.contains("pacing") && u["pacing"].is_object()) {
            const json& p = u["pacing"];
            PacingSettings& ps = ultraLow.pacing;
            ps.source = p.value("source", ps.source);
            ps.targetUsagePct = number(p, "targetUsagePct", ps.targetUsagePct, 1.0, 100.0);
            std::string h = p.value("horizon", ps.horizon);
            if (horizonSeconds(h) != 0) ps.horizon = h;
            ps.safetyMarginPct = number(p, "safetyMarginPct", ps.safetyMarginPct, 0.0, 50.0);
            ps.orchestratorReservePct = number(p, "orchestratorReservePct", ps.orchestratorReservePct, 0.0, 50.0);
            ps.onBudgetExhausted = p.value("onBudgetExhausted", ps.onBudgetExhausted);
            ps.weeklyLimitGuardPct = p.contains("weeklyLimitGuardPct") && p["weeklyLimitGuardPct"].is_number()
                                         ? std::clamp(p["weeklyLimitGuardPct"].get<double>(), 1.0, 100.0)
                                         : -1.0;
        }
    }
}

std::vector<std::string> validateLocalModes(const LocalModesSettings& s) {
    std::vector<std::string> errors;
    if (!s.active()) return errors;
    if (s.mode == EconomyMode::UltraLow) {
        const auto& esc = s.ultraLow.escalation;
        if (esc.empty()) errors.push_back("La chaîne d'escalade est vide.");
        else if (!esc.back().isReplan() && esc.back().isLocal())
            errors.push_back("La chaîne d'escalade doit finir par un modèle Claude ou par un redécoupage.");
        if (s.ultraLow.reviewer == "local")
            errors.push_back("Le relecteur ne peut pas être le modèle local (jamais Qwen ne relit Qwen).");
        const PacingSettings& p = s.ultraLow.pacing;
        if (p.safetyMarginPct + p.orchestratorReservePct >= p.targetUsagePct)
            errors.push_back("Marge de sécurité et réserve de l'orchestrateur dépassent le plafond visé.");
        if (horizonSeconds(p.horizon) == 0) errors.push_back("Horizon illisible : « " + p.horizon + " ».");
    }
    if (s.mode == EconomyMode::Slow && s.slow.reviewer == "local")
        errors.push_back("Le relecteur ne peut pas être le modèle local (jamais Qwen ne relit Qwen).");
    if (s.verification.frozenPaths.empty())
        errors.push_back("Aucun chemin figé : les tests d'un worker local ne seraient pas protégés.");
    return errors;
}

}  // namespace claude
