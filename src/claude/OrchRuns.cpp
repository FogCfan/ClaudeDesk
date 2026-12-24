#include "claude/OrchRuns.h"
#include "claude/TaskHistory.h"

#include <algorithm>
#include <climits>

#include <nlohmann/json.hpp>

#include "claude/Friction.h"
#include "util/Paths.h"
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
    if (engine.running() || engine.draining() || engine.tasksWorking() > 0 || engine.publishBusy() || !engine.integ.idle()) return true;
    for (auto& j : engine.jobs)
        if (j.running()) return true;
    return false;
}

bool OrchRun::busy() const {
    if (engine.running()) return true;
    return engine.state != OrchState::Idle && active();
}

namespace {

int heldPlaces(const Orchestrator& o) {
    return (int)std::count_if(o.tasks.begin(), o.tasks.end(),
                              [](const OrchTask& t) { return t.sent && !t.done && !t.mission; });
}

std::string quoted(const std::string& name) { return "« " + name + " »"; }

OrchVerdict refuse(std::string reason, std::string conflictId = {}) {
    return {false, std::move(reason), std::move(conflictId)};
}

}  // namespace

std::vector<OrchSummary> OrchRuns::summarize(const std::string& shown, int64_t now, int64_t windowResetsAt,
                                             const std::function<OrchFacts(const OrchRun&)>& facts) const {
    std::vector<OrchSummary> out;
    for (OrchRun* r : all()) {
        const Orchestrator& o = r->engine;
        const OrchFacts f = facts(*r);
        OrchSummary s;
        s.id = r->project;
        s.name = f.name;
        s.state = o.state;
        s.shown = r->project == shown;
        s.active = r->busy();
        s.draining = o.state == OrchState::Paused && o.draining();
        s.brainBusy = f.brainBusy;
        s.cycle = o.cycle;
        s.maxCycles = std::max(0, o.settings.maxCycles);
        s.working = o.tasksWorking();
        s.agents = f.agents;
        for (auto& t : o.tasks) {
            if (t.done) continue;
            if (!t.sent) ++s.queued;
            if (!t.sent && s.waitReason.empty()) s.waitReason = t.waitReason;
        }
        if (s.waitReason.empty()) s.waitReason = o.integ.verifyWait();
        s.questionSeq = o.questionSeq;
        s.approvals = f.approvals;
        if (o.state == OrchState::WaitingHuman) {
            s.questions = std::max(1, (int)o.questions.size());
            s.questionTitle = o.questions.empty() ? o.humanQuestion.substr(0, o.humanQuestion.find('\n'))
                                                  : o.questions.front().title;
        }
        if (o.state != OrchState::Idle || o.cycle > 0) {
            const bool stale = o.subscription && !o.running() && o.windowStale(windowResetsAt, now);
            const double used = o.budgetFraction();
            s.budget = used < 0 ? -1 : stale ? 0 : used;
            s.budgetLabel = o.budgetLabel();
        }
        if (o.state == OrchState::Paused || o.state == OrchState::UsagePause) s.pauseReason = o.pauseReasonAt(now);
        s.startedAt = o.runStartedAt;
        if (!o.log.empty()) s.lastEventAt = o.log.back().time, s.lastEvent = o.log.back().text;
        out.push_back(std::move(s));
    }
    auto rank = [](const OrchSummary& s) { return s.questions > 0 || s.approvals > 0 ? 0 : s.active ? 1 : 2; };
    std::stable_sort(out.begin(), out.end(),
                     [&](const OrchSummary& a, const OrchSummary& b) { return rank(a) < rank(b); });
    return out;
}

OrchPool OrchRuns::pool(int maxAgents, double usage, double ceiling) const {
    OrchPool p;
    p.automatic = maxAgents <= 0;
    p.usage = usage;
    p.ceiling = ceiling;
    std::vector<SlotRun> slots;
    int widest = 0;
    for (OrchRun* r : all()) {
        const Orchestrator& o = r->engine;
        SlotRun s;
        s.active = r->busy();
        s.maxParallel = std::max(1, o.settings.maxParallel);
        s.held = heldPlaces(o);
        if (s.active) widest = std::max(widest, s.maxParallel);
        p.working += s.held;
        for (auto& t : o.tasks)
            if (!t.sent && !t.done && util::startsWith(t.waitReason, "attend une place")) ++p.waiting;
        if (o.subscription && o.reservesSession() && o.windowBase >= 0)
            p.reserved += std::max(0.0, o.sessionAllowance() - o.windowSpent);
        slots.push_back(s);
    }
    p.maxAgents = slotCeiling(slots, maxAgents);
    if (p.maxAgents <= 0) p.maxAgents = widest;  // une seule active : son propre plafond
    return p;
}

OrchVerdict OrchRuns::launchVerdict(const std::string& id, const LaunchFacts& f) const {
    if (!f.exists) return refuse("Ce projet n'existe plus dans vos projets.");
    if (f.agents <= 0) return refuse(quoted(f.name) + " n'a aucun agent : créez un dossier par agent.");
    if (!f.cliFound) return refuse("Claude Code est introuvable sur cette machine.");
    if (const OrchRun* r = find(id)) {
        const OrchState st = r->engine.state;
        if (r->engine.running()) return refuse("L'orchestration de " + quoted(f.name) + " est déjà au travail.", id);
        if (st == OrchState::Paused && r->busy())
            return refuse(quoted(f.name) + " finit encore ses tâches : attendez la fin avant d'en lancer une neuve.", id);
        if (st == OrchState::Paused)
            return refuse(quoted(f.name) + " est en pause : reprenez-la, ou arrêtez-la avant d'en lancer une neuve.", id);
    }
    if (!f.refusal.empty()) return refuse(f.refusal, f.conflictId);
    if (f.objectiveMissing) return refuse("Donnez d'abord un objectif à cette orchestration.");
    return {};
}

OrchVerdict OrchRuns::resumeVerdict(const std::string& id, const LaunchFacts& f) const {
    if (!f.exists) return refuse("Ce projet n'existe plus dans vos projets.");
    const OrchRun* r = find(id);
    if (!r || (r->engine.state != OrchState::Paused && r->engine.state != OrchState::UsagePause))
        return refuse("L'orchestration de " + quoted(f.name) + " n'est pas en pause.");
    if (!f.cliFound) return refuse("Claude Code est introuvable sur cette machine.");
    if (!f.refusal.empty()) return refuse(f.refusal, f.conflictId);
    return {};
}

OrchVerdict OrchRuns::answerVerdict(const std::string& id, int questionSeq, const std::string& answer) const {
    const OrchRun* r = find(id);
    if (!r) return refuse("Cette orchestration n'est plus chargée.");
    if (r->engine.state != OrchState::WaitingHuman) return refuse("Cette orchestration n'attend aucune réponse.");
    if (r->engine.questionSeq != questionSeq)
        return refuse("La question a changé entre-temps : relisez-la avant de répondre.");
    if (util::trim(answer).empty()) return refuse("La réponse est vide.");
    return {};
}

OrchVerdict OrchRuns::designVerdict(const std::string& id, const std::string& name) const {
    const OrchRun* r = find(id);
    if (!r || !r->busy()) return {};
    if (r->engine.running())
        return refuse("L'orchestrateur de " + quoted(name) + " travaille : arrêtez-le avant d'ajouter une équipe.", id);
    return refuse(quoted(name) + " finit encore ses tâches : attendez la fin avant d'ajouter une équipe.", id);
}

OrchVerdict OrchRuns::replaceVerdict(const std::string& id, const std::string& name) const {
    const OrchRun* r = find(id);
    if (!r || !r->busy()) return {};
    if (r->engine.running())
        return refuse("L'orchestration de " + quoted(name) + " travaille : mettez-la en pause pour le remplacer.", id);
    return refuse(quoted(name) + " finit encore ses tâches : attendez la fin pour le remplacer.", id);
}

std::vector<OrchRun*> OrchRuns::limitTargets(const OrchRun* owner, bool accountWide) const {
    std::vector<OrchRun*> out;
    for (OrchRun* r : all())
        if (r == owner || (accountWide && r->engine.running())) out.push_back(r);
    return out;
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

OrchRun* OrchRuns::nextResume(const std::string& preferred) {
    std::vector<OrchRun*> waiting;
    for (OrchRun* r : all()) {
        if (!r->resumeWanted) continue;
        if (r->engine.state != OrchState::Paused || r->engine.pauseReason != r->autoReason) r->resumeWanted = false;
        else waiting.insert(r->project == preferred ? waiting.begin() : waiting.end(), r);
    }
    for (OrchRun* r : waiting) {
        const std::string why = arbiter.launchRefusal(r->project);
        if (why.empty()) {
            r->resumeWanted = false;
            return r;
        }
        const std::string note = "reprise automatique en attente : " + why;
        if (r->engine.pauseReason != note) {
            r->engine.pauseReason = r->autoReason = note;
            r->engine.changed = true;
        }
    }
    return nullptr;
}

void OrchRuns::retryRefused(OrchRun& run, OrchState before, const std::string& note) {
    if (before != OrchState::UsagePause || run.engine.state != OrchState::Paused) return;
    if (arbiter.launchRefusal(run.project).empty()) return;  // en pause pour une autre raison
    run.resumeWanted = true;
    run.autoReason = run.engine.pauseReason;
    run.resumeNote = note;
}

const char* stateWord(const OrchSummary& s) {
    if (s.questions > 0) return "question";
    if (s.approvals > 0) return "autorisation";
    if (s.draining) return "finit";
    switch (s.state) {
        case OrchState::Thinking:
        case OrchState::Working: return "travaille";
        case OrchState::WaitingHuman: return "question";
        case OrchState::Paused:
        case OrchState::UsagePause: return "en pause";
        case OrchState::Finished: return "terminée";
        default: return "au repos";
    }
}

const char* savedStateWord(const std::string& fileText) {
    const auto j = nlohmann::json::parse(fileText, nullptr, false);
    if (!j.is_object()) return "";
    const auto it = j.find("state");
    const std::string st = it != j.end() && it->is_string() ? it->get<std::string>() : std::string();
    if (st == "waitingHuman") return "question";
    if (st == "finished") return "terminée";
    // Relue du disque, une orchestration interrompue en plein travail est en pause.
    if (st == "paused" || st == "usagePause" || st == "thinking" || st == "working") return "en pause";
    return "";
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
    runs_.back()->engine.frictionFile = util::pathFromUtf8(project) / kFrictionFile;
    runs_.back()->engine.taskHistoryFile = util::pathFromUtf8(project) / kTaskHistoryFile;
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
