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

// Une pause simple (ou d'usage) ne relève pas les comptes rendus, c'est fait à la reprise : une tâche dont le tour est
// fini ne travaille plus, et ne retient ni place ni dossier.
bool atWork(const ArbiterMember& m, const OrchTask& t) {
    if (!t.sent || t.done) return false;
    const Orchestrator& o = *m.engine;
    const bool parked = (o.state == OrchState::Paused && !o.draining()) || o.state == OrchState::UsagePause;
    if (!parked || t.viaLocal) return true;
    if (t.integrating) return !o.integ.idle();
    if (!m.status) return true;
    const ParticipantStatus st = m.status(t.convId);
    return st.busy || st.needsHuman;
}

int heldSlots(const ArbiterMember& m) {
    int n = 0;
    for (auto& t : m.engine->tasks)
        if (!t.mission && atWork(m, t)) ++n;
    return n;
}

// Travaille, ou peut se remettre à envoyer sans reprise. Une pause sans travail en cours ne retient rien.
bool isActive(const ArbiterMember& m) {
    const Orchestrator& o = *m.engine;
    if (o.state == OrchState::Thinking || o.state == OrchState::Working || o.state == OrchState::WaitingHuman) return true;
    if (o.state == OrchState::Idle) return false;
    return o.jobsRunning() > 0 || !o.integ.idle() ||
           std::any_of(o.tasks.begin(), o.tasks.end(), [&](const OrchTask& t) { return atWork(m, t); });
}

bool holdsLocalLane(const ArbiterMember& m) {
    for (auto& t : m.engine->tasks)
        if (t.viaLocal && !t.done) return true;
    return m.engine->settings.localModes.active() && isActive(m);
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
        r.active = isActive(m);
        r.maxParallel = std::max(1, m.engine->settings.maxParallel);
        r.held = heldSlots(m);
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
        const int held = heldSlots(m);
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

std::string OrchArbiter::launchRefusal(const std::string& project, std::string* conflict) const {
    const std::vector<ArbiterMember> all = photo();
    auto me = std::find_if(all.begin(), all.end(), [&](const ArbiterMember& m) { return m.project == project; });
    if (me == all.end()) return {};
    for (auto& m : all) {
        if (m.project == project) continue;
        if (conflict) *conflict = m.project;  // lu seulement si une raison est rendue
        if (isActive(m) && workspacesConflict(me->dir, m.dir))
            return m.name + " travaille déjà dans ce dépôt. Mettez-la en pause, ou donnez à ce projet un clone séparé.";
        if (me->engine->settings.localModes.active() && holdsLocalLane(m))
            return m.name + " utilise déjà le modèle local. Mettez-la en pause, ou lancez ce projet sans mode d'économie.";
    }
    if (conflict) conflict->clear();
    return {};
}

double OrchArbiter::usageShare(const std::string& project, int64_t now) {
    const std::vector<ArbiterMember> all = photo();
    if (all.size() < 2) return 1.0;
    if (sharesFrame_ != frame_) {
        sharesFrame_ = frame_;
        shares_.clear();
        double total = 0;
        for (auto& m : all) {
            const double w = m.status ? m.engine->usageWeight(m.status, now) : -1;
            if (w >= 0) shares_[m.project] = w, total += w;
        }
        for (auto& [id, share] : shares_) share = total > 0 ? share / total : 1.0 / (double)shares_.size();
    }
    if (shares_.empty()) return 1.0;
    auto it = shares_.find(project);
    return it == shares_.end() ? 0.0 : it->second;
}

double OrchArbiter::sessionGrant(const std::string& project) {
    struct Ask {
        std::string id;
        const Orchestrator* o;
        double ceiling;
    };
    std::vector<Ask> asks;
    std::string key = std::to_string(usageCeiling);
    bool mine = false;
    double top = 0, newest = 0, oldest = 1e9;  // usage actuel vu par la plus à jour et la moins à jour
    for (auto& m : photo()) {
        const Orchestrator& o = *m.engine;
        if (!o.reservesSession()) continue;
        const double ceiling = usageCeiling > 0 ? std::min(o.ceiling(), usageCeiling) : o.ceiling();
        asks.push_back({m.project, &o, ceiling});
        mine = mine || m.project == project;
        top = std::max(top, ceiling);
        newest = std::max(newest, o.windowBase + o.windowSpent);
        oldest = std::min(oldest, o.windowBase + o.windowSpent);
        key += "|" + m.project + ":" + std::to_string(o.windowSerial()) + ":" + std::to_string(o.settings.sessionShare) +
               ":" + std::to_string(o.settings.budgetEnd) + ":" + std::to_string(ceiling) +
               (o.budgetOverridden() ? ":f" : "");
    }
    if (asks.size() < 2) {
        grants_.clear();
        grantKey_.clear();
        return -1;
    }
    if (!mine) return -1;
    const bool event = key != grantKey_;
    // Entre deux événements : la mesure la moins avancée, pour ne pas compter deux fois la consommation d'une
    // orchestration qui n'a pas encore relevé sa part.
    const double usage = event ? newest : oldest;
    std::vector<double> want;
    double sum = 0;
    for (auto& a : asks) {
        const double spent = a.o->windowSpent;
        const double w = std::max(0.0, (event ? a.o->normalAllowance() : grants_[a.id]) - spent);
        want.push_back(w);
        sum += w;
    }
    const double rest = std::max(0.0, top - usage);
    const double factor = sum > rest ? rest / sum : 1.0;
    for (size_t i = 0; i < asks.size(); ++i) {
        const Ask& a = asks[i];
        const double g = a.o->windowSpent + std::min(want[i] * factor, std::max(0.0, a.ceiling - usage));
        grants_[a.id] = event ? g : std::min(grants_[a.id], g);
    }
    grantKey_ = key;
    return grants_[project];
}

bool OrchArbiter::refreshAllowed(int64_t now) {
    if (lastRefresh_ > 0 && now - lastRefresh_ < 60) return false;
    lastRefresh_ = now;
    return true;
}

}  // namespace claude
