#include "claude/OrchRuns.h"

#include <algorithm>

#include "util/Strings.h"

namespace claude {

void OrchForm::sync(int questionSeq, const std::vector<HumanQuestion>& questions) {
    if (seq == questionSeq && sel.size() == questions.size()) return;
    seq = questionSeq;
    sel.assign(questions.size(), -1);
    other.assign(questions.size(), std::string());
    extra.clear();
    for (size_t i = 0; i < questions.size(); ++i)
        for (size_t k = 0; k < questions[i].options.size(); ++k)
            if (util::containsInsensitive(questions[i].options[k], "recommand")) {
                sel[i] = (int)k;
                break;
            }
}

bool OrchRun::active() const {
    if (engine.running() || engine.draining() || engine.tasksWorking() > 0 || !engine.integ.idle()) return true;
    for (auto& j : engine.jobs)
        if (j.running()) return true;
    return false;
}

RestorePlan planRestore(const std::string& latest, const std::vector<std::string>& listed,
                        const std::function<bool(const std::string&)>& exists) {
    RestorePlan p;
    auto seen = [](const std::vector<std::string>& v, const std::string& s) {
        return std::find(v.begin(), v.end(), s) != v.end();
    };
    if (!latest.empty()) p.load.push_back(latest);
    for (auto& s : listed) {
        if (s.empty() || seen(p.load, s) || seen(p.missing, s)) continue;
        (exists(s) ? p.load : p.missing).push_back(s);
    }
    return p;
}

OrchRun* OrchRuns::otherRunning(const std::string& project) const {
    for (auto& r : runs_)
        if (!r->removing && r->project != project && r->engine.running()) return r.get();
    return nullptr;
}

int OrchRuns::pauseAll(AutoPause cause, const std::string& reason) {
    int n = 0;
    for (OrchRun* r : all()) {
        bool& flag = cause == AutoPause::Auth ? r->pausedForAuth : r->pausedForApi;
        if (r->engine.running()) {
            r->engine.pause(reason);
            r->engine.changed = true;
            r->autoReason = reason;
            r->resumeWanted = false;
            flag = true;
            ++n;
        } else if (r->resumeWanted && cause == AutoPause::Auth) {  // nouvelle déconnexion avant sa reprise
            r->resumeWanted = false;
            flag = true;
        }
    }
    return n;
}

void OrchRuns::release(AutoPause cause, const std::string& note) {
    for (OrchRun* r : all()) {
        bool& flag = cause == AutoPause::Auth ? r->pausedForAuth : r->pausedForApi;
        if (!flag) continue;
        flag = false;
        if (r->engine.state != OrchState::Paused || r->engine.pauseReason != r->autoReason) continue;
        r->resumeWanted = true;
        r->resumeNote = note;
    }
}

void OrchRuns::queueLaunchResumes(const std::string& note) {
    for (OrchRun* r : all())
        if (r->engine.resumeOnLaunch && r->engine.state == OrchState::Paused) {
            r->resumeWanted = true;
            r->autoReason = r->engine.pauseReason;
            r->resumeNote = note;
        }
}

OrchRun* OrchRuns::nextResume(const std::string& preferred, const std::function<std::string(const std::string&)>& name) {
    OrchRun* next = nullptr;
    for (OrchRun* r : all()) {
        if (!r->resumeWanted) continue;
        if (r->engine.state != OrchState::Paused || r->engine.pauseReason != r->autoReason) r->resumeWanted = false;
        else if (!next || r->project == preferred) next = r;
    }
    if (!next) return nullptr;
    OrchRun* busy = otherRunning("");
    if (!busy) {
        next->resumeWanted = false;
        return next;
    }
    const std::string why = "reprendra quand « " + name(busy->project) + " » ne travaillera plus";
    for (OrchRun* r : all())
        if (r->resumeWanted && r->engine.pauseReason != why) {
            r->engine.pauseReason = r->autoReason = why;
            r->engine.changed = true;
        }
    return nullptr;
}

std::vector<std::string> OrchRuns::openList() const {
    std::vector<std::string> out;
    for (OrchRun* r : all())
        if (r->engaged && r->engine.state != OrchState::Idle) out.push_back(r->project);
    return out;
}

std::vector<RunWork> OrchRuns::work() const {
    std::vector<RunWork> out;
    for (OrchRun* r : all())
        out.push_back({r->project, r->engine.tasksWorking(), r->engine.running(), r->engine.draining()});
    return out;
}

std::vector<OrchRun*> OrchRuns::stopTargets() const {
    std::vector<OrchRun*> out = all();
    if (out.size() > 1)
        out.erase(std::remove_if(out.begin(), out.end(), [](OrchRun* r) { return !r->active() && !r->autoPaused(); }),
                  out.end());
    return out;
}

OrchRun* OrchRuns::find(const std::string& project) const {
    for (auto& r : runs_)
        if (!r->removing && r->project == project) return r.get();
    return nullptr;
}

OrchRun* OrchRuns::ownerOf(const std::string& convId) const {
    if (convId.empty()) return nullptr;
    for (auto& r : runs_) {
        if (r->removing) continue;
        const Orchestrator& o = r->engine;
        if (o.brainConvId == convId) return r.get();
        for (auto& [agent, conv] : o.agentConv)
            if (conv == convId) return r.get();
        for (auto& t : o.tasks)
            if (t.convId == convId) return r.get();
    }
    return nullptr;
}

OrchRun& OrchRuns::add(const std::string& project) {
    if (OrchRun* r = find(project)) return *r;
    runs_.push_back(std::make_unique<OrchRun>());
    runs_.back()->project = project;
    return *runs_.back();
}

void OrchRuns::requestRemove(const std::string& project) {
    if (OrchRun* r = find(project)) r->removing = true;
}

void OrchRuns::sweep() {
    runs_.erase(std::remove_if(runs_.begin(), runs_.end(), [](const auto& r) { return r->removing; }), runs_.end());
}

std::vector<OrchRun*> OrchRuns::all() const {
    std::vector<OrchRun*> out;
    for (auto& r : runs_)
        if (!r->removing) out.push_back(r.get());
    return out;
}

bool OrchRuns::anyRunning() const {
    return std::any_of(runs_.begin(), runs_.end(), [](const auto& r) { return !r->removing && r->engine.running(); });
}

int OrchRuns::size() const {
    return (int)std::count_if(runs_.begin(), runs_.end(), [](const auto& r) { return !r->removing; });
}

void OrchRuns::conversationReplaced(const std::string& oldId, const std::string& newId) {
    if (OrchRun* r = ownerOf(oldId)) r->engine.conversationReplaced(oldId, newId);
}

}  // namespace claude
