#include "claude/UsageTracker.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <ctime>

#include "util/Paths.h"
#include "util/Strings.h"

namespace claude {

namespace {

// Mois abrégés anglais, tels que `/usage` les écrit.
int monthFromAbbrev(const std::string& low) {
    static constexpr const char* kMonths[] = {"jan", "feb", "mar", "apr", "may", "jun",
                                              "jul", "aug", "sep", "oct", "nov", "dec"};
    for (int i = 0; i < 12; ++i)
        if (low.rfind(kMonths[i], 0) == 0) return i;
    return -1;
}

// « Dec 8 at 3pm », « Dec 12 at 7:30am », « Dec 8 at 15:00 » -> secondes Unix. 0 si illisible.
//
// Deux choses manquent au texte, et chacune se règle par une hypothèse explicite :
//  - l'ANNÉE : on retient celle qui place la date au plus près de maintenant, ce qui règle de
//    lui-même le passage de décembre à janvier ;
//  - le FUSEAU : le nom entre parenthèses est ignoré, le CLI écrivant l'heure locale de la
//    machine. Si un jour il écrivait autre chose, la date lue serait décalée — c'est le seul
//    point de ce parseur qui mérite d'être revérifié.
int64_t parseResetTime(const std::string& s, int64_t now) {
    char mon[8] = {0}, ampm[4] = {0};
    int day = 0, hour = 0, minute = 0;
    const char* p = s.c_str();
    if (std::sscanf(p, "%7s %d at %d:%d%2s", mon, &day, &hour, &minute, ampm) == 5) {
    } else if (std::sscanf(p, "%7s %d at %d%2s", mon, &day, &hour, ampm) == 4) {
        minute = 0;
    } else if (std::sscanf(p, "%7s %d at %d:%d", mon, &day, &hour, &minute) == 4) {
        ampm[0] = '\0';
    } else if (std::sscanf(p, "%7s %d at %d", mon, &day, &hour) == 3) {
        minute = 0;
        ampm[0] = '\0';
    } else {
        return 0;
    }

    const int month = monthFromAbbrev(util::toLower(mon));
    if (month < 0 || day < 1 || day > 31 || hour < 0 || hour > 23 || minute < 0 || minute > 59) return 0;

    const std::string meridiem = util::toLower(ampm);
    if (meridiem.rfind("pm", 0) == 0 && hour < 12) hour += 12;
    if (meridiem.rfind("am", 0) == 0 && hour == 12) hour = 0;

    std::time_t nowT = static_cast<std::time_t>(now);
    std::tm local{};
#ifdef _WIN32
    localtime_s(&local, &nowT);
#else
    localtime_r(&nowT, &local);
#endif
    const int nowYear = local.tm_year;

    int64_t best = 0;
    int64_t bestGap = 0;
    for (int dy = -1; dy <= 1; ++dy) {
        std::tm cand{};
        cand.tm_year = nowYear + dy;
        cand.tm_mon = month;
        cand.tm_mday = day;
        cand.tm_hour = hour;
        cand.tm_min = minute;
        cand.tm_isdst = -1;  // laisse mktime trancher l'heure d'été
        const std::time_t t = std::mktime(&cand);
        if (t == static_cast<std::time_t>(-1)) continue;
        const int64_t gap = std::llabs(static_cast<int64_t>(t) - now);
        if (best == 0 || gap < bestGap) {
            best = static_cast<int64_t>(t);
            bestGap = gap;
        }
    }
    return best;
}

}  // namespace

RateWindow& UsageTracker::upsert(const std::string& name) {
    for (auto& x : windows)
        if (x.name == name) return x;
    windows.push_back({name});
    return windows.back();
}

void UsageTracker::onRateLimitEvent(const nlohmann::json& info) {
    if (!info.is_object()) return;
    overageStatus = info.value("overageStatus", overageStatus);
    usingOverage = info.value("isUsingOverage", usingOverage);
    auto apply = [&](const std::string& name, const nlohmann::json& w) {
        RateWindow& rw = upsert(name);
        if (w.contains("utilization") && w["utilization"].is_number()) rw.utilization = w["utilization"].get<double>();
        if (w.contains("resetsAt") && w["resetsAt"].is_number()) rw.resetsAt = w["resetsAt"].get<int64_t>();
        rw.status = w.value("status", rw.status);
    };
    if (info.contains("unifiedWindows") && info["unifiedWindows"].is_object()) {
        for (auto& [name, w] : info["unifiedWindows"].items()) apply(name, w);
    } else if (info.contains("rateLimitType")) {
        apply(info.value("rateLimitType", "five_hour"), info);
    }
    recordSample();
}

bool UsageTracker::onUsageReport(const nlohmann::json& rl) {
    if (!rl.is_object() || !rl.contains("limits") || !rl["limits"].is_array()) return false;
    bool any = false;
    for (auto& l : rl["limits"]) {
        if (!l.is_object() || !l.contains("percent") || !l["percent"].is_number()) continue;
        std::string kind = l.value("kind", "");
        // Mêmes noms que les rate_limit_event, pour que le reste de l'appli (orchestrateur…) s'y retrouve.
        std::string name = kind == "session"         ? "five_hour"
                           : kind == "weekly_all"    ? "seven_day"
                           : kind == "weekly_opus"   ? "seven_day_opus"
                           : kind == "weekly_sonnet" ? "seven_day_sonnet"
                                                     : kind;
        if (name.empty()) continue;
        RateWindow& rw = upsert(name);
        double pct = l["percent"].get<double>();
        rw.utilization = pct / 100.0;
        if (l.contains("resets_at") && l["resets_at"].is_string())
            if (int64_t t = util::unixFromIso(l["resets_at"].get<std::string>()); t > 0) rw.resetsAt = t;
        std::string sev = l.value("severity", "normal");
        rw.status = pct >= 100 ? "rejected" : (sev.empty() || sev == "normal") ? "allowed" : "allowed_warning";
        any = true;
    }
    if (rl.contains("extra_usage") && rl["extra_usage"].is_object()) {
        auto& x = rl["extra_usage"];
        usingOverage = x.value("is_enabled", false) && x.value("used_credits", 0.0) > 0;
    }
    if (any) recordSample();
    return any;
}

bool UsageTracker::onUsageText(const std::string& text) {
    const int64_t now = util::nowUnix();
    bool any = false;
    for (const std::string& raw : util::splitLines(text)) {
        const std::string line = util::trim(raw);
        const std::string low = util::toLower(line);
        // Seules les lignes « Current … : N% used » décrivent une fenêtre. Le rapport contient
        // d'autres pourcentages (« 56% of your usage was at >150k context ») qu'il ne faut
        // surtout pas prendre pour des limites : d'où ce filtre, et non une recherche de « % ».
        if (!util::startsWith(low, "current ")) continue;
        const size_t colon = line.find(':');
        if (colon == std::string::npos || colon <= 8) continue;
        const std::string label = low.substr(8, colon - 8);
        const std::string rest = line.substr(colon + 1);

        // Mêmes noms que les rate_limit_event, pour que le reste de l'appli s'y retrouve.
        std::string name;
        if (label.find("session") != std::string::npos) {
            name = "five_hour";
        } else if (label.find("week") != std::string::npos) {
            name = label.find("opus") != std::string::npos     ? "seven_day_opus"
                   : label.find("sonnet") != std::string::npos ? "seven_day_sonnet"
                                                               : "seven_day";
        } else {
            continue;
        }

        const size_t pc = rest.find('%');
        if (pc == std::string::npos) continue;
        size_t b = pc;
        while (b > 0 && (std::isdigit(static_cast<unsigned char>(rest[b - 1])) || rest[b - 1] == '.')) --b;
        if (b == pc) continue;
        const double pct = std::strtod(rest.substr(b, pc - b).c_str(), nullptr);
        if (pct < 0 || pct > 100) continue;

        RateWindow& rw = upsert(name);
        rw.utilization = pct / 100.0;
        // Le texte ne porte aucune sévérité, contrairement aux rate_limit_event : on la déduit
        // du pourcentage. `status` ne sert qu'aux pastilles d'affichage (UsagePanel).
        rw.status = pct >= 100 ? "rejected" : pct >= 80 ? "allowed_warning" : "allowed";
        if (const size_t r = rest.find("resets "); r != std::string::npos)
            if (const int64_t t = parseResetTime(util::trim(rest.substr(r + 7)), now); t > 0) rw.resetsAt = t;
        any = true;
    }
    if (any) recordSample();
    return any;
}

void UsageTracker::recordSample() {
    // Ordre d'affichage stable : 5 h puis 7 jours puis le reste.
    std::stable_sort(windows.begin(), windows.end(), [](const RateWindow& a, const RateWindow& b) {
        auto rank = [](const std::string& n) { return n == "five_hour" ? 0 : n == "seven_day" ? 1 : 2; };
        return rank(a.name) < rank(b.name);
    });
    lastUpdate = util::nowUnix();
    UsageSample s{lastUpdate};
    // `current` et non `utilization` : une fenêtre dont la date de réinitialisation est passée
    // est repartie de 0. Enregistrer sa dernière valeur brute figeait l'historique — la courbe
    // est restée à 90 % pendant une journée alors que la session avait été remise à zéro.
    if (auto* w = find("five_hour")) s.fiveHour = w->current(lastUpdate);
    if (auto* w = find("seven_day")) s.sevenDay = w->current(lastUpdate);
    // Mesure identique à la précédente il y a moins d'une minute (plusieurs agents, refus en série) : rien de neuf.
    const bool same = !history.empty() && history.back().fiveHour == s.fiveHour &&
                      history.back().sevenDay == s.sevenDay && s.time - history.back().time < 60;
    if (!same) history.push_back(s);
    while (!history.empty() && history.front().time < lastUpdate - 8 * 86400) history.erase(history.begin());
    dirty = true;
}

const RateWindow* UsageTracker::find(const std::string& name) const {
    for (auto& w : windows)
        if (w.name == name) return &w;
    return nullptr;
}

void UsageTracker::load(const std::string& path) {
    std::string txt;
    if (!util::readFile(util::pathFromUtf8(path), txt)) return;
    auto j = nlohmann::json::parse(txt, nullptr, false);
    if (!j.is_object()) return;
    windows.clear();
    for (auto& w : j.value("windows", nlohmann::json::array()))
        windows.push_back({w.value("name", ""), w.value("utilization", 0.0), w.value("resetsAt", (int64_t)0),
                           w.value("status", "")});
    history.clear();
    for (auto& h : j.value("history", nlohmann::json::array()))
        history.push_back({h.value("t", (int64_t)0), h.value("h5", 0.0), h.value("d7", 0.0)});
    lastUpdate = j.value("lastUpdate", (int64_t)0);
    overageStatus = j.value("overageStatus", "");
    subscription = j.value("subscription", "");
    if (j.contains("api")) api.fromJson(j["api"]);
}

void UsageTracker::save(const std::string& path) const {
    nlohmann::json j;
    j["windows"] = nlohmann::json::array();
    for (auto& w : windows)
        j["windows"].push_back({{"name", w.name}, {"utilization", w.utilization}, {"resetsAt", w.resetsAt}, {"status", w.status}});
    j["history"] = nlohmann::json::array();
    for (auto& h : history) j["history"].push_back({{"t", h.time}, {"h5", h.fiveHour}, {"d7", h.sevenDay}});
    j["lastUpdate"] = lastUpdate;
    j["overageStatus"] = overageStatus;
    j["subscription"] = subscription;
    j["api"] = api.toJson();
    util::writeFileAtomic(util::pathFromUtf8(path), j.dump(1));
}

std::string windowLabel(const std::string& name) {
    if (name == "five_hour") return "Limite de 5 h";
    if (name == "seven_day") return "Semaine (tous modèles)";
    if (name == "seven_day_opus") return "Semaine (Opus)";
    if (name == "seven_day_sonnet") return "Semaine (Sonnet)";
    return name;
}

nlohmann::json SessionStats::toJson() const {
    nlohmann::json turnsJ = nlohmann::json::array();
    for (auto& t : turnHistory)
        turnsJ.push_back({{"t", t.time}, {"c", t.costUsd}, {"i", t.inputTokens}, {"o", t.outputTokens}, {"d", t.durationS}});
    return {{"costUsd", costUsd},           {"inputTokens", inputTokens},   {"outputTokens", outputTokens},
            {"cacheRead", cacheReadTokens}, {"cacheWrite", cacheWriteTokens}, {"turns", turns}, {"apiCalls", apiCalls}, {"toolCalls", toolCalls},
            {"contextTokens", contextTokens}, {"contextWindow", contextWindow}, {"apiSeconds", apiSeconds},
            {"lastModel", lastModel},       {"turnHistory", turnsJ}};
}

void SessionStats::fromJson(const nlohmann::json& j) {
    if (!j.is_object()) return;
    costUsd = j.value("costUsd", 0.0);
    inputTokens = j.value("inputTokens", (int64_t)0);
    outputTokens = j.value("outputTokens", (int64_t)0);
    cacheReadTokens = j.value("cacheRead", (int64_t)0);
    cacheWriteTokens = j.value("cacheWrite", (int64_t)0);
    turns = j.value("turns", 0);
    apiCalls = j.value("apiCalls", 0);
    toolCalls = j.value("toolCalls", 0);
    contextTokens = j.value("contextTokens", (int64_t)0);
    contextWindow = j.value("contextWindow", (int64_t)0);
    apiSeconds = j.value("apiSeconds", 0.0);
    lastModel = j.value("lastModel", "");
    turnHistory.clear();
    for (auto& t : j.value("turnHistory", nlohmann::json::array()))
        turnHistory.push_back({t.value("t", (int64_t)0), t.value("c", 0.0), t.value("i", (int64_t)0),
                               t.value("o", (int64_t)0), t.value("d", 0.0)});
}

}  // namespace claude
