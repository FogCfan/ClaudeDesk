#include "claude/OrchRuns.h"

#include <algorithm>

namespace claude {

OrchRun* OrchRuns::find(const std::string& project) {
    for (auto& r : runs_)
        if (!r->removing && r->project == project) return r.get();
    return nullptr;
}

OrchRun* OrchRuns::ownerOf(const std::string& convId) {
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

bool OrchRuns::anyRunning() const {
    return std::any_of(runs_.begin(), runs_.end(), [](const auto& r) { return !r->removing && r->engine.running(); });
}

}  // namespace claude
