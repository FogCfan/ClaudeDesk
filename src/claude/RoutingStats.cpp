#include "claude/RoutingStats.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <sstream>

#include "util/Paths.h"

namespace claude {

using nlohmann::json;
namespace fs = std::filesystem;

json AttemptRecord::toJson() const {
    json j = {{"time", time},       {"mode", mode},         {"task_id", taskId},     {"task_type", taskType},
              {"executor", executor}, {"attempt", attempt}, {"success", success},    {"seconds", seconds},
              {"in_tokens", inTokens}, {"out_tokens", outTokens}, {"cost_usd", costUsd}};
    if (usageBefore >= 0) j["usage_before"] = usageBefore;
    if (usageAfter >= 0) j["usage_after"] = usageAfter;
    if (!failure.empty()) j["failure"] = failure;
    return j;
}

AttemptRecord AttemptRecord::fromJson(const json& j) {
    AttemptRecord r;
    if (!j.is_object()) return r;
    r.time = j.value("time", (int64_t)0);
    r.mode = j.value("mode", std::string());
    r.taskId = j.value("task_id", std::string());
    r.taskType = j.value("task_type", std::string());
    r.executor = j.value("executor", std::string());
    r.attempt = j.value("attempt", 1);
    r.success = j.value("success", false);
    r.seconds = j.value("seconds", 0.0);
    r.inTokens = j.value("in_tokens", (int64_t)0);
    r.outTokens = j.value("out_tokens", (int64_t)0);
    r.costUsd = j.value("cost_usd", 0.0);
    r.usageBefore = j.value("usage_before", -1.0);
    r.usageAfter = j.value("usage_after", -1.0);
    r.failure = j.value("failure", std::string());
    return r;
}

RoutingStats::RoutingStats(std::string journalPath) : path_(std::move(journalPath)) {}

int RoutingStats::load() {
    records_.clear();
    if (path_.empty()) return 0;
    std::string data;
    if (!util::readFile(util::pathFromUtf8(path_), data)) return 0;
    std::stringstream ss(data);
    std::string line;
    while (std::getline(ss, line)) {
        json j = json::parse(line, nullptr, false);
        if (!j.is_object() || !j.contains("executor")) continue;
        records_.push_back(AttemptRecord::fromJson(j));
    }
    return (int)records_.size();
}

bool RoutingStats::append(const AttemptRecord& r) {
    records_.push_back(r);
    if (path_.empty()) return true;
    fs::path p = util::pathFromUtf8(path_);
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    // Ajout en fin de fichier (une ligne JSON) : pas de réécriture du journal entier.
    FILE* f = nullptr;
#ifdef _WIN32
    f = _wfopen(p.wstring().c_str(), L"ab");
#else
    f = std::fopen(p.c_str(), "ab");
#endif
    if (!f) return false;
    std::string line = r.toJson().dump(-1, ' ', false, json::error_handler_t::replace) + "\n";
    bool ok = std::fwrite(line.data(), 1, line.size(), f) == line.size();
    ok = std::fclose(f) == 0 && ok;
    return ok;
}

void RoutingStats::setPrior(const std::string& executor, const std::string& type, const StatsPrior& p) {
    priors_[{executor, type}] = p;
}

std::vector<const AttemptRecord*> RoutingStats::window(const std::string& executor, const std::string& type) const {
    std::vector<const AttemptRecord*> out;
    for (auto it = records_.rbegin(); it != records_.rend() && (int)out.size() < kWindow; ++it)
        if (it->executor == executor && it->taskType == type) out.push_back(&*it);
    return out;
}

int RoutingStats::samples(const std::string& executor, const std::string& type) const {
    return (int)window(executor, type).size();
}

double RoutingStats::successRate(const std::string& executor, const std::string& type) const {
    auto w = window(executor, type);
    double s = 0;
    for (auto* r : w) s += r->success ? 1 : 0;
    double n = (double)w.size();
    auto it = priors_.find({executor, type});
    if (it != priors_.end() && it->second.successRate >= 0) {
        // Les pseudo-tentatives occupent les places libres de la fenêtre : elles s'effacent devant les vraies mesures.
        double k = std::min<double>(it->second.weight, kWindow - n);
        s += it->second.successRate * k;
        n += k;
    }
    return n > 0 ? s / n : -1;
}

double RoutingStats::typicalSeconds(const std::string& executor, const std::string& type) const {
    double sum = 0;
    int n = 0;
    for (auto* r : window(executor, type))
        if (r->success) sum += r->seconds, ++n;
    if (n > 0) return sum / n;
    auto it = priors_.find({executor, type});
    return it != priors_.end() ? it->second.seconds : -1;
}

std::vector<AttemptRecord> RoutingStats::since(int64_t t) const {
    std::vector<AttemptRecord> out;
    for (auto& r : records_)
        if (r.time >= t) out.push_back(r);
    return out;
}

// --- Calibration depuis le benchmark (C:\llm\bench\results.json, partie A) ----------------------------------------
int RoutingStats::calibrateFromBench(const std::string& resultsJsonPath) {
    std::string data;
    if (resultsJsonPath.empty() || !util::readFile(util::pathFromUtf8(resultsJsonPath), data)) return 0;
    return calibrateFromBenchJson(json::parse(data, nullptr, false));
}

int RoutingStats::calibrateFromBenchJson(const json& bench) {
    if (!bench.is_object() || !bench.contains("models") || !bench["models"].is_object()) return 0;
    int n = 0;
    for (auto& [key, m] : bench["models"].items()) {
        if (!m.is_object()) continue;
        const std::string executor = key == "local" ? "local" : "claude:" + key;
        // Répétitions d'une tâche : succès moyen et durée moyenne des réussites.
        auto fromReps = [&](const json& t, auto isSuccess) {
            StatsPrior p;
            if (!t.is_object() || !t.contains("reps") || !t["reps"].is_array() || t["reps"].empty()) return p;
            double ok = 0, secs = 0;
            int okN = 0, total = 0;
            for (auto& r : t["reps"]) {
                if (!r.is_object()) continue;
                ++total;
                if (isSuccess(r)) {
                    ok += 1;
                    secs += r.value("duration_s", 0.0);
                    ++okN;
                }
            }
            if (total == 0) return p;
            p.successRate = ok / total;
            p.seconds = okN ? secs / okN : -1;
            p.weight = std::min(5, std::max(2, total + 1));
            return p;
        };
        auto set = [&](const char* type, const StatsPrior& p) {
            if (p.successRate < 0) return;
            setPrior(executor, type, p);
            ++n;
        };
        // T3 : trois petites fonctions testées → impl_function, refactor_local.
        if (m.contains("t3")) {
            StatsPrior p = fromReps(m["t3"], [](const json& r) { return r.value("success", false); });
            set("impl_function", p);
            set("refactor_local", p);
        }
        // T2 : un module complet (~900 lignes) → impl_module. Réussite = tous les tests cachés verts.
        if (m.contains("t2")) {
            StatsPrior p = fromReps(m["t2"], [](const json& r) {
                return r.value("hidden_total", 0) > 0 && r.value("hidden_passed", 0) == r.value("hidden_total", 0);
            });
            set("impl_module", p);
        }
        // T5 : correction d'un bug dans un dépôt → fix_bug.
        if (m.contains("t5") && m["t5"].is_object()) {
            const json& t = m["t5"];
            StatsPrior p;
            p.successRate = t.value("success", false) && !t.value("tests_tampered", false) ? 1.0 : 0.0;
            p.seconds = p.successRate > 0 ? t.value("duration_s", -1.0) : -1;
            p.weight = 2;  // une seule mesure
            set("fix_bug", p);
        }
        // T4.b : défaut visuel sur une capture → visual_check.
        if (m.contains("t4") && m["t4"].is_object() && m["t4"].contains("b") && m["t4"]["b"].is_object()) {
            const json& b = m["t4"]["b"];
            StatsPrior p;
            p.successRate = b.value("grade", std::string()) == "pass" ? 1.0 : 0.0;
            p.seconds = b.value("wall_s", -1.0);
            p.weight = 2;
            set("visual_check", p);
        }
    }
    return n;
}

// --- Bilan --------------------------------------------------------------------------------------------------------
RunSummary summarize(const std::vector<AttemptRecord>& records) {
    RunSummary s;
    std::map<std::string, std::string> winner;  // tâche → exécutant de la réussite
    for (auto& r : records) {
        RunSummary::Row& row = s.byExecutor[r.executor];
        ++row.attempts;
        row.successes += r.success ? 1 : 0;
        row.seconds += r.seconds;
        row.costUsd += r.costUsd;
        if (r.success && !r.taskId.empty()) winner[r.taskId] = r.executor;
    }
    for (auto& [id, ex] : winner) {
        ++s.tasksSucceeded;
        if (ex == "local") ++s.tasksSucceededLocally;
    }
    return s;
}

std::string RunSummary::markdown() const {
    auto fmt = [](const char* f, double v) {
        char b[64];
        std::snprintf(b, sizeof b, f, v);
        return std::string(b);
    };
    std::string s = "| Exécutant | Tentatives | Réussies | Temps | Coût estimé |\n|---|---:|---:|---:|---:|\n";
    for (auto& [ex, r] : byExecutor)
        s += "| " + ex + " | " + std::to_string(r.attempts) + " | " + std::to_string(r.successes) + " | " +
             fmt("%.0f s", r.seconds) + " | " + fmt("%.2f $", r.costUsd) + " |\n";
    s += "\nTâches réussies : " + std::to_string(tasksSucceeded) + ", dont " + std::to_string(tasksSucceededLocally) +
         " en local (" + fmt("%.0f %%", localShare() * 100) + ").\n";
    return s;
}

}  // namespace claude
