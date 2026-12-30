#include "claude/Models.h"
#include "app/DashModel.h"
#include "util/Paths.h"

#include "util/Strings.h"

#include <algorithm>
#include <cstdio>
#include <ctime>
#include <fstream>

namespace app {

bool DashQueue::has(const std::string& key) const { return std::find(keys_.begin(), keys_.end(), key) != keys_.end(); }

int64_t DashQueue::since(const std::string& key) const {
    auto it = since_.find(key);
    return it != since_.end() ? it->second : 0;
}

void DashQueue::advance(size_t rank, double now) {
    selected_ = keys_.empty() ? std::string() : keys_[rank < keys_.size() ? rank : 0];
    armedAt_ = now + kInert;
}

bool DashQueue::sync(const std::vector<std::string>& present, double now, int64_t wall) {
    auto there = [&](const std::string& k) { return std::find(present.begin(), present.end(), k) != present.end(); };
    bool lost = false;
    size_t rank = 0;
    std::vector<std::string> kept;
    for (auto& k : keys_) {
        if (k == selected_) rank = kept.size(), lost = !there(k);
        if (there(k)) kept.push_back(k);
        else since_.erase(k);
    }
    for (auto& k : present)
        if (!has(k)) kept.push_back(k), since_[k] = wall;
    keys_ = std::move(kept);
    if (lost) advance(rank, now);
    else if (selected_.empty() && !keys_.empty()) advance(0, now);
    return lost;
}

void DashQueue::answered(const std::string& key, double now) {
    auto it = std::find(keys_.begin(), keys_.end(), key);
    if (it == keys_.end()) return;
    const size_t rank = (size_t)(it - keys_.begin());
    keys_.erase(it);
    since_.erase(key);
    if (selected_ == key) advance(rank, now);
}

std::string DashQueue::next(const std::string& key) const {
    if (keys_.empty()) return {};
    auto it = std::find(keys_.begin(), keys_.end(), key);
    if (it == keys_.end()) return keys_.front();
    if (keys_.size() == 1) return {};
    return ++it == keys_.end() ? keys_.front() : *it;
}

void DashQueue::skip(double now) {
    std::string n = next(selected_);
    if (n.empty()) return;
    selected_ = n;
    armedAt_ = now + kInert;
}

LogOutcome logOutcome(const std::string& text) {
    if (text.rfind("✓ ", 0) == 0 && text.find(" a terminé") != std::string::npos) return LogOutcome::Done;
    if (text.find(" : processus arrêté.") != std::string::npos) return LogOutcome::Failed;
    if (text.rfind("✗ ", 0) == 0 && (text.find("abandonnée") != std::string::npos || text.find("en échec") != std::string::npos))
        return LogOutcome::Failed;
    return LogOutcome::None;
}

std::string newsText(const std::string& project, int done, int failed, bool waiting) {
    std::string t;
    if (done) t += std::to_string(done) + (done > 1 ? " tâches finies" : " tâche finie");
    if (failed) t += (t.empty() ? "" : ", ") + std::to_string(failed) + (failed > 1 ? " échecs" : " échec");
    if (waiting) t += std::string(t.empty() ? "" : ", ") + "attend une réponse";
    return t.empty() ? t : project + " : " + t;
}

std::string sinceLabel(int64_t since, int64_t now) {
    auto local = [](int64_t t) {
        std::time_t tt = (std::time_t)t;
        std::tm* p = std::localtime(&tt);
        return p ? *p : std::tm{};
    };
    const std::tm a = local(since), b = local(now), y = local(now - 86400);
    auto sameDay = [](const std::tm& x, const std::tm& z) { return x.tm_year == z.tm_year && x.tm_yday == z.tm_yday; };
    char buf[64];
    if (sameDay(a, b)) std::snprintf(buf, sizeof buf, "Depuis %02d:%02d", a.tm_hour, a.tm_min);
    else if (sameDay(a, y)) std::snprintf(buf, sizeof buf, "Depuis hier %02d:%02d", a.tm_hour, a.tm_min);
    else std::snprintf(buf, sizeof buf, "Depuis le %02d/%02d", a.tm_mday, a.tm_mon + 1);
    return buf;
}

std::vector<PendingChef> pendingChefs(const std::vector<claude::OrchSummary>& orchestrations) {
    std::vector<PendingChef> out;
    for (auto& s : orchestrations)
        if (s.questions > 0) out.push_back({s.id, s.name + " › " + kBrainLabel, s.questionSeq});
    return out;
}

// Textes du journal de l'orchestrateur (Orchestrator.cpp), précédés du nom du projet (OrchestratorPanel.cpp).
bool announces(const std::string& text, const DashRequest& r) {
    const std::string sep = " › ";
    const size_t at = r.who.find(sep);
    const std::string project = r.who.substr(0, at);
    const std::string agent = at == std::string::npos ? std::string() : r.who.substr(at + sep.size());
    if (!util::startsWith(text, std::string(kBrainLabel) + " : ") && !util::startsWith(text, project + " : ")) return false;
    auto has = [&](const std::string& part) { return text.find(part) != std::string::npos; };
    if (r.publish)
        return has(" : Publication prête") || has(" : Publication en attente") || has(" : Publication retenue");
    if (r.question && r.convId.empty()) return has(" : Question pour vous : ");
    if (agent == kBrainLabel) return has("L'orchestrateur attend votre autorisation");
    return has(" : " + agent + " attend votre autorisation");
}

const claude::BackgroundJob* runningJob(const std::vector<claude::BackgroundJob>& jobs, const std::string& agent) {
    for (auto& j : jobs)
        if (j.running() && !agent.empty() && j.agent == agent) return &j;
    return nullptr;
}

std::string jobOwner(const claude::BackgroundJob& job) {
    return job.agent.empty() ? std::string("racine du projet") : job.agent;
}

std::string backgroundStatus(const std::vector<claude::BackgroundJob>& jobs, int64_t now) {
    const claude::BackgroundJob* first = nullptr;
    int n = 0;
    for (auto& j : jobs)
        if (j.running()) {
            ++n;
            if (!first) first = &j;
        }
    if (!first) return {};
    const std::string head = n == 1 ? "Tâche de fond en cours · " + jobOwner(*first)
                                    : std::to_string(n) + " tâches de fond en cours";
    return head + " · " + util::humanDuration(std::max<int64_t>(0, now - first->startedAt));
}

std::string onlyJobsStatus(const claude::Orchestrator& o, int64_t now) {
    if (o.brainPaused() || o.state == claude::OrchState::Paused || o.state == claude::OrchState::UsagePause ||
        o.state == claude::OrchState::Thinking || o.state == claude::OrchState::WaitingHuman || o.tasksWorking() > 0)
        return {};
    return backgroundStatus(o.jobs, now);
}

std::string jobResult(const claude::BackgroundJob& job) {
    if (!job.error.empty()) return "échec : " + job.error;
    if (job.exitCode != 0) return "échec (code " + std::to_string(job.exitCode) + ")";
    // Commandes enchaînées : le code 0 ne dit rien des précédentes.
    return claude::chainsCommands(job.command) ? "code 0 de la dernière commande" : "réussie";
}

std::string lastOutputLine(const std::string& tail) {
    size_t end = tail.size();
    while (end > 0) {
        size_t begin = end;
        while (begin > 0 && tail[begin - 1] != '\n' && tail[begin - 1] != '\r') --begin;  // \r : barres de progression
        std::string out;
        // Seuls les caractères UTF-8 entiers sont gardés ; les caractères de commande deviennent des espaces.
        for (size_t i = begin; i < end;) {
            const unsigned char ch = (unsigned char)tail[i];
            const size_t len = ch < 0x80 ? 1 : (ch & 0xE0) == 0xC0 ? 2 : (ch & 0xF0) == 0xE0 ? 3 : (ch & 0xF8) == 0xF0 ? 4 : 0;
            bool whole = len > 0 && i + len <= end;
            for (size_t k = 1; whole && k < len; ++k) whole = ((unsigned char)tail[i + k] & 0xC0) == 0x80;
            if (!whole) {
                ++i;
                continue;
            }
            if (len == 1 && ch < 0x20)
                out += ' ';
            else
                out.append(tail, i, len);
            i += len;
        }
        out = util::trim(out);
        if (!out.empty()) return out;
        end = begin > 0 ? begin - 1 : 0;
    }
    return {};
}

const std::string& OutputTail::line(const std::filesystem::path& file, double now) {
    if (now - readAt_ < 2.0) return line_;
    readAt_ = now;
    line_.clear();
    std::ifstream in(file, std::ios::binary);
    if (!in) return line_;
    in.seekg(0, std::ios::end);
    const std::streamoff size = in.tellg();
    if (size <= 0) return line_;
    const std::streamoff take = std::min<std::streamoff>(size, 4096);
    in.seekg(size - take);
    std::string data((size_t)take, '\0');
    in.read(data.data(), take);
    data.resize((size_t)std::max<std::streamsize>(0, in.gcount()));
    line_ = lastOutputLine(data);
    return line_;
}

int activeOrchestrations(const std::vector<claude::OrchSummary>& orchestrations) {
    return (int)std::count_if(orchestrations.begin(), orchestrations.end(), [](const auto& s) { return s.active; });
}

std::vector<DashRequest> listRequests(const std::vector<PendingSource>& conversations,
                                      const std::vector<PendingChef>& chefs,
                                      const std::vector<PendingPublish>& publications) {
    std::vector<DashRequest> out;
    for (auto& c : conversations)
        for (auto& i : c.items) {
            DashRequest r;
            r.key = c.convId + "\n" + i.requestId;
            r.convId = c.convId;
            r.requestId = i.requestId;
            r.who = c.who;
            r.question = i.question;
            r.what = i.question ? "question" : i.plan ? "plan à valider" : "autorisation : " + i.action;
            out.push_back(std::move(r));
        }
    for (auto& c : chefs) {
        DashRequest r;
        r.key = "question:" + c.orch + "\n" + std::to_string(c.questionSeq);
        r.who = c.who;
        r.what = "question, en attente de vous";
        r.question = true;
        r.orch = c.orch;
        r.questionSeq = c.questionSeq;
        out.push_back(std::move(r));
    }
    for (auto& p : publications) {
        DashRequest r;
        r.key = "publication:" + p.orch;  // stable : une demande remplacée garde sa place
        r.who = p.who;
        r.what = p.what;
        r.orch = p.orch;
        r.publish = true;
        r.publishState = p.state;
        r.publishUnconfirmed = p.unconfirmed;
        out.push_back(std::move(r));
    }
    return out;
}

std::string requestTitle(const DashRequest& r) {
    using S = claude::PublishState;
    if (!r.publish) return r.access ? "Accès en lecture" : r.question ? "Question" : "Autorisation";
    switch (r.publishState) {
        case S::Failed: return "Publication échouée";
        case S::Published: return r.publishUnconfirmed ? "Publication non confirmée" : "Publication faite";
        case S::Checking:
        case S::Sending: return "Publication en cours";
        default: return "Publication à valider";
    }
}

std::vector<PublishChoice> publishChoices(const claude::PublishRequest& p, bool ghFound) {
    using C = PublishChoice;
    using S = claude::PublishState;
    if (p.state == S::Published) return {C::Close};
    if (p.state == S::Pending) {
        if (!p.blocked.empty()) return {C::Retry, C::Later};
        return {p.warnings.empty() ? C::Publish : C::PublishAnyway, C::Later};
    }
    if (p.state != S::Failed) return {};
    if (p.failure == claude::PublishFailure::Auth) return {ghFound ? C::CopyLogin : C::CopyInstall, C::Retry, C::Later};
    return {C::Retry, C::Later};
}

std::string publishStamp(const claude::PublishRequest& p) {
    std::string s = p.sha + "|" + p.remote + "|" + p.remoteBranch + "|" + p.remoteUrl + "|" + p.blocked;
    for (auto& w : p.warnings) s += "|" + w.file + "," + w.commit + "," + w.kind;
    return s;
}

bool publishAllowed(const claude::PublishRequest& p, PublishChoice c, const std::string& shown) {
    using S = claude::PublishState;
    switch (c) {
        case PublishChoice::Publish:
            return p.sendable() && p.warnings.empty() && shown == publishStamp(p);
        case PublishChoice::PublishAnyway:
            return p.sendable() && !p.warnings.empty() && shown == publishStamp(p);
        case PublishChoice::Later: return p.state == S::Pending || p.state == S::Failed;
        case PublishChoice::Retry: return p.state == S::Failed || (p.state == S::Pending && !p.blocked.empty());
        default: return true;
    }
}

bool publishListed(const claude::PublishRequest& p, bool enabled, bool followed) {
    using S = claude::PublishState;
    if (p.state == S::Published) return followed;
    if (!enabled) return false;
    if (p.state == S::Pending || p.state == S::Failed) return true;
    return followed && (p.state == S::Checking || p.state == S::Sending);
}

std::string publishCountText(int commits) {
    if (commits <= 0) return "aucune nouvelle modification";
    return std::to_string(commits) + (commits > 1 ? " modifications" : " modification");
}

std::string publishPendingText(int files) {
    if (files <= 0) return {};
    return files > 1 ? std::to_string(files) + " fichiers non enregistrés ne partent pas."
                     : std::string("1 fichier non enregistré ne part pas.");
}

std::string publishListText(const claude::PublishRequest& p) {
    using S = claude::PublishState;
    switch (p.state) {
        case S::Checking: return "publication : contrôle en cours";
        case S::Sending: return "publication : envoi en cours";
        case S::Published: return p.unconfirmed ? "envoyée, non confirmée" : "publié";
        case S::Failed: return "publication en échec";
        case S::Pending:
            if (!p.blocked.empty()) return "publication en attente de votre branche";
            if (!p.warnings.empty()) return "publication retenue : contenu sensible possible";
            return "publication à valider : " + publishCountText(p.commitCount);
        default: return {};
    }
}

std::string repoWebUrl(const std::string& remoteUrl) {
    std::string path;
    for (const char* prefix : {"https://github.com/", "http://github.com/", "ssh://git@github.com/", "git@github.com:"})
        if (util::startsWith(remoteUrl, prefix)) path = remoteUrl.substr(std::string(prefix).size());
    while (!path.empty() && path.back() == '/') path.pop_back();
    if (path.size() > 4 && path.compare(path.size() - 4, 4, ".git") == 0) path.resize(path.size() - 4);
    return path.empty() ? std::string() : "https://github.com/" + path;
}

std::string repoLabel(const claude::PublishRequest& p) {
    if (p.createRepo) return "nouveau dépôt GitHub privé « " + p.repoName + " »";
    const std::string web = repoWebUrl(p.remoteUrl);
    if (!web.empty()) return web.substr(std::string("https://github.com/").size());
    return p.remoteUrl.empty() ? p.remote : p.remoteUrl;
}

void PublishGate::see(const std::string& now_, double now) {
    if (now_ == stamp) return;
    changed = !stamp.empty();
    stamp = now_;
    confirm = false;
    armedAt = changed ? now + kInert : 0;
}

const char* commandRisk(const std::string& command) {
    const std::string cmd = " " + command + " ";
    for (const char* k : {" rm ", "rmdir", " del ", "Remove-Item", " -delete", "git clean", "reset --hard"})
        if (util::containsInsensitive(cmd, k)) return "supprimer des fichiers";
    for (const char* k : {"git push", " scp ", "rsync ", " publish", "gh pr ", "gh release", "curl -X POST", "curl -d "})
        if (util::containsInsensitive(cmd, k)) return "envoyer en ligne";
    return nullptr;
}

bool opensOnDashboard(size_t requests, size_t orchestrations, size_t conversations) {
    return requests || orchestrations || conversations;
}

std::string launchBlock(const LaunchCheck& c) {
    if (!c.claudeFound) return "Claude Code est introuvable sur cet ordinateur.";
    if (!c.hasProject) return "Choisissez un projet.";
    if (c.unreadable) return "L'orchestration enregistrée est illisible : voyez « Tous les réglages ».";
    if (c.ownActive) return "Ce projet a déjà une orchestration en cours ou en pause.";
    if (!c.folderOk) return "Le dossier de travail du projet est introuvable.";
    if (!c.agents) return "Ce projet n'a pas encore d'équipe : ajoutez-lui un thème.";
    if (!c.suggest && util::trim(c.objective).empty()) return "Écrivez ce qu'il faut obtenir.";
    return {};
}

std::string delegateBlock(const LaunchCheck& c, const claude::OrchVerdict& verdict) {
    if (c.claudeFound && c.hasProject && !verdict.ok) return verdict.reason;
    return launchBlock(c);
}

DelegatePreview delegatePreview(const std::filesystem::path& projectDir, const std::string& live) {
    DelegatePreview out;
    claude::Orchestrator o;
    std::string txt = live;
    if (!txt.empty() || util::readFile(projectDir / "_orchestrateur.json", txt)) {
        try {
            const auto saved = nlohmann::json::parse(txt);
            o.fromJson(saved);
            // Même règle qu'au chargement (loadOrchestrator) : le récapitulatif annonce la conduite du départ.
            if (!saved.contains("settings") || !saved["settings"].contains("autoLead"))
                o.settings.autoLead = o.settings.soloAgent.empty();
        } catch (const std::exception&) {
            out.unreadable = true;
        }
    } else {
        claude::applyBudgetPreset(o.settings, claude::BudgetPreset::Medium);
        o.settings.autoLead = true;
    }
    if (util::readFile(projectDir / "_orchestrateur.suite.json", txt)) {
        const auto prepared = nlohmann::json::parse(txt, nullptr, false);
        if (prepared.is_object()) o.applyPrepared(prepared);
    }
    out.settings = o.settings;
    out.state = o.state;
    out.last = lastRun(o.settings, o.state, o.cycle, !o.brainConvId.empty());
    dropExampleObjective(out.settings, out.last);
    return out;
}

LastRun lastRun(const claude::OrchestratorSettings& s, claude::OrchState state, int cycle, bool launched) {
    if (state == claude::OrchState::Finished) return LastRun::Finished;
    if (state != claude::OrchState::Idle) return LastRun::Running;
    // Une conversation d'orchestrateur ou un cycle : le projet a déjà été lancé.
    return cycle > 0 || (launched && s.hasRunObjective()) ? LastRun::Stopped : LastRun::None;
}

std::string exampleObjective(claude::ProjectKind k) {
    switch (k) {
        case claude::ProjectKind::Concept:
            return "Mener la réflexion du projet jusqu'à des documents clairs dans le dossier du projet : synthèse, "
                   "options comparées, décisions argumentées et plan d'action, relus et cohérents.";
        case claude::ProjectKind::Data:
            return "Analyser les données du dossier du projet (sans jamais modifier les fichiers d'origine) et livrer un "
                   "rapport de conclusions avec graphiques, chaque chiffre produit par un script reproductible.";
        case claude::ProjectKind::Document:
            return "Produire le document du projet (plan validé d'abord), structuré et sourcé, relu de façon croisée, "
                   "et exporté au format demandé.";
        case claude::ProjectKind::Hybrid:
            return "Mener le projet de la conception (besoins, choix, maquette) à la réalisation, en suivant le plan "
                   "(docs/PLAN.md s'il existe), avec documents et réalisation vérifiés et cohérents.";
        case claude::ProjectKind::Auto:
            return "Mener le projet à son terme en suivant son plan (docs/PLAN.md s'il existe), étape par étape, chaque "
                   "livrable vérifié.";
        default:
            return "Terminer la construction du logiciel en suivant le plan du projet (docs/PLAN.md s'il existe), "
                   "phase par phase, avec des tests qui passent à chaque étape.";
    }
}

void dropExampleObjective(claude::OrchestratorSettings& s, LastRun last) {
    if (last != LastRun::None) return;
    for (claude::ProjectKind k : claude::allProjectKinds())
        if (s.objective == exampleObjective(k)) s.objective.clear();
}

ObjectiveView objectiveView(const claude::OrchestratorSettings& s, const DelegateDraft& d, LastRun last) {
    ObjectiveView v;
    if (last == LastRun::Running) {
        v.suggest = s.suggest;
        v.text = s.suggest ? s.suggestFocus : s.objective;
        return v;
    }
    v.suggest = d.suggest ? *d.suggest : s.nextSuggest.value_or(s.suggest);
    // Ce qu'a utilisé le dernier lancement dans ce mode. Après des propositions, l'objectif écrit est plus ancien.
    const std::string& saved = v.suggest ? s.suggestFocus : s.objective;
    const bool sameMode = v.suggest == s.suggest;
    std::optional<std::string> typed = v.suggest ? s.nextFocus : s.nextObjective;
    if (v.suggest && d.focus) typed = d.focus;
    if (!v.suggest && d.typed) typed = d.objective;
    if (typed) v.text = *typed;
    else if (last != LastRun::Finished && sameMode) v.text = saved;
    if (last == LastRun::None) return v;
    if (v.text.empty()) v.previous = saved;
    v.fromLast = last == LastRun::Stopped && sameMode && !v.text.empty() && v.text == saved;
    return v;
}

claude::OrchestratorSettings draftSettings(const claude::OrchestratorSettings& saved, const DelegateDraft& d) {
    claude::OrchestratorSettings s = saved;
    if (d.preset >= 0) {
        if (!claude::budgetPresetMatches(s, claude::kBudgetPresets[d.preset]))
            claude::applyBudgetPreset(s, claude::kBudgetPresets[d.preset]);
    } else if (d.budget)
        claude::copyBudget(*d.budget, s);
    return s;
}

void applyDraftBudget(claude::OrchestratorSettings& s, claude::BudgetChoice& choice, const DelegateDraft& d) {
    if (d.preset >= 0) {
        claude::chooseBudgetPreset(s, choice, claude::kBudgetPresets[d.preset]);
        return;
    }
    if (d.budget) claude::copyBudget(*d.budget, s);
    if (d.custom) choice.custom = true;
}

std::string delegateDefault(const std::vector<std::string>& wanted, const std::vector<std::string>& projects) {
    for (auto& w : wanted)
        for (auto& p : projects)
            if (w == p) return p;
    return projects.empty() ? std::string() : projects.front();
}

const char* rowActionLabel(RowAction a) {
    switch (a) {
        case RowAction::Open: return "Ouvrir";
        case RowAction::Interrupt: return "Interrompre";
        case RowAction::Pause: return "Pause";
        case RowAction::Resume: return "Reprendre";
    }
    return "";
}

std::vector<RowAction> talkActions(bool active, bool busy, bool expanded) {
    if (!active) return {};
    if (busy && !expanded) return {RowAction::Open, RowAction::Interrupt};
    return {RowAction::Open};
}

std::vector<RowAction> workActions(bool active, bool loaded, bool running, claude::OrchState state) {
    if (!active) return {};
    if (loaded && (state == claude::OrchState::Paused || state == claude::OrchState::UsagePause))
        return {RowAction::Open, RowAction::Resume};
    if (loaded && running && state != claude::OrchState::WaitingHuman) return {RowAction::Open, RowAction::Pause};
    return {RowAction::Open};
}

void NextChoices::applyTo(claude::SessionConfig& c) const {
    if (model) c.model = *model;
    if (effort) c.effort = *effort;
    if (mode) c.permissionMode = *mode;
}

std::string settingsChipLabel(const claude::SessionConfig& c) {
    std::string label = c.model.empty() ? std::string("Modèle par défaut") : claude::modelDisplayName(c.model);
    if (!c.effort.empty()) {
        std::string effort = c.effort;
        for (auto& e : claude::effortChoices())
            if (e.value == c.effort) effort = util::toLower(e.label);
        label += " · réflexion " + effort;
    }
    if (!c.permissionMode.empty() && c.permissionMode != "default") {
        std::string mode = c.permissionMode;
        for (auto& m : claude::permissionModeChoices())
            if (m.value == c.permissionMode) mode = m.label;
        label += (c.permissionMode == "bypassPermissions" ? " · ⚠ " : " · mode ") + util::toLower(mode);
    }
    return label;
}

void handToForm(DelegateDraft& d, const std::string& field) {
    if (field.empty()) {  // champ vidé : une saisie antérieure ne revient pas
        if (d.typed) d.objective.clear();
        return;
    }
    d.objective = field;
    d.typed = true;
    d.suggest = false;
}

std::string takeFromForm(const DelegateDraft& d) { return d.typed ? d.objective : std::string(); }

}  // namespace app
