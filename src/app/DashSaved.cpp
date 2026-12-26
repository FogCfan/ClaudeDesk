#include "app/DashSaved.h"

#include <chrono>

#include "app/DashModel.h"
#include "util/Paths.h"

namespace app {
namespace {

using claude::OrchState;

OrchState savedState(const std::string& key) {
    if (key == "thinking") return OrchState::Thinking;
    if (key == "working") return OrchState::Working;
    if (key == "waitingHuman") return OrchState::WaitingHuman;
    if (key == "paused") return OrchState::Paused;
    if (key == "usagePause") return OrchState::UsagePause;
    if (key == "finished") return OrchState::Finished;
    return OrchState::Idle;
}

void addEvent(DashRecord& r, int64_t time, const std::string& text) {
    const LogOutcome out = logOutcome(text);
    if (out == LogOutcome::Done) r.done.push_back(time);
    if (out == LogOutcome::Failed) r.failed.push_back(time);
}

}  // namespace

DashRecord dashRecord(const nlohmann::json& j) {
    DashRecord r;
    const nlohmann::json settings = j.value("settings", nlohmann::json::object());
    r.maxCycles = settings.value("maxCycles", claude::OrchestratorSettings{}.maxCycles);
    r.cycle = j.value("cycle", 0);
    r.state = savedState(j.value("state", std::string("idle")));

    // Règles de reprise de Orchestrator::fromJson qui changent l'état.
    bool brainPause = j.value("usageWindow", std::string()) == "brain";
    const std::string question = j.value("humanQuestion", std::string());
    if (r.state == OrchState::WaitingHuman && !question.empty()) {
        const claude::Directives d = claude::parseDirectives("@@HUMAIN\n" + question + "\n@@FIN");
        if (d.pause && !d.needHuman) r.state = OrchState::UsagePause, brainPause = true;
    }
    if (r.state == OrchState::Thinking || r.state == OrchState::Working || (r.state == OrchState::UsagePause && !brainPause))
        r.state = OrchState::Paused;
    // Une lecture à autoriser attend aussi une réponse.
    for (const auto& x : j.value("access", nlohmann::json::object()).value("entries", nlohmann::json::array()))
        if (x.value("state", std::string()) == "pending") r.state = OrchState::WaitingHuman;

    const auto log = j.find("log");
    if (log != j.end())
        for (auto& e : *log) addEvent(r, e.value("t", (int64_t)0), e.value("text", std::string()));
    return r;
}

DashRecord dashRecord(const claude::Orchestrator& o) {
    DashRecord r;
    r.state = o.access.hasPending() ? OrchState::WaitingHuman : o.state;
    r.cycle = o.cycle;
    r.maxCycles = o.settings.maxCycles;
    for (auto& e : o.log) addEvent(r, e.time, e.text);
    return r;
}

DashSaved dashSaved(const DashRecord& r, int64_t since) {
    DashSaved s;
    s.state = claude::orchStateLabel(r.state);
    s.cycle = r.cycle;
    s.maxCycles = r.maxCycles;
    s.waiting = r.state == OrchState::WaitingHuman;
    for (int64_t t : r.done) s.done += t > since;
    for (int64_t t : r.failed) s.failed += t > since;
    return s;
}

void DashSavedStore::refresh(const std::vector<std::filesystem::path>& files) {
    if (busy()) {
        pending_ = files;
        return;
    }
    Entries stale;
    for (auto& f : files) {
        std::error_code timeError, sizeError;
        Stamp stamp{std::filesystem::last_write_time(f, timeError), std::filesystem::file_size(f, sizeError)};
        if (timeError || sizeError) {
            entries_.erase(f);  // absent (projet supprimé, jamais lancé)
            continue;
        }
        const auto known = entries_.find(f);
        if (known == entries_.end() || !(known->second.stamp == stamp)) stale.push_back({f, {stamp, {}}});
    }
    if (stale.empty()) return;
    job_ = std::async(std::launch::async, [this, stale = std::move(stale)]() mutable {
        for (auto& [file, entry] : stale) {
            if (cancel_) break;
            std::string text;
            if (!util::readFile(file, text)) continue;
            try {
                entry.record = dashRecord(nlohmann::json::parse(text));
            } catch (const std::exception&) {  // fichier abîmé : pas de valeurs
            }
        }
        return std::move(stale);
    });
}

bool DashSavedStore::poll(bool wait) {
    bool changed = false;
    while (busy() && (wait || job_.wait_for(std::chrono::seconds(0)) == std::future_status::ready)) {
        for (auto& [file, entry] : job_.get()) {
            entries_[file] = std::move(entry);
            ++reads_;
            changed = true;
        }
        if (!pending_.empty()) refresh(std::exchange(pending_, {}));
    }
    return changed;
}

const DashRecord* DashSavedStore::find(const std::filesystem::path& file) const {
    const auto e = entries_.find(file);
    return e != entries_.end() && e->second.record ? &*e->second.record : nullptr;
}

}  // namespace app
