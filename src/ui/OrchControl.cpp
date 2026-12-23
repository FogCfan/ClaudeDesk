// Interface de programmation des orchestrations pour les pages (App.h), sans présentation. La fabrication des
// synthèses, le tri et les raisons de refus sont dans claude::OrchRuns, testés sans fenêtre.
#include <algorithm>

#include "app/App.h"
#include "util/Paths.h"
#include "util/Strings.h"

namespace app {

std::string App::orchName(const std::string& id) {
    const ws::Folder* f = workspace_.findFolderByPath(util::pathFromUtf8(id));
    return f ? f->name : id;
}

const std::vector<App::OrchSummary>& App::orchList() {
    if (orchListFrame_ == orchFrame_) return orchList_;
    orchListFrame_ = orchFrame_;
    const claude::RateWindow* five = usage_.find("five_hour");
    orchList_ = orchRuns_.summarize(
        orchProject_, util::nowUnix(), five ? five->resetsAt : 0, [this](const claude::OrchRun& run) {
            claude::OrchFacts f;
            const ws::Folder* p = orchFolder(run);
            f.name = p ? p->name : run.project;
            f.agents = p ? (int)p->agents().size() : 0;
            for (auto& [oc, who] : orchestrationConversations(run)) {
                f.approvals += (int)oc->session->permissions.size();
                const claude::SessionState st = oc->session->state;
                if (oc->session->localId == run.engine.brainConvId)
                    f.brainBusy = st == claude::SessionState::Busy || st == claude::SessionState::Starting;
            }
            return f;
        });
    return orchList_;
}

App::OrchPool App::orchPool() const {
    const claude::RateWindow* five = usage_.find("five_hour");
    return orchRuns_.pool(settings_.orchMaxAgents, five ? five->utilization : -1, settings_.orchUsageCeiling);
}

claude::LaunchFacts App::orchLaunchFacts(const std::string& id) {
    claude::LaunchFacts f;
    ws::Folder* p = workspace_.findFolderByPath(util::pathFromUtf8(id));
    f.exists = p && p->isProject;
    f.name = p ? p->name : id;
    f.cliFound = !claudeExe_.empty();
    f.agents = p ? (int)p->agents().size() : 0;
    if (const claude::OrchRun* run = orchRuns_.find(id)) {
        f.objectiveMissing = util::trim(run->engine.settings.objective).empty();
        f.refusal = orchRuns_.arbiter.launchRefusal(id, &f.conflictId);
        return f;
    }
    // Pas encore chargée : l'arbitre ne la connaît pas. Seul un dossier partagé avec une active peut la bloquer ; la
    // lecture des dépôts est gardée une seconde.
    if (!f.exists) return f;
    if (orchConflictKey_ != id || now_ - orchConflictAt_ > 1.0) {
        orchConflictKey_ = id, orchConflictAt_ = now_;
        orchConflictReason_.clear(), orchConflictId_.clear();
        for (claude::OrchRun* run : orchRuns_.all()) {
            const ws::Folder* other = orchFolder(*run);
            if (!other || !run->busy() || !claude::workspacesConflict(id, run->project)) continue;
            orchConflictReason_ = other->name + " travaille déjà dans ce dépôt. Mettez-la en pause, ou donnez à ce "
                                                "projet un clone séparé.";
            orchConflictId_ = run->project;
            break;
        }
    }
    f.refusal = orchConflictReason_, f.conflictId = orchConflictId_;
    return f;
}

App::OrchVerdict App::orchCanLaunch(const std::string& id, const std::string& objective) {
    claude::LaunchFacts facts = orchLaunchFacts(id);
    if (!util::trim(objective).empty()) facts.objectiveMissing = false;
    return orchRuns_.launchVerdict(id, facts, [this](const std::string& p) { return orchName(p); });
}

bool App::orchLoad(const std::string& id) {
    if (orch_ && orchProject_ == id) return true;
    return loadOrchestrator(workspace_.findFolderByPath(util::pathFromUtf8(id)));
}

App::OrchVerdict App::orchLaunch(const std::string& id, const std::string& objective, const DelegateDraft* budget) {
    claude::LaunchFacts facts = orchLaunchFacts(id);
    const bool given = !util::trim(objective).empty();
    if (given) facts.objectiveMissing = false;
    const auto name = [this](const std::string& p) { return orchName(p); };
    OrchVerdict v = orchRuns_.launchVerdict(id, facts, name);
    if (!v.ok) return v;
    // Chargée au besoin (et relue du disque) ; l'arbitre la connaît alors et peut encore refuser.
    if (!loadOrchestrator(workspace_.findFolderByPath(util::pathFromUtf8(id))) && !(orch_ && orchProject_ == id))
        return {false, "Impossible d'ouvrir cette orchestration : une autre travaille.", orchProject_};
    showOrchestrator(id);
    facts = orchLaunchFacts(id);
    if (given) facts.objectiveMissing = false;
    v = orchRuns_.launchVerdict(id, facts, name);
    if (!v.ok) return v;
    if (given) orch_->settings.objective = objective, orch_->changed = true;
    if (budget) applyDraftBudget(orch_->settings, budgetChoice_[id], *budget), orch_->changed = true;
    if (!orchestratorStart())
        return {false, orch_->log.empty() ? "Le lancement a échoué." : orch_->log.back().text, {}};
    return {};
}

void App::orchShow(const std::string& id, bool discussion) {
    if (!orchLoad(id)) {
        if (orch_ && orch_->running())
            toast("L'orchestrateur d'un autre projet travaille : mettez-le en pause pour ouvrir celui de « " +
                      orchName(id) + " ».",
                  true);
        return;
    }
    openOrchestratorPage(discussion);
}

void App::orchPause(const std::string& id, const std::string& reason) {
    claude::OrchRun* run = orchRuns_.find(id);
    if (!run) return;
    run->cancelAuto();  // l'humain décide : plus de reprise d'office
    if (run->engine.running())
        run->engine.pause(reason.empty() ? "mise en pause par vous (les tours en cours se terminent)" : reason);
    saveOrchestrator(*run);
    syncOpenOrchestrations();
}

App::OrchVerdict App::orchResume(const std::string& id) {
    if (!orchRuns_.find(id) && !orchLoad(id))
        return {false, "Impossible d'ouvrir cette orchestration : une autre travaille.", orchProject_};
    const OrchVerdict v =
        orchRuns_.resumeVerdict(id, orchLaunchFacts(id), [this](const std::string& p) { return orchName(p); });
    if (!v.ok) return v;
    claude::OrchRun& run = *orchRuns_.find(id);
    orchestratorResume(run);
    if (!run.engine.running()) return {false, run.engine.pauseReasonAt(util::nowUnix()), {}};
    return {};
}

void App::orchStop(const std::string& id, AgentStop mode) { orchestratorStopAgents(mode, false, false, id); }

App::OrchVerdict App::orchAnswer(const std::string& id, int questionSeq, const std::string& answer) {
    OrchVerdict v = orchRuns_.answerVerdict(id, questionSeq, answer);
    if (v.ok && !orchestratorAnswer(answer, orchRuns_.find(id)))
        v = {false, "Réponse impossible pour l'instant : l'orchestrateur est occupé.", {}};
    return v;
}

void App::orchInterrupt(const std::string& id, const std::string& agent, const std::string& reason) {
    orchestratorInterruptAgent(id, agent, reason);
}

void App::orchClose(const std::string& id) {
    claude::OrchRun* run = orchRuns_.find(id);
    if (!run || run->busy() || run->autoPaused()) return;
    saveOrchestrator(*run);
    orchRuns_.requestRemove(id);  // détruite au prochain tick
    if (orchProject_ == id) showOrchestrator({});
    syncOpenOrchestrations();
}

claude::OrchForm* App::orchForm(const std::string& id) {
    claude::OrchRun* run = orchRuns_.find(id);
    return run ? &run->form : nullptr;
}

std::string App::orchRunningOther(const std::string& id) {
    const claude::OrchRun* other = orchRuns_.otherRunning(id);
    return other ? orchName(other->project) : std::string();
}

claude::Orchestrator* App::orchEngine(const std::string& id) {
    claude::OrchRun* run = orchRuns_.find(id);
    return run ? &run->engine : nullptr;
}

}  // namespace app
