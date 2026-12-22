#include "claude/OrchArbiter.h"

#include <algorithm>
#include <filesystem>
#include <fstream>

#include "claude/Orchestrator.h"
#include "util/Paths.h"
#include "util/Strings.h"

namespace fs = std::filesystem;

namespace claude {

int slotCeiling(const std::vector<SlotRun>& runs, int maxAgents) {
    if (maxAgents > 0) return maxAgents;
    int active = 0, widest = 0;
    for (auto& r : runs)
        if (r.active) {
            ++active;
            widest = std::max(widest, r.maxParallel);
        }
    return active <= 1 ? 0 : std::max(widest, active);
}

bool slotFree(const std::vector<SlotRun>& runs, int maxAgents, size_t me) {
    const int ceiling = slotCeiling(runs, maxAgents);
    if (ceiling == 0) return true;
    int free = ceiling;
    for (auto& r : runs) free -= r.held;
    if (free <= 0) return false;
    const SlotRun& m = runs[me];
    int ahead = 0;  // demandeurs prioritaires : chacun a droit à l'une des places libres
    for (size_t i = 0; i < runs.size(); ++i) {
        const SlotRun& r = runs[i];
        if (i == me || !r.active || !r.wants || r.held >= r.maxParallel) continue;
        if (r.held < m.held || (r.held == m.held && r.servedAt < m.servedAt)) ++ahead;
    }
    return ahead < free;
}

namespace {

std::string firstLineOf(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    std::string line;
    std::getline(in, line);
    return util::trim(line);
}

// `b` est-il `a` ou l'un de ses sous-dossiers ? (chemins canoniques ; fs::equivalent suit la casse du système)
bool contains(const fs::path& a, fs::path b) {
    std::error_code ec;
    while (!b.empty()) {
        if (fs::equivalent(a, b, ec)) return true;
        fs::path up = b.parent_path();
        if (up == b) break;
        b = up;
    }
    return false;
}

// Dossier .git commun du dépôt qui contient `dir`, lu sans lancer git ("" : pas de dépôt).
fs::path gitCommonDir(fs::path dir) {
    std::error_code ec;
    while (!dir.empty()) {
        fs::path dot = dir / ".git";
        if (fs::is_directory(dot, ec)) return dot;
        if (fs::is_regular_file(dot, ec)) {  // worktree ou sous-module : « gitdir: <chemin> »
            std::string line = firstLineOf(dot);
            if (!util::startsWith(line, "gitdir:")) return {};
            fs::path git = dir / util::pathFromUtf8(util::trim(line.substr(7)));  // chemin absolu : remplace `dir`
            std::string common = firstLineOf(git / "commondir");
            if (!common.empty()) git /= util::pathFromUtf8(common);
            fs::path real = fs::canonical(git, ec);
            return ec ? fs::path() : real;
        }
        fs::path up = dir.parent_path();
        if (up == dir) break;
        dir = up;
    }
    return {};
}

int heldSlots(const Orchestrator& o) {
    int n = 0;
    for (auto& t : o.tasks)
        if (t.sent && !t.done && !t.mission) ++n;
    return n;
}

// Travaille, ou peut se remettre à envoyer sans reprise. Une pause sans travail en cours ne retient rien.
bool isActive(const Orchestrator& o) {
    if (o.state == OrchState::Thinking || o.state == OrchState::Working || o.state == OrchState::WaitingHuman) return true;
    if (o.state == OrchState::Idle) return false;
    return o.tasksWorking() > 0 || o.jobsRunning() > 0 || !o.integ.idle();
}

bool holdsLocalLane(const Orchestrator& o) {
    for (auto& t : o.tasks)
        if (t.viaLocal && !t.done) return true;
    return o.settings.localModes.active() && isActive(o);
}

}  // namespace

bool workspacesConflict(const std::string& dirA, const std::string& dirB) {
    if (dirA.empty() || dirB.empty()) return false;
    std::error_code ea, eb;
    fs::path a = fs::canonical(util::pathFromUtf8(dirA), ea);
    fs::path b = fs::canonical(util::pathFromUtf8(dirB), eb);
    if (ea || eb) return false;
    if (contains(a, b) || contains(b, a)) return true;
    fs::path ga = gitCommonDir(a), gb = gitCommonDir(b);
    std::error_code ec;
    return !ga.empty() && !gb.empty() && fs::equivalent(ga, gb, ec);
}

std::vector<SlotRun> OrchArbiter::slotRuns(const std::vector<ArbiterMember>& all) const {
    std::vector<SlotRun> runs;
    for (auto& m : all) {
        SlotRun r;
        r.active = isActive(*m.engine);
        r.maxParallel = std::max(1, m.engine->settings.maxParallel);
        r.held = heldSlots(*m.engine);
        if (auto it = memo_.find(m.project); it != memo_.end()) {
            r.wants = it->second.wantedFrame > 0 && it->second.wantedFrame + 1 >= frame_;
            r.servedAt = it->second.servedAt;
        }
        runs.push_back(r);
    }
    return runs;
}

bool OrchArbiter::agentSlot(const std::string& project, bool wanted) {
    const std::vector<ArbiterMember> all = photo();
    std::vector<SlotRun> runs = slotRuns(all);
    for (size_t i = 0; i < all.size(); ++i) {
        if (all[i].project != project) continue;
        const bool ok = slotFree(runs, maxAgents, i);
        if (wanted) {
            Memo& memo = memo_[project];
            memo.wantedFrame = ok ? 0 : frame_;
            if (ok) memo.servedAt = ++served_;
        }
        return ok;
    }
    return true;
}

std::string OrchArbiter::slotReason(const std::string& project) const {
    int total = 0, most = 0;
    std::string other;
    for (auto& m : photo()) {
        const int held = heldSlots(*m.engine);
        total += held;
        if (m.project != project && held > most) most = held, other = m.name;
    }
    std::string s = "attend une place (" + std::to_string(total) + (total > 1 ? " agents" : " agent") + " au travail";
    if (most > 0) s += ", dont " + std::to_string(most) + " pour " + other;
    return s + ")";
}

std::string OrchArbiter::verifyHolder(const std::string& project) const {
    // Un moteur à l'arrêt complet n'avance plus son intégrateur : il ne retient pas la place.
    for (auto& m : photo())
        if (m.project != project && m.engine->state != OrchState::Idle && m.engine->integ.verifying()) return m.name;
    return {};
}

std::string OrchArbiter::launchRefusal(const std::string& project) const {
    const std::vector<ArbiterMember> all = photo();
    auto me = std::find_if(all.begin(), all.end(), [&](const ArbiterMember& m) { return m.project == project; });
    if (me == all.end()) return {};
    for (auto& m : all) {
        if (m.project == project) continue;
        if (isActive(*m.engine) && workspacesConflict(me->dir, m.dir))
            return m.name + " travaille déjà dans ce dépôt. Mettez-la en pause, ou donnez à ce projet un clone séparé.";
        if (me->engine->settings.localModes.active() && holdsLocalLane(*m.engine))
            return m.name + " utilise déjà le modèle local. Mettez-la en pause, ou lancez ce projet sans mode d'économie.";
    }
    return {};
}

}  // namespace claude
