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
