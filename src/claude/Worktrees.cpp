#include "claude/Worktrees.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <filesystem>

#include "util/Paths.h"
#include "util/Strings.h"

namespace fs = std::filesystem;
using nlohmann::json;

namespace claude {

json isolationToJson(const IsolationSettings& s) {
    return {{"enabled", s.enabled},
            {"verifyCommand", s.verifyCommand},
            {"pushTarget", s.pushTarget},
            {"verifyTimeoutSeconds", s.verifyTimeoutSeconds},
            {"maxFixRounds", s.maxFixRounds},
            {"autoResolve", s.autoResolve},
            {"setupCommand", s.setupCommand},
            {"setupTimeoutSeconds", s.setupTimeoutSeconds},
            {"sharedDirs", s.sharedDirs}};
}

IsolationSettings isolationFromJson(const json& j) {
    IsolationSettings s;
    if (!j.is_object()) return s;
    s.enabled = j.value("enabled", s.enabled);
    s.verifyCommand = j.value("verifyCommand", s.verifyCommand);
    s.pushTarget = j.value("pushTarget", s.pushTarget);
    s.verifyTimeoutSeconds = j.value("verifyTimeoutSeconds", s.verifyTimeoutSeconds);
    s.maxFixRounds = j.value("maxFixRounds", s.maxFixRounds);
    s.autoResolve = j.value("autoResolve", s.autoResolve);
    s.setupCommand = j.value("setupCommand", s.setupCommand);
    s.setupTimeoutSeconds = j.value("setupTimeoutSeconds", s.setupTimeoutSeconds);
    if (j.contains("sharedDirs") && j["sharedDirs"].is_array()) {
        s.sharedDirs.clear();
        for (auto& d : j["sharedDirs"])
            if (d.is_string() && !util::trim(d.get<std::string>()).empty()) s.sharedDirs.push_back(d.get<std::string>());
    }
    return s;
}

const char* agentStageId(AgentStage s) {
    switch (s) {
        case AgentStage::Preparing: return "preparing";
        case AgentStage::Ready: return "ready";
        case AgentStage::Collecting: return "collecting";
        case AgentStage::Queued: return "queued";
        case AgentStage::Merging: return "merging";
        case AgentStage::Verifying: return "verifying";
        case AgentStage::Integrated: return "integrated";
        case AgentStage::Branched: return "branched";
        case AgentStage::NoChange: return "nochange";
        case AgentStage::Conflict: return "conflict";
        case AgentStage::TestsFailed: return "testsfailed";
        case AgentStage::Error: return "error";
        default: return "none";
    }
}

AgentStage agentStageFromId(const std::string& id) {
    for (AgentStage s : {AgentStage::Preparing, AgentStage::Ready, AgentStage::Collecting, AgentStage::Queued,
                         AgentStage::Merging, AgentStage::Verifying, AgentStage::Integrated, AgentStage::Branched,
                         AgentStage::NoChange,
                         AgentStage::Conflict, AgentStage::TestsFailed, AgentStage::Error})
        if (id == agentStageId(s)) return s;
    return AgentStage::None;
}

std::string agentSlug(const std::string& agent) {
    // Accents français courants translittérés ; tout le reste (espaces, ponctuation, autres octets) → « - ».
    static const std::pair<const char*, char> kMap[] = {
        {"é", 'e'}, {"è", 'e'}, {"ê", 'e'}, {"ë", 'e'}, {"É", 'e'}, {"È", 'e'}, {"à", 'a'}, {"â", 'a'}, {"ä", 'a'},
        {"À", 'a'}, {"î", 'i'}, {"ï", 'i'}, {"ô", 'o'}, {"ö", 'o'}, {"ù", 'u'}, {"û", 'u'}, {"ü", 'u'}, {"ç", 'c'},
        {"Ç", 'c'}, {"œ", 'o'}};
    std::string out;
    for (size_t i = 0; i < agent.size();) {
        unsigned char c = (unsigned char)agent[i];
        char put = '-';
        size_t len = 1;
        if (c < 0x80) {
            if (std::isalnum(c)) put = (char)std::tolower(c);
        } else {
            len = (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : (c & 0xF8) == 0xF0 ? 4 : 1;
            for (auto& [k, v] : kMap)
                if (agent.compare(i, std::strlen(k), k) == 0) put = v;
        }
        if (put != '-' || (!out.empty() && out.back() != '-')) out += put;
        i += len;
    }
    while (!out.empty() && out.back() == '-') out.pop_back();
    if (out.size() > 40) out.resize(40);
    return out.empty() ? "agent" : out;
}

bool conflictsArePureInsertions(const std::string& text) {
    enum { Out, Ours, Base, Theirs } st = Out;
    bool any = false, sawBase = false;
    for (auto& line : util::splitLines(text)) {
        if (util::startsWith(line, "<<<<<<< ")) st = Ours, any = true, sawBase = false;
        else if (st == Ours && util::startsWith(line, "|||||||")) st = Base, sawBase = true;
        else if ((st == Ours || st == Base) && util::startsWith(line, "=======")) {
            if (!sawBase) return false;  // pas de style diff3 : on ne sait pas
            st = Theirs;
        } else if (st == Theirs && util::startsWith(line, ">>>>>>> ")) st = Out;
        else if (st == Base && !util::trim(line).empty()) return false;
    }
    return any && st == Out;
}

std::vector<std::string> buildDirsIn(const std::vector<std::string>& paths) {
    std::vector<std::string> out;
    auto add = [&](std::string d) {
        if (d.empty()) return;
        if (d.back() != '/') d += '/';
        for (auto& o : out)
            if (util::startsWith(d, o)) return;  // déjà couvert par un dossier parent
        out.erase(std::remove_if(out.begin(), out.end(), [&](const std::string& o) { return util::startsWith(o, d); }),
                  out.end());
        out.push_back(d);
    };
    for (std::string p : paths) {
        std::replace(p.begin(), p.end(), '\\', '/');
        size_t slash = p.rfind('/');
        std::string dir = slash == std::string::npos ? "" : p.substr(0, slash);
        std::string name = slash == std::string::npos ? p : p.substr(slash + 1);
        if (name == "CMakeCache.txt" || name == ".ninja_log" || name == ".ninja_deps" || name == "build.ninja") {
            add(dir);
        } else if (size_t c = p.find("/CMakeFiles/"); c != std::string::npos) {
            add(p.substr(0, c));
        } else if (util::startsWith(p, "CMakeFiles/")) {
            // build dans la racine même : rien de sûr à exclure en bloc
        }
    }
    return out;
}

// ---------------------------------------------------------------------------------------------------------------
// Chemins
// ---------------------------------------------------------------------------------------------------------------

namespace {

// Première ligne d'un message de commit : 72 caractères (pas octets) au plus, coupée entre deux mots, « … » compris.
std::string commitSubject(const std::string& line) {
    constexpr size_t kMax = 72;
    size_t chars = 0, cut = 0;  // `cut` : octets des kMax - 1 premiers caractères
    for (size_t i = 0; i < line.size(); ++i) {
        if (((unsigned char)line[i] & 0xC0) == 0x80) continue;
        if (chars == kMax - 1) cut = i;
        ++chars;
    }
    if (chars <= kMax) return line;
    const size_t space = line.rfind(' ', cut);
    if (space != std::string::npos && space > 0) cut = space;  // un mot démesuré est coupé entre deux caractères
    std::string s = line.substr(0, cut);
    while (!s.empty() && std::string(" ,;:.(-").find(s.back()) != std::string::npos) s.pop_back();
    return s + "…";
}

}  // namespace

std::string Integrator::commitMessage(const std::string& agent, const std::string& title) const {
    std::string full;
    for (const std::string& l : util::splitLines(title))
        if (full = util::trim(l); !full.empty()) break;
    if (!settings.neutralCommits) full = agent + " : " + full;
    else if (full.empty()) return "chore: intégration";
    const std::string subject = commitSubject(full);
    return subject == full ? subject : subject + "\n\n" + full;  // titre coupé : entier dans le corps
}

std::string Integrator::worktreeRoot() const {
    if (repoDir.empty()) return {};
    fs::path r = util::pathFromUtf8(repoDir);
    fs::path name = r.filename();
    if (name.empty()) name = r.parent_path().filename();
    std::string s = util::pathToUtf8(r.parent_path() / (util::pathToUtf8(name) + ".agents"));
    std::replace(s.begin(), s.end(), '\\', '/');  // comme git (« C:/Dev/x ») : chemins homogènes dans le journal
    return s;
}

std::string Integrator::integDir() const {
    std::string root = worktreeRoot();
    return root.empty() ? root : root + "/_integration";
}

std::string Integrator::agentDir(const std::string& agent) const {
    std::string root = worktreeRoot();
    return root.empty() ? root : root + "/" + agentSlug(agent);
}

// Sous-dossier du projet dans le dépôt (« » si le projet est la racine) : la conversation de l'agent travaille dans
// le même sous-dossier de son worktree.
static std::string relativeIn(const std::string& projectDir, const std::string& repoDir) {
    std::error_code ec;
    fs::path p = fs::weakly_canonical(util::pathFromUtf8(projectDir), ec);
    fs::path r = fs::weakly_canonical(util::pathFromUtf8(repoDir), ec);
    fs::path rel = p.lexically_relative(r);
    std::string s = util::pathToUtf8(rel);
    std::replace(s.begin(), s.end(), '\\', '/');
    if (s == "." || s.empty() || util::startsWith(s, "..")) return {};
    return s;
}

std::string Integrator::agentWorkDir(const std::string& agent) const {
    std::string d = agentDir(agent);
    std::string rel = relativeIn(projectDir, repoDir);
    return d.empty() || rel.empty() ? d : d + "/" + rel;
}

AgentLane& Integrator::lane(const std::string& agent) {
    AgentLane& l = lanes[agent];
    if (l.agent.empty()) {
        l.agent = agent;
        l.slug = agentSlug(agent);
        l.branch = "orch/" + l.slug;
    }
    l.dir = agentDir(agent);
    return l;
}

const AgentLane* Integrator::findLane(const std::string& agent) const {
    auto it = lanes.find(agent);
    return it == lanes.end() ? nullptr : &it->second;
}

int Integrator::queuePosition(const std::string& agent) const {
    for (size_t i = 0; i < queue.size(); ++i)
        if (queue[i] == agent) return (int)i + 1;
    return 0;
}

void Integrator::setStage(AgentLane& l, AgentStage s, const std::string& detail) {
    l.stage = s;
    l.since = now_;
    l.detail = detail;
}

// ---------------------------------------------------------------------------------------------------------------
// API
// ---------------------------------------------------------------------------------------------------------------

void Integrator::begin(const std::string& dir) {
    projectDir = dir;
    repo = Repo::Checking;
    repoError.clear();
    if (!hasOp(OpKind::Repo)) addOp(OpKind::Repo, {});
}

bool Integrator::prepare(const std::string& agent, const std::string& branch) {
    if (!ready()) return false;
    AgentLane& l = lane(agent);
    if (l.stage == AgentStage::Ready && l.workBranch == branch) return true;
    if (l.stage != AgentStage::None && l.stage != AgentStage::Integrated && l.stage != AgentStage::NoChange &&
        l.stage != AgentStage::Branched && l.stage != AgentStage::Ready)
        return false;  // préparation, intégration ou erreur en cours : l'orchestrateur décide
    if (hasOp(OpKind::Prepare, agent)) return false;
    l.workBranch = branch;
    std::error_code ec;
    bool exists = fs::exists(util::pathFromUtf8(l.dir) / ".git", ec);
    const bool setupOk = l.setupDone || util::trim(settings.setupCommand).empty();
    // Même branche nommée que la tâche précédente : on la reprend telle quelle (pas de recalage).
    const bool sameNamed = !branch.empty() && l.onBranch == branch;
    if (exists && l.prepared && setupOk && l.onBranch == branch && (sameNamed || !l.needsReset)) {
        setStage(l, AgentStage::Ready);
        return true;
    }
    setStage(l, AgentStage::Preparing);
    if (!hasOp(OpKind::Prepare, agent)) addOp(OpKind::Prepare, agent);
    return false;
}

void Integrator::submit(const std::string& agent, const std::string& title, const std::string& tests) {
    AgentLane& l = lane(agent);
    l.title = title;
    l.tests = tests;
    l.commit.clear();
    l.verifyNote.clear();
    setStage(l, AgentStage::Collecting);
    if (!hasOp(OpKind::Collect, agent)) addOp(OpKind::Collect, agent);
}

void Integrator::reopen(const std::string& agent) {
    AgentLane& l = lane(agent);
    l.needsReset = false;
    setStage(l, AgentStage::Ready);
}

void Integrator::finish(const std::string& agent) {
    AgentLane& l = lane(agent);
    if (l.stage == AgentStage::Collecting || l.stage == AgentStage::Queued || l.stage == AgentStage::Merging ||
        l.stage == AgentStage::Verifying)
        return;  // intégration en cours : on ne l'abandonne pas en plein vol
    l.needsReset = true;
    // Résultat non intégré (conflit ou tests après les renvois, erreur, tâche interrompue) : sauvegardé au recalage.
    // Une tâche sur une branche nommée (Branched) a son travail committé sur cette branche : rien à sauvegarder.
    l.backup = l.stage != AgentStage::Integrated && l.stage != AgentStage::NoChange && l.stage != AgentStage::None &&
               l.stage != AgentStage::Branched;
    setStage(l, AgentStage::None);
}

void Integrator::excludeDirs(const std::vector<std::string>& dirs) {
    if (commonDir_.empty() || dirs.empty()) return;
    fs::path ex = util::pathFromUtf8(commonDir_) / "info" / "exclude";
    std::string cur;
    util::readFile(ex, cur);
    std::string add;
    for (auto& d : dirs) {
        std::string line = "/" == d.substr(0, 1) || d.find('*') != std::string::npos || d == ".claudedesk/" ? d : "/" + d;
        bool present = false;
        for (auto& l : util::splitLines(cur))
            if (util::trim(l) == line) present = true;
        if (!present) add += line + "\n";
    }
    if (add.empty()) return;
    std::error_code ec;
    fs::create_directories(ex.parent_path(), ec);
    if (!cur.empty() && cur.back() != '\n') cur += '\n';
    if (cur.find("# ClaudeDesk") == std::string::npos) cur += "# ClaudeDesk (isolation des agents)\n";
    util::writeFileAtomic(ex, cur + add);
}

// Dossiers partagés (IsolationSettings::sharedDirs) : lien du worktree de l'agent vers le dossier du projet principal.
// Rien si le worktree n'existe pas sur le disque (bancs simulés) ; un vrai dossier non vide déjà là est laissé tel quel.
void Integrator::linkSharedDirs(const std::string& agent) {
    if (settings.sharedDirs.empty() || projectDir.empty()) return;
    const std::string work = agentWorkDir(agent);
    std::error_code ec;
    if (work.empty() || !fs::is_directory(util::pathFromUtf8(work), ec)) return;
    const std::string rel = relativeIn(projectDir, repoDir);
    std::vector<std::string> excl;
    for (const std::string& raw : settings.sharedDirs) {
        std::string d = util::trim(raw);
        std::replace(d.begin(), d.end(), '\\', '/');
        while (!d.empty() && (d.back() == '/' || d.front() == '/')) d.back() == '/' ? d.pop_back() : (void)d.erase(0, 1);
        if (d.empty() || d.find("..") != std::string::npos) continue;
        // Sans « / » final : le motif couvre aussi un lien (git ne voit pas toujours une jonction comme un dossier).
        excl.push_back("/" + (rel.empty() ? d : rel + "/" + d));
        fs::path target = util::pathFromUtf8(projectDir) / util::pathFromUtf8(d);
        fs::path link = util::pathFromUtf8(work) / util::pathFromUtf8(d);
        if (util::isDirectoryLink(link)) continue;
        fs::create_directories(target, ec);
        if (fs::exists(fs::symlink_status(link, ec))) {
            if (!fs::is_directory(link, ec) || !fs::is_empty(link, ec)) {
                event(agent + " : « " + d + "/ » existe déjà dans sa copie de travail, non partagé.");
                continue;
            }
            fs::remove(link, ec);
        }
        fs::create_directories(link.parent_path(), ec);
        std::string err;
        if (!util::linkDirectory(target, link, &err)) event(agent + " : partage de « " + d + "/ » impossible — " + err, true);
    }
    excludeDirs(excl);
}

bool Integrator::hasOp(OpKind k, const std::string& agent) const {
    for (auto& o : ops_)
        if (o->kind == k && (agent.empty() || o->agent == agent) && !o->done) return true;
    return false;
}

void Integrator::addOp(OpKind k, const std::string& agent) {
    auto op = std::make_unique<Op>();
    op->kind = k;
    op->agent = agent;
    op->step = -1;  // pas encore démarrée
    ops_.push_back(std::move(op));
}

// ---------------------------------------------------------------------------------------------------------------
// Boucle
// ---------------------------------------------------------------------------------------------------------------

namespace {
struct PendingGit {
    std::string cwd;
    std::vector<std::string> args;
    std::string exe;  // vide = git
    int timeout = 300;
};
}  // namespace

// Commande git demandée par une opération : lancée tout de suite si aucune autre ne tourne, sinon au prochain tick.
// (Stockée dans op.a/op.b serait fragile : une table à part.)
static std::map<const void*, PendingGit>& pendingGit() {
    static std::map<const void*, PendingGit> m;
    return m;
}

void Integrator::startGit(Op& op, const std::string& cwd, const std::vector<std::string>& args) {
    startProc(op, gitExe, args, cwd, 300);
}

void Integrator::startProc(Op& op, const std::string& exe, const std::vector<std::string>& args, const std::string& cwd,
                           int timeoutSeconds) {
    if (!runner_) return;
    if (gitBusy_) {
        pendingGit()[&op] = {cwd, args, exe, timeoutSeconds};
        return;
    }
    gitBusy_ = true;
    // Un push ne pose jamais de question dans un terminal invisible.
    if (exe == gitExe && !args.empty() && args.front() == "push")
        op.cmd = runner_->startWithEnv(exe, args, cwd, timeoutSeconds,
                                       {{"GIT_TERMINAL_PROMPT", "0"}, {"GCM_INTERACTIVE", "never"}});
    else
        op.cmd = runner_->start(exe, args, cwd, timeoutSeconds);
}

bool Integrator::verifying() const {
    return std::any_of(ops_.begin(), ops_.end(), [](const std::unique_ptr<Op>& o) { return o->verifying && !o->done; });
}

std::string Integrator::verifyWait() const {
    const bool waiting =
        std::any_of(ops_.begin(), ops_.end(), [](const std::unique_ptr<Op>& o) { return o->waitingVerify && !o->done; });
    return waiting ? verifyWaitNote_ : std::string();
}

bool Integrator::verifyMustWait(Op& op, std::string& why) {
    why = verifyHeld_ ? verifyHeld_() : std::string();
    if (!why.empty()) verifyWaitNote_ = why;
    op.waitingVerify = !why.empty();
    return op.waitingVerify;
}

void Integrator::tick(CommandRunner& runner, int64_t now, std::function<std::string()> verifyHeld) {
    verifyHeld_ = std::move(verifyHeld);
    struct Forget {  // le rappel ne vaut que pendant ce tick
        std::function<std::string()>& f;
        ~Forget() { f = nullptr; }
    } forget{verifyHeld_};
    runner_ = &runner;
    now_ = now;
    // Reprise après rechargement : les étapes interrompues repartent.
    if (ready())
        for (auto& [name, l] : lanes) {
            if (l.stage == AgentStage::Collecting && !hasOp(OpKind::Collect, name)) addOp(OpKind::Collect, name);
            if (l.stage == AgentStage::Preparing && !hasOp(OpKind::Prepare, name)) addOp(OpKind::Prepare, name);
            if (l.stage == AgentStage::Queued && !queuePosition(name) && !hasOp(OpKind::Merge, name)) queue.push_back(name);
        }
    // Commandes finies
    for (auto& op : ops_) {
        if (op->done || op->cmd == 0) continue;
        CommandResult r;
        if (!runner.poll(op->cmd, r)) continue;
        op->cmd = 0;
        gitBusy_ = false;
        run(*op, &r);
    }
    // Vérifications en cours, démarrages, commandes en attente du verrou git
    for (size_t i = 0; i < ops_.size(); ++i) {
        Op& op = *ops_[i];
        if (op.done || op.cmd != 0) continue;
        auto pg = pendingGit().find(&op);
        if (pg != pendingGit().end()) {
            if (gitBusy_) continue;
            PendingGit p = pg->second;
            pendingGit().erase(pg);
            startProc(op, p.exe.empty() ? gitExe : p.exe, p.args, p.cwd, p.timeout);
            continue;
        }
        if (op.step == -1) {
            if (op.kind != OpKind::Repo && !ready()) continue;
            if (gitBusy_) continue;
            op.step = 0;
            run(op, nullptr);
        } else if (op.verifying || op.waitingVerify) {
            run(op, nullptr);
        }
    }
    for (auto& op : ops_)
        if (op->done) pendingGit().erase(op.get());
    ops_.erase(std::remove_if(ops_.begin(), ops_.end(), [](const std::unique_ptr<Op>& o) { return o->done; }), ops_.end());
    if (!ready()) return;
    // File de fusion : une à la fois, jamais pendant l'avance de la cible (même worktree _integration).
    if (!queue.empty() && !hasOp(OpKind::Merge) && !hasOp(OpKind::Target)) {
        std::string agent = queue.front();
        queue.pop_front();
        addOp(OpKind::Merge, agent);
        AgentLane& l = lane(agent);
        setStage(l, AgentStage::Merging);
    }
    // Avance de la cible : après une intégration (pokeTarget), puis toutes les 15 s tant qu'elle attend.
    bool due = lastTargetCheck == 0 || (pendingForTarget > 0 && now - lastTargetCheck >= 15);
    if (due && !hasOp(OpKind::Merge) && !hasOp(OpKind::Target) && !verifiedHead.empty()) {
        lastTargetCheck = now;
        addOp(OpKind::Target, {});
    }
}

void Integrator::run(Op& op, const CommandResult* r) {
    switch (op.kind) {
        case OpKind::Repo: runRepo(op, r); break;
        case OpKind::Prepare: runPrepare(op, r); break;
        case OpKind::Collect: runCollect(op, r); break;
        case OpKind::Merge: runMerge(op, r); break;
        case OpKind::Target: runTarget(op, r); break;
    }
}

static std::string firstLines(const std::string& text, size_t n) {
    std::string out;
    size_t k = 0;
    for (auto& l : util::splitLines(text)) {
        if (util::trim(l).empty()) continue;
        out += (out.empty() ? "" : "\n") + l;
        if (++k >= n) break;
    }
    return out;
}

static std::string gitFailure(const CommandResult& r) {
    std::string m = !r.error.empty() ? r.error : firstLines(r.output, 4);
    return m.empty() ? "git a échoué (code " + std::to_string(r.exitCode) + ")" : m;
}

// --- Dépôt : racine, branche cible, branche et worktree d'intégration -------------------------------------------
void Integrator::runRepo(Op& op, const CommandResult* r) {
    auto fail = [&](const std::string& why) {
        repo = Repo::Error;
        repoError = why;
        event("Isolation des agents impossible : " + why, true);
        op.done = true;
    };
    for (;;) {
        switch (op.step) {
            case 0:
                if (!r) return startGit(op, projectDir, {"rev-parse", "--show-toplevel"});
                if (!r->ok()) return fail("« " + projectDir + " » n'est pas dans un dépôt git (réglage « Dossier du dépôt », Réglages › Exécution)");
                repoDir = util::trim(r->output);
                op.step = 1, r = nullptr;
                continue;
            case 1:
                if (!r) return startGit(op, repoDir, {"symbolic-ref", "--short", "HEAD"});
                if (!r->ok()) return fail("le dépôt n'est sur aucune branche (HEAD détachée)");
                if (target.empty()) target = util::trim(r->output);
                op.step = 2, r = nullptr;
                continue;
            case 2:
                if (!r) return startGit(op, repoDir, {"rev-parse", "--git-common-dir"});
                if (r->ok()) {
                    // Le build de vérification (_integration/.claudedesk/build) et les dossiers de build des agents
                    // ne doivent jamais être committés : info/exclude est commun à tous les worktrees.
                    fs::path common = util::pathFromUtf8(util::trim(r->output));
                    if (common.is_relative()) common = util::pathFromUtf8(repoDir) / common;
                    commonDir_ = util::pathToUtf8(common);
                    excludeDirs({".claudedesk/", "build-*/", "cmake-build-*/"});
                }
                op.step = 3, r = nullptr;
                continue;
            case 3:
                if (!r) return startGit(op, repoDir, {"rev-parse", "--verify", "--quiet", "refs/heads/" + integBranch});
                op.step = r->ok() ? 5 : 4, r = nullptr;
                continue;
            case 4:
                if (!r) return startGit(op, repoDir, {"branch", integBranch, target});
                if (!r->ok()) return fail("création de " + integBranch + " : " + gitFailure(*r));
                event("Branche de fusion « " + integBranch + " » créée depuis « " + target + " ».");
                op.step = 5, r = nullptr;
                continue;
            case 5: {
                std::error_code ec;
                op.step = fs::exists(util::pathFromUtf8(integDir()) / ".git", ec) ? 8 : 6;
                continue;
            }
            case 6:
                if (!r) return startGit(op, repoDir, {"worktree", "prune"});
                op.step = 7, r = nullptr;
                continue;
            case 7:
                if (!r) return startGit(op, repoDir, {"worktree", "add", integDir(), integBranch});
                if (!r->ok()) return fail("copie de fusion : " + gitFailure(*r));
                op.step = util::trim(settings.setupCommand).empty() ? 8 : 11, r = nullptr;
                continue;
            case 11: {
                // Worktree d'intégration neuf : même préparation que ceux des agents (la vérification y tourne).
                std::string rel = relativeIn(projectDir, repoDir);
                std::string dir = integDir() + (rel.empty() ? "" : "/" + rel);
                if (!r) {
#ifdef _WIN32
                    return startProc(op, "cmd.exe", {"/d", "/s", "/c", settings.setupCommand}, dir,
                                     settings.setupTimeoutSeconds);
#else
                    return startProc(op, "/bin/sh", {"-c", settings.setupCommand}, dir, settings.setupTimeoutSeconds);
#endif
                }
                if (!r->ok())
                    return fail("préparation de la copie de fusion en échec (code " + std::to_string(r->exitCode) +
                                ")" + (r->error.empty() ? "" : " : " + r->error) + "\n" + firstLines(r->output, 8));
                event("Copie de fusion préparée (commande du projet).");
                op.step = 8, r = nullptr;
                continue;
            }
            case 8:
                if (!r) return startGit(op, integDir(), {"rev-parse", "HEAD"});
                if (!r->ok()) return fail("copie de fusion illisible : " + gitFailure(*r));
                op.a = util::trim(r->output);
                // Une fusion non vérifiée (ClaudeDesk fermé en pleine vérification) est retirée.
                op.step = (!verifiedHead.empty() && verifiedHead != op.a) ? 9 : 10;
                if (op.step == 10) verifiedHead = op.a;
                r = nullptr;
                continue;
            case 9:
                if (!r) return startGit(op, integDir(), {"reset", "--hard", "-q", verifiedHead});
                if (!r->ok()) verifiedHead = op.a;
                op.step = 10, r = nullptr;
                continue;
            case 10:
                if (!r) return startGit(op, integDir(), {"clean", "-fdq"});
                repo = Repo::Ready;
                for (auto& [name, l] : lanes) l.dir = agentDir(name);
                event("Isolation des agents prête : copies de travail dans « " + worktreeRoot() + " », cible « " + target + " ».");
                op.done = true;
                return;
        }
        return;
    }
}

// --- Préparation du worktree d'un agent ------------------------------------------------------------------------
void Integrator::runPrepare(Op& op, const CommandResult* r) {
    AgentLane& l = lane(op.agent);
    auto fail = [&](const std::string& why) {
        setStage(l, AgentStage::Error, why);
        event(op.agent + " : copie de travail impossible — " + why, true);
        op.done = true;
    };
    for (;;) {
        switch (op.step) {
            case 0: {
                std::error_code ec;
                op.step = fs::exists(util::pathFromUtf8(l.dir) / ".git", ec) ? 10 : 1;
                continue;
            }
            case 1:
                if (!r) return startGit(op, repoDir, {"worktree", "prune"});
                op.step = 2, r = nullptr;
                continue;
            case 2:
                if (!r) return startGit(op, repoDir, {"worktree", "add", "-B", l.branch, l.dir, integBranch});
                if (!r->ok()) return fail(gitFailure(*r));
                event(op.agent + " : copie de travail créée (" + l.branch + ").");
                l.onBranch.clear();
                l.setupDone = false;
                op.step = l.workBranch.empty() ? 18 : 16, r = nullptr;
                continue;
            // Worktree existant : sauvegarde de ce qui n'a pas été intégré, puis recalage sur l'intégration.
            case 10:
                if (!r) return startGit(op, l.dir, {"status", "--porcelain"});
                op.step = (r->ok() && !util::trim(r->output).empty()) ? 11 : 13, r = nullptr;
                if (op.step == 11) op.b = "dirty";
                continue;
            case 11:
                if (!r) return startGit(op, l.dir, {"add", "-A"});
                op.step = 12, r = nullptr;
                continue;
            case 12:
                if (!r) return startGit(op, l.dir, {"commit", "-q", "-m", op.agent + " : travail non intégré (sauvegarde)"});
                op.step = 13, r = nullptr;
                continue;
            case 13:
                // Travail non intégré (tâche en échec, modification hors tâche) : branche de sauvegarde avant recalage.
                op.step = (op.b == "dirty" || l.backup) ? 14 : (l.workBranch.empty() ? 15 : 16);
                continue;
            case 14: {
                std::string backup = "orch/rejet/" + l.slug + "-" + std::to_string(++l.rejects);
                if (!r) return startGit(op, l.dir, {"branch", "-f", backup, "HEAD"});
                event(op.agent + " : travail non intégré sauvegardé dans « " + backup + " ».", true);
                l.backup = false;
                op.step = l.workBranch.empty() ? 15 : 16, r = nullptr;
                continue;
            }
            case 15:
                // Recalage sur l'intégration, en revenant sur sa branche orch/<agent> si une tâche l'avait mis sur une
                // branche nommée (checkout -B = reset --hard quand on y est déjà).
                if (!r) return startGit(op, l.dir, {"checkout", "-q", "-f", "-B", l.branch, integBranch});
                if (!r->ok()) return fail("recalage sur " + integBranch + " : " + gitFailure(*r));
                l.backup = false;
                l.onBranch.clear();
                op.step = 18, r = nullptr;
                continue;
            // Branche nommée : reprise si elle existe, sinon créée depuis l'état intégré.
            case 16:
                if (!r)
                    return startGit(op, l.dir, {"rev-parse", "--verify", "--quiet", "refs/heads/" + l.workBranch});
                op.step = r->ok() ? 17 : 19, r = nullptr;
                continue;
            case 17:
                if (!r) return startGit(op, l.dir, {"checkout", "-q", l.workBranch});
                if (!r->ok())
                    return fail("branche « " + l.workBranch + " » : " + gitFailure(*r) +
                                " (déjà extraite dans un autre worktree ?)");
                event(op.agent + " : reprend la branche « " + l.workBranch + " ».");
                l.onBranch = l.workBranch;
                op.step = 18, r = nullptr;
                continue;
            case 19:
                if (!r) return startGit(op, l.dir, {"checkout", "-q", "-b", l.workBranch, integBranch});
                if (!r->ok()) return fail("création de la branche « " + l.workBranch + " » : " + gitFailure(*r));
                event(op.agent + " : branche « " + l.workBranch + " » créée depuis " + integBranch + ".");
                l.onBranch = l.workBranch;
                op.step = 18, r = nullptr;
                continue;
            // Commande de préparation du projet, une fois par worktree.
            case 18: {
                if (l.setupDone || util::trim(settings.setupCommand).empty()) {
                    op.step = 20;
                    continue;
                }
                if (!r) {
#ifdef _WIN32
                    return startProc(op, "cmd.exe", {"/d", "/s", "/c", settings.setupCommand}, agentWorkDir(op.agent),
                                     settings.setupTimeoutSeconds);
#else
                    return startProc(op, "/bin/sh", {"-c", settings.setupCommand}, agentWorkDir(op.agent),
                                     settings.setupTimeoutSeconds);
#endif
                }
                if (!r->ok()) {
                    auto all = util::splitLines(r->output);
                    std::string tail;
                    for (size_t i = all.size() > 8 ? all.size() - 8 : 0; i < all.size(); ++i) tail += all[i] + "\n";
                    return fail("commande de préparation en échec (code " + std::to_string(r->exitCode) + ")" +
                                (r->error.empty() ? "" : " : " + r->error) + (tail.empty() ? "" : "\n" + tail));
                }
                l.setupDone = true;
                event(op.agent + " : copie de travail préparée (commande du projet).");
                op.step = 20, r = nullptr;
                continue;
            }
            case 20:
                linkSharedDirs(op.agent);
                l.prepared = true;
                l.needsReset = false;
                setStage(l, AgentStage::Ready);
                op.done = true;
                return;
        }
        return;
    }
}

// --- Fin de tâche : commit du travail de l'agent dans son worktree ----------------------------------------------
void Integrator::runCollect(Op& op, const CommandResult* r) {
    AgentLane& l = lane(op.agent);
    auto fail = [&](const std::string& why) {
        setStage(l, AgentStage::Error, why);
        event(op.agent + " : commit impossible — " + why, true);
        op.done = true;
    };
    for (;;) {
        switch (op.step) {
            case 0:
                if (!r) return startGit(op, l.dir, {"status", "--porcelain"});
                if (!r->ok()) return fail(gitFailure(*r));
                op.step = util::trim(r->output).empty() ? 5 : 1, r = nullptr;
                if (op.step == 5) op.b = "clean";
                continue;
            case 1:
                if (!r) return startGit(op, l.dir, {"add", "-A"});
                if (!r->ok()) return fail(gitFailure(*r));
                op.step = 2, r = nullptr;
                continue;
            case 2: {
                if (!r) return startGit(op, l.dir, {"diff", "--cached", "--name-only", "-z"});  // noms bruts, accents compris
                size_t n = 0;
                std::vector<std::string> names;
                for (size_t at = 0, end; at < r->output.size(); at = end + 1) {
                    end = std::min(r->output.find('\0', at), r->output.size());
                    const std::string name = r->output.substr(at, end - at);
                    if (!util::trim(name).empty()) {
                        ++n;
                        names.push_back(name);
                    }
                }
                // Chemins rapportés au dossier du projet (sous-dossier du dépôt compris), comme les fichiers réservés.
                std::string sub = relativeIn(projectDir, repoDir);
                std::replace(sub.begin(), sub.end(), '\\', '/');
                if (sub == ".") sub.clear();
                if (!sub.empty() && sub.back() != '/') sub += '/';
                for (const std::string& f : names)
                    l.changed.push_back(!sub.empty() && util::startsWith(f, sub) ? f.substr(sub.size()) : f);
                // Dossier de build créé par l'agent (build-dates/…) : jamais committé. Banc du 07/12 : deux dossiers
                // de build fusionnés dans main, un cycle du cerveau pour les retirer.
                op.buildDirs = buildDirsIn(names);
                if (!op.buildDirs.empty()) {
                    op.step = 6, r = nullptr;
                    continue;
                }
                // Garde-fou : un dossier de build ou de dépendances non ignoré enverrait des milliers de fichiers.
                if (n > 400) {
                    op.a = std::to_string(n);
                    op.step = 3, r = nullptr;
                    continue;
                }
                op.step = 4, r = nullptr;
                continue;
            }
            case 3:
                if (!r) return startGit(op, l.dir, {"reset", "-q"});
                return fail(op.a + " fichiers à committer : un dossier de build ou de dépendances n'est sans doute pas "
                            "ignoré (.gitignore)");
            case 4:
                if (!r) return startGit(op, l.dir, {"commit", "-q", "-m", commitMessage(op.agent, l.title)});
                if (!r->ok()) return fail(gitFailure(*r));
                op.step = 5, r = nullptr;
                continue;
            case 6: {
                if (!r) {
                    std::vector<std::string> args = {"rm", "-r", "-q", "--cached", "--ignore-unmatch", "--"};
                    for (auto& d : op.buildDirs) args.push_back(d.substr(0, d.size() - 1));
                    return startGit(op, l.dir, args);
                }
                excludeDirs(op.buildDirs);
                std::string list;
                for (auto& d : op.buildDirs) list += (list.empty() ? "" : ", ") + d;
                event(op.agent + " : dossier(s) de build écarté(s) du commit et ignoré(s) : " + list + ".");
                op.buildDirs.clear();
                op.step = 2, r = nullptr;  // recompte sans eux
                continue;
            }
            case 5:
                // Branche nommée : le travail reste sur la branche, pas de fusion (le cerveau décidera).
                if (!l.workBranch.empty()) {
                    op.step = 7;
                    continue;
                }
                // Changements de la branche depuis son départ de l'intégration ?
                if (!r) return startGit(op, l.dir, {"diff", "--quiet", integBranch + "...HEAD"});
                if (r->exitCode == 0 && r->error.empty()) {
                    setStage(l, AgentStage::NoChange);
                } else if (r->exitCode != 1) {
                    return fail(gitFailure(*r));
                } else {
                    setStage(l, AgentStage::Queued);
                    if (!queuePosition(op.agent)) queue.push_back(op.agent);
                }
                op.done = true;
                return;
            case 7:
                if (!r) return startGit(op, l.dir, {"rev-parse", "--short=8", "HEAD"});
                l.commit = util::trim(r->output);
                setStage(l, AgentStage::Branched, op.b == "clean" ? "aucune modification dans cette tâche" : "");
                event(op.agent + " : travail enregistré sur « " + l.workBranch + " » (" + l.commit + "), non fusionné.");
                op.done = true;
                return;
        }
        return;
    }
}

// --- Vérification -----------------------------------------------------------------------------------------------
void Integrator::startVerify(Op& op, const std::string& tests) {
    std::string rel = relativeIn(projectDir, repoDir);
    std::string dir = integDir() + (rel.empty() ? "" : "/" + rel);
    op.verifying = true;
    op.verifier.reset();
    op.verifyCmd = 0;
    if (!util::trim(settings.verifyCommand).empty()) {
#ifdef _WIN32
        op.verifyCmd = runner_->start("cmd.exe", {"/d", "/s", "/c", settings.verifyCommand}, dir, settings.verifyTimeoutSeconds);
#else
        op.verifyCmd = runner_->start("/bin/sh", {"-c", settings.verifyCommand}, dir, settings.verifyTimeoutSeconds);
#endif
        return;
    }
    std::error_code ec;
    if (fs::is_regular_file(util::pathFromUtf8(dir) / "CMakeLists.txt", ec)) {
        VerifyRequest req;
        req.projectDir = dir;
        req.strictWarnings = false;
        req.unitTests = true;
        req.runHidden = false;
        req.sanitizers = false;
        req.unitFilter = tests;
        req.stepTimeoutSeconds = settings.verifyTimeoutSeconds;
        op.verifier = std::make_unique<Verifier>(*runner_, req);
        op.b = tests;
    }
}

bool Integrator::pollVerify(Op& op, bool& ok, std::string& note, std::string& summary) {
    if (op.verifyCmd) {
        CommandResult r;
        if (!runner_->poll(op.verifyCmd, r)) return false;
        op.verifyCmd = 0;
        op.verifying = false;
        ok = r.ok();
        note = ok ? "vérifiée (commande du projet)" : "commande de vérification en échec";
        if (!ok) {
            std::vector<std::string> lines = compilerErrors(r.output);
            for (auto& l : testFailureLines(r.output)) lines.push_back(l);
            if (lines.empty()) {
                auto all = util::splitLines(r.output);
                for (size_t i = all.size() > 25 ? all.size() - 25 : 0; i < all.size(); ++i) lines.push_back(all[i]);
            }
            if (!r.error.empty()) lines.insert(lines.begin(), r.error);
            for (auto& l : lines) summary += l + "\n";
        }
        return true;
    }
    if (op.verifier) {
        op.verifier->tick();
        if (!op.verifier->done()) return false;
        const VerifyResult& res = op.verifier->result();
        bool noTests = false;
        for (auto& c : res.checks)
            if (c.name == "unit_tests" && c.status == CheckStatus::Failed && c.detail == "aucun test trouvé") noTests = true;
        if (noTests && !op.b.empty()) {
            // Le filtre du cerveau ne correspond à aucun test : toute la suite.
            event(op.agent + " : aucun test ne correspond à « " + op.b + " » — toute la suite est lancée.");
            startVerify(op, {});
            op.b.clear();
            return false;
        }
        op.verifying = false;
        if (noTests) {
            ok = true;
            note = "compilée (le projet n'a aucun test)";
            return true;
        }
        ok = res.success();
        note = res.unitTotal > 0 ? std::to_string(res.unitPassed) + "/" + std::to_string(res.unitTotal) + " tests" +
                                       (op.b.empty() ? "" : " (filtre « " + op.b + " »)")
                                 : (ok ? "compilée" : "compilation en échec");
        summary = res.summary;
        return true;
    }
    op.verifying = false;
    ok = true;
    note = "non vérifiée (ni commande de vérification ni CMakeLists.txt)";
    return true;
}

// --- Fusion squash dans orch/integration, puis vérification ----------------------------------------------------
void Integrator::runMerge(Op& op, const CommandResult* r) {
    AgentLane& l = lane(op.agent);
    const std::string dir = integDir();
    for (;;) {
        switch (op.step) {
            case 0:
                if (!r) return startGit(op, dir, {"reset", "--hard", "-q", verifiedHead});
                op.step = 1, r = nullptr;
                continue;
            case 1:
                if (!r) return startGit(op, dir, {"clean", "-fdq"});
                op.step = 2, r = nullptr;
                continue;
            case 2:
                // diff3 : la base commune apparaît dans les blocs de conflit (ajouts purs = base vide).
                if (!r) return startGit(op, dir, {"-c", "merge.conflictStyle=diff3", "merge", "--squash", l.branch});
                if (!r->ok()) {
                    op.a = firstLines(r->output, 6);
                    op.step = 20, r = nullptr;
                    continue;
                }
                op.step = 3, r = nullptr;
                continue;
            case 3:
                if (!r) return startGit(op, dir, {"diff", "--cached", "--quiet"});
                if (r->exitCode == 0 && r->error.empty()) {  // déjà intégré
                    setStage(l, AgentStage::NoChange);
                    op.done = true;
                    return;
                }
                op.step = 4, r = nullptr;
                continue;
            case 4:
                if (!r)
                    return startGit(op, dir, {"commit", "-q", "-m",
                                              commitMessage(op.agent, l.title) +
                                                  (op.unionTried ? (settings.neutralCommits
                                                                        ? "\n\nConflit résolu par fusion union : "
                                                                        : "\n\nConflit résolu par fusion union (ClaudeDesk) : ") +
                                                                       op.files
                                                                 : std::string())});
                if (!r->ok()) {
                    op.a = gitFailure(*r);
                    op.step = 30, r = nullptr;
                    continue;
                }
                op.step = 5, r = nullptr;
                continue;
            case 5:
                if (std::string why; verifyMustWait(op, why)) {
                    if (l.detail != why) setStage(l, AgentStage::Verifying, why);
                    return;
                }
                setStage(l, AgentStage::Verifying);
                // Fusion union : fichiers partagés touchés d'office → suite complète (banc du 07/12 : filtre « nombres »).
                startVerify(op, op.unionTried ? std::string() : l.tests);
                op.step = 6;
                return;
            case 6: {
                bool ok = false;
                std::string note, summary;
                if (!pollVerify(op, ok, note, summary)) return;
                l.verifyNote = note;
                if (!ok) {
                    op.a = summary;
                    op.step = op.unionTried ? 41 : 40;  // union refusée : le conflit revient à l'agent
                    continue;
                }
                if (op.unionTried) l.verifyNote += " · conflit résolu par fusion union (" + op.files + ")";
                op.step = 7;
                continue;
            }
            case 7:
                if (!r) return startGit(op, dir, {"rev-parse", "HEAD"});
                verifiedHead = util::trim(r->output);
                l.commit = verifiedHead.substr(0, 8);
                setStage(l, AgentStage::Integrated);
                event("✓ " + op.agent + " intégré dans " + integBranch + " (" + l.commit + ", " + l.verifyNote + ").");
                pokeTarget();
                op.done = true;
                return;
            // Conflit : fichiers en conflit, puis retour à la tête vérifiée.
            case 20:
                if (!r) return startGit(op, dir, {"diff", "--name-only", "--diff-filter=U"});
                op.b = util::trim(r->output);
                // Fusion union seulement si chaque conflit n'est fait que d'ajouts des deux côtés (base vide) : deux
                // agents qui MODIFIENT la même ligne garderaient sinon les deux versions.
                op.unionSafe = !op.b.empty();
                for (auto& f : util::splitLines(op.b)) {
                    if (util::trim(f).empty()) continue;
                    std::string text;
                    if (!util::readFile(util::pathFromUtf8(dir) / util::pathFromUtf8(util::trim(f)), text) ||
                        !conflictsArePureInsertions(text))
                        op.unionSafe = false;
                }
                op.step = 21, r = nullptr;
                continue;
            case 21:
                if (!r) return startGit(op, dir, {"reset", "--hard", "-q", verifiedHead});
                {
                    std::string files;
                    for (auto& f : util::splitLines(op.b))
                        if (!util::trim(f).empty()) files += (files.empty() ? "" : ", ") + util::trim(f);
                    if (settings.autoResolve && !op.unionTried && op.unionSafe && !files.empty()) {
                        // Nouvel essai en fusion « union » (lignes des deux côtés gardées), puis vérification.
                        op.unionTried = true;
                        op.files = files;
                        op.step = 22, r = nullptr;
                        continue;
                    }
                    setStage(l, AgentStage::Conflict, files.empty() ? (op.files.empty() ? op.a : op.files) : files);
                    event("⚠ " + op.agent + " : conflit de fusion" + (files.empty() ? "" : " (" + files + ")") + ".", true);
                }
                op.done = true;
                return;
            case 22: {
                std::string attr = worktreeRoot() + "/.union-attributes";
                if (!r) {
                    util::writeFileAtomic(util::pathFromUtf8(attr), "* merge=union\n");
                    return startGit(op, dir, {"-c", "core.attributesFile=" + attr, "merge", "--squash", l.branch});
                }
                if (!r->ok()) {  // même en union (fichier binaire…) : conflit pour l'agent
                    op.b.clear();
                    op.step = 21, r = nullptr;
                    continue;
                }
                event(op.agent + " : conflit (" + op.files + ") résolu par fusion union, à vérifier.");
                op.step = 3, r = nullptr;
                continue;
            }
            case 30:
                if (!r) return startGit(op, dir, {"reset", "--hard", "-q", verifiedHead});
                setStage(l, AgentStage::Error, "commit de fusion impossible : " + op.a);
                event(op.agent + " : commit de fusion impossible — " + op.a, true);
                op.done = true;
                return;
            case 41:
                if (!r) return startGit(op, dir, {"reset", "--hard", "-q", verifiedHead});
                setStage(l, AgentStage::Conflict, op.files);
                event("⚠ " + op.agent + " : conflit (" + op.files + ") — la fusion union ne passe pas la vérification.", true);
                op.done = true;
                return;
            case 40:
                if (!r) return startGit(op, dir, {"reset", "--hard", "-q", verifiedHead});
                setStage(l, AgentStage::TestsFailed, op.a);
                event("⚠ " + op.agent + " : vérification en échec après fusion (" + l.verifyNote + ") — retirée.", true);
                op.done = true;
                return;
        }
        return;
    }
}

// --- Avance de la branche cible ---------------------------------------------------------------------------------
void Integrator::runTarget(Op& op, const CommandResult* r) {
    const std::string dir = integDir();
    for (;;) {
        switch (op.step) {
            case 0:
                if (!r) return startGit(op, repoDir, {"rev-list", "--count", target + ".." + integBranch});
                pendingForTarget = r->ok() ? std::atoi(util::trim(r->output).c_str()) : 0;
                if (pendingForTarget == 0) {
                    targetNote.clear();
                    targetBlocked = false;
                    op.done = true;
                    return;
                }
                op.step = 1, r = nullptr;
                continue;
            case 1:
                if (!r) return startGit(op, repoDir, {"symbolic-ref", "--short", "HEAD"});
                if (util::trim(r->output) != target) {
                    targetNote = "vous êtes sur la branche « " + util::trim(r->output) + " », pas sur « " + target + " »";
                    op.done = true;
                    return;
                }
                op.step = 2, r = nullptr;
                continue;
            case 2:
                if (!r) return startGit(op, repoDir, {"status", "--porcelain", "--untracked-files=no"});
                if (!r->ok() || !util::trim(r->output).empty()) {
                    targetNote = "votre arbre a des modifications non committées";
                    op.done = true;
                    return;
                }
                op.step = 3, r = nullptr;
                continue;
            case 3:
                if (!r) return startGit(op, repoDir, {"merge-base", "--is-ancestor", target, integBranch});
                op.step = r->exitCode == 0 ? 4 : 10, r = nullptr;
                continue;
            case 4:
                if (!r) return startGit(op, repoDir, {"merge", "--ff-only", "-q", integBranch});
                if (!r->ok()) {
                    targetNote = "avance impossible : " + gitFailure(*r);
                    op.done = true;
                    return;
                }
                event("« " + target + " » avancée de " + std::to_string(pendingForTarget) + " fusion(s).", true);
                pendingForTarget = 0;
                targetNote.clear();
                targetBlocked = false;
                if (!settings.pushTarget) {
                    op.done = true;
                    return;
                }
                op.step = 5, r = nullptr;
                continue;
            case 5:
                if (!r) return startGit(op, repoDir, {"push", "-q"});
                event(r->ok() ? "« " + target + " » poussée." : "Push de « " + target + " » en échec : " + gitFailure(*r), !r->ok());
                op.done = true;
                return;
            // La cible a reçu des commits de l'humain : l'intégration est rebasée dessus, puis revérifiée.
            case 10:
                if (targetBlocked) {
                    op.done = true;  // déjà signalé : on attend l'humain
                    return;
                }
                op.a = verifiedHead;
                if (!r) return startGit(op, dir, {"rebase", "-q", target});
                if (!r->ok()) {
                    op.step = 11, r = nullptr;
                    continue;
                }
                op.step = 12, r = nullptr;
                continue;
            case 11:
                if (!r) return startGit(op, dir, {"rebase", "--abort"});
                targetBlocked = true;
                targetNote = "conflit entre vos commits sur « " + target + " » et l'intégration : à résoudre à la main";
                event("⚠ " + targetNote + ".", true);
                op.done = true;
                return;
            case 12:
                if (std::string why; verifyMustWait(op, why)) return;
                startVerify(op, {});
                op.step = 13;
                return;
            case 13: {
                bool ok = false;
                std::string note, summary;
                if (!pollVerify(op, ok, note, summary)) return;
                if (!ok) {
                    op.b = note;
                    op.step = 15;
                    continue;
                }
                op.step = 14;
                continue;
            }
            case 14:
                if (!r) return startGit(op, dir, {"rev-parse", "HEAD"});
                verifiedHead = util::trim(r->output);
                event("Fusion rebasée sur vos commits de « " + target + " » et revérifiée.");
                op.step = 0, r = nullptr;
                continue;
            case 15:
                if (!r) return startGit(op, dir, {"reset", "--hard", "-q", op.a});
                targetBlocked = true;
                targetNote = "rebasée sur vos commits, l'intégration ne passe plus la vérification (" + op.b + ")";
                event("⚠ " + targetNote + ".", true);
                op.done = true;
                return;
        }
        return;
    }
}

// ---------------------------------------------------------------------------------------------------------------
// Sauvegarde
// ---------------------------------------------------------------------------------------------------------------

json Integrator::toJson() const {
    json j = stateJson();
    if (!repoSetting.empty()) j["repoSetting"] = repoSetting;
    if (!parked_.empty()) j["parked"] = parked_;
    return j;
}

void Integrator::fromJson(const json& j) {
    if (!j.is_object()) return;
    repoSetting = j.value("repoSetting", "");
    parked_ = j.contains("parked") && j["parked"].is_object() ? j["parked"] : json::object();
    loadState(j);
}

void Integrator::switchRepo(const std::string& setting) {
    if (setting == repoSetting) return;
    parked_[repoSetting] = stateJson();
    repoSetting = setting;
    target.clear();
    verifiedHead.clear();
    lanes.clear();
    queue.clear();
    projectDir.clear();
    repoDir.clear();
    commonDir_.clear();
    targetNote.clear();
    targetBlocked = false;
    pendingForTarget = 0;
    lastTargetCheck = 0;
    repoError.clear();
    repo = Repo::Unknown;
    if (parked_.contains(setting)) {
        loadState(parked_[setting]);
        parked_.erase(setting);
    }
}

json Integrator::stateJson() const {
    json jl = json::object();
    for (auto& [name, l] : lanes)
        jl[name] = {{"stage", agentStageId(l.stage)}, {"since", l.since},     {"title", l.title},
                    {"tests", l.tests},               {"detail", l.detail},   {"commit", l.commit},
                    {"verifyNote", l.verifyNote},     {"prepared", l.prepared}, {"needsReset", l.needsReset},
                    {"rejects", l.rejects},           {"backup", l.backup},
                    {"setupDone", l.setupDone},       {"workBranch", l.workBranch}, {"onBranch", l.onBranch}};
    json q = json::array();
    for (auto& a : queue) q.push_back(a);
    return {{"target", target}, {"verifiedHead", verifiedHead}, {"lanes", jl}, {"queue", q}};
}

void Integrator::loadState(const json& j) {
    if (!j.is_object()) return;
    target = j.value("target", target);
    verifiedHead = j.value("verifiedHead", verifiedHead);
    lanes.clear();
    queue.clear();
    if (j.contains("lanes") && j["lanes"].is_object())
        for (auto& [name, v] : j["lanes"].items()) {
            AgentLane& l = lane(name);
            l.stage = agentStageFromId(v.value("stage", "none"));
            l.since = v.value("since", (int64_t)0);
            l.title = v.value("title", "");
            l.tests = v.value("tests", "");
            l.detail = v.value("detail", "");
            l.commit = v.value("commit", "");
            l.verifyNote = v.value("verifyNote", "");
            l.prepared = v.value("prepared", false);
            l.needsReset = v.value("needsReset", true);
            l.rejects = v.value("rejects", 0);
            l.backup = v.value("backup", false);
            l.setupDone = v.value("setupDone", false);
            l.workBranch = v.value("workBranch", "");
            l.onBranch = v.value("onBranch", "");
            // Fusion ou vérification interrompue : elle repart de la file (la tête vérifiée est restaurée).
            if (l.stage == AgentStage::Merging || l.stage == AgentStage::Verifying) l.stage = AgentStage::Queued;
        }
    if (j.contains("queue") && j["queue"].is_array())
        for (auto& a : j["queue"])
            if (a.is_string()) queue.push_back(a.get<std::string>());
    repo = Repo::Unknown;
}

}  // namespace claude
