// Fenêtre « Orchestrateur » : un projet cowork piloté automatiquement.
// Chaque thème (dossier) du projet est un agent ; une conversation « Orchestrateur »
// à la racine du projet décide, délègue et vérifie (voir claude/Orchestrator.h).
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <optional>
#include <set>

#include <SDL3/SDL.h>
#include <imgui.h>
#include <imgui_internal.h>  // liste des projets ouverte pour une capture
#include <imgui_stdlib.h>

#include "app/App.h"
#include "app/DashModel.h"
#include "app/OrchSettingsModel.h"
#include "ui/NarrowFit.h"
#include "ui/Dictation.h"
#include "ui/Anim.h"
#include "ui/Theme.h"
#include "util/Paths.h"
#include "util/Strings.h"

namespace app {

using json = nlohmann::json;

namespace {

const char* kOrchFile = "_orchestrateur.json";
// Résumé du rôle d'un agent : premières lignes utiles des notes de son dossier.
// Phrases entières (coupées à la fin d'une phrase, sinon d'un mot), sans Markdown :
// le résumé est inséré dans un message, un « ** » ou un « ` » orphelin casserait la mise en forme.
std::string agentBrief(const std::string& notes) {
    std::string out;
    for (const std::string& raw : util::splitLines(notes)) {
        std::string l = util::trim(raw);
        if (l.empty() || l[0] == '#' || l[0] == '(' || l[0] == '|' || util::startsWith(l, "---")) continue;
        if (!out.empty()) out += " ";
        out += l;
        if (out.size() > 400) break;
    }
    util::replaceAll(out, "**", "");
    util::replaceAll(out, "`", "");
    const size_t maxLen = 200;
    if (out.size() <= maxLen) return out;
    size_t cut = std::string::npos;
    for (size_t i = 0; i + 1 < out.size() && i < maxLen; ++i)
        if ((out[i] == '.' || out[i] == '!' || out[i] == '?') && out[i + 1] == ' ' && i > 40) cut = i + 1;
    if (cut != std::string::npos) return out.substr(0, cut);
    std::string t = util::truncateUtf8(out, maxLen);
    size_t sp = t.rfind(' ');
    return (sp != std::string::npos && sp > 40 ? t.substr(0, sp) : t) + "…";
}

std::string clockOf(int64_t t) {
    std::string iso = util::isoFromUnix(t);
    return iso.size() >= 16 ? iso.substr(11, 5) : iso;
}

std::string pctText(double f) { return std::to_string((int)std::lround(f * 100)) + " %"; }
// Pourcentage entier (arrondi stable : 0,145 calculé en 0,14499… donne 15, pas 14).
int pctInt(double f) { return (int)std::lround(f * 100 + 1e-6); }
std::string pctOf(int v) { return std::to_string(v) + " %"; }

// Même dossier ? (barres obliques, casse sous Windows, chemins relatifs)
bool samePath(const std::string& a, const std::string& b) {
    std::error_code ec;
    auto norm = [&](const std::string& s) {
        std::string n = util::pathToUtf8(std::filesystem::weakly_canonical(util::pathFromUtf8(s), ec));
        std::replace(n.begin(), n.end(), '\\', '/');
        while (n.size() > 1 && n.back() == '/') n.pop_back();
#ifdef _WIN32
        n = util::toLower(n);
#endif
        return n;
    };
    return norm(a) == norm(b);
}

struct Alias {
    const char* value;
    const char* label;
};
const Alias kModels[] = {{"haiku", "Haiku"}, {"sonnet", "Sonnet"}, {"opus", "Opus"}, {"fable", "Fable"}};

// « 1 agent », « 3 agents » : le nom s'accorde avec son nombre.
std::string counted(int n, const char* one, const char* many) { return std::to_string(n) + " " + (n > 1 ? many : one); }

}  // namespace

// ---------------------------------------------------------------------------
// Hôte : relie le moteur aux conversations de l'application
// ---------------------------------------------------------------------------

// « Bash : git status », « Edit : src/x.cpp » : une demande d'autorisation en une ligne (journal, compte rendu).
std::string permissionSummary(const claude::PermissionRequest& p) {
    std::string what;
    for (const char* k : {"command", "file_path", "notebook_path", "path", "url", "pattern"})
        if (p.input.is_object() && p.input.contains(k) && p.input[k].is_string()) {
            what = p.input[k].get<std::string>();
            break;
        }
    if (what.empty()) what = p.description;
    what = util::firstLine(what, 140);
    return what.empty() ? p.toolName : p.toolName + " : " + what;
}

class AppOrchHost : public claude::OrchestratorHost {
public:
    AppOrchHost(App& a, claude::OrchRun& r) : app(a), run(r) { wire(a); }
    // L'arbitre lit les réglages communs et la photo des orchestrations chargées.
    static void wire(App& a) {
        a.orchRuns_.arbiter.maxAgents = a.settings_.orchMaxAgents;
        a.orchRuns_.arbiter.usageCeiling = a.settings_.orchUsageCeiling;
        a.orchRuns_.arbiter.members = [&a] {
            std::vector<claude::ArbiterMember> out;
            for (claude::OrchRun* x : a.orchRuns_.all()) {
                ws::Folder* f = a.orchFolder(*x);
                out.push_back({x->project, f ? f->name : x->project, f ? f->effectiveCwd() : std::string(), &x->engine,
                               [&a, x](const std::string& id) { return AppOrchHost(a, *x, Bare{}).status(id); }});
            }
            return out;
        };
    }
    struct Bare {};  // hôte de lecture seule, sans rebrancher l'arbitre (appelé depuis celui-ci)
    AppOrchHost(App& a, claude::OrchRun& r, Bare) : app(a), run(r) {}
    App& app;
    claude::OrchRun& run;  // l'orchestration dont c'est l'hôte

    OpenConversation* find(const std::string& id) {
        for (auto& oc : app.open_)
            if (oc->session->localId == id) return oc.get();
        return nullptr;
    }

    // Une conversation que l'orchestrateur ouvre lui-même travaille en arrière-plan, sans onglet dans le cockpit :
    // elle n'apparaît que si l'utilisateur la demande (« Ouvrir » sur la carte de l'agent → focusConversation).
    void background(OpenConversation* oc) {
        if (!oc) return;
        oc->hiddenTab = true;
        int i = app.indexOfConversation(oc->session->localId);
        if (app.selectTab_ == i) app.selectTab_ = -1;
        if (app.active_ == i) app.active_ = app.firstVisibleTab();
    }

    std::vector<claude::AgentInfo> agents() override {
        std::vector<claude::AgentInfo> v;
        if (ws::Folder* p = app.orchFolder(run))
            for (ws::Folder* ch : p->agents()) v.push_back({ch->name, agentBrief(ch->notes)});
        return v;
    }

    bool askQuick(const std::string& prompt) override {
        run.quick.reset();
        if (app.claudeExe_.empty()) return false;
        auto answer = std::make_shared<claude::QuickAnswer>();
        answer->state = claude::QuickAnswer::State::Pending;
        auto job = std::make_unique<claude::OneShot>();
        job->label = "Choix de la conduite";
        job->onDone = [answer](claude::OneShot& j) {
            answer->state = j.ok() ? claude::QuickAnswer::State::Done : claude::QuickAnswer::State::Failed;
            answer->text = j.result();
            answer->costUsd = j.costUsd();
        };
        if (!job->start(app.claudeExe_, "haiku", prompt, util::pathToUtf8(util::homeDir()))) return false;
        app.jobs_.push_back(std::move(job));
        run.quick = std::move(answer);
        return true;
    }
    claude::QuickAnswer quickAnswer() override { return run.quick ? *run.quick : claude::QuickAnswer{}; }

    std::string openBrain(const std::string& hint, const std::string& systemPrompt,
                          const std::vector<std::string>& tools, const std::vector<std::string>& allowRules,
                          const std::vector<std::string>& addDirs) override {
        OpenConversation* oc = nullptr;
        if (!hint.empty() && ensureOpen(hint)) oc = find(hint);
        if (!oc) {
            ws::Folder* p = app.orchFolder(run);
            if (!p) return {};
            oc = app.newConversation(p, {}, false);
            if (!oc) return {};
            oc->session->title = "Orchestrateur";
            oc->meta.pinned = true;
            oc->meta.status = "active";
        }
        auto& s = *oc->session;
        // Règles de consultation du cerveau : retirées puis remises selon le réglage (lecture seule ou non), sans
        // toucher aux règles que l'utilisateur aurait ajoutées lui-même.
        // Les règles d'un dépôt précédent (« git -C <ancien> … ») partent aussi : reconnues par leur forme, ou mémorisées.
        claude::AccessBook& access = run.engine.access;
        std::vector<std::string> allowed = claude::withoutBrainRules(s.config.allowedTools, access.issued);
        allowed.insert(allowed.end(), allowRules.begin(), allowRules.end());
        access.noteIssued(allowRules);
        // Dossiers lisibles en plus (worktrees des agents, « <dépôt>.agents ») : ceux d'avant sont remplacés, ceux de
        // l'utilisateur gardés.
        std::vector<std::string> kept = s.config.addDirs, denied;
        std::erase_if(kept, [&](const std::string& d) { return access.wasIssued(d); });
        const std::vector<std::string> dirs = claude::Orchestrator::mergeBrainDirs(kept, addDirs);
        // Lecture seulement : si le cerveau peut écrire, jamais dans ce qui vient d'être ouvert.
        for (auto& r : s.config.disallowedTools)
            if (!access.wasIssued(r)) denied.push_back(r);
        if (!run.engine.settings.brainReadOnly)
            for (auto& r : access.denyEditRules()) denied.push_back(r), access.noteIssued({r});
        access.noteIssued(access.dirs());
        access.noteIssued(access.readRules());
        if (s.config.systemPrompt != systemPrompt || s.config.systemPromptMode != claude::SystemPromptMode::Append ||
            s.config.enabledTools != tools || s.config.allowedTools != allowed || s.config.addDirs != dirs ||
            s.config.disallowedTools != denied) {
            claude::SessionConfig cfg = s.config;
            cfg.systemPromptMode = claude::SystemPromptMode::Append;
            cfg.systemPrompt = systemPrompt;
            cfg.enabledTools = tools;  // lecture seule : ni tests ni build sur le modèle le plus cher
            cfg.allowedTools = allowed;
            cfg.addDirs = dirs;
            cfg.disallowedTools = denied;
            if (s.processRunning()) s.applyConfig(cfg);
            else s.config = cfg;
        }
        return s.localId;
    }

    std::string openAgent(const std::string& agent, const std::string& hint, const std::string& cwd = {}) override {
        // Isolation : la conversation doit travailler dans le worktree de l'agent ; une conversation qui travaille
        // ailleurs (avant l'isolation) est laissée telle quelle et une neuve est créée (mémoire du thème injectée).
        auto fits = [&](OpenConversation* oc) { return oc && (cwd.empty() || samePath(oc->session->cwd, cwd)); };
        if (!hint.empty() && ensureOpen(hint) && fits(find(hint))) return hint;
        ws::Folder* p = app.orchFolder(run);
        if (!p) return {};
        ws::Folder* f = nullptr;
        for (ws::Folder* ch : p->agents())
            if (ch->name == agent) f = ch;
        if (!f) return {};
        // Conversation existante du thème : épinglée d'abord, puis la plus récente.
        const ws::ConversationMeta* best = nullptr;
        for (auto& m : f->conversations)
            if (!best || (m.pinned && !best->pinned) || (m.pinned == best->pinned && m.updated > best->updated)) best = &m;
        if (best) {
            bool wasOpen = find(best->id) != nullptr;
            if (OpenConversation* oc = app.openConversation(best->id, false)) {
                if (!wasOpen) background(oc);
                if (fits(oc)) return oc->session->localId;
            }
        }
        OpenConversation* oc = app.newConversation(f, cwd, false);
        if (!oc) return {};
        oc->session->title = "Tâches de l'orchestrateur";
        background(oc);
        return oc->session->localId;
    }

    bool ensureOpen(const std::string& id) override {
        if (id.empty()) return false;
        if (find(id)) return true;
        OpenConversation* oc = app.openConversation(id, false);
        if (oc && id != run.engine.brainConvId) background(oc);  // rouverte par l'orchestrateur : sans onglet
        return oc != nullptr;
    }

    bool send(const std::string& id, const std::string& text, const claude::SendOptions& opt) override {
        OpenConversation* oc = find(id);
        if (!oc || app.claudeExe_.empty()) return false;
        auto& s = *oc->session;
        if (!opt.permissionMode.empty() && s.config.permissionMode != opt.permissionMode) {
            if (s.processRunning()) s.setPermissionMode(opt.permissionMode);
            else s.config.permissionMode = opt.permissionMode;
        }
        // Conversation neuve (jamais démarrée) : version allégée. Une conversation en cours garde ses réglages
        // (changer ses outils invaliderait tout son cache) ; elle sera allégée à sa prochaine rotation.
        if (opt.lean && s.claudeSessionId.empty() && !s.processRunning()) {
            for (const char* t : {"Agent", "Task"})
                if (std::find(s.config.disallowedTools.begin(), s.config.disallowedTools.end(), t) == s.config.disallowedTools.end())
                    s.config.disallowedTools.push_back(t);
            for (const char* f : {"--disable-slash-commands", "--strict-mcp-config"})
                if (s.config.extraArgs.find(f) == std::string::npos)
                    s.config.extraArgs += (util::trim(s.config.extraArgs).empty() ? "" : " ") + std::string(f);
            // Liste d'outils choisie par l'utilisateur pour cette conversation : gardée.
            if (!opt.brain && !opt.coordinator && s.config.enabledTools.empty()) s.config.enabledTools = opt.tools;
            s.dirty = true;
        }
        // Super agent : outils de coordination (lecture seule, comme le cerveau), appliqués s'ils diffèrent — relance
        // --resume, une seule fois en pratique (ils ne changent qu'avec les réglages du cerveau).
        if (opt.coordinator && (s.config.enabledTools != opt.tools || s.config.allowedTools != opt.allowRules)) {
            claude::SessionConfig cfg = s.config;
            cfg.enabledTools = opt.tools;
            cfg.allowedTools = opt.allowRules;
            if (s.processRunning()) s.applyConfig(cfg);
            else s.config = cfg;
            s.dirty = true;
        }
        // Le modèle se change à chaud ; l'effort et le navigateur relancent la session (--resume) avant l'envoi.
        if (!opt.model.empty() && s.config.model != opt.model) s.setModel(opt.model);
        if ((!opt.effort.empty() && s.config.effort != opt.effort) || s.config.chrome != opt.chrome) {
            claude::SessionConfig cfg = s.config;
            if (!opt.effort.empty()) cfg.effort = opt.effort;
            cfg.chrome = opt.chrome;
            s.applyConfig(cfg);
        }
        // Compte d'IA de la tâche (voie demandée par le cerveau, sinon politique de routage) : relance si besoin.
        // Commits sans attribution : appliqué au prochain démarrage du processus seulement (le changer en cours de route
        // relancerait la conversation et réécrirait tout son cache).
        if (s.config.noAttribution != opt.noAttribution && !s.processRunning()) {
            s.config.noAttribution = opt.noAttribution;
            s.dirty = true;
        }
        // Excellence : un modèle de secours plus modeste (--fallback-model) n'a pas sa place.
        if (opt.claudeOnly && !s.config.fallbackModel.empty() && claude::modelTier(s.config.fallbackModel) < 3) {
            s.config.fallbackModel.clear();
            s.dirty = true;
        }
        app.orchPrepareAccount(*oc, opt.lane, opt.brain, opt.model, opt.avoidAccounts, opt.claudeOnly);
        if (oc->meta.status.empty() || oc->meta.status == "idea") oc->meta.status = "active";
        if (!app.sendText(*oc, text, {}, false)) return false;  // plafond de dépenses API : l'orchestrateur se met en pause
        return s.state == claude::SessionState::Busy || s.state == claude::SessionState::Starting;
    }

    std::string lanesNote() override { return app.orchLanesNote(); }

    claude::ParticipantStatus status(const std::string& id) override {
        claude::ParticipantStatus st;
        OpenConversation* oc = find(id);
        if (!oc) return st;
        auto& s = *oc->session;
        st.exists = true;
        st.busy = s.state == claude::SessionState::Busy || s.state == claude::SessionState::Starting || s.queuedMessages > 0;
        // Tour refusé par la passerelle, renvoi sur Claude en attente : la tâche continue, ce n'est pas une fin.
        if (app.fallbackPending(s.localId)) st.busy = true;
        st.needsHuman = !s.permissions.empty();
        if (st.needsHuman) st.pendingTool = permissionSummary(s.permissions.front());
        st.stopped = s.state == claude::SessionState::Stopped;
        st.turns = s.stats.turns;
        st.costUsd = s.stats.costUsd;
        st.context = s.stats.contextWindow > 0 ? (double)s.stats.contextTokens / (double)s.stats.contextWindow : 0.0;
        st.contextTokens = s.stats.contextTokens;
        st.lastTurnAt = s.stats.turnHistory.empty() ? 0 : s.stats.turnHistory.back().time;
        st.model = !s.config.model.empty() ? s.config.model : s.stats.lastModel;
        st.effort = s.config.effort;
        st.apiCalls = s.stats.apiCalls;
        st.toolCalls = s.stats.toolCalls;
        st.cacheReadTokens = s.stats.cacheReadTokens;
        st.cacheWriteTokens = s.stats.cacheWriteTokens;
        st.outputTokens = s.stats.outputTokens;
        st.interrupts = s.interruptCount;
        st.toolRunning = st.busy && s.toolRunning();
        st.account = app.orchAccountOf(s, &st.freeAccount, &st.accountId);
        if (!st.busy) {
            st.lastText = claude::lastTurnText(s.entries);
            st.reportText = claude::finalTurnText(s.entries);
            st.deferredResult = claude::turnDeferredResult(s.entries);
        }
        return st;
    }

    bool steer(const std::string& id, const std::string& text) override {
        OpenConversation* oc = find(id);
        return oc && oc->session->steer(text);
    }

    std::vector<claude::FileEdit> editsSince(const std::string& id, int64_t since) override {
        OpenConversation* oc = find(id);
        if (!oc) return {};
        return claude::fileEditsSince(oc->session->entries, since, oc->session->cwd);
    }
    std::vector<claude::FileEdit> readsSince(const std::string& id, int64_t since) override {
        OpenConversation* oc = find(id);
        if (!oc) return {};
        return claude::fileReadsSince(oc->session->entries, since, oc->session->cwd);
    }

    std::vector<claude::AddedText> addedSince(const std::string& id, int64_t since) override {
        OpenConversation* oc = find(id);
        if (!oc) return {};
        return claude::addedTextsSince(oc->session->entries, since, oc->session->cwd);
    }

    double utilization(const std::string& window) override {
        const claude::RateWindow* w = app.usage_.find(window);
        // `current` et non `utilization` : une fenêtre dont la réinitialisation est passée est
        // repartie de 0. Toute l'interface utilisait déjà `current`, mais l'orchestrateur lisait
        // la valeur brute — il se croyait donc à 90 % d'une fenêtre expirée depuis la veille, et
        // n'allouait plus aucun budget à ses délégations.
        return w ? w->current(util::nowUnix()) : -1.0;
    }
    int64_t resetsAt(const std::string& window) override {
        const claude::RateWindow* w = app.usage_.find(window);
        return w ? w->resetsAt : 0;
    }
    bool isSubscription() override { return app.subscriptionBilling(); }
    bool apiKeyBilling() override { return app.apiBilling(); }
    std::string planName() override { return app.usage_.subscription; }
    int64_t now() override { return util::nowUnix(); }
    // Modes d'économie : dossier de travail du projet, voie locale, mesure d'usage (UsageTracker, /usage).
    std::string projectDir() override { return app.orchProjectDir(run); }
    claude::LocalLane* localLane() override { return app.localLane(run); }
    bool agentSlot(bool wanted) override { return app.orchRuns_.arbiter.agentSlot(run.project, wanted); }
    std::string slotReason() override { return app.orchRuns_.arbiter.slotReason(run.project); }
    bool verifySlot() override { return app.orchRuns_.arbiter.verifySlot(run.project); }
    std::string verifyReason() override {
        std::string who = app.orchRuns_.arbiter.verifyHolder(run.project);
        return who.empty() ? who : "attend la vérification de " + who;
    }
    std::string launchRefusal() override { return app.orchRuns_.arbiter.launchRefusal(run.project); }
    double usageShare() override { return app.orchRuns_.arbiter.usageShare(run.project, now()); }
    double sessionGrant() override { return app.orchRuns_.arbiter.sessionGrant(run.project); }
    double commonCeiling(const std::string& window) override {
        return window == "five_hour" ? app.settings_.orchUsageCeiling : 0.0;
    }
    int64_t usageMeasuredAt() override { return app.usage_.lastUpdate; }
    void refreshUsage() override {
        if (app.orchRuns_.arbiter.refreshAllowed(now())) app.refreshUsage(true);
    }
    claude::CommandRunner* gitRunner() override { return app.gitRunner(); }

    // Rotation de contexte : récap (Haiku) de la conversation, puis nouvelle conversation dans le même dossier ;
    // la mémoire cowork (notes, synthèse, récaps dont celui-ci) y est injectée au démarrage.
    std::string rotate(const std::string& agent, const std::string& convId) override {
        if (!app.rotating_.count(convId)) {
            app.rotating_.insert(convId);
            // Récap déjà à jour (fait en fin de phase, rien de neuf depuis) : on repart tout de suite.
            OpenConversation* oc = find(convId);
            if (oc && oc->session->dirty) app.saveConversation(*oc);
            if (!oc || App::needsRecap(oc->meta)) {
                app.requestRecap(convId, true);  // attendu : sur Claude, jamais sur un compte gratuit qui traîne
                return {};
            }
        }
        for (auto& j : app.jobs_)
            if (j->target == convId && !j->finished()) {  // récap en cours (de fin de phase, sur un compte gratuit ?)
                app.moveOneShotToClaude(*j, "résumé attendu par l'orchestrateur");
                return {};
            }
        app.rotating_.erase(convId);
        ws::Folder* p = app.orchFolder(run);
        if (!p) return {};
        ws::Folder* folder = p;
        if (!agent.empty())
            for (ws::Folder* ch : p->agents())
                if (ch->name == agent) folder = ch;
        OpenConversation* prev = find(convId);
        bool shown = prev && !prev->hiddenTab;  // la nouvelle session garde l'onglet de l'ancienne, s'il était affiché
        OpenConversation* oc =
            app.replaceConversation(convId, folder, agent.empty() ? "Orchestrateur" : "Tâches de l'orchestrateur");
        if (oc && !shown && !agent.empty()) background(oc);
        return oc ? oc->session->localId : std::string();
    }

    void interrupt(const std::string& id) override {
        if (OpenConversation* oc = find(id))
            if (oc->session->state == claude::SessionState::Busy) oc->session->interrupt();
    }

    void forceStop(const std::string& id) override {
        if (OpenConversation* oc = find(id)) oc->session->stop(false);  // en arrière-plan : l'interface ne se fige pas
    }

    void notifyUser(const std::string& text) override {
        ws::Folder* p = app.orchFolder(run);
        app.toast((p ? p->name : std::string("Orchestrateur")) + " : " + text);
        if (!app.windowFocused_) SDL_FlashWindow(app.window_, SDL_FLASH_UNTIL_FOCUSED);
    }

    int pendingPermissions() override {
        int n = 0;
        for (auto& oc : app.open_)
            if (app.orchRunOf(oc->session->localId) == &run) n += (int)oc->session->permissions.size();
        return n;
    }

    void onEvent(const std::string& text, bool important) override {
        // À plusieurs orchestrations chargées, la notification nomme le projet.
        ws::Folder* p = app.orchRuns_.size() > 1 ? app.orchFolder(run) : nullptr;
        if (important) app.toast((p ? p->name : std::string("Orchestrateur")) + " : " + text);
        if (OpenConversation* oc = find(run.engine.brainConvId))
            app.pushActivity(*oc, important ? ActivityKind::Attention : ActivityKind::Info, text);
    }
};

// ---------------------------------------------------------------------------
// Cycle de vie
// ---------------------------------------------------------------------------

ws::Folder* App::orchFolder(const claude::OrchRun& run) {
    return workspace_.findFolderByPath(util::pathFromUtf8(run.project));
}

std::string App::orchProjectDir(const claude::OrchRun& run) {
    ws::Folder* f = orchFolder(run);
    return f ? f->effectiveCwd() : std::string();
}

ws::Folder* App::orchProjectFolder() {
    if (orchProject_.empty()) return nullptr;
    return workspace_.findFolderByPath(util::pathFromUtf8(orchProject_));
}

int App::indexOfConversation(const std::string& id) const {
    for (int i = 0; i < (int)open_.size(); ++i)
        if (open_[i]->session->localId == id) return i;
    return -1;
}

void App::showOrchestrator(const std::string& project) {
    claude::OrchRun* run = orchRuns_.find(project);
    orch_ = run ? &run->engine : nullptr;
    orchProject_ = run ? run->project : std::string();
}

bool App::loadOrchestrator(ws::Folder* project) {
    if (!project || !project->isProject) return false;
    const std::string path = util::pathToUtf8(project->path);
    claude::OrchRun* old = orchRuns_.find(path);
    // Chargée et au travail (affichée ou non) : la mémoire fait foi.
    if (old && (old->busy() || (path != orchProject_ && old->active()))) {
        showOrchestrator(path);
        return true;
    }
    if (claude::OrchRun* shown = shownRun()) {
        saveOrchestrator();
        if (!shown->retained()) orchRuns_.requestRemove(shown->project);
    }
    // Relue du disque, même pour le même projet ; ce que l'application sait d'elle est gardé.
    claude::OrchRun keep;
    if ((old = orchRuns_.find(path))) {
        keep.pausedForAuth = old->pausedForAuth, keep.pausedForApi = old->pausedForApi;
        keep.resumeWanted = old->resumeWanted, keep.engaged = old->engaged, keep.prevState = old->prevState;
        keep.autoReason = old->autoReason, keep.resumeNote = old->resumeNote;
        orchRuns_.requestRemove(path);
    }
    claude::OrchRun& run = orchRuns_.add(path);
    run.pausedForAuth = keep.pausedForAuth, run.pausedForApi = keep.pausedForApi;
    run.resumeWanted = keep.resumeWanted, run.engaged = keep.engaged, run.prevState = keep.prevState;
    run.autoReason = keep.autoReason, run.resumeNote = keep.resumeNote;
    showOrchestrator(path);
    std::string txt;
    if (util::readFile(project->path / kOrchFile, txt)) {
        try {
            const json saved = json::parse(txt);
            orch_->fromJson(saved);
            // Enregistrée avant le choix automatique : il s'applique au prochain départ, sauf agent déjà désigné.
            if (!saved.contains("settings") || !saved["settings"].contains("autoLead"))
                orch_->settings.autoLead = orch_->settings.soloAgent.empty();
        } catch (const std::exception& e) {
            toast(std::string("Orchestrateur illisible : ") + e.what(), true);
        }
    } else {
        claude::applyBudgetPreset(orch_->settings, claude::BudgetPreset::Medium);
        orch_->settings.autoLead = true;
        // Nouvel orchestrateur : réglé d'après le type du projet
        if (!project->projectKind.empty()) {
            const auto& info = claude::projectKindInfo(claude::projectKindFromId(project->projectKind));
            orch_->settings.visualChecks = info.visualChecks;
        }
    }
    // Le type du projet fait foi (il peut avoir été changé depuis l'Inspecteur)
    if (!project->projectKind.empty()) orch_->settings.projectKind = project->projectKind;
    dropExampleObjective(orch_->settings,
                         lastRun(orch_->settings, orch_->state, orch_->cycle, !orch_->brainConvId.empty()));
    // Consignes préparées pour la prochaine session (_orchestrateur.suite.json) : appliquées une fois, puis archivées.
    {
        const auto prep = project->path / "_orchestrateur.suite.json";
        std::string ptxt;
        if (util::readFile(prep, ptxt)) {
            json pj = json::parse(ptxt, nullptr, false);
            std::string what = pj.is_object() ? orch_->applyPrepared(pj) : std::string();
            std::error_code ec;
            std::filesystem::rename(prep, project->path / "_orchestrateur.suite.appliquee.json", ec);
            if (!what.empty()) {
                toast("Orchestrateur : préparé pour cette session — " + what + ".");
                util::writeFileAtomic(project->path / kOrchFile, orch_->toJson().dump(1));
            } else {
                toast("_orchestrateur.suite.json illisible : ignoré.", true);
            }
        }
    }
    // Conversation du cerveau absente du disque, ou identifiant vide alors que l'orchestration a déjà travaillé : on
    // reprend la plus récente conversation « Orchestrateur » du projet. Aucune ? L'identifiant est gardé tel quel (il
    // peut redevenir lisible) et la reprise en ouvrira une neuve. Jamais effacé : la page resterait sur « introuvable ».
    const bool worked = orch_->cycle > 0 || orch_->state != claude::OrchState::Idle;
    if ((worked || !orch_->brainConvId.empty()) && !workspace_.findConversation(orch_->brainConvId).second) {
        const ws::ConversationMeta* best = nullptr;
        for (auto& m : project->conversations)
            if (m.title == "Orchestrateur" && (!best || m.updated > best->updated)) best = &m;
        if (best) {
            orch_->brainConvId = best->id;
            orch_->changed = true;
        }
        toast(std::string("Conversation de l'orchestrateur introuvable : ") +
                  (best ? "reprise de la plus récente (" + best->id.substr(0, 8) + ")."
                        : std::string("une neuve sera créée à la reprise.")),
              true);
        if (best) saveOrchestrator();
    }
    run.seenQuestion = orch_->questionSeq;
    return true;
}

void App::saveOrchestrator() {
    if (claude::OrchRun* run = shownRun()) saveOrchestrator(*run);
}

void App::saveOrchestrator(claude::OrchRun& run) {
    claude::Orchestrator& o = run.engine;
    ws::Folder* f = orchFolder(run);
    if (!f) return;
    if (o.state == claude::OrchState::Idle && o.log.empty() && o.brainConvId.empty() && !o.changed)
        return;  // rien à garder
    util::writeFileAtomic(f->path / kOrchFile, o.toJson().dump(1));
    o.changed = false;
    run.lastSave = now_;
}

void App::saveOrchestrations() {
    saveOrchestrator();
    for (claude::OrchRun* run : orchRuns_.all())
        if (run->project != orchProject_ && run->engine.changed) saveOrchestrator(*run);
}

void App::syncOpenOrchestrations() {
    if (!orchRestored_) return;  // une image peut être dessinée avant le rechargement : la liste serait effacée
    std::vector<std::string> open = orchRuns_.openList();
    if (open == settings_.openOrchestrations) return;
    settings_.openOrchestrations = std::move(open);
    settings_.save(settingsPath_);
}

bool App::orchestratorStart() {
    if (!orch_) return false;
    claude::OrchRun& run = *shownRun();
    AppOrchHost h(*this, run);
    bool ok = orch_->start(h);
    if (ok) run.cancelAuto(), run.engaged = true;
    saveOrchestrator();
    syncOpenOrchestrations();
    return ok;
}

void App::orchestratorResume() {
    if (claude::OrchRun* run = shownRun()) orchestratorResume(*run);
}

// Refusée par l'arbitre (dépôt ou modèle local pris), elle reste en pause avec la raison. L'affichage ne change pas.
void App::orchestratorResume(claude::OrchRun& run) {
    AppOrchHost h(*this, run);
    run.cancelAuto();
    run.engine.resume(h);
    if (run.engine.running()) {
        run.engaged = true;
        if (!orch_) showOrchestrator(run.project);
    }
    saveOrchestrator(run);
    syncOpenOrchestrations();
}

void App::autoApproveAgents(OpenConversation* only, claude::OrchRun* run) {
    // Une demande reste rattachée à l'orchestration de l'agent qui la pose.
    if (only) run = orchRunOf(only->session->localId);
    if (!run) run = shownRun();  // discussion avec un agent, hors de toute tâche
    if (!run) return;
    claude::Orchestrator& o = run->engine;
    const std::string policy = o.settings.agentApprovals;
    if (policy != "edits" && policy != "all") return;
    AppOrchHost h(*this, *run);
    for (auto& [oc, who] : orchestrationConversations(*run)) {
        auto& s = *oc->session;
        if ((only && oc != only) || s.permissions.empty()) continue;
        // Cerveau : ses outils suivent « tout accepter » ; ses questions restent posées à l'utilisateur.
        const bool brain = s.localId == o.brainConvId;
        if (brain ? policy != "all" || !o.running() : !o.agentAtWork(s.localId)) continue;
        const auto reqs = s.permissions;  // répondre retire la demande de la liste
        for (auto& p : reqs) {
            // Un dossier ouvert en lecture : une commande qui le cite reste à l'appréciation de l'utilisateur.
            if (brain && o.access.commandCitesGrant(p.toolName, p.input, s.cwd, claude::userHome())) continue;
            claude::AgentApproval a = claude::agentApprovalFor(policy, p.toolName);
            if (a == claude::AgentApproval::Allow) {
                answerRequest(*oc, p.requestId, true, p.toolName == "ExitPlanMode");
                o.logEvent(h, "✓ " + who + " : autorisé d'office — " + permissionSummary(p));
            } else if (a == claude::AgentApproval::AnswerAlone && !brain) {
                s.respondPermission(p.requestId, false, claude::kAgentAloneAnswer);
                o.logEvent(h, who + " posait une question : renvoyée à l'agent pour qu'il décide seul.");
            }
        }
    }
}

std::vector<std::pair<OpenConversation*, std::string>> App::orchestrationConversations() {
    if (const claude::OrchRun* run = shownRun()) return orchestrationConversations(*run);
    return {};
}

std::vector<std::pair<OpenConversation*, std::string>> App::orchestrationConversations(const claude::OrchRun& run) {
    std::vector<std::pair<OpenConversation*, std::string>> v;
    const claude::Orchestrator& orch = run.engine;
    ws::Folder* project = orchFolder(run);
    for (auto& o : open_) {
        const std::string& id = o->session->localId;
        std::string who;
        if (id == orch.brainConvId) who = "Orchestrateur";
        for (auto& t : orch.tasks)
            if (who.empty() && t.convId == id) who = t.agent;
        for (auto& [agent, conv] : orch.agentConv)
            if (who.empty() && conv == id) who = agent;
        // Conversation d'un thème du projet hors de toute tâche (discussion avec un agent).
        if (who.empty() && project)
            if (ws::Folder* f = folderOf(*o); f && f->project() == project) who = f->name;
        if (!who.empty()) v.push_back({o.get(), who});
    }
    return v;
}

void App::drawOrchestratorRequests() {
    const auto& pal = ui::palette();
    int count = 0, approvals = 0;
    const auto convs = orchestrationConversations();
    for (auto& [oc, who] : convs)
        for (auto& p : oc->session->permissions) {
            ++count;
            if (!p.isQuestion) ++approvals;
        }
    if (!count) return;

    ImGui::PushStyleColor(ImGuiCol_Border, pal.warn);
    ImGui::SetNextWindowSizeConstraints(ImVec2(0, 0), ImVec2(FLT_MAX, std::max(ImGui::GetFontSize() * 10,
                                                                              ImGui::GetContentRegionAvail().y * 0.7f)));
    ImGui::BeginChild("##requests", ImVec2(0, 0), ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY);
    ImGui::PopStyleColor();
    ImGui::PushFont(fontBold, 0.0f);
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(pal.warn, "À traiter (%d)", count);
    ImGui::PopFont();
    bool acceptAll = false;
    if (approvals) {
        ui::sameLineIfFits(ui::buttonWidth("Tout accepter désormais"));
        acceptAll = ui::smallButton("Tout accepter désormais");
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Autorise les demandes en attente, et les suivantes des agents au travail sans vous les poser.\n"
                              "Réglable dans Réglages › Exécution › Demandes des agents.");
    }
    if (acceptAll) {
        orch_->settings.agentApprovals = "all";
        orch_->changed = true;
        for (auto& [oc, who] : convs) {
            const auto reqs = oc->session->permissions;
            for (auto& p : reqs)
                if (!p.isQuestion) answerRequest(*oc, p.requestId, true, p.toolName == "ExitPlanMode");
        }
        saveOrchestrator();
    } else {
        for (auto& [oc, who] : convs) {
            const auto reqs = oc->session->permissions;
            for (auto& p : reqs) {
                ImGui::Separator();
                drawPendingRequest(*oc, p, who);
            }
        }
    }
    ImGui::EndChild();
}

void App::orchestratorInterruptAgent(const std::string& project, const std::string& agent, const std::string& reason) {
    claude::OrchRun* run = orchRuns_.find(project);
    if (!run) return;
    AppOrchHost h(*this, *run);
    std::string err = run->engine.interruptAgent(h, agent, reason, false);
    if (!err.empty()) toast(agent + " : rien à interrompre — " + err + ".");
    saveOrchestrator(*run);
}

void App::orchestratorStopAgents(AgentStop mode, bool closing, bool shownOnly, const std::string& only) {
    std::vector<claude::OrchRun*> targets = orchRuns_.stopTargets();
    if (shownOnly) {
        targets.clear();
        if (claude::OrchRun* run = shownRun()) targets.push_back(run);
    }
    if (!only.empty()) {
        targets.clear();
        if (claude::OrchRun* run = orchRuns_.find(only)) targets.push_back(run);
    }
    for (claude::OrchRun* run : targets) {
        AppOrchHost h(*this, *run);
        run->cancelAuto();  // l'humain décide : plus de reprise d'office
        switch (mode) {
            case AgentStop::Interrupt: run->engine.interruptAll(h); break;
            case AgentStop::Finish: run->engine.finishThenPause(h); break;
            case AgentStop::Save: run->engine.suspend(h, closing); break;
        }
        saveOrchestrator(*run);
    }
    syncOpenOrchestrations();
}

void App::orchestratorLimitReached(claude::OrchRun& run, const std::string& win) {
    AppOrchHost h(*this, run);
    run.engine.limitReached(h, win);
    saveOrchestrator(run);
}

claude::CommandRunner* App::gitRunner() {
    if (!gitRunner_) {
        gitRunner_ = std::make_unique<claude::ProcessRunner>();
        // Vérification CMake : cmake et ninja de la chaîne (MSYS2…) devant le PATH, comme la voie locale.
        std::string tools = claude::findBuildToolsDir();
        if (!tools.empty()) {
#ifdef _WIN32
            const wchar_t* p = _wgetenv(L"PATH");
            std::string cur = p ? util::narrow(p) : std::string();
            gitRunner_->env.push_back({"PATH", tools + ";" + cur});
#else
            const char* p = std::getenv("PATH");
            gitRunner_->env.push_back({"PATH", tools + ":" + std::string(p ? p : "")});
#endif
        }
    }
    return gitRunner_.get();
}

void App::orchestratorRefreshBrain(claude::OrchRun& run) {
    claude::Orchestrator& o = run.engine;
    if (o.brainConvId.empty()) return;
    AppOrchHost h(*this, run);
    // Sans effet si rien n'a changé ; sinon la session repart (--resume, historique gardé) au prochain message.
    h.openBrain(o.brainConvId, o.brainPrompt(h.projectDir()), o.brainTools(), o.brainAllowRules(h.projectDir()), o.brainDirs(h.projectDir()));
}

bool App::orchestratorHoldChat(claude::OrchRun& run, OpenConversation& oc, const std::string& text,
                               const std::vector<claude::ImageAttachment>& images) {
    claude::Orchestrator& o = run.engine;
    std::vector<HeldBrainChat>& queue = orchUi_[run.project].heldChat;
    const std::string id = oc.session->localId;
    // Un message déjà retenu : les suivants attendent derrière lui (ordre conservé).
    if (queue.empty()) {
        AppOrchHost h(*this, run);
        if (o.holdChatForRotation(h).empty()) return false;
        // Récap déjà à jour : la conversation neuve est créée sur-le-champ et reprend le brouillon de l'ancienne,
        // qui contient encore ce message (sendDraft ne le vide qu'après) — il ne doit pas y réapparaître.
        if (o.brainConvId != id)
            if (OpenConversation* n = h.find(o.brainConvId); n && n->draft == text) {
                n->draft.clear();
                n->replaceDraft.clear();
                n->hasReplace = true;
            }
    }
    queue.push_back({id, text, images, now_});
    pushActivity(oc, ActivityKind::Info, "Votre message partira après le résumé de l'orchestrateur (cache expiré).");
    saveOrchestrator(run);
    return true;
}

void App::flushHeldBrainChat(const std::string& project) {
    std::vector<HeldBrainChat>& queue = orchUi_[project].heldChat;
    if (queue.empty() || orchForcePreparing_) return;
    claude::OrchRun* run = orchRuns_.find(project);  // nullptr : projet déchargé depuis
    AppOrchHost h(*this, run ? *run : *shownRun());
    std::string target;
    if (!run || !run->engine.chatRotationPending()) {
        target = queue.front().convId;  // rotation abandonnée (orchestrateur rechargé) : envoi tel quel
    } else if (run->engine.chatRotationReady(h)) {
        target = run->engine.brainConvId;
    } else if (now_ - queue.front().since > 300.0) {
        // Récap bloqué : mieux vaut un message cher qu'un message perdu.
        run->engine.cancelChatRotation();
        target = run->engine.brainConvId;
        if (!run->engine.brainRotating()) rotating_.erase(target);  // la prochaine rotation relancera son récap
        toast("Résumé de l'orchestrateur trop long : votre message part dans la conversation actuelle.", true);
    } else {
        return;
    }
    std::vector<HeldBrainChat> held = std::move(queue);
    queue.clear();
    if (!h.ensureOpen(target)) {
        toast("Message à l'orchestrateur non envoyé : sa conversation est introuvable.", true);
        return;
    }
    OpenConversation* oc = h.find(target);
    if (!oc) return;
    if (run && target == run->engine.brainConvId) orchestratorRefreshBrain(*run);
    for (auto& m : held) sendText(*oc, m.text, m.images, false);  // la session met les suivants en file
}

bool App::orchDecideAccess(const std::string& id, int accessId, claude::AccessState choice) {
    claude::OrchRun* run = orchRuns_.find(id);
    if (!run) return false;
    AppOrchHost h(*this, *run);
    const bool ok = run->engine.decideAccess(h, accessId, choice);
    saveOrchestrator(*run);
    return ok;
}

bool App::orchestratorAnswer(const std::string& answer, claude::OrchRun* run) {
    if (!run) run = shownRun();
    if (!run) return false;
    AppOrchHost h(*this, *run);
    if (!run->engine.answerHuman(h, answer)) return false;
    saveOrchestrator(*run);
    return true;
}

std::string App::economyReportText() {
    if (!orch_) return {};
    AppOrchHost h(*this, *shownRun());
    return orch_->economyReport(h);
}

claude::LocalLane* App::localLane() {
    const claude::OrchRun* run = shownRun();
    return run ? localLane(*run) : nullptr;
}

claude::LocalLane* App::localLane(const claude::OrchRun& run) {
    if (!run.engine.settings.localModes.active()) return nullptr;
    const claude::VerificationSettings& v = run.engine.settings.localModes.verification;
    // Réglages changés (vérification du projet, serveur local) : nouvelle voie, seulement quand elle est vide.
    const std::vector<claude::OrchRun*> all = orchRuns_.all();
    const bool taken = !run.busy() && std::any_of(all.begin(), all.end(), [](const claude::OrchRun* r) {
        return r->busy() && r->engine.settings.localModes.active();
    });
    if (localRt_ && localRt_->idle() && !taken &&
        (localRt_->verification.frozenPaths != v.frozenPaths || localRt_->verification.hiddenTestsDir != v.hiddenTestsDir ||
         localRt_->verification.checks != v.checks || localRt_->llm.toJson() != settings_.localLlm.toJson()))
        localRt_.reset();
    if (!localRt_) localRt_ = std::make_unique<claude::LocalRuntime>(settings_.localLlm, v, claudeExe_, dataDir_);
    return localRt_->lane.get();
}

void App::tickOrchestration(claude::OrchRun& run) {
    claude::Orchestrator& o = run.engine;
    if (!orchFolder(run)) {
        if (o.running()) o.pause("le projet n'existe plus dans vos projets");
        return;
    }
    AppOrchHost h(*this, run);
    o.blockedModels = settings_.modelAccess.blocked(accountPlan());  // ex. Fable hors abonnement Pro
    autoApproveAgents(nullptr, &run);  // avant le tick : une demande réglée d'office ne passe pas pour une attente de l'humain
    const claude::OrchState before = o.state;
    o.tick(h);
    orchRuns_.retryRefused(run, before, "Orchestration reprise : la place s'est libérée.");
    // Travaille, ou suit des tests en ligne : reste chargée et sera rechargée au lancement.
    if (o.running() || o.publishRequest().ci.state == claude::CiState::Watching) run.engaged = true;
    // Nouvelle question : la fenêtre système clignote ; la barre d'état et le sélecteur de pages le signalent.
    if (o.state == claude::OrchState::WaitingHuman && o.questionSeq != run.seenQuestion) {
        run.seenQuestion = o.questionSeq;
        if (!windowFocused_ && !o.quiet(util::nowUnix())) SDL_FlashWindow(window_, SDL_FLASH_UNTIL_FOCUSED);
    }
    if (o.changed && (now_ - run.lastSave > 2.0 || !o.running())) saveOrchestrator(run);
}

bool App::orchPublish(const std::string& id, PublishChoice choice, const std::string& shown) {
    claude::OrchRun* run = orchRuns_.find(id);
    // Revérifié sur le moteur : un accord ne vaut que pour ce qui était affiché.
    if (!run || !publishAllowed(run->engine.publishRequest(), choice, shown)) return false;
    AppOrchHost h(*this, *run);
    claude::Orchestrator& o = run->engine;
    const bool ok = choice == PublishChoice::Publish         ? o.publishAccept(h)
                    : choice == PublishChoice::PublishAnyway ? o.publishAcceptDespiteWarnings(h)
                    : choice == PublishChoice::Later         ? o.publishRefuse(h)
                    : choice == PublishChoice::Retry         ? o.publishRetry(h)
                                                             : false;
    if (ok) saveOrchestrator(*run);
    return ok;
}

void App::tickOrchestrator() {
    ++orchFrame_;
    orchRuns_.sweep();
    orchRuns_.arbiter.beginFrame();
    // Option cliquée dans le fil : réponse à la question en attente, sinon simple message au cerveau (orchestration
    // en pause ou arrêtée : ses directives seront appliquées à la reprise).
    if (!orchQuickAnswer_.empty()) {
        std::string a = std::move(orchQuickAnswer_), id = std::move(orchQuickAnswerConv_);
        orchQuickAnswer_.clear();
        claude::OrchRun* owner = orchRunOf(id);  // le clic vise le cerveau de cette conversation
        if (owner && owner->engine.state == claude::OrchState::WaitingHuman && id == owner->engine.brainConvId) {
            if (!orchestratorAnswer(a, owner)) toast("Réponse impossible pour l'instant : l'orchestrateur est occupé.", true);
        } else if (int idx = indexOfConversation(id); idx >= 0) {
            sendText(*open_[idx], a);
        }
    }
    // Clé API au plafond (sans « Envoyer quand même ») : pause avant toute nouvelle tâche.
    if (orchRuns_.anyRunning() && apiBilling() && settings_.apiLimits.block && !apiOverrideActive()) {
        claude::ApiLimitState api = apiLimitState();
        if (api.level == claude::ApiLimitLevel::Reached) {
            orchRuns_.pauseAll(claude::AutoPause::Api, "limite de dépense API atteinte (" + api.reason + ") : voir le panneau Usage");
            saveOrchestrations();
        }
    }
    if (localRt_) localRt_->tick(util::nowUnix());
    // Reprises dues (connexion retrouvée, plafond levé, lancement, place libérée) : une par image, sous l'arbitre.
    AppOrchHost::wire(*this);
    if (claude::OrchRun* run = orchRuns_.nextResume(orchProject_)) {
        const std::string note = run->resumeNote;
        orchestratorResume(*run);
        const ws::Folder* f = orchFolder(*run);
        const std::string who = orchRuns_.size() > 1 && f ? f->name + " : " : std::string();
        if (run->engine.running()) toast(who + note);
        else toast(who + "reprise refusée — " + run->engine.pauseReason, true);
    }
    // Une erreur sur l'une la met en pause : les autres continuent.
    for (claude::OrchRun* run : orchRuns_.all()) {
        try {
            tickOrchestration(*run);
        } catch (const std::exception& e) {
            if (!run->engine.running()) continue;
            run->engine.pause(std::string("erreur interne : ") + e.what());
            run->engine.changed = true;
            const ws::Folder* f = orchFolder(*run);
            toast((f ? f->name : run->project) + " : orchestration en pause après une erreur — " + e.what(), true);
        }
    }
    // Messages directs retenus le temps du récap d'un cerveau (y compris d'un projet déchargé depuis).
    for (auto& [project, ui] : orchUi_)
        if (!ui.heldChat.empty() && shownRun()) flushHeldBrainChat(project);
    syncOpenOrchestrations();
}

// ---------------------------------------------------------------------------
// Page « Orchestrateur »
// ---------------------------------------------------------------------------

bool App::isOrchBrain(const std::string& convId) const {
    const claude::OrchRun* run = orchRunOf(convId);
    return run && run->engine.brainConvId == convId;
}

void App::openOrchestratorPage(bool discussion) {
    if (dash_ && ImGui::GetCurrentContext() != mainCtx_) SDL_RaiseWindow(window_);
    page_ = 2;
    if (discussion) {
        orchShowDiscussion_ = true;
        if (orch_ && !orch_->brainConvId.empty()) {
            AppOrchHost host(*this, *shownRun());
            host.ensureOpen(orch_->brainConvId);
        }
    }
    SDL_RaiseWindow(window_);
}

void App::autoLoadOrchestrator() {
    if (orch_) {
        orchRestored_ = true;
        return;
    }
    ws::Folder* best = nullptr;
    fs::file_time_type bestT{};
    for (auto& p : workspace_.projects()) {
        std::error_code ec;
        auto f = p->path / kOrchFile;
        if (!fs::exists(f, ec)) continue;
        auto t = fs::last_write_time(f, ec);
        if (!best || t > bestT) best = p.get(), bestT = t;
    }
    // La plus récente, comme toujours, puis celles qui étaient en cours à la fermeture (ou au plantage).
    const claude::RestorePlan plan = claude::planRestore(
        best ? util::pathToUtf8(best->path) : std::string(), settings_.openOrchestrations, [this](const std::string& path) {
            ws::Folder* p = workspace_.findFolderByPath(util::pathFromUtf8(path));
            std::error_code ec;
            return p && p->isProject && fs::exists(p->path / kOrchFile, ec);
        });
    const std::vector<std::string> listed = settings_.openOrchestrations;
    AppOrchHost::wire(*this);
    std::string shown, working;
    for (auto& path : plan.load) {
        showOrchestrator("");  // chacune reste chargée : la précédente n'est ni quittée ni déchargée
        if (!loadOrchestrator(workspace_.findFolderByPath(util::pathFromUtf8(path)))) continue;
        claude::OrchRun& run = *shownRun();
        if (std::find(listed.begin(), listed.end(), path) != listed.end()) run.engaged = true;
        if (shown.empty()) shown = path;
        if (!run.engine.running()) continue;
        // Relue avec une question en attente dans un dépôt où une autre travaille déjà : elle attend son tour.
        if (const std::string why = orchRuns_.arbiter.launchRefusal(run.project); !why.empty()) {
            run.autoReason = "reprise automatique en attente : " + why;
            run.engine.pause(run.autoReason);
            run.resumeWanted = true;
            saveOrchestrator(run);
        } else if (working.empty()) {
            working = path;
        }
    }
    showOrchestrator(working.empty() ? shown : working);
    for (auto& path : plan.missing)
        toast("Orchestration non rechargée, projet introuvable : " + util::pathToUtf8(util::pathFromUtf8(path).filename()) + ".",
              true);
    orchRestored_ = true;
    syncOpenOrchestrations();
}

// État + budget + commandes.
// Jauge de budget : remplissage jusqu'à cible + tolérance, repère de la cible, zone de tolérance teintée.
void App::drawBudgetGauge(double f, double tol, float width, float height) {
    const auto& pal = ui::palette();
    tol = std::max(0.0, tol);
    ImVec2 p0 = ImGui::GetCursorScreenPos();
    if (width <= 0) width = ImGui::GetContentRegionAvail().x;
    ImGui::Dummy(ImVec2(width, height));
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float span = (float)(1.0 + tol);
    float xt = p0.x + width * (1.0f / span);  // position de la cible
    ImVec2 p1(p0.x + width, p0.y + height);
    float r = height * 0.5f;
    dl->AddRectFilled(p0, p1, ui::col(pal.cardBg), r);
    if (tol > 0) dl->AddRectFilled(ImVec2(xt, p0.y), p1, ui::col(pal.warn, 0.16f), r, ImDrawFlags_RoundCornersRight);
    float fill = (float)std::clamp(f / span, 0.0, 1.0);
    ImVec4 c = f >= 1.0 + tol ? pal.err : f >= 1.0 ? pal.warn : f >= 0.75 ? ImVec4(0.90f, 0.72f, 0.25f, 1) : pal.ok;
    if (fill > 0) dl->AddRectFilled(p0, ImVec2(p0.x + std::max(width * fill, r * 2), p1.y), ui::col(c), r);
    // Repères : phase finale (75 %) et cible
    float x75 = p0.x + width * (0.75f / span);
    dl->AddLine(ImVec2(x75, p0.y + 2), ImVec2(x75, p1.y - 2), ui::col(pal.dim, 0.6f), 1.0f);
    dl->AddLine(ImVec2(xt, p0.y - 3), ImVec2(xt, p1.y + 3), ui::col(ImGui::GetStyleColorVec4(ImGuiCol_Text), 0.9f), 2.0f);
    dl->AddRect(p0, p1, ui::col(ImGui::GetStyleColorVec4(ImGuiCol_Border)), r);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Trait fin : phase finale (75 %%) — l'orchestrateur resserre le périmètre.\n"
                          "Trait épais : la cible (100 %%).\n"
                          "Zone orangée : marge (+%d %%) pour terminer proprement ; arrêt ferme au bout.",
                          (int)std::lround(tol * 100));
}

namespace {
// Dépense, limite et part utilisée d'une orchestration lancée. Session de 5 h tout juste réinitialisée (ou comptes
// restés sur une session passée) : chiffres de la nouvelle session, estimés jusqu'à la prochaine mesure.
struct BudgetNow {
    bool limited = false, capped = false;
    double spent = 0, allowance = 0, fraction = -1;
};
BudgetNow budgetNow(claude::Orchestrator& o, const claude::RateWindow* five, bool sub, int64_t now) {
    BudgetNow b;
    b.limited = sub ? o.settings.sessionShare > 0 : o.settings.maxCostUsd > 0;
    const bool stale = sub && five && o.windowStale(five->resetsAt, now);
    const bool fresh = sub && five && five->expired(now);
    const double u = sub && five ? five->current(now) : -1;
    b.spent = sub ? (stale ? 0.0 : o.windowSpent) : o.budgetSpentUsd();
    b.allowance = sub ? o.sessionAllowance() : o.settings.maxCostUsd;
    b.fraction = b.limited ? o.budgetFraction() : -1;
    if (fresh || stale) {
        b.spent = 0;
        b.allowance = b.limited ? o.allowanceFor(fresh ? 0.0 : std::max(0.0, u)) : 0;
        b.fraction = b.limited ? 0.0 : -1;
    }
    b.capped = sub && five && o.settings.usagePause > 0 && u >= o.settings.usagePause;
    return b;
}
}  // namespace

// Carte « Budget » : chiffres lisibles, jauge, quota du compte, relance.
void App::drawOrchestratorBudgetCard(bool sub, bool withBar) {
    const auto& pal = ui::palette();
    auto& o = *orch_;
    AppOrchHost host(*this, *shownRun());
    float fs = ImGui::GetFontSize();
    const claude::RateWindow* five = usage_.find("five_hour");
    const claude::RateWindow* week = usage_.find("seven_day");
    int64_t nowT = util::nowUnix();
    bool idle = o.state == claude::OrchState::Idle;

    // Titre + relance
    ImGui::PushFont(fontBold, 0.0f);
    ImGui::TextUnformatted("Budget");
    ImGui::PopFont();
    ImGui::SameLine();
    if (sub)
        ImGui::TextDisabled("abonnement%s · limite de 5 h en cours",
                            usage_.subscription.empty() ? "" : (" " + usage_.subscription).c_str());
    else
        ImGui::TextDisabled("API · en dollars");
    bool limited = sub ? o.settings.sessionShare > 0 : o.settings.maxCostUsd > 0;
    // Comptes de l'orchestrateur restés sur une session de 5 h passée (orchestration terminée depuis) : rien
    // n'a été consommé par elle dans la session en cours.
    const bool staleWindow = sub && five && o.windowStale(five->resetsAt, nowT);
    double spent = sub ? (staleWindow ? 0.0 : o.windowSpent) : o.budgetSpentUsd();
    if (!idle && limited) {
        // Rien de consommé mais une limite figée par une relance précédente : on peut revenir à la part du niveau.
        bool recalc = sub && spent <= 1e-9 && o.budgetOverridden();
        const char* lbl = recalc ? "↺ Recalculer le budget" : "↺ Relancer le budget";
        ImGui::SameLine(std::max(ImGui::GetCursorPosX(), ImGui::GetWindowContentRegionMax().x - ImGui::CalcTextSize(lbl).x -
                                                             ImGui::GetStyle().FramePadding.x * 2));
        ImGui::BeginDisabled(spent <= 1e-9 && !recalc);
        if (ImGui::SmallButton(lbl)) {
            o.resetBudget(host);
            saveOrchestrator();
        }
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            if (recalc) {
                double u5 = five ? five->current(nowT) : -1;
                double room = u5 >= 0 ? std::max(0.0, o.ceiling() - (u5 - spent)) : -1;
                ImGui::SetTooltip("La limite actuelle (%s) vient d'une relance précédente.\n"
                                  "Revenir à la part normale du niveau : %s de ce qui reste%s.",
                                  pctText(o.sessionAllowance()).c_str(), pctText(o.settings.sessionShare).c_str(),
                                  room >= 0 ? (", soit ≈ " + pctText(o.settings.sessionShare * room) + " de la limite de 5 h").c_str() : "");
            } else if (spent <= 1e-9) {
                ImGui::SetTooltip("Rien n'a encore été consommé : le budget prévu (zone bleue) est entier.");
            } else {
                ImGui::SetTooltip("Remet le compteur à 0 pour prolonger le travail au même niveau.\n"
                                  "La limite reste la même, sauf s'il reste moins que cela sur la limite de 5 h :\n"
                                  "elle est alors ramenée à ce qui reste (abonnement).");
            }
        }
    }

    auto fmt = [&](double v) { return sub ? pctText(v) : util::formatUsd(v); };
    float avail = ImGui::GetContentRegionAvail().x;
    auto stat = [&](const char* label, const std::string& value, ImVec4 color, float w, bool last = false) {
        ImGui::BeginGroup();
        ImGui::TextDisabled("%s", label);
        ImGui::PushFont(fontBold, ImGui::GetStyle().FontSizeBase * 1.55f);
        ImGui::TextColored(color, "%s", value.c_str());
        ImGui::PopFont();
        ImGui::EndGroup();
        if (!last) ImGui::SameLine(0, std::max(fs * 0.6f, w - ImGui::GetItemRectSize().x));
    };
    // Abonnement : où en est la session de 5 h du compte (le chiffre qui compte vraiment)
    const double u = sub && five ? five->current(nowT) : -1;
    const double ceil = o.ceiling();
    auto sessionColor = [&](double v) {
        return v >= ceil ? pal.err : v >= ceil - 0.15 ? pal.warn : ImGui::GetStyleColorVec4(ImGuiCol_Text);
    };
    auto sessionStat = [&](float w, bool last = false) {
        if (u >= 0) stat("Limite de 5 h", pctText(u), sessionColor(u), w, last);
    };
    const double base = o.windowBase >= 0 && !staleWindow ? o.windowBase : std::max(0.0, u - spent);
    // Tolérance en vigueur : repères ancrés (fins fixes dans la session) ou part du budget
    const double tol = idle ? o.toleranceFor(std::max(0.0, u)) : o.tolerance();

    if (idle) {
        // Avant le départ : ce que représentera le budget
        float colW = std::max(fs * 8.0f, avail / 2);
        if (!limited) {
            sessionStat(colW);
            stat("Budget", "Aucune", pal.dim, colW, true);
            ImGui::TextDisabled(sub ? "Seules les limites d'usage arrêtent l'orchestration ; elle enchaîne les périodes de 5 h."
                                    : "Aucune limite de dépense.");
            if (u >= 0 && withBar) {
                SessionBarEdit e;
                drawSessionBar(u, u, 0, 0, 0, ceil, -1, fs * 1.35f, &e);
                applySessionBarEdit(e, u, 0, 0);
            }
        } else if (sub && five) {
            double room = std::max(0.0, ceil - u);
            const double alloc = o.allowanceFor(u);
            sessionStat(colW);
            stat("Alloué (limite de 5 h)", "≈ " + pctText(alloc), pal.accent, colW, true);
            if (withBar) {
                SessionBarEdit e;
                e.limited = true;
                drawSessionBar(u, u, 0, alloc, tol, ceil, -1, fs * 1.35f, &e);
                applySessionBarEdit(e, u, alloc, tol);
            }
            if (o.settings.budgetEnd >= 0)
                ImGui::TextDisabled("Fin du budget fixée à %s de la limite de 5 h (repère déplacé à la main)",
                                    pctText(o.settings.budgetEnd).c_str());
            else
                ImGui::TextDisabled("%s de ce qui reste avant la limite (%s) · renouvelé à chaque réinitialisation",
                                    pctText(o.settings.sessionShare).c_str(), pctText(room).c_str());
        } else if (sub) {
            stat("Alloué", pctText(o.settings.sessionShare) + " du restant", pal.accent, fs * 14, true);
            ImGui::TextDisabled("Forfait mesuré au démarrage.");
        } else {
            stat("Budget", util::formatUsd(o.settings.maxCostUsd), pal.accent, fs * 10, true);
        }
    } else {
        const BudgetNow now = budgetNow(o, five, sub, nowT);
        const double allowance = now.allowance, f = now.fraction;
        spent = now.spent;
        ImVec4 vc = f >= 1.0 + tol ? pal.err : f >= 1.0 ? pal.warn : f >= 0.75 ? ImVec4(0.90f, 0.72f, 0.25f, 1) : pal.ok;
        const bool capped = now.capped;
        int cols = (u >= 0 ? 1 : 0) + (limited ? 4 : 1);
        float colW = std::max(fs * 6.5f, avail / (float)cols);
        sessionStat(colW);
        // Abonnement : entiers cohérents avec la barre (reste = limite − orchestration)
        const int iSpent = pctInt(spent), iLimit = pctInt(allowance);
        stat(sub ? "Orchestration" : "Consommé", sub ? pctOf(iSpent) : fmt(spent),
             limited ? vc : ImGui::GetStyleColorVec4(ImGuiCol_Text), colW, !limited);
        if (limited) {
            stat("Budget", capped ? std::string("—") : sub ? pctOf(iLimit) : fmt(allowance), ImGui::GetStyleColorVec4(ImGuiCol_Text), colW);
            stat("Reste", capped ? std::string("—") : sub ? pctOf(std::max(0, iLimit - iSpent)) : fmt(std::max(0.0, allowance - spent)),
                 pal.dim, colW);
            stat("Budget utilisé", std::to_string((int)std::lround(f * 100)) + " %", vc, colW, true);
        }
        if (sub && five && five->expired(nowT) && !idle) {
            // La session de 5 h vient de se réinitialiser : l'ancien budget ne vaut plus, le nouveau sera calculé à
            // la prochaine mesure (dès qu'un agent ou l'orchestrateur répond, ou à l'actualisation de l'usage).
            ImGui::TextColored(pal.link, "Limite de 5 h réinitialisée : le budget sera recalculé dès la prochaine mesure.");
            drawSessionBar(0, 0, 0, allowance, tol, ceil, -1, fs * 1.35f);
        } else if (u >= 0 && withBar) {
            SessionBarEdit e;
            e.limited = limited && !capped;
            drawSessionBar(u, base, spent, limited && !capped ? allowance : 0, tol, ceil, -1, fs * 1.35f, &e);
            // Part rapportée à windowBase, comme sessionAllowance : la zone bleue suit exactement la souris.
            applySessionBarEdit(e, base,
                                limited && !capped ? allowance : 0, tol);
            if (limited && !capped && o.settings.budgetEnd >= 0 && allowance <= 1e-9) {
                // Le message est long et la carte étroite : sans enveloppe, il est coupé au bord.
                ImGui::PushTextWrapPos(0);
                ImGui::TextColored(pal.warn,
                                   "Fin du budget fixée à %s, déjà dépassée par l'usage actuel (%s) : plus rien n'est "
                                   "alloué. Faites glisser le repère bleu vers la droite.",
                                   pctText(o.settings.budgetEnd).c_str(), pctText(u).c_str());
                ImGui::PopTextWrapPos();
            }
            else if (limited && !capped && o.settings.budgetEnd >= 0)
                ImGui::TextDisabled("Fin du budget fixée à %s de la limite de 5 h (repère déplacé à la main)",
                                    pctText(o.settings.budgetEnd).c_str());
        }
        if (u < 0 && limited) drawBudgetGauge(f, tol, -1, fs * 0.85f);
        if (limited) {
            if (capped)
                ImGui::TextColored(pal.warn, "Limite du compte atteinte (%s ≥ %s) : l'orchestration attend la réinitialisation "
                                             "de la limite de 5 h%s, puis reprend avec un budget renouvelé.",
                                   pctText(u).c_str(), pctText(o.settings.usagePause).c_str(),
                                   five->resetsAt > nowT ? (" (dans " + util::humanDuration(five->resetsAt - nowT) + ")").c_str() : "");
            else if (f >= 1.0 + tol)
                ImGui::TextColored(pal.err, "Budget épuisé (cible + marge).");
            else if (f >= 1.0)
                ImGui::TextColored(pal.warn, "Cible atteinte : marge utilisable jusqu'à %s pour terminer proprement.",
                                   sub && o.windowBase >= 0
                                       ? (pctText(std::min(1.0, o.windowBase + allowance * (1.0 + tol))) + " de la limite de 5 h").c_str()
                                       : pctText(1.0 + tol).c_str());
            else if (f >= 0.75)
                ImGui::TextColored(ImVec4(0.90f, 0.72f, 0.25f, 1), "Phase finale : l'orchestrateur resserre le périmètre.");
        } else {
            ImGui::TextDisabled("Sans limite%s.", sub ? " : seules les limites d'usage arrêtent l'orchestration" : "");
        }
    }
    // Quota du compte et équivalent API, sur une ligne
    if (sub && five) {
        std::string info;
        if (five->expired(nowT))
            info = "limite de 5 h réinitialisée : mesure en attente";
        else if (five->resetsAt > nowT)
            info = "réinitialisation dans " + util::humanDuration(five->resetsAt - nowT);
        info += std::string(info.empty() ? "" : " · ") + "semaine à " + (week ? pctText(week->current(nowT)) : std::string("?"));
        if (o.spentUsd > 0)
            info += " · équivalent API " + util::formatUsd(o.spentUsd) +
                    (o.brainSpentUsd > 0 ? ", dont orchestrateur " + util::formatUsd(o.brainSpentUsd) : std::string()) +
                    " (non facturé)";
        ImGui::TextDisabled("%s", info.c_str());
        if (ImGui::IsItemHovered() && o.spentUsd > 0)
            ImGui::SetTooltip("Ce que l'orchestration aurait coûté facturée à l'usage (API). Avec l'abonnement, seul le\n"
                              "forfait compte : rien n'est facturé.\n\n"
                              "« Dont orchestrateur » : sa propre discussion, qu'il relit à chaque tour. Son modèle se\n"
                              "règle dans l'onglet Modèles.");
    } else if (sub && o.spentUsd > 0) {
        ImGui::TextDisabled("Équivalent API indicatif : %s (non facturé)", util::formatUsd(o.spentUsd).c_str());
    } else if (!sub && o.spentUsd > o.budgetSpentUsd() + 1e-9) {
        ImGui::TextDisabled("Total depuis le départ : %s", util::formatUsd(o.spentUsd).c_str());
    }
}

// Barre de la session de 5 h (0 → 100 % de la fenêtre du compte), lisible d'un coup d'œil :
//   gris      = usage hors orchestration (vos autres conversations, l'usage d'avant le départ)
//   vert      = consommé par l'orchestration (orange puis rouge au-delà du budget)
//   bleu      = ce qui RESTE du budget de l'orchestration (le cadre bleu = tout son budget)
//   hachures  = dépassement toléré pour finir proprement
//   rouge     = au-delà du plafond du compte
// Chaque segment porte sa valeur, centrée, s'il est assez large ; la fin du budget et le plafond sont repérés sur
// une règle sous la barre ; l'infobulle décrit le segment survolé.
// « compact » (en-tête) : la barre seule, en lecture seule, sans texte, règle, légende ni infobulle ; tout segment
// non nul fait 2 px au moins et les trois repères (budget, tolérance, plafond) sont des traits distincts.
void App::drawSessionBar(double used, double base, double spent, double allowance, double tol, double ceiling,
                         float width, float height, SessionBarEdit* edit, bool compact) {
    const auto& pal = ui::palette();
    ImVec2 p0 = ImGui::GetCursorScreenPos();
    if (width <= 0) width = ImGui::GetContentRegionAvail().x;
    ImGuiID barId = 0;
    bool hovered = false, itemActive = false, itemActivated = false, itemReleased = false;
    if (edit) {
        // Repères saisissables un peu au-dessus et au-dessous de la barre. L'état est lu juste après le bouton :
        // le Dummy qui suit devient le « dernier élément ».
        const float grab = height * 0.35f;
        ImGui::SetCursorScreenPos(ImVec2(p0.x, p0.y - grab));
        ImGui::InvisibleButton("##sessionbar", ImVec2(width, height + grab * 2));
        barId = ImGui::GetItemID();
        hovered = ImGui::IsItemHovered();
        itemActive = ImGui::IsItemActive();
        itemActivated = ImGui::IsItemActivated();
        itemReleased = ImGui::IsItemDeactivated();
        ImGui::SetCursorScreenPos(ImVec2(p0.x, p0.y + height));
        ImGui::Dummy(ImVec2(0, 0));
    } else {
        ImGui::Dummy(ImVec2(width, height));
        hovered = ImGui::IsItemHovered();
    }
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p1(p0.x + width, p0.y + height);
    const float r = height * 0.35f;
    auto X = [&](double v) { return p0.x + width * (float)std::clamp(v, 0.0, 1.0); };
    used = std::clamp(used, 0.0, 1.0);
    spent = std::clamp(spent, 0.0, used);
    (void)base;  // la référence de l'orchestrateur peut être périmée : on part toujours de l'usage réel
    const double others = std::max(0.0, used - spent);
    const double zoneEnd = others + allowance;               // fin du budget de l'orchestration
    const double tolEnd = others + allowance * (1.0 + tol);   // fin de la tolérance
    const double left = std::max(0.0, zoneEnd - used);        // ce qui reste du budget
    const ImVec4 planned = ImVec4(0.36f, 0.58f, 0.98f, 1.0f);
    const ImVec4 grey = ImVec4(pal.dim.x, pal.dim.y, pal.dim.z, 0.55f);
    // Valeurs affichées, cohérentes entre elles
    const int iUsed = pctInt(used), iSpent = std::min(pctInt(spent), iUsed), iOthers = iUsed - iSpent;
    const int iBudget = pctInt(allowance), iLeft = std::max(0, iBudget - iSpent), iEnd = iOthers + iBudget;
    const int iCeil = pctInt(ceiling), iTolEnd = iOthers + pctInt(allowance * (1.0 + tol));
    const ImVec4 oc = allowance > 0 && spent >= allowance * (1.0 + tol) ? pal.err
                      : allowance > 0 && spent >= allowance                ? pal.warn
                                                                           : pal.ok;

    // --- Segments ---
    // Un segment qui touche un bout de la barre en reprend l'arrondi, sinon ses coins carrés en dépassent.
    auto segment = [&](float x0, float x1, ImU32 c) {
        if (x1 <= x0) return;
        ImDrawFlags f = (x0 <= p0.x + 0.5f ? ImDrawFlags_RoundCornersLeft : 0) |
                        (x1 >= p1.x - 0.5f ? ImDrawFlags_RoundCornersRight : 0);
        dl->AddRectFilled(ImVec2(x0, p0.y), ImVec2(x1, p1.y), c, f ? r : 0.0f, f ? f : ImDrawFlags_RoundCornersNone);
    };
    // Bornes des segments ; en compact, chacun de ceux qui ne sont pas nuls garde au moins 2 px.
    const float minW = compact ? 2.0f : 0.0f;
    auto after = [&](float from, double v, bool shown) {
        return shown ? std::min(p1.x, std::max(X(v), from + minW)) : from;
    };
    const float xOthers = after(p0.x, others, others > 0);
    const float xUsed = after(xOthers, used, spent > 0);
    const float xZone = allowance > 0 && left > 0 ? after(xUsed, zoneEnd, true) : X(zoneEnd);
    dl->AddRectFilled(p0, p1, ui::col(pal.cardBg), r);
    if (ceiling < 1.0) segment(X(ceiling), p1.x, ui::col(pal.err, 0.13f));
    if (others > 0) segment(p0.x, xOthers, ui::col(grey));
    if (allowance > 0 && left > 0) segment(xUsed, xZone, ui::col(planned, 0.42f));
    // Tolérance : hachures
    if (allowance > 0 && tol > 0) {
        float h0 = std::max(xUsed, std::max(X(zoneEnd), xZone)), h1 = X(tolEnd);
        if (h1 > h0 + 1) {
            dl->PushClipRect(ImVec2(h0, p0.y), ImVec2(h1, p1.y), true);
            for (float x = h0 - height; x < h1; x += 5.0f)
                dl->AddLine(ImVec2(x, p1.y), ImVec2(x + height, p0.y), ui::col(pal.warn, 0.55f), 1.0f);
            dl->PopClipRect();
        }
    }
    if (spent > 0) segment(xOthers, xUsed, ui::col(oc, 0.9f));
    if (allowance > 0 && !compact)
        dl->AddRect(ImVec2(xOthers, p0.y + 1), ImVec2(xZone, p1.y - 1), ui::col(planned), 2.0f, 0, 1.5f);
    dl->AddRect(p0, p1, ui::col(ImGui::GetStyleColorVec4(ImGuiCol_Border)), r);
    if (compact) {
        // Budget : bleu, dépasse en haut et en bas. Tolérance : orange, dépasse en bas seulement. Plafond : rouge,
        // le plus haut. Budget confondu avec le plafond : décalé à sa gauche.
        auto tick = [&](float x, float up, float down, const ImVec4& c) {
            x = std::clamp(x, p0.x + 1, p1.x - 1);
            dl->AddRectFilled(ImVec2(x - 1, p0.y - up), ImVec2(x + 1, p1.y + down), ui::col(c));
        };
        if (allowance > 0) {
            float xb = X(zoneEnd);
            if (ceiling < 1.0 && std::fabs(xb - X(ceiling)) < 3) xb = X(ceiling) - 3;
            tick(xb, 3, 3, planned);
            if (tol > 0) tick(std::max(X(tolEnd), xb + 3), 0, 4, pal.warn);
        }
        if (ceiling < 1.0) tick(X(ceiling), 5, 5, pal.err);
        return;
    }
    if (ceiling < 1.0) dl->AddLine(ImVec2(X(ceiling), p0.y - 3), ImVec2(X(ceiling), p1.y + 3), ui::col(pal.err), 2.0f);

    // --- Repères déplaçables : fin du budget (bleu), fin de la tolérance (jaune), plafond (rouge) ---
    enum Handle { HNone = 0, HBudget, HTol, HCeil };
    int handle = HNone, hoverHandle = HNone;
    if (edit) {
        struct H {
            int id;
            double v;
            float bias;  // repères confondus : à gauche le budget, à droite le plafond
        };
        std::vector<H> hs;
        if (allowance > 0) {
            hs.push_back({HBudget, zoneEnd, -3.0f});
            hs.push_back({HTol, tolEnd, 0.0f});
        } else if (edit->limited) {
            // Budget limité mais à zéro : le repère posé à la main a été dépassé par l'usage hors
            // orchestration, donc l'allocation est nulle (comportement voulu). Il faut malgré tout
            // garder son repère — sans lui, plus rien à saisir, et aucun moyen de le ramener en
            // avant. On le pose au bord du consommé, d'où il ne peut que repartir vers la droite.
            // Le repère de tolérance réapparaît de lui-même dès que l'allocation redevient positive.
            hs.push_back({HBudget, used, 0.0f});
        }
        hs.push_back({HCeil, ceiling, 3.0f});
        const float mx = ImGui::GetMousePos().x;
        float best = ImGui::GetFontSize() * 0.55f;
        for (auto& h : hs) {
            float d = std::fabs(mx - (X(h.v) + h.bias));
            if (d < best) best = d, hoverHandle = h.id;
        }
        ImGuiStorage* st = ImGui::GetStateStorage();
        if (itemActivated) st->SetInt(barId, hoverHandle);
        handle = itemActive || itemReleased ? st->GetInt(barId, HNone) : HNone;
        if (!hovered && !itemActive) hoverHandle = HNone;
        if (handle != HNone || hoverHandle != HNone) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
        if (itemActive && handle != HNone) {
            double v = std::round(std::clamp((double)((mx - p0.x) / width), 0.0, 1.0) * 100.0) / 100.0;
            edit->others = others;
            const auto which = handle == HBudget ? claude::BudgetMarker::Budget
                               : handle == HTol  ? claude::BudgetMarker::Tolerance
                                                 : claude::BudgetMarker::Ceiling;
            const auto m = claude::moveBudgetMarker(which, v, used, others, zoneEnd, tolEnd, ceiling, allowance > 0);
            edit->budgetEnd = m.budgetEnd;
            edit->tolEnd = m.tolEnd;
            edit->ceiling = m.ceiling;
        }
        if (itemReleased && handle != HNone) edit->released = true;
        // Positions réellement saisissables (et non « allowance > 0 »), pour que le test scripté
        // puisse viser le repère de budget même dans le cas dégénéré ci-dessus.
        auto posOf = [&](int id) {
            for (auto& x : hs)
                if (x.id == id) return (double)x.v;
            return -1.0;
        };
        sessionBarGeom_ = {p0.x, p0.y + height * 0.5f, width, posOf(HBudget), posOf(HTol), ceiling};
        // Poignées : trait vertical qui dépasse de la barre + pastille
        for (auto& h : hs) {
            ImVec4 c = h.id == HBudget ? planned : h.id == HTol ? pal.warn : pal.err;
            bool hot = handle == h.id || (handle == HNone && hoverHandle == h.id);
            float x = X(h.v);
            float ext = height * (hot ? 0.38f : 0.25f);
            float hw = hot ? 3.5f : 2.5f;
            dl->AddRectFilled(ImVec2(x - hw, p0.y - ext), ImVec2(x + hw, p1.y + ext), ui::col(c, hot ? 1.0f : 0.85f), 2.0f);
            dl->AddRect(ImVec2(x - hw, p0.y - ext), ImVec2(x + hw, p1.y + ext), ui::col(ImVec4(0, 0, 0, 0.55f)), 2.0f);
        }
    }

    // --- Valeurs centrées dans leur segment (seulement si elles y tiennent) ---
    ImFont* font = fontBold ? fontBold : ImGui::GetFont();
    const float fsz = ui::fontPx(std::min(height * 0.72f, ImGui::GetFontSize()));
    const float ty = p0.y + (height - fsz) * 0.5f;
    auto textW = [&](const std::string& t) { return font->CalcTextSizeA(fsz, FLT_MAX, 0, t.c_str()).x; };
    auto centered = [&](double a, double b, const std::string& t, ImU32 c) {
        float x0 = X(a), x1 = X(b), w = textW(t);
        if (x1 - x0 < w + 8) return;
        dl->AddText(font, fsz, ImVec2((x0 + x1 - w) * 0.5f, ty), c, t.c_str());
    };
    const ImU32 white = ui::col(ImVec4(1, 1, 1, 0.95f));
    centered(0, others, pctOf(iOthers), white);
    centered(others, used, pctOf(iSpent), ui::col(ImVec4(0.05f, 0.05f, 0.05f, 0.9f)));
    if (allowance > 0 && left > 0) {
        std::string lt = "reste " + pctOf(iLeft);
        if (X(zoneEnd) - X(used) >= textW(lt) + 8) centered(used, zoneEnd, lt, white);
        else centered(used, zoneEnd, pctOf(iLeft), white);
    }

    // --- Règle sous la barre : fin du budget, plafond ---
    {
        const float rfs = ui::fontPx(ImGui::GetFontSize() * 0.8f);
        ImFont* rf = fontUi ? fontUi : ImGui::GetFont();
        float y = p1.y + 2;
        struct Mark {
            double v;
            std::string text;
            ImVec4 color;
        };
        std::vector<Mark> marks;
        if (allowance > 0) marks.push_back({zoneEnd, "fin du budget " + pctOf(iEnd), planned});
        if (ceiling < 1.0) marks.push_back({ceiling, "pause à " + pctOf(iCeil), pal.err});
        std::sort(marks.begin(), marks.end(), [](const Mark& a, const Mark& b) { return a.v < b.v; });
        float taken = p0.x - 1e6f;
        for (auto& m : marks) {
            float w = rf->CalcTextSizeA(rfs, FLT_MAX, 0, m.text.c_str()).x;
            float x = X(m.v);
            float lx = std::clamp(x - w * 0.5f, p0.x, p1.x - w);
            if (lx < taken + 8) {  // chevauchement : on décale à droite si possible
                lx = taken + 8;
                if (lx + w > p1.x) continue;
            }
            dl->AddLine(ImVec2(x, p1.y), ImVec2(x, y + 3), ui::col(m.color, 0.8f), 1.5f);
            dl->AddText(rf, rfs, ImVec2(lx, y + 3), ui::col(m.color), m.text.c_str());
            taken = lx + w;
        }
        ImGui::Dummy(ImVec2(width, rfs + 4));
    }

    // --- Légende : pastille + valeur ---
    {
        float sw = ImGui::GetFontSize() * 0.62f;
        auto chip = [&](ImU32 fill, ImU32 border, const std::string& text, bool hatch = false) {
            ImVec2 c = ImGui::GetCursorScreenPos();
            float y = c.y + (ImGui::GetTextLineHeight() - sw) * 0.5f;
            ImGui::Dummy(ImVec2(sw, ImGui::GetTextLineHeight()));
            ImDrawList* d = ImGui::GetWindowDrawList();
            d->AddRectFilled(ImVec2(c.x, y), ImVec2(c.x + sw, y + sw), fill, 2.0f);
            if (hatch)
                for (float k = 0; k < sw * 2; k += 3.5f)
                    d->AddLine(ImVec2(c.x + std::max(0.0f, k - sw), y + std::min(sw, k)),
                               ImVec2(c.x + std::min(sw, k), y + std::max(0.0f, k - sw)), ui::col(pal.warn, 0.8f), 1.0f);
            if (border) d->AddRect(ImVec2(c.x, y), ImVec2(c.x + sw, y + sw), border, 2.0f, 0, 1.5f);
            ImGui::SameLine(0, 4);
            ImGui::TextDisabled("%s", text.c_str());
        };
        float gapX = ImGui::GetFontSize() * 0.9f;
        auto next = [&](const std::string& t) { ui::sameLineIfFits(ImGui::CalcTextSize(t.c_str()).x + sw + 4 + gapX); };
        std::string t1 = "autres usages " + pctOf(iOthers);
        chip(ui::col(grey), 0, t1);
        std::string t2 = "orchestration " + pctOf(iSpent);
        next(t2);
        chip(ui::col(oc, 0.9f), 0, t2);
        if (allowance > 0) {
            std::string t3 = "budget " + pctOf(iBudget) + " (reste " + pctOf(iLeft) + ")";
            next(t3);
            chip(ui::col(planned, 0.42f), ui::col(planned), t3);
            if (tol > 0) {
                std::string t4 = "marge jusqu'à " + pctOf(std::min(100, iTolEnd));  // position dans la session, comme les repères
                next(t4);
                chip(ui::col(pal.cardBg), 0, t4, true);
            }
        }
        if (ceiling < 1.0) {
            std::string t5 = "pause à " + pctOf(iCeil);
            next(t5);
            chip(ui::col(pal.err, 0.13f), ui::col(pal.err), t5);
        }
    }

    // --- Infobulle : repère glissé ou survolé ---
    if (edit && (handle != HNone || hoverHandle != HNone)) {
        int h = handle != HNone ? handle : hoverHandle;
        ImGui::BeginTooltip();
        if (h == HBudget)
            ImGui::TextColored(planned, "Fin du budget : %s de la limite de 5 h (budget %s)",
                               pctOf(iEnd).c_str(), pctOf(iBudget).c_str());
        else if (h == HTol)
            ImGui::TextColored(pal.warn, "Fin de la marge : %s de la limite de 5 h", pctOf(iTolEnd).c_str());
        else
            ImGui::TextColored(pal.err, "Pause à %s : au-delà, l'orchestration se met en pause", pctOf(iCeil).c_str());
        if (handle == HNone)
            ImGui::TextDisabled(h == HBudget ? "Glisser pour régler le budget (jamais sous ce qui est déjà consommé)."
                                : h == HTol  ? "Glisser pour régler la fin de la marge (en descendant, elle pousse\nle budget)."
                                             : "Glisser pour régler le seuil de pause (le budget garde sa taille).");
        ImGui::EndTooltip();
    } else if (hovered) {
        double v = std::clamp((double)((ImGui::GetMousePos().x - p0.x) / width), 0.0, 1.0);
        ImGui::BeginTooltip();
        if (v < others)
            ImGui::TextColored(pal.dim, "Hors orchestration : %s — vos autres conversations et l'usage d'avant le départ.",
                               pctOf(iOthers).c_str());
        else if (v < used)
            ImGui::TextColored(oc, "Consommé par l'orchestration : %s (sur un budget de %s).", pctOf(iSpent).c_str(),
                               pctOf(iBudget).c_str());
        else if (allowance > 0 && v < zoneEnd)
            ImGui::TextColored(planned, "Reste du budget de l'orchestration : %s, jusqu'à %s de la limite de 5 h.",
                               pctOf(iLeft).c_str(), pctOf(iEnd).c_str());
        else if (allowance > 0 && tol > 0 && v < tolEnd)
            ImGui::TextColored(pal.warn, "Marge : jusqu'à %s pour finir proprement plutôt que de bâcler la fin.",
                               pctOf(iTolEnd).c_str());
        else if (ceiling < 1.0 && v >= ceiling)
            ImGui::TextColored(pal.err, "Au-delà du seuil de pause (%s) : l'orchestration se met en pause jusqu'à la "
                                        "réinitialisation.",
                               pctText(ceiling).c_str());
        else
            ImGui::TextDisabled("Libre sur la limite de 5 h (hors budget de l'orchestration).");
        ImGui::Separator();
        ImGui::TextDisabled("Limite de 5 h de votre abonnement : %s utilisés sur 100 %%.", pctOf(iUsed).c_str());
        ImGui::EndTooltip();
    }
}

// Test sans souris réelle : « --panel orchestrator:glisser:budget|tol|plafond:<0..1> » glisse le repère jusqu'à la
// valeur (part de la session) une seconde avant la capture, par les événements d'ImGui (jamais l'écran de l'utilisateur).
void App::scriptSessionBarDrag() {
    const std::string pre = "orchestrator:glisser:";
    if (optPanel_.rfind(pre, 0) != 0) return;
    if (now_ < optAfter_ - 3.0) orchBudgetOpen_ = true;  // au repos, la barre est sous « Détail »
    if (sessionBarGeom_.w <= 0) return;
    std::string rest = optPanel_.substr(pre.size());
    size_t c = rest.find(':');
    if (c == std::string::npos) return;
    std::string which = rest.substr(0, c);
    double target = std::atof(rest.substr(c + 1).c_str());
    const auto& g = sessionBarGeom_;
    static double from = -2;
    if (from < -1) from = which == "budget" ? g.budget : which == "tol" ? g.tol : g.ceiling;
    if (from < 0) return;
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigInputTrickleEventQueue = false;
    // Phases longues : au repos, une image toutes les 250 ms (ecoIdle).
    double t0 = optAfter_ - 3.0, t = now_;
    auto xOf = [&](double v) { return g.x0 + std::min(g.w - 2.0f, g.w * (float)v); };
    if (t < t0) return;
    // Repères confondus : comme à la main, un peu à gauche pour le budget, à droite pour le plafond.
    const float side = which == "budget" ? -3.0f : which == "plafond" ? 3.0f : 0.0f;
    if (t < t0 + 0.6) {
        io.AddMousePosEvent(xOf(from) + side, g.y);
    } else if (t < t0 + 1.2) {
        io.AddMousePosEvent(xOf(from) + side, g.y);  // clic sur le repère
        io.AddMouseButtonEvent(0, true);
    } else if (t < t0 + 2.2) {
        double k = std::min(1.0, (t - t0 - 1.2) / 0.8);
        io.AddMousePosEvent(xOf(from + (target - from) * k), g.y);
    } else if (t < t0 + 2.6) {
        io.AddMousePosEvent(xOf(target), g.y);  // arrêt sur la cible, bouton tenu : la dernière position compte
    } else if (t < t0 + 2.9) {
        io.AddMousePosEvent(xOf(target), g.y);
        io.AddMouseButtonEvent(0, false);
    } else {
        io.AddMousePosEvent(xOf(target), g.y);  // survol : poignée et infobulle visibles sur la capture
    }
}

void App::applySessionBarEdit(const SessionBarEdit& e, double roomBase, double allowance, double tolerance) {
    if (!orch_ || (!e.any() && !e.released)) return;
    if (e.any()) {
        claude::applyBudgetMarkers(orch_->settings, {e.budgetEnd, e.tolEnd, e.ceiling}, e.others, roomBase, allowance,
                                   tolerance);
        // Un repère glissé : le budget est désormais « Personnalisé ».
        budgetChoice_[orchProject_].custom = true;
        if (auto it = delegate_.drafts.find(orchProject_); it != delegate_.drafts.end()) {
            it->second.preset = -1;
            it->second.budget.reset();
        }
        orch_->changed = true;
    }
    if (e.released) saveOrchestrator();
}

// Budget « Personnalisé » : la barre de session et, dessous, un curseur nommé par repère (réglable au clavier).
bool App::drawBudgetCustom(claude::OrchestratorSettings& s, const claude::Orchestrator* live, float width,
                           bool& released, bool* typing) {
    const float fs = ImGui::GetFontSize();
    bool changed = false;
    released = false;
    auto track = [&] {
        if (ImGui::IsItemDeactivatedAfterEdit()) released = true;
        if (typing && ImGui::IsItemActive() && ImGui::GetIO().WantTextInput) *typing = true;
    };
    // Nom à gauche s'il reste de la place pour le curseur, sinon au-dessus.
    const float labelW = ImGui::CalcTextSize("Fin de la marge").x + fs;
    const bool beside = width >= labelW + fs * 12;
    auto row = [&](const char* name) {
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(name);
        if (beside) ImGui::SameLine(0, labelW - ImGui::CalcTextSize(name).x);  // relatif : on est dans un groupe
        ImGui::SetNextItemWidth(beside ? width - labelW : width);
    };
    ImGui::PushID("budgetperso");
    ImGui::BeginGroup();
    if (!claude::Orchestrator::resolveSubscription(s, subscriptionBilling())) {
        float usd = (float)s.maxCostUsd;
        row("Montant maximal");
        if (ui::sliderFloat("##usd", &usd, 0.0f, std::max(200.0f, usd), "%.2f $", ImGuiSliderFlags_AlwaysClamp,
                            {"sans limite", usd <= 0, true})) {
            s.maxCostUsd = usd;
            changed = true;
        }
        track();
        double exact = s.maxCostUsd;
        row("Saisie en $");
        if (ImGui::InputDouble("##usdexact", &exact, 1.0, 10.0, "%.2f")) {
            s.maxCostUsd = std::max(0.0, exact);
            changed = true;
        }
        track();
    } else {
        const claude::RateWindow* five = usage_.find("five_hour");
        const int64_t nowT = util::nowUnix();
        const double u = five ? five->current(nowT) : -1;
        const bool running = live && live->state != claude::OrchState::Idle && live->state != claude::OrchState::Finished &&
                             live->windowBase >= 0 && five && !live->windowStale(five->resetsAt, nowT);
        claude::Orchestrator calc;
        calc.settings = s;
        const bool limited = s.sessionShare > 0;
        const double ceiling = calc.ceiling();
        const double base = running ? live->windowBase : std::max(0.0, u);
        const double spent = running ? std::min(live->windowSpent, std::max(0.0, u)) : 0.0;
        const double allowance = !limited ? 0.0 : running ? live->sessionAllowance() : calc.allowanceFor(base);
        const double tol = running ? live->tolerance() : calc.toleranceFor(base);
        SessionBarEdit e;
        if (u >= 0) {
            e.limited = limited;
            drawSessionBar(u, base, spent, allowance, tol, ceiling, width, fs * 1.35f, &e);
            if (e.any()) {
                claude::applyBudgetMarkers(s, {e.budgetEnd, e.tolEnd, e.ceiling}, e.others, base, allowance, tol);
                changed = true;
            }
            released |= e.released;
        } else {
            ImGui::TextDisabled("Forfait mesuré au démarrage.");
        }
        // Curseurs : mêmes valeurs que les repères, en % de la fenêtre de 5 h.
        const double others = std::max(0.0, u - spent);
        const double zoneEnd = others + allowance, tolEnd = others + allowance * (1.0 + tol);
        auto marker = [&](const char* name, const char* id, claude::BudgetMarker which, double value, bool unlimited) {
            int v = (int)std::lround(std::clamp(value, 0.0, 1.0) * 100);
            row(name);
            if (ui::sliderInt(id, &v, 0, 100, "%d %%", ImGuiSliderFlags_AlwaysClamp, {"sans limite", unlimited})) {
                const auto m = claude::moveBudgetMarker(which, v / 100.0, u, others, zoneEnd, tolEnd, ceiling,
                                                        allowance > 0);
                claude::applyBudgetMarkers(s, m, others, base, allowance, tol);
                changed = true;
            }
            track();
        };
        if (u >= 0) {
            marker("Fin du budget", "##fin", claude::BudgetMarker::Budget, limited ? zoneEnd : 0.0, !limited);
            if (allowance > 0) marker("Fin de la marge", "##tol", claude::BudgetMarker::Tolerance, tolEnd, false);
            marker("Pause", "##plafond", claude::BudgetMarker::Ceiling, ceiling, false);
        } else {
            // Sans mesure, pas de position dans la session : la part et le plafond seulement.
            int share = (int)std::lround(s.sessionShare * 100);
            row("Part du restant");
            if (ui::sliderInt("##part", &share, 0, 100, "%d %%", ImGuiSliderFlags_AlwaysClamp,
                              {"sans limite", share == 0})) {
                s.sessionShare = share / 100.0;
                s.budgetEnd = s.toleranceEnd = -1;
                changed = true;
            }
            track();
            int cap = (int)std::lround(ceiling * 100);
            row("Pause");
            if (ui::sliderInt("##plafond", &cap, 1, 100, "%d %%", ImGuiSliderFlags_AlwaysClamp)) {
                s.usagePause = cap / 100.0;
                changed = true;
            }
            track();
        }
    }
    ImGui::EndGroup();
    ImGui::PopID();
    return changed;
}

// Avancement + budget, côte à côte quand la place le permet.
// Démarrer / Pause / Reprendre / Arrêter (carte « Avancement » et en-tête réduit).
// Liste des projets (page Orchestrateur) : chacun avec son état en un mot, les questions en tête. Choisir change
// ce qui est affiché, sans rien arrêter.
void App::drawOrchestratorProjectCombo(float width) {
    const auto& pal = ui::palette();
    const float fs = ImGui::GetFontSize();
    ws::Folder* proj = orchProjectFolder();
    ImGui::SetNextItemWidth(width);
    if (optPanel_ == "orchestrator:plusieurs:selecteur")  // capture : liste ouverte
        ImGui::OpenPopupEx(ImHashStr("##ComboPopup", 0, ImGui::GetID("##orchproj")));
    ImGui::SetNextWindowSizeConstraints(ImVec2(std::max(width, fs * 18), 0), ImVec2(fs * 30, fs * 22));
    const std::string full = proj ? proj->name : "Choisir un projet…";
    const std::string preview =
        ui::fitText(full, width - ImGui::GetFrameHeight() - ImGui::GetStyle().FramePadding.x * 2);
    const bool open = ImGui::BeginCombo("##orchproj", preview.c_str());
    if (!open) {
        if (preview != full && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", full.c_str());
        return;
    }

    struct Row {
        std::string id, name, word, tip;
        int rank = 3;
    };
    if (ImGui::IsWindowAppearing()) {  // les projets non chargés : lus une fois, à l'ouverture
        orchSavedWords_.clear();
        for (auto& p : workspace_.projects()) {
            std::string txt;
            if (util::readFile(p->path / kOrchFile, txt))
                orchSavedWords_[util::pathToUtf8(p->path)] = claude::savedStateWord(txt);
        }
    }
    std::vector<Row> rows;
    std::set<std::string> loaded;
    for (const OrchSummary& o : orchList()) {
        if (o.name == "Divers") continue;
        loaded.insert(o.id);
        Row r{o.id, o.name, claude::stateWord(o), counted(o.agents, "agent", "agents")};
        r.rank = o.questions > 0 || o.approvals > 0 ? 0 : o.active ? 1 : 2;
        if (o.cycle > 0) r.tip += " · étape " + std::to_string(o.cycle);
        if (!o.budgetLabel.empty()) r.tip += "\n" + o.budgetLabel;
        const std::string& why = !o.questionTitle.empty() ? o.questionTitle
                                 : !o.pauseReason.empty() ? o.pauseReason
                                                          : o.waitReason;
        if (!why.empty()) r.tip += "\n" + why;
        rows.push_back(std::move(r));
    }
    for (auto& p : workspace_.projects()) {
        const std::string id = util::pathToUtf8(p->path);
        if (p->name == "Divers" || loaded.count(id)) continue;
        const auto it = orchSavedWords_.find(id);
        const std::string word = it != orchSavedWords_.end() && !it->second.empty() ? it->second : "au repos";
        Row r{id, p->name, word, counted((int)p->agents().size(), "agent", "agents")};
        r.rank = word == "question" ? 0 : 3;
        rows.push_back(std::move(r));
    }
    std::stable_sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) { return a.rank < b.rank; });

    for (const Row& r : rows) {
        ImGui::PushID(r.id.c_str());
        const float wordW = ImGui::CalcTextSize(r.word.c_str()).x;
        const float room = ImGui::GetContentRegionAvail().x - wordW - fs;
        const std::string name = ui::fitText(r.name, room);
        const ImVec2 at = ImGui::GetCursorScreenPos();
        if (ImGui::Selectable((name + "###projet").c_str(), r.id == orchProject_)) orchPick_ = r.id;
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s\n%s", r.name.c_str(), r.tip.c_str());
        const bool asks = r.rank == 0;
        const ImVec4 c = asks ? pal.warn : r.word == "travaille" || r.word == "finit" ? pal.accent : pal.dim;
        ImGui::GetWindowDrawList()->AddText(ImVec2(ImGui::GetItemRectMax().x - wordW, at.y), ui::col(c), r.word.c_str());
        ImGui::PopID();
    }
    ImGui::EndCombo();
}

// « cycle 18 / 20 » : en couleur d'alerte à l'avant-dernier cycle et au-delà (on voit venir l'arrêt).
void App::drawCycleCounter() {
    const auto& pal = ui::palette();
    auto& o = *orch_;
    const int max = o.settings.maxCycles;
    if (max <= 0) {
        ImGui::TextDisabled("étape %d", o.cycle);
        return;
    }
    const int left = max - o.cycle;
    if (left > 1) ImGui::TextDisabled("étape %d / %d", o.cycle, max);
    else ImGui::TextColored(pal.warn, left <= 0 ? "étape %d / %d · plus aucune" : "étape %d / %d · dernière", o.cycle, max);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Une étape = une série de tâches confiées aux agents : chaque compte rendu, et chaque consigne\n"
                          "donnée en discutant avec vous, en ouvre une. À la limite (%d), l'orchestration se met en pause\n"
                          "et plus rien ne part. Réglages › Exécution : « Étapes maximum ».",
                          max);
}

// Orchestration lancée : tout l'en-tête tient sur une ligne (projet, état, cycle, budget, commandes).
namespace {

// « Ne pas déranger » : heure de fin choisie (minutes depuis minuit), commune à tous les accès.
int quietChoice = 8 * 60;

std::string clockLabel(int minutes) {
    char label[16];
    std::snprintf(label, sizeof label, "%02d h %02d", minutes / 60, minutes % 60);
    return label;
}

void drawQuietPicker(claude::Orchestrator& o) {
    const int64_t clock = util::nowUnix();
    const bool active = o.quiet(clock);
    // Heure affichée : celle en cours, sinon le dernier choix (8 h au départ).
    const std::string shown = active ? claude::hourLabel(o.settings.quietUntil) : std::string();
    if (int hh = 0, mm = 0; active && std::sscanf(shown.c_str(), "%d h %d", &hh, &mm) == 2) quietChoice = hh * 60 + mm;
    auto until = [&] {
        o.settings.quietUntil = claude::nextTimeOfDay(clock, quietChoice / 60, quietChoice % 60);
        o.changed = true;
    };
    if (active) ImGui::TextColored(ui::palette().accent, "Ne pas déranger jusqu'à %s", shown.c_str());
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 7);
    if (ImGui::BeginCombo("##quietHour", active ? shown.c_str() : clockLabel(quietChoice).c_str())) {
        for (int at = 0; at < 24 * 60; at += 15) {
            if (ImGui::Selectable(clockLabel(at).c_str(), at == quietChoice)) {
                quietChoice = at;
                if (active) until();
            }
            if (at == quietChoice && ImGui::IsWindowAppearing()) ImGui::SetScrollHereY();
        }
        ImGui::EndCombo();
    }
    ui::sameLineIfFits(ui::buttonWidth("Activer"));
    if (active) {
        if (ImGui::Button("Arrêter##quiet")) o.settings.quietUntil = 0, o.changed = true;
    } else if (ImGui::Button("Activer##quiet"))
        until();
}

constexpr const char* kPaceLabels[] = {"Économiser", "Équilibré", "Au plus vite"};
constexpr const char* kPaceIds[] = {claude::kPaceSave, claude::kPaceBalanced, claude::kPaceFast};

int paceIndex(const std::string& pace) { return pace == kPaceIds[0] ? 0 : pace == kPaceIds[2] ? 2 : 1; }

void drawPacePicker(claude::Orchestrator& o) {
    int p = paceIndex(o.settings.pace);
    float w = ImGui::GetStyle().ItemSpacing.x * 2;
    for (const char* l : kPaceLabels) w += ui::buttonWidth(l);
    ui::sameLineIfFits(w);
    if (ui::segmented("##pace", &p, kPaceLabels, 3)) o.settings.pace = kPaceIds[p], o.changed = true;
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Ton des consignes à l'orchestrateur, dès le prochain message.\n"
                          "Au plus vite : employer le quota avant sa réinitialisation.\n"
                          "Le budget, les pauses et les modèles permis restent des plafonds.");
}

}  // namespace

void App::drawOrchestratorHeaderLine(bool sub) {
    const auto& pal = ui::palette();
    auto& o = *orch_;
    const float fs = ImGui::GetFontSize();
    const float gap = ImGui::GetStyle().ItemSpacing.x;
    const float pad = ImGui::GetStyle().FramePadding.x * 2;
    const int64_t nowT = util::nowUnix();
    const bool paused = o.state == claude::OrchState::Paused || o.state == claude::OrchState::UsagePause;
    const bool finished = o.state == claude::OrchState::Finished;
    // Publication qui attend l'accord : couleur d'attente et rien qui tourne. Envoi et tests en ligne avancent seuls.
    const bool approval = *o.publishWaitLabel() && o.publishRequest().state == claude::PublishState::Pending;
    const bool spinning = !approval && (o.state == claude::OrchState::Thinking || o.state == claude::OrchState::Working);
    const claude::RateWindow* five = usage_.find("five_hour");
    const BudgetNow b = budgetNow(o, five, sub, nowT);

    const ImVec4 sc = o.jobsRunning() && finished && o.tasksWorking() == 0 ? pal.accent
                      : finished                                                 ? pal.ok
                      : o.state == claude::OrchState::WaitingHuman || paused || approval ? pal.warn
                      : o.running()                                            ? pal.accent
                                                                               : pal.dim;
    std::string state = o.brainPaused()    ? "En pause"
                        : o.awaitsAccess() ? "Attend votre accord de lecture"
                        : *o.publishWaitLabel() ? o.publishWaitLabel()
                                                : claude::orchStateLabel(o.state);
    // Plus aucun agent au travail mais une tâche de fond tourne : le dire, ce n'est pas terminé.
    const std::string background = app::onlyJobsStatus(o, nowT);
    const bool onlyJobs = !background.empty();
    if (onlyJobs) state = background;
    // Budget : en abonnement, la barre de la session (mêmes chiffres que le détail) et, à côté, la part de
    // l'orchestration sur son budget, en points de session. En API, le montant ; sans limite, aucune barre.
    const double u = sub && five && !five->expired(nowT) ? five->current(nowT) : -1;  // -1 : pas de mesure valable
    const bool budgeted = b.limited && !b.capped;
    const double allowance = budgeted ? b.allowance : 0.0;
    const double tol = o.tolerance();
    const bool hasBar = sub ? u >= 0 : b.limited;
    std::string value, tip;
    ImVec4 vc = ImGui::GetStyleColorVec4(ImGuiCol_Text);
    if (!sub) {
        value = util::formatUsd(b.spent);
        tip = "Dépense de l'orchestration : " + value;
        if (b.limited) {
            value += " sur " + util::formatUsd(b.allowance);
            tip += "\nReste du budget : " + util::formatUsd(std::max(0.0, b.allowance - b.spent)) + " sur " +
                   util::formatUsd(b.allowance);
            if (b.fraction >= 1.0 + tol) vc = pal.err;
            else if (b.fraction >= 1.0) vc = pal.warn;
        } else {
            tip += "\nSans limite";
        }
    } else if (u < 0) {
        value = "mesure en attente";
        vc = pal.dim;
        tip = five && five->expired(nowT) ? "Limite de 5 h réinitialisée : les chiffres reviennent à la prochaine mesure."
                                          : "Usage du compte pas encore mesuré.";
    } else {
        const int iUsed = pctInt(u), iSpent = std::min(pctInt(b.spent), iUsed), iBudget = pctInt(allowance);
        value = pctOf(iSpent);
        tip = "Orchestration (vert) : " + pctOf(iSpent) + " de la limite de 5 h\nHors orchestration (gris) : " +
              pctOf(iUsed - iSpent);
        if (b.capped) {
            value += " · limite atteinte";
            vc = pal.warn;
        } else if (b.limited) {
            value += " sur " + pctOf(iBudget);
            if (iSpent > iBudget) tip += "\nBudget dépassé de " + pctOf(iSpent - iBudget) + " (budget : " + pctOf(iBudget) + ")";
            else tip += "\nReste du budget (bleu) : " + pctOf(iBudget - iSpent) + " sur " + pctOf(iBudget);
            if (b.fraction >= 1.0 + tol) vc = pal.err;
            else if (b.fraction >= 1.0) vc = pal.warn;
        } else {
            value += " · sans limite";
            tip += "\nSans limite de budget";
        }
        tip += "\nSeuil de pause (rouge) : " + pctText(o.ceiling());
        if (five->resetsAt > nowT) tip += "\nRéinitialisation dans " + util::humanDuration(five->resetsAt - nowT);
    }
    if (b.capped && u >= 0) tip += "\nLimite atteinte : en attente de la réinitialisation.";
    tip += "\n\nCliquer : repères, limite, équivalent API, relance du budget.";
    value += orchBudgetOpen_ ? " ▴" : " ▾";

    // Terminée et plus rien au travail : rien à arrêter.
    const bool stoppable = !finished || o.tasksWorking() > 0;
    // Boutons de droite : mesurés d'abord, le projet et la barre se partagent le reste.
    float right = (stoppable ? ui::buttonWidth("Arrêter ▾") + gap : 0.0f) + ui::buttonWidth("…");
    if (o.running()) right += ui::buttonWidth("Pause") + gap;
    if (paused) right += ui::buttonWidth("Reprendre") + gap;
    const std::string cycle = o.settings.maxCycles > 0
                                  ? "étape " + std::to_string(o.cycle) + " / " + std::to_string(o.settings.maxCycles)
                                  : "étape " + std::to_string(o.cycle);
    // Le texte d'état cède avant les boutons : il reste au moins le choix du projet et un bout de barre.
    const float stateRoom = ImGui::GetContentRegionAvail().x - right - ImGui::CalcTextSize(value.c_str()).x - pad - fs * 10;
    const std::string stateShown = ui::fitText(state, std::max(fs * 6, stateRoom));
    const float stateW = ImGui::CalcTextSize(stateShown.c_str()).x + gap + (spinning || onlyJobs ? fs * 1.3f : 0.0f);
    const float cycleW = ImGui::CalcTextSize(cycle.c_str()).x + gap;
    const float valueW = ImGui::CalcTextSize(value.c_str()).x + pad + gap;
    const std::string paceChip = std::string(kPaceLabels[paceIndex(o.settings.pace)]) + " ▾";
    const std::string quietChip =
        o.quiet(nowT) ? "jusqu'à " + claude::hourLabel(o.settings.quietUntil) : std::string("Ne pas déranger…");
    const float chipsW = ui::buttonWidth(paceChip.c_str()) + ui::buttonWidth(quietChip.c_str()) + gap * 2;
    const bool chipsInline = stoppable && ImGui::GetContentRegionAvail().x - right - stateW - valueW - gap * 4 -
                                              chipsW >= fs * 16;
    if (chipsInline) right += chipsW;
    float flex = ImGui::GetContentRegionAvail().x - right - stateW - valueW - gap * 4;
    const bool showCycle = flex - cycleW >= fs * 11;
    if (showCycle) flex -= cycleW;
    float barW = hasBar ? std::clamp(flex * 0.45f, fs * 5, fs * 14) : 0.0f;
    float comboW = std::clamp(flex - barW, fs * 7, fs * 15);
    // Fenêtre étroite : la liste puis la barre cèdent sous leur largeur habituelle, les boutons restent entiers.
    float excess = comboW + barW - flex;
    if (excess > 0) {
        const float cut = std::min(excess, comboW - fs * 4);
        comboW -= cut, excess -= cut;
        if (hasBar) barW = std::max(fs * 2, barW - std::max(0.0f, excess));
    }

    drawOrchestratorProjectCombo(comboW);
    ImGui::SameLine(0, fs * 0.8f);
    ImGui::AlignTextToFramePadding();
    if (spinning || onlyJobs) {
        ui::spinner((float)now_, pal.accent);
        ImGui::SameLine();
    }
    ImGui::TextColored(sc, "%s", stateShown.c_str());
    if (ImGui::IsItemHovered() && (!showCycle || o.brainPaused() || stateShown != state))
        ImGui::SetTooltip("%s%s%s", o.brainPaused() ? "En pause jusqu'à la réinitialisation de la limite de 5 h" : state.c_str(),
                          " · ", cycle.c_str());
    if (showCycle) {
        ImGui::SameLine();
        drawCycleCounter();
    }
    ImGui::SameLine(0, fs * 0.8f);
    const float barH = fs * 0.6f;
    const float y = ImGui::GetCursorPosY();
    if (hasBar) {
        ImGui::SetCursorPosY(y + (ImGui::GetFrameHeight() - barH) * 0.5f);
        if (sub)
            drawSessionBar(u, o.windowBase, b.spent, allowance, tol, o.ceiling(), barW, barH, nullptr, true);
        else
            drawBudgetGauge(std::max(0.0, b.fraction), tol, barW, barH);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tip.c_str());
        if (ImGui::IsItemClicked()) orchBudgetOpen_ = !orchBudgetOpen_;
        ImGui::SameLine();
        ImGui::SetCursorPosY(y);
    }
    if (ui::chip((value + "###orchbudgetchip").c_str(), &vc)) orchBudgetOpen_ = !orchBudgetOpen_;
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tip.c_str());

    ImGui::SameLine();
    ImGui::SameLine(std::max(ImGui::GetCursorPosX(), ImGui::GetWindowContentRegionMax().x - right));
    auto quickChips = [&] {
        if (ui::chip((paceChip + "###orchpacechip").c_str(), &pal.dim)) ImGui::OpenPopup("##orchpace");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Rythme de l'orchestration");
        if (ImGui::BeginPopup("##orchpace")) {
            ImGui::TextUnformatted("Rythme");
            drawPacePicker(o);
            ImGui::EndPopup();
        }
        ImGui::SameLine();
        const ImVec4 quietColor = o.quiet(nowT) ? pal.accent : pal.dim;
        if (ui::chip((quietChip + "###orchquietchip").c_str(), &quietColor) || optPanel_ == "orchestrator:absence")
            if (!ImGui::IsPopupOpen("##orchquiet")) ImGui::OpenPopup("##orchquiet");
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", orchpage::entry("quietUntil").help);
        if (ImGui::BeginPopup("##orchquiet")) {
            if (!o.quiet(nowT)) ImGui::TextUnformatted("Ne pas déranger");  // actif : la phrase le dit déjà
            drawQuietPicker(o);
            ImGui::EndPopup();
        }
    };
    if (chipsInline) {
        quickChips();
        ImGui::SameLine();
    }
    if (o.running()) {
        if (ImGui::Button("Pause")) orchPause(orchProject_);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Aucune nouvelle tâche n'est envoyée ; les agents finissent leur tour en cours.");
        ImGui::SameLine();
    }
    if (paused) {
        ui::pushAccentButton();
        if (ImGui::Button("Reprendre")) orchestratorResume();
        ui::popAccentButton();
        ImGui::SameLine();
    }
    if (stoppable) {
        if (ImGui::Button("Arrêter ▾")) ImGui::OpenPopup("##orchstop");
        if (ImGui::BeginPopup("##orchstop")) {
            if (ImGui::MenuItem("Arrêter l'orchestration")) {
                if (claude::OrchRun* run = shownRun()) run->cancelAuto();
                o.stop();
                saveOrchestrator();
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Les tours en cours ne sont pas interrompus.");
            if (o.running() || o.tasksWorking() > 0) {
                ImGui::Separator();
                ImGui::TextDisabled("Les agents");
                drawStopAgentsItems(true);
            }
            ImGui::EndPopup();
        }
        ImGui::SameLine();
    }
    if (ImGui::Button("…")) ImGui::OpenPopup("##orchmore");
    if (ImGui::BeginPopup("##orchmore")) {
        if (ImGui::MenuItem((o.log.empty() ? std::string("Journal") : "Journal (" + std::to_string(o.log.size()) + ")").c_str())) orchShowJournal_ = true;
        ImGui::EndPopup();
    }
    // Fenêtre étroite : le rythme et « Ne pas déranger » passent à la ligne, jamais masqués.
    if (stoppable && !chipsInline) {
        ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX(), ImGui::GetWindowContentRegionMax().x - chipsW + gap * 2));
        quickChips();
    }
    // Détail déplié : juste sous la barre qui l'ouvre.
    if (orchBudgetOpen_) {
        ImGui::PushStyleColor(ImGuiCol_ChildBg, pal.cardBg);
        ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, ImGui::GetStyle().FrameRounding + 3);
        ImGui::SetNextWindowSizeConstraints(ImVec2(0, 0), ImVec2(FLT_MAX, std::max(fs * 10, ImGui::GetMainViewport()->WorkSize.y * 0.40f)));
        ImGui::BeginChild("##orchbudget", ImVec2(0, 0),
                          ImGuiChildFlags_AlwaysUseWindowPadding | ImGuiChildFlags_AutoResizeY);
        drawOrchestratorBudgetCard(sub);
        ImGui::EndChild();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();
    }
}

// Sous la ligne et la question : ce qui ne doit pas être manqué.
void App::drawOrchestratorHeaderNotes() {
    const auto& pal = ui::palette();
    auto& o = *orch_;
    const float fs = ImGui::GetFontSize();
    const float maxH = std::max(fs * 10, ImGui::GetMainViewport()->WorkSize.y * 0.40f);
    const bool paused = o.state == claude::OrchState::Paused || o.state == claude::OrchState::UsagePause;
    if (paused && !o.brainPaused() && !o.cyclesExhausted() && !o.pauseReason.empty()) {
        ImGui::PushTextWrapPos(0);
        ui::SelScope sel("##pausereason");  // le compte à rebours change le texte : repère fixe
        ui::plainText(o.pauseReasonAt(util::nowUnix()), pal.warn);
        ImGui::PopTextWrapPos();
    }
    if (o.finalPhase()) ImGui::TextColored(pal.warn, "Conclusion demandée.");
    if (integrationBlocked()) drawIntegrationLine();
    if (o.state != claude::OrchState::WaitingHuman && o.brainPaused()) {
        ImGui::SetNextWindowSizeConstraints(ImVec2(0, 0), ImVec2(FLT_MAX, maxH));
        ImGui::BeginChild("##brainnote", ImVec2(0, 0), ImGuiChildFlags_AutoResizeY);
        drawOrchestratorPauseNote();
        ImGui::EndChild();
    }
}

bool App::integrationBlocked() const {
    if (!orch_ || !orch_->settings.isolation.enabled || orch_->state == claude::OrchState::Idle) return false;
    const auto& in = orch_->integ;
    return in.repo == claude::Integrator::Repo::Error || (in.ready() && in.pendingForTarget > 0);
}

// Résumé de l'équipe et dernier événement, en haut de l'onglet « Équipe ».
void App::drawOrchestratorActivity() {
    auto& o = *orch_;
    ws::Folder* proj = orchProjectFolder();
    int working = 0, waiting = 0, done = 0, failed = 0, queued = 0;
    if (proj)
        for (ws::Folder* ch : proj->agents()) {
            AgentView v = agentView(ch->name);
            working += v.working;
            waiting += v.attention;
            if (v.task && v.task->done && (v.working || !app::runningJob(o.jobs, ch->name)))
                (v.task->failed ? failed : done)++;
            if (v.task && !v.task->sent && !v.task->done) ++queued;
        }
    std::string team = counted(proj ? (int)proj->agents().size() : 0, "agent", "agents");
    if (working) team += " · " + std::to_string(working) + " au travail";
    if (waiting) team += " · " + std::to_string(waiting) + (waiting > 1 ? " vous attendent" : " vous attend");
    if (queued) team += " · " + std::to_string(queued) + " en file";
    if (done) team += " · " + std::to_string(done) + (done > 1 ? " terminés" : " terminé");
    if (failed) team += " · " + std::to_string(failed) + (failed > 1 ? " échecs" : " échec");
    if (const int bg = o.jobsRunning())
        team += " · " + counted(bg, "tâche de fond", "tâches de fond");
    ImGui::PushTextWrapPos(0);
    ImGui::TextDisabled("Équipe : %s", team.c_str());
    ImGui::PopTextWrapPos();
    if (o.settings.isolation.enabled && o.state != claude::OrchState::Idle && !integrationBlocked()) drawIntegrationLine();
    if (!o.log.empty()) {
        float room = ImGui::GetContentRegionAvail().x - ImGui::CalcTextSize("Dernier événement :").x -
                     ImGui::GetStyle().ItemSpacing.x;
        const std::string ev = ui::fitText(o.log.back().text, room);
        ImGui::TextDisabled("Dernier événement :");
        ImGui::SameLine();
        ImGui::TextUnformatted(ev.c_str());
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", o.log.back().text.c_str());
    }
    drawBackgroundJobs();
}

// Une ligne par tâche de fond en cours, ou finie et pas encore transmise.
void App::drawBackgroundJobs() {
    auto& o = *orch_;
    ws::Folder* proj = orchProjectFolder();
    if (!proj || o.jobs.empty()) return;
    const auto& pal = ui::palette();
    // Racine du projet : la sortie est relative au dossier de travail, lu une fois par image seulement s'il y a des tâches.
    const std::filesystem::path root = util::pathFromUtf8(AppOrchHost(*this, *shownRun()).projectDir());
    static std::map<std::string, app::OutputTail> tails;
    for (const claude::BackgroundJob& j : o.jobs) {
        if (!j.running() && j.reported) continue;
        const std::filesystem::path file = root / util::pathFromUtf8(j.output);
        ImGui::PushID(j.id);
        const bool ok = j.error.empty() && j.exitCode == 0;
        // Code 0 d'un enchaînement : ni réussite ni échec, un point à vérifier.
        const bool unsure = ok && !j.running() && claude::chainsCommands(j.command);
        const ImVec4 color = j.running() ? pal.accent : unsure ? pal.warn : ok ? pal.ok : pal.err;
        std::string state;
        if (j.running()) {
            state = util::humanDuration(std::max<int64_t>(0, util::nowUnix() - j.startedAt)) + " / " +
                    util::humanDuration((int64_t)j.timeoutMinutes * 60);
            ui::spinner((float)now_, color);
        } else {
            state = app::jobResult(j);
            ImGui::TextColored(color, "%s", unsure ? "!" : ok ? "✓" : "✗");
        }
        ImGui::SameLine();
        const std::string head = "n° " + std::to_string(j.id) + " · " + app::jobOwner(j) + " · " + state;
        const std::string shown = ui::fitText(head, ImGui::GetContentRegionAvail().x);
        ImGui::TextColored(color, "%s", shown.c_str());
        if (shown != head && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", head.c_str());
        ImGui::Indent();
        const std::string cmd = util::firstLine(j.command, 200);
        ImGui::TextUnformatted(ui::fitText(cmd, ImGui::GetContentRegionAvail().x).c_str());
        if (ImGui::IsItemHovered()) {
            ImGui::BeginTooltip();
            ImGui::PushTextWrapPos(ImGui::GetFontSize() * 35);
            ImGui::TextUnformatted(j.command.c_str());
            ImGui::PopTextWrapPos();
            ImGui::EndTooltip();
        }
        const std::string last = j.running() ? tails[util::pathToUtf8(file)].line(file, now_) : app::lastOutputLine(j.tail);
        const float linkW = ui::buttonWidth("Sortie");
        const std::string text = last.empty() ? std::string("pas encore de sortie") : last;
        const std::string fitted = ui::fitText(text, ImGui::GetContentRegionAvail().x - linkW - ImGui::GetStyle().ItemSpacing.x);
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(pal.dim, "%s", fitted.c_str());
        if (fitted != text && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", text.c_str());
        ui::sameLineIfFits(linkW);
        if (ui::chip("Sortie", &pal.link)) util::openInShell(util::pathToUtf8(file));
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Ouvrir le fichier de sortie : %s", j.output.c_str());
        ImGui::Unindent();
        ImGui::PopID();
    }
}

// Saisie faite sur la page ou dans les réglages : préparée pour le prochain lancement, l'objectif du précédent reste
// enregistré. Elle l'emporte sur ce qui avait été tapé dans « Déléguer » sans lancer.
void App::keepObjective(const ObjectiveView& view, ObjectiveEdit edit) {
    auto& s = orch_->settings;
    ws::Folder* proj = orchProjectFolder();
    const auto it = proj ? delegate_.drafts.find(util::pathToUtf8(proj->path)) : delegate_.drafts.end();
    DelegateDraft* draft = it != delegate_.drafts.end() ? &it->second : nullptr;
    // Le mode montré est enregistré même quand seul le texte change (il a pu venir de « Déléguer »).
    s.nextSuggest = view.suggest;
    if (draft) draft->suggest.reset();
    if (edit == ObjectiveEdit::Text) {
        (view.suggest ? s.nextFocus : s.nextObjective) = view.text;
        if (draft && view.suggest) draft->focus.reset();
        if (draft && !view.suggest) draft->typed = false;
    }
    orch_->changed = true;
}

// Au repos (avant le départ, et après la fin) : objectif, budget, équipe, réglages et le bouton de lancement.
void App::drawOrchestratorRest() {
    const auto& pal = ui::palette();
    auto& o = *orch_;
    ws::Folder* proj = orchProjectFolder();
    const float fs = ImGui::GetFontSize();
    const float width = std::min(ImGui::GetContentRegionAvail().x, fs * 52);
    const std::string project = util::pathToUtf8(proj->path);
    if (rest_.project != project) rest_.error.clear();
    if (rest_.project != project || now_ - rest_.readAt > 1.0) {
        rest_.project = project;
        rest_.readAt = now_;
        rest_.check = launchCheckFor(proj);
        rest_.verdict = orchCanLaunch(project, "-");  // « - » : l'objectif saisi est jugé juste après
    }
    auto heading = [&](const char* text) {
        ImGui::PushFont(fontBold, 0.0f);
        ImGui::TextUnformatted(text);
        ImGui::PopFont();
    };
    const bool again = o.cycle > 0;

    ImGui::Spacing();
    const LastRun last = lastRun(o.settings, o.state, o.cycle, !o.brainConvId.empty());
    heading(last == LastRun::Finished ? "Que faut-il obtenir ensuite ?" : "Que faut-il obtenir ?");
    ImGui::SameLine();
    ui::helpMarker(kObjectiveHelp);
    // Même saisie que « Déléguer » : ce qui y a été tapé sans lancer s'affiche ici, mais rien n'est écrit dans le
    // projet tant qu'on n'agit pas sur cette page.
    const auto kept = delegate_.drafts.find(project);
    const DelegateDraft draft = kept != delegate_.drafts.end() ? kept->second : DelegateDraft{};
    ObjectiveView view = objectiveView(o.settings, draft, last);
    const auto kind = claude::projectKindFromId(o.settings.projectKind);
    const ObjectiveEdit edit = drawObjectiveEditor("##page", view, kind, last, width, 3, false);
    if (edit != ObjectiveEdit::None) keepObjective(view, edit);
    ImGui::Spacing();
    ImGui::AlignTextToFramePadding();
    heading("Budget");
    ImGui::SameLine(0, fs);
    claude::OrchestratorSettings shown = draftSettings(o.settings, draft);
    claude::BudgetChoice& choice = budgetChoice_[project];
    if (draft.preset >= 0) choice.custom = false;
    else if (draft.custom) choice.custom = true;
    // Un choix ou un réglage sur cette page écrit le projet et remplace le budget du brouillon.
    auto keep = [&] {
        if (!claude::sameBudget(shown, o.settings)) {
            claude::copyBudget(shown, o.settings);
            o.changed = true;
        }
        if (auto it = delegate_.drafts.find(project); it != delegate_.drafts.end()) {
            it->second.preset = -1;
            it->second.custom = false;
            it->second.budget.reset();
        }
    };
    const int picked = launchBudgetCombo(shown, budgetIndex(shown, choice.custom),
                                         std::min(fs * 20, ImGui::GetContentRegionAvail().x));
    if (picked >= 0) {
        if (picked < 4) claude::chooseBudgetPreset(shown, choice, claude::kBudgetPresets[picked]);
        else claude::chooseCustomBudget(shown, choice);
        keep();
    }
    const bool custom = budgetIndex(shown, choice.custom) == 4;
    if (picked >= 0 || !ImGui::IsMouseDown(0)) rest_.custom = custom;
    const char* detail = orchBudgetOpen_ ? "Détail ▴###restbudget" : "Détail ▾###restbudget";
    ui::sameLineIfFits(ui::buttonWidth("Détail ▾"));
    if (ui::chip(detail)) orchBudgetOpen_ = !orchBudgetOpen_;
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Limite de 5 h, repères, équivalent API.");
    if (const std::string hint = budgetHint(shown, custom); !hint.empty()) {
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + width);
        ImGui::TextDisabled("%s", hint.c_str());
        ImGui::PopTextWrapPos();
    }
    ImGui::AlignTextToFramePadding();
    heading("Rythme");
    ImGui::SameLine(0, fs);
    drawPacePicker(o);
    if (rest_.custom) {
        bool released = false;
        if (drawBudgetCustom(shown, nullptr, width, released)) {
            choice.custom = true;
            keep();
        }
        if (released) saveOrchestrator();
    }
    if (orchBudgetOpen_) {
        ImGui::PushStyleColor(ImGuiCol_ChildBg, pal.cardBg);
        ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, ImGui::GetStyle().FrameRounding + 3);
        ImGui::BeginChild("##orchbudget", ImVec2(width, 0),
                          ImGuiChildFlags_AlwaysUseWindowPadding | ImGuiChildFlags_AutoResizeY);
        // La barre n'est dessinée qu'une fois : au-dessus quand le budget est personnalisé.
        drawOrchestratorBudgetCard(claude::Orchestrator::resolveSubscription(o.settings, subscriptionBilling()),
                                   !rest_.custom);
        ImGui::EndChild();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();
    }

    // Équipe et réglages, une ligne chacun.
    std::string names;
    const auto agents = proj->agents();
    for (auto* a : agents) names += (names.empty() ? " : " : ", ") + a->name;
    const std::string team = counted((int)agents.size(), "agent", "agents") + names;
    auto oneLine = [&](const std::string& full, float room) {
        const std::string line = ui::fitText(full, room);
        ImGui::TextDisabled("%s", line.c_str());
        if (line != full && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", full.c_str());
    };
    heading("Équipe");
    ImGui::SameLine(0, fs);
    oneLine(team, width - ImGui::GetCursorPosX());

    namespace page = orchpage;
    std::string changes;
    claude::OrchestratorSettings shownSettings = o.settings;
    shownSettings.objective = claude::OrchestratorSettings{}.objective;  // déjà écrit au-dessus
    const bool sub = claude::Orchestrator::resolveSubscription(o.settings, subscriptionBilling());
    for (auto [g, title] : {std::pair{page::Group::Goal, "Objectif et budget"}, std::pair{page::Group::Models, "Modèles"},
                            std::pair{page::Group::Exec, "Exécution"}, std::pair{page::Group::Economy, "Économie"}}) {
        const std::string sum = page::summary(shownSettings, settings_.localLlm, g, sub);
        if (sum == "tout est au défaut") continue;
        // Les modèles se nomment d'eux-mêmes : pas de titre devant.
        changes += (changes.empty() ? "" : " · ") + (g == page::Group::Models ? sum : std::string(title) + " : " + sum);
    }
    ImGui::AlignTextToFramePadding();
    heading("Réglages");
    ImGui::SameLine(0, fs);
    // En entier, quitte à passer à la ligne : aucun réglage coupé.
    ImGui::PushTextWrapPos(std::max(ImGui::GetCursorPosX() + fs * 8, width - ui::buttonWidth("Modifier") - fs));
    ImGui::TextDisabled("%s", changes.empty() ? "tout est au défaut" : changes.c_str());
    ImGui::PopTextWrapPos();
    ImGui::SameLine();
    if (ui::chip("Modifier", &pal.link)) orchSettingsTab_ = 0;
    drawRepoAdvice(*shownRun(), true);

    ImGui::Spacing();
    LaunchCheck check = rest_.check;
    check.objective = view.text;
    check.suggest = view.suggest;
    const std::string block = delegateBlock(check, rest_.verdict);
    ImGui::BeginDisabled(!block.empty());
    ui::pushAccentButton();
    const bool go = ImGui::Button(view.suggest ? "Proposer" : again ? "Relancer" : "Démarrer", ImVec2(fs * 8, 0));
    ui::popAccentButton();
    ImGui::EndDisabled();
    if (again && ImGui::IsItemHovered())
        ImGui::SetTooltip("Repart de zéro (étapes, budget, journal) ;\nla conversation « Orchestrateur » garde sa mémoire.");
    const std::string& why = block.empty() ? rest_.error : block;
    if (!why.empty()) {
        ui::sameLineIfFits(ImGui::CalcTextSize(why.c_str()).x);
        ImGui::AlignTextToFramePadding();
        ImGui::PushTextWrapPos(0.0f);
        ui::plainText(why, pal.warn);
        ImGui::PopTextWrapPos();
    }
    ImGui::Spacing();
    if (go && block.empty()) {
        rest_.error.clear();
        DelegateDraft sent = draft;
        sent.suggest = view.suggest;
        if (launchOrchestration(proj, view.text, sent, rest_.error)) delegate_.drafts.erase(project);
    }
}

void App::drawOrchestratorBilan() {
    const auto& pal = ui::palette();
    const float fs = ImGui::GetFontSize();
    ImGui::Spacing();
    ImGui::PushFont(fontBold, 0.0f);
    ImGui::TextColored(pal.ok, "✓ Bilan");
    ImGui::PopFont();
    ImGui::SameLine();
    if (ui::chip("Tout lire", &pal.link)) orchShowBilan_ = true;
    // Hauteur du texte, bornée : au-delà il défile, et l'onglet « Bilan » le montre en entier.
    ImGui::SetNextWindowSizeConstraints(ImVec2(0, 0),
                                        ImVec2(FLT_MAX, std::max(fs * 6, ImGui::GetMainViewport()->WorkSize.y * 0.24f)));
    ImGui::BeginChild("##bilanhaut", ImVec2(std::min(ImGui::GetContentRegionAvail().x, fs * 52), 0),
                      ImGuiChildFlags_AutoResizeY);
    ui::MdStyle md{fontUi, fontBold, fontMono, settings_.wrapCode, fontItalic};
    ui::renderMarkdown(ui::parseMarkdown(orch_->finalSummary), md, 890000);
    if (optPanel_ == "orchestrator:termine:selection") {
        const ImVec2 p = ImGui::GetWindowPos(), s = ImGui::GetWindowSize();
        scriptSelBox_ = ImVec4(p.x, p.y, p.x + s.x, p.y + s.y);
    }
    ImGui::EndChild();
}

// Pause décidée par l'orchestrateur lui-même (@@PAUSE) : une information, pas une question.
void App::drawOrchestratorPauseNote() {
    const auto& pal = ui::palette();
    AppOrchHost host(*this, *shownRun());
    auto& o = *orch_;
    ImGui::Spacing();
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(pal.link.x, pal.link.y, pal.link.z, 0.8f));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(pal.link.x, pal.link.y, pal.link.z, 0.06f));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 1.5f);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 8.0f);
    ImGui::BeginChild("##brainpause", ImVec2(0, 0), ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_AlwaysUseWindowPadding);
    ImGui::PushFont(fontBold, 0.0f);
    ImGui::TextColored(pal.link, "⏸ L'orchestrateur s'est mis en pause");
    ImGui::PopFont();
    int64_t nowS = host.now();
    if (o.state == claude::OrchState::UsagePause && o.pauseUntil > nowS)
        ImGui::TextDisabled("Rien à faire de votre côté : il reprendra seul à la réinitialisation de la limite de 5 h (dans %s), avec son plan.",
                            util::countdown(o.pauseUntil - nowS).c_str());
    else if (o.state == claude::OrchState::UsagePause)
        ImGui::TextDisabled("Rien à faire de votre côté : il reprendra seul à la réinitialisation de la limite de 5 h, avec son plan.");
    else
        ImGui::TextDisabled("Mise en pause manuelle par-dessus : cliquez sur Reprendre pour qu'il reprenne son plan.");
    ImGui::Spacing();
    {
        ui::MdStyle md{fontUi, fontBold, fontMono, settings_.wrapCode, fontItalic};
        static std::string cachedText;
        static std::vector<ui::MdBlock> cachedBlocks;
        if (cachedText != o.pauseNote) {
            cachedText = o.pauseNote;
            cachedBlocks = ui::parseMarkdown(o.pauseNote);
        }
        ui::renderMarkdown(cachedBlocks, md, 977001);
    }
    ImGui::Spacing();
    if (ImGui::Button("▶ Reprendre maintenant")) {
        o.resume(host);
        saveOrchestrator();
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Relance l'orchestrateur tout de suite avec son plan de reprise, sans attendre la réinitialisation de la limite de 5 h.");
    ImGui::SameLine();
    if (ImGui::Button("Voir la discussion")) openOrchestratorPage(true);
    ImGui::EndChild();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(2);
}

// Plus aucun cycle disponible (ou travail confié pendant une pause) : l'orchestrateur peut encore répondre dans la
// discussion et y annoncer des tâches, mais rien ne part. Sans cette carte on n'y comprenait rien (vu sur Harvest :
// « Je fais ajouter ces principes », et aucun agent ne bougeait). Hors de l'en-tête : visible même en-tête réduit.
void App::drawOrchestratorStalledNote() {
    const auto& pal = ui::palette();
    AppOrchHost host(*this, *shownRun());
    auto& o = *orch_;
    const bool cycles = o.cyclesExhausted();
    // Agents à qui du travail a été confié pendant la pause (analyse gardée tant que la réponse ne change pas)
    static std::string parsedFor;
    static std::string agents;
    if (parsedFor != o.waitingDirectives()) {
        parsedFor = o.waitingDirectives();
        agents.clear();
        for (auto& d : claude::parseDirectives(parsedFor).delegations)
            if (agents.find("« " + d.agent + " »") == std::string::npos)
                agents += (agents.empty() ? "" : ", ") + ("« " + d.agent + " »");
    }
    ImGui::Spacing();
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(pal.warn.x, pal.warn.y, pal.warn.z, 0.85f));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(pal.warn.x, pal.warn.y, pal.warn.z, 0.07f));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 1.5f);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 8.0f);
    ImGui::BeginChild("##stalled", ImVec2(0, 0), ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_AlwaysUseWindowPadding);
    ImGui::PushFont(fontBold, 0.0f);
    if (cycles)
        ImGui::TextColored(pal.warn, "⏸ Plus aucune étape disponible (%d / %d)", o.cycle, o.settings.maxCycles);
    else
        ImGui::TextColored(pal.warn, "⏸ Du travail attend la reprise");
    ImGui::PopFont();
    ImGui::PushTextWrapPos(0);
    if (cycles) {
        ImGui::TextUnformatted("L'orchestration est en pause : elle a atteint son nombre maximum d'étapes. Rien ne part aux agents.");
        ImGui::TextDisabled("Vous pouvez encore discuter avec l'orchestrateur, mais les tâches qu'il annonce attendront la reprise.");
    } else {
        ImGui::TextDisabled("L'orchestration est en pause : rien ne part aux agents avant la reprise.");
    }
    if (o.directivesWaiting()) {
        ImGui::Spacing();
        ImGui::TextColored(pal.warn, "→");
        ImGui::SameLine();
        std::string w = "L'orchestrateur a confié du travail" + (agents.empty() ? std::string() : " à " + agents) +
                        " : il partira dès la reprise.";
        ui::plainText(w);
    }
    ImGui::PopTextWrapPos();
    ImGui::Spacing();
    if (cycles) {
        if (ImGui::Button("+10 étapes et reprendre")) {
            o.addCyclesAndResume(host, 10);
            saveOrchestrator();
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Porte la limite à %d étapes et reprend.\n"
                              "Une étape = une série de tâches confiées aux agents : chaque compte rendu,\n"
                              "et chaque consigne donnée en discutant avec vous, en ouvre une.",
                              std::max(o.cycle, o.settings.maxCycles) + 10);
        ImGui::SameLine();
        if (ImGui::Button("Sans limite et reprendre")) {
            o.addCyclesAndResume(host, 0);
            saveOrchestrator();
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Retire la limite d'étapes (le budget reste le seul frein) et reprend.");
        ImGui::SameLine();
        if (ui::chip("Régler…", &pal.link)) orchSettingsTab_ = 5;
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Réglages › Exécution › Suivi : « Étapes maximum ».");
    } else {
        if (ImGui::Button("▶ Reprendre")) {
            o.resume(host);
            saveOrchestrator();
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(2);
}

// Réglages : page simple (niveaux de budget) ou avancée (onglets).
// « Dossier du dépôt » : appliqué à la sortie du champ (pas à chaque frappe, qui changerait de dépôt à mi-chemin).
void App::drawRepoDirField(claude::OrchRun& run) {
    namespace page = app::orchpage;
    claude::Orchestrator& o = run.engine;
    OrchUiState& ui = orchUi_[run.project];
    const std::string projectDir = orchProjectDir(run);
    auto apply = [](claude::Orchestrator& engine, const std::string& value) {
        if (page::setRepoDir(engine.settings, value)) engine.changed = true;
    };

    ImGui::TextUnformatted("Dossier du dépôt");
    ImGui::SameLine();
    ui::helpMarker(page::entry("repoDir").help);
    if (!ui.repoEditing) ui.repoEdit = o.settings.repoDir;
    const char* browse = "Choisir…";
    const float button = ImGui::CalcTextSize(browse).x + ImGui::GetStyle().FramePadding.x * 2;
    ImGui::SetNextItemWidth(std::max(ImGui::GetFontSize() * 6,
                                     std::min(ImGui::GetContentRegionAvail().x - button - ImGui::GetStyle().ItemSpacing.x,
                                              ImGui::GetFontSize() * 22)));
    ImGui::InputTextWithHint("##repoDir", "dossier du projet", &ui.repoEdit);
    ui.repoEditing = ImGui::IsItemActive();
    if (ImGui::IsItemDeactivatedAfterEdit()) apply(o, ui.repoEdit);
    ui::sameLineIfFits(button);
    if (ImGui::Button(browse) && !projectDir.empty()) {
        const std::string project = run.project;
        openFolderDialog(
            [this, project, projectDir, apply](const std::string& picked) {
                claude::OrchRun* target = orchRuns_.find(project);
                if (!target) return;
                const std::filesystem::path rel =
                    util::pathFromUtf8(picked).lexically_relative(util::pathFromUtf8(projectDir));
                const std::string r = util::pathToUtf8(rel);
                apply(target->engine, r.empty() || util::startsWith(r, "..") ? picked : r);
            },
            projectDir);
    }

    drawRepoAdvice(run, false);
}

// Message et propositions sous le champ, et sur la carte de départ (seulement s'il y a à proposer ou à corriger).
void App::drawRepoAdvice(claude::OrchRun& run, bool start) {
    namespace page = app::orchpage;
    claude::Orchestrator& o = run.engine;
    OrchUiState& ui = orchUi_[run.project];
    const std::string projectDir = orchProjectDir(run);
    // Disque : au plus une fois toutes les 2 s (ou quand le réglage change), jamais à chaque image.
    const std::string key = projectDir + "\n" + o.settings.repoDir;
    if (key != ui.repoCheckedFor || ImGui::GetTime() - ui.repoCheckedAt > 2.0) {
        ui.repoCheckedFor = key;
        ui.repoCheckedAt = ImGui::GetTime();
        ui.repoAdvice = page::repoAdvice(projectDir, o.settings.repoDir);
    }
    const page::RepoAdvice advice = ui.repoAdvice;  // copie : un clic change le réglage pendant la boucle
    if (advice.message.empty()) return;
    if (start && advice.choices.empty() && o.settings.repoDir.empty()) return;  // projet sans git : rien à dire ici
    ImGui::PushID(start ? "repoStart" : "repoField");
    ImGui::PushTextWrapPos(0);
    if (advice.warning)
        ImGui::TextColored(ui::palette().warn, "%s", advice.message.c_str());
    else
        ImGui::TextDisabled("%s", advice.message.c_str());
    ImGui::PopTextWrapPos();
    for (size_t i = 0; i < advice.choices.size(); ++i) {
        const std::string label = page::repoChoiceLabel(advice.choices[i]) + "##repo" + std::to_string(i);
        if (i) ui::sameLineIfFits(ImGui::CalcTextSize(label.c_str(), nullptr, true).x +
                                  ImGui::GetStyle().FramePadding.x * 2);
        if (ui::fitChip(label.c_str()) && page::setRepoDir(o.settings, advice.choices[i])) o.changed = true;
    }
    ImGui::PopID();
}

void App::drawOrchestratorSettings() {
    namespace page = app::orchpage;
    const auto& pal = ui::palette();
    AppOrchHost host(*this, *shownRun());
    auto& o = *orch_;
    // --- Réglages : une page, des groupes repliés et résumés, une recherche (OrchSettingsModel) -----------------
    // Lien vers un groupe (--panel, « Régler… », « Tous les réglages ») : il s'ouvre et vient en haut.
    int jump = -1;
    if (orchSettingsTab_ > 0) {
        jump = orchSettingsTab_;
        orchSettingsSearch_.clear();
        ++orchGroupSeq_[jump == 5 ? (int)page::Group::Exec : jump - 1];
        if (jump == 5) ++orchFollowSeq_;
    }
    orchSettingsTab_ = -1;

    const bool clearable = !orchSettingsSearch_.empty();
    ImGui::SetNextItemWidth(std::min(ImGui::GetContentRegionAvail().x - (clearable ? ImGui::GetFrameHeight() * 2 : 0.0f),
                                     ImGui::GetFontSize() * 22));
    ImGui::InputTextWithHint("##chercher", "Chercher un réglage", &orchSettingsSearch_);
    if (clearable) {
        ImGui::SameLine();
        if (ui::chip("Effacer")) orchSettingsSearch_.clear();
    }
    ImGui::Spacing();
    const std::string query = util::trim(orchSettingsSearch_);
    const std::set<std::string> hits = page::search(query);
    if (!query.empty() && hits.empty()) {
        ImGui::PushTextWrapPos(0);
        ImGui::TextDisabled("Aucun réglage ne correspond à « %s ».", query.c_str());
        ImGui::PopTextWrapPos();
        return;
    }
    const std::function<bool(const char*)> show = [&](const char* id) { return query.empty() || hits.count(id) > 0; };
    auto shows = [&](page::Sub s) {
        for (const page::Entry& e : page::entries())
            if (e.sub == s && show(e.id)) return true;
        return false;
    };
    auto help = [&](const char* id) {
        ImGui::SameLine();
        ui::helpMarker(page::entry(id).help);
    };
    // Bloc repliable. Pendant une recherche, l'identifiant dépend du texte : les blocs trouvés s'ouvrent, sans toucher
    // à ce qui était ouvert avant. Renvoie true : dessiner puis ui::endDisclosure() ; endSection() dans tous les cas.
    auto block = [&](const char* id, const char* title, const std::string& summary, bool visible, int seq, bool target) {
        ImGui::PushID(query.c_str());
        ImGui::PushID(seq);
        if (!visible) return false;
        if (target) ImGui::SetScrollHereY(0.0f);
        return ui::beginDisclosure(id, title, query.empty() ? summary.c_str() : nullptr, !query.empty() || seq > 0);
    };
    auto endSection = [] {
        ImGui::PopID();
        ImGui::PopID();
    };
    struct Section {
        decltype(block)& blockFn;
        decltype(shows)& showsFn;
        const std::function<bool(const char*)>& showFn;
        const claude::OrchestratorSettings& s;
        const claude::LocalLlmSettings& llm;
        bool subscription;
        int* seq;
        int followSeq, jump;
        bool operator()(const char* id, const char* title, page::Group g) const {
            bool visible = false;
            for (const page::Entry& e : page::entries()) visible |= e.group == g && showFn(e.id);
            return blockFn(id, title, page::summary(s, llm, g, subscription), visible, seq[(int)g],
                           jump == (int)g + 1 && g != page::Group::Goal);  // le premier reste sous la recherche
        }
        bool operator()(const char* id, const char* title, page::Sub sub) const {
            return blockFn(id, title, page::summary(s, llm, sub), showsFn(sub), sub == page::Sub::Follow ? followSeq : 0,
                           sub == page::Sub::Follow && jump == 5);
        }
    } section{block, shows, show, o.settings, settings_.localLlm,
              o.running() ? o.subscription : claude::Orchestrator::resolveSubscription(o.settings, host.isSubscription()),
              orchGroupSeq_, orchFollowSeq_, jump};
    {
        float w = ImGui::GetFontSize() * 10;
        auto changedIf = [&](bool c) {
            if (c) o.changed = true;
        };
        bool subNow = o.running() ? o.subscription : claude::Orchestrator::resolveSubscription(o.settings, host.isSubscription());
        int64_t nowT = util::nowUnix();
        const claude::RateWindow* five = usage_.find("five_hour");
        const claude::RateWindow* week = usage_.find("seven_day");
        double rem = five ? std::max(0.0, (o.settings.usagePause > 0 ? o.settings.usagePause : 1.0) - five->current(nowT)) : 1.0;
        std::string resetIn = five && five->resetsAt > nowT ? util::humanDuration(five->resetsAt - nowT) : std::string();

        if (section("goal", "Objectif et budget", page::Group::Goal)) {
            const bool detected = host.isSubscription();
            const bool sub = o.running() ? o.subscription : claude::Orchestrator::resolveSubscription(o.settings, detected);
            if (show("objective")) {
                ImGui::TextUnformatted("Objectif");
                help("objective");
                ImGui::BeginDisabled(o.running());
                const LastRun last = lastRun(o.settings, o.state, o.cycle, !o.brainConvId.empty());
                const auto kept = orchProjectFolder()
                                      ? delegate_.drafts.find(util::pathToUtf8(orchProjectFolder()->path))
                                      : delegate_.drafts.end();
                ObjectiveView view = objectiveView(
                    o.settings, kept != delegate_.drafts.end() ? kept->second : DelegateDraft{}, last);
                const ObjectiveEdit edit = drawObjectiveEditor(
                    "##reglages", view, claude::projectKindFromId(o.settings.projectKind), last, 0, 4, false);
                if (edit != ObjectiveEdit::None) keepObjective(view, edit);
                ImGui::EndDisabled();
            }
            if (show("standingRules")) {
                OrchUiState& edit = orchUi();
                ImGui::TextUnformatted("Consignes permanentes");
                help("standingRules");
                if (!edit.rulesEditing) edit.rulesEdit = edit.rulesBase = o.settings.standingRules;
                ImGui::InputTextMultiline("##standingRules", &edit.rulesEdit,
                                          ImVec2(-1, ImGui::GetTextLineHeight() * 4.6f), ImGuiInputTextFlags_WordWrap);
                edit.rulesEditing = ImGui::IsItemActive();
                if (ImGui::IsItemDeactivatedAfterEdit()) {
                    // Une ligne notée par @@CONSIGNE pendant la saisie n'est pas écrasée.
                    const std::string merged =
                        claude::mergeStandingRules(edit.rulesBase, edit.rulesEdit, o.settings.standingRules);
                    if (merged != o.settings.standingRules) o.settings.standingRules = merged, o.changed = true;
                }
            }
            if (show("quietUntil")) {
                ImGui::TextUnformatted("Ne pas déranger");
                help("quietUntil");
                drawQuietPicker(o);
            }
            if (show("level")) {
                                ImGui::PushFont(fontBold, 0.0f);
                ImGui::TextUnformatted("Niveau de budget");
                ImGui::PopFont();
                ImGui::SameLine();
                if (subNow)
                    ImGui::TextDisabled("— abonnement%s : part de votre forfait",
                                        usage_.subscription.empty() ? "" : (" " + usage_.subscription).c_str());
                else
                    ImGui::TextDisabled("— facturation API : en dollars");
                help("level");

                // Cartes des niveaux
                float avail = ImGui::GetContentRegionAvail().x;
                float gap = ImGui::GetStyle().ItemSpacing.x;
                int cols = avail > ImGui::GetFontSize() * 58 ? 5 : avail > ImGui::GetFontSize() * 34 ? 3 : 2;
                float cw = (avail - gap * (cols - 1)) / cols;
                ImVec2 pad = ImGui::GetStyle().FramePadding;
                // Quatre niveaux, puis « Personnalisé ».
                const std::string proj = orchProject_;
                claude::BudgetChoice& choice = budgetChoice_[proj];
                const int current = budgetIndex(o.settings, choice.custom);
                const std::string customSum =
                    claude::budgetCustomSummary(o.settings, subNow, five ? five->current(nowT) : -1.0);
                auto summaryOf = [&](int i) {
                    return i < 4 ? claude::budgetPresetSummary(claude::kBudgetPresets[i], subNow, five ? rem : -1.0)
                                 : customSum;
                };
                // Hauteur commune : celle du résumé le plus long une fois renvoyé à la ligne.
                float ch = 0;
                for (int i = 0; i < 5; ++i) {
                    const std::string sum = summaryOf(i);
                    float th = fontUi->CalcTextSizeA(ui::fontPx(ImGui::GetFontSize() * 0.92f), FLT_MAX, cw - pad.x * 3, sum.c_str()).y;
                    ch = std::max(ch, th);
                }
                ch += ImGui::GetTextLineHeightWithSpacing() * 1.15f + pad.y * 5;
                for (int i = 0; i < 5; ++i) {
                    if (i % cols) ImGui::SameLine(0, gap);
                    ImGui::PushID(i);
                    ImVec2 p0 = ImGui::GetCursorScreenPos();
                    bool clicked = ImGui::InvisibleButton("##preset", ImVec2(cw, ch));
                    bool hov = ImGui::IsItemHovered();
                    bool active = i == current;
                    ImVec2 p1(p0.x + cw, p0.y + ch);
                    ImDrawList* dl = ImGui::GetWindowDrawList();
                    ImVec4 bg = active ? ImVec4(pal.accent.x, pal.accent.y, pal.accent.z, 0.20f) : pal.cardBg;
                    if (hov && !active) bg.w = std::min(1.0f, bg.w + 0.15f);
                    dl->AddRectFilled(p0, p1, ui::col(bg), 8.0f);
                    dl->AddRect(p0, p1, ui::col(active ? pal.accent : hov ? pal.dim : ImGui::GetStyleColorVec4(ImGuiCol_Border)), 8.0f, 0,
                                active ? 2.0f : 1.0f);
                    ImVec2 tp(p0.x + pad.x * 1.5f, p0.y + pad.y * 2);
                    std::string title = std::string(active ? "● " : "") +
                                        (i < 4 ? claude::budgetPresetLabel(claude::kBudgetPresets[i], subNow) : "Personnalisé");
                    dl->AddText(fontBold, ImGui::GetFontSize(), tp, ui::col(active ? pal.accent : ImGui::GetStyleColorVec4(ImGuiCol_Text)),
                                title.c_str());
                    const std::string sum = summaryOf(i);
                    dl->AddText(fontUi, ui::fontPx(ImGui::GetFontSize() * 0.92f), ImVec2(tp.x, tp.y + ImGui::GetTextLineHeightWithSpacing() * 1.15f),
                                ui::col(pal.dim), sum.c_str(), nullptr, cw - pad.x * 3);
                    if (hov)
                        ImGui::SetTooltip("%s\n%s", sum.c_str(), i < 4 ? "Cliquez pour appliquer ce niveau."
                                                                     : "Régler vous-même le budget avec les barres.");
                    if (clicked) {
                        if (i < 4) claude::chooseBudgetPreset(o.settings, choice, claude::kBudgetPresets[i]);
                        else claude::chooseCustomBudget(o.settings, choice);
                        if (auto it = delegate_.drafts.find(proj); it != delegate_.drafts.end()) {
                            it->second.preset = -1;
                            it->second.custom = false;
                            it->second.budget.reset();
                        }
                        o.changed = true;
                    }
                    ImGui::PopID();
                }
                if (current == 4) {
                    claude::OrchestratorSettings edited = o.settings;
                    bool released = false;
                    if (drawBudgetCustom(edited, &o, ImGui::GetContentRegionAvail().x, released)) {
                        claude::copyBudget(edited, o.settings);
                        choice.custom = true;
                        o.changed = true;
                    }
                    if (released) saveOrchestrator();
                }

            }
            if (query.empty()) {
                ImGui::PushTextWrapPos(0);
                ImGui::PushTextWrapPos(0);
                if (subNow && five) {
                    // Où en est la session de 5 h, et où s'arrêterait l'orchestration avec le niveau choisi
                    double u5 = five->current(nowT);
                    ImGui::PushFont(fontBold, ImGui::GetStyle().FontSizeBase * 1.2f);
                    ImGui::Text("Limite de 5 h : %s", pctText(u5).c_str());
                    ImGui::PopFont();
                    ImGui::SameLine();
                    ImGui::TextDisabled("%s · semaine à %s", resetIn.empty() ? "" : ("réinitialisation dans " + resetIn).c_str(),
                                        week ? pctText(week->current(nowT)).c_str() : "?");
                    bool running = o.state != claude::OrchState::Idle && o.windowBase >= 0 &&
                                   !o.windowStale(five->resetsAt, nowT);  // comptes d'une session passée : ignorés
                    double base = running ? o.windowBase : u5;
                    double allowance = o.settings.sessionShare > 0 ? (running ? o.sessionAllowance() : o.allowanceFor(u5)) : 0;
                    if (budgetIndex(o.settings, budgetChoice_[orchProject_].custom) < 4)  // sinon déjà dessinée au-dessus
                        drawSessionBar(u5, base, running ? o.windowSpent : 0, allowance,
                                       running ? o.tolerance() : o.toleranceFor(u5), o.ceiling(), -1,
                                       ImGui::GetFontSize() * 1.35f);
                    if (rem < 0.05)
                        ImGui::TextColored(pal.warn, "Il ne reste que %s avant la limite de %s : l'orchestration se mettra vite en "
                                                     "pause, puis reprendra seule à la réinitialisation%s.",
                                           pctText(rem).c_str(), pctText(o.settings.usagePause).c_str(),
                                           resetIn.empty() ? "" : (" (dans " + resetIn + ")").c_str());
                    else if (o.settings.sessionShare > 0)
                        ImGui::TextDisabled("D'ici la réinitialisation : ≈ %s de la limite de 5 h alloués à l'orchestration (%s des %s qui "
                                            "restent avant la pause). Le budget se renouvelle à chaque réinitialisation.",
                                            pctText(o.settings.sessionShare * rem).c_str(), pctText(o.settings.sessionShare).c_str(),
                                            pctText(rem).c_str());
                    else
                        ImGui::TextDisabled("Sans limite : l'orchestration continue d'une période de 5 h à la suivante, en pause à %s de la limite.",
                                            pctText(o.settings.usagePause).c_str());
                } else if (subNow) {
                    ImGui::TextDisabled("Votre forfait sera mesuré dès la première réponse de Claude.");
                }
                ImGui::PopTextWrapPos();
                ImGui::Spacing();
            }
            if (show("pace")) {
                ImGui::AlignTextToFramePadding();
                ImGui::TextUnformatted("Rythme");
                drawPacePicker(o);
                help("pace");
            }
            if (show("budgetMode")) {
                ImGui::BeginDisabled(o.running());
                ImGui::SetNextItemWidth(-(ImGui::CalcTextSize("Type de budget").x + ImGui::GetStyle().ItemInnerSpacing.x * 2));
                std::string autoLabel = std::string("Automatique — ") +
                                        (detected ? "abonnement détecté" + (usage_.subscription.empty() ? std::string() : " (" + usage_.subscription + ")")
                                                  : "facturation API");
                const char* modes[] = {"auto", "subscription", "api"};
                std::string labels[] = {autoLabel, "Abonnement : part du forfait", "API : dollars"};
                int cur = o.settings.budgetMode == "subscription" ? 1 : o.settings.budgetMode == "api" ? 2 : 0;
                if (ImGui::BeginCombo("Type de budget", labels[cur].c_str())) {
                    for (int i = 0; i < 3; ++i)
                        if (ImGui::Selectable(labels[i].c_str(), cur == i)) {
                            o.settings.budgetMode = modes[i];
                            o.changed = true;
                        }
                    ImGui::EndCombo();
                }
                ImGui::EndDisabled();
            }
            if (sub) {
                if (!five && query.empty() && ImGui::SmallButton("Mesurer maintenant")) refreshUsage();
                if (show("share")) {
                    ImGui::TextUnformatted("Part de ce qui reste (limite de 5 h)");
                    int share = (int)std::lround(o.settings.sessionShare * 100);
                    ImGui::SetNextItemWidth(-1);
                    if (ui::sliderInt("##share", &share, 0, 100, "%d %%", 0, {"sans limite", share == 0})) {
                        o.settings.sessionShare = share / 100.0;
                        o.settings.budgetEnd = o.settings.toleranceEnd = -1;  // la part remplace les repères ancrés
                        o.changed = true;
                    }
                    if (o.settings.budgetEnd >= 0) {
                        ImGui::TextColored(ui::palette().link, "Repères posés à la main : fin du budget à %s, marge jusqu'à %s "
                                                               "de la limite de 5 h.",
                                           pctText(o.settings.budgetEnd).c_str(),
                                           pctText(std::max(o.settings.budgetEnd, o.settings.toleranceEnd)).c_str());
                        ImGui::SameLine();
                        if (ImGui::SmallButton("Revenir à la part")) {
                            o.settings.budgetEnd = o.settings.toleranceEnd = -1;
                            o.changed = true;
                        }
                    }
                    auto quick = [&](const char* label, double v) {
                        std::string l = std::string(label) + (v > 0 && five ? " (≈ " + pctText(v * rem) + ")" : std::string());
                        if (ImGui::SmallButton(l.c_str())) {
                            o.settings.sessionShare = v;
                            o.settings.budgetEnd = o.settings.toleranceEnd = -1;
                            o.changed = true;
                        }
                        ImGui::SameLine();
                    };
                    quick("Tout le restant", 1.0);
                    quick("La moitié", 0.5);
                    quick("Un quart", 0.25);
                    quick("Sans limite", 0.0);
                    ImGui::NewLine();
                    ImGui::NewLine();
                    if (o.windowSpent > 0 || o.windowBase >= 0) {
                        if (ImGui::SmallButton("Relancer le budget (compteur à 0, même limite)")) {
                            o.resetBudget(host);
                            saveOrchestrator();
                        }
                        if (ImGui::IsItemHovered())
                            ImGui::SetTooltip("Considère que l'orchestration n'a encore rien consommé depuis la dernière réinitialisation\n"
                                              "et recalcule sa part sur ce qui reste maintenant.");
                    }
                }
                if (show("usagePause")) {
                    int p5 = (int)std::lround(o.settings.usagePause * 100);
                    ImGui::SetNextItemWidth(w);
                    if (ui::sliderInt("Pause sur la limite de 5 h", &p5, 0, 100, "%d %%", 0, {"aucune", p5 == 0})) {
                        o.settings.usagePause = p5 / 100.0;
                        o.changed = true;
                    }
                    help("usagePause");
                }
                if (show("weeklyPause")) {
                    int p7 = (int)std::lround(o.settings.weeklyPause * 100);
                    ImGui::SetNextItemWidth(w);
                    if (ui::sliderInt("Pause sur la semaine", &p7, 0, 100, "%d %%", 0, {"aucune", p7 == 0})) {
                        o.settings.weeklyPause = p7 / 100.0;
                        o.changed = true;
                    }
                }
            } else if (show("maxCost")) {
                ImGui::SetNextItemWidth(w);
                if (ImGui::InputDouble("Budget en $ (0 = illimité)", &o.settings.maxCostUsd, 1.0, 10.0, "%.2f")) {
                    o.settings.maxCostUsd = std::max(0.0, o.settings.maxCostUsd);
                    o.changed = true;
                }
                for (double v : {5.0, 10.0, 25.0, 50.0}) {
                    std::string l = util::formatUsd(v);
                    if (ImGui::SmallButton(l.c_str())) {
                        o.settings.maxCostUsd = v;
                        o.changed = true;
                    }
                    ImGui::SameLine();
                }
                if (ImGui::SmallButton("Illimité")) {
                    o.settings.maxCostUsd = 0;
                    o.changed = true;
                }
                ImGui::TextDisabled("Coût cumulé des tours, tel que rapporté par Claude Code.");
            }
            if (show("tolerance")) {
                int tolPct = (int)std::lround(o.settings.budgetTolerance * 100);
                ImGui::SetNextItemWidth(w);
                if (ui::sliderInt("Marge de dépassement", &tolPct, 0, 50, "+%d %%", 0, {"aucune", tolPct == 0})) {
                    o.settings.budgetTolerance = tolPct / 100.0;
                    o.settings.toleranceEnd = -1;  // tolérance en part du budget (la fin du budget reste ancrée)
                    o.changed = true;
                }
                if (o.settings.budgetEnd >= 0 && o.settings.toleranceEnd >= 0) {
                    ImGui::SameLine();
                    ImGui::TextColored(ui::palette().link, "· repère : jusqu'à %s de la limite de 5 h",
                                       pctText(std::min(1.0, o.settings.toleranceEnd)).c_str());
                    if (ImGui::IsItemHovered())
                        ImGui::SetTooltip("Fin de la marge posée à la main sur la barre de la carte Budget.\n"
                                          "Régler le curseur la remplace par une part du budget.");
                }
                help("tolerance");
            }
            if (show("strict")) {
                changedIf(ImGui::Checkbox("Obtenir un résultat dans ce budget", &o.settings.strictBudget));
                help("strict");
            }
            ui::endDisclosure();
        }
        endSection();
        if (section("models", "Modèles", page::Group::Models)) {
            if (query.empty()) {
                ImGui::PushTextWrapPos(0);
                ImGui::TextDisabled("L'orchestrateur choisit le modèle et la réflexion de chaque tâche "
                                    "(« @@DELEGUER agent | modele=%s effort=medium »), dans les limites ci-dessous.",
                                    o.settings.excellence() ? "opus" : "sonnet");
                ImGui::PopTextWrapPos();
            }
            if (show("quality")) {
                ImGui::AlignTextToFramePadding();
                ImGui::TextUnformatted("Qualité");
                ImGui::SameLine();
                int q = o.settings.excellence() ? 1 : 0;
                const char* labels[] = {"Équilibré", "Excellence"};
                // Un mode d'économie ne se quitte pas en pleine orchestration : Excellence attend son arrêt.
                const bool locked = o.running() && o.settings.localModes.active();
                ImGui::BeginDisabled(locked);
                if (ui::segmented("##quality", &q, labels, 2)) {
                    economyOff_ = q == 1 && o.settings.localModes.active();
                    o.settings.setQuality(q == 1 ? claude::kQualityExcellence : claude::kQualityBalanced);
                    o.changed = true;
                }
                ImGui::EndDisabled();
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                    ImGui::SetTooltip("Excellence : Opus au minimum pour tous, réflexion ajustée à chaque tâche.\n"
                                      "Consomme le forfait nettement plus vite.%s",
                                      locked ? "\n\nArrêtez l'orchestration pour quitter le mode d'économie." : "");
                ImGui::PushTextWrapPos(0);
                if (o.settings.excellence()) {
                    if (o.effectiveModel("opus").empty())
                        ImGui::TextColored(ui::palette().err, "Opus n'est pas utilisable avec votre abonnement : rien ne "
                                                              "sera lancé sur un modèle inférieur.");
                    else
                        ImGui::TextDisabled("Haiku et Sonnet sont relevés à Opus.");
                    if (economyOff_) ImGui::TextDisabled("Mode d'économie désactivé : incompatible avec Excellence.");
                }
                ImGui::PopTextWrapPos();
            }
            if (show("allowedModels")) {
                ImGui::TextUnformatted("Modèles autorisés");
                for (auto& m : kModels) {
                    auto& al = o.settings.allowedModels;
                    bool on = std::find(al.begin(), al.end(), m.value) != al.end();
                    ImGui::SameLine();
                    bool usable = modelUsable(m.value);
                    const bool below = o.settings.excellence() && claude::modelTier(m.value) < 3;
                    ImGui::BeginDisabled(below);
                    if (!usable) ImGui::PushStyleColor(ImGuiCol_Text, ui::palette().dim);
                    if (ImGui::Checkbox(m.label, &on)) {
                        if (on) al.push_back(m.value);
                        else if (al.size() > 1) al.erase(std::remove(al.begin(), al.end(), std::string(m.value)), al.end());
                        o.changed = true;
                    }
                    if (!usable) ImGui::PopStyleColor();
                    ImGui::EndDisabled();
                    if (!usable && ImGui::IsItemHovered())
                        ImGui::SetTooltip("%s n'est pas utilisable avec votre abonnement (%s) : l'orchestrateur ne le choisira\n"
                                          "pas, même coché. Il prend à la place le meilleur modèle inclus.",
                                          m.label,
                                          claude::modelAccessLabel(settings_.modelAccess.access(m.value, accountPlan())));
                }
            }
            auto effortCombo = [&](const char* label, std::string& v, const char* emptyLabel) {
                ImGui::SetNextItemWidth(w);
                const char* cur = emptyLabel;
                for (auto& c : claude::effortChoices())
                    if (v == c.value && *c.value) cur = c.label;
                if (ImGui::BeginCombo(label, cur)) {
                    for (auto& c : claude::effortChoices()) {
                        const char* l = *c.value ? c.label : emptyLabel;
                        if (ImGui::Selectable(l, v == c.value)) {
                            v = c.value;
                            o.changed = true;
                        }
                    }
                    ImGui::EndCombo();
                }
            };
            auto modelCombo = [&](const char* label, std::string& v, const char* emptyLabel) {
                ImGui::SetNextItemWidth(w);
                const char* cur = emptyLabel;
                for (auto& m : kModels)
                    if (v == m.value) cur = m.label;
                if (ImGui::BeginCombo(label, cur)) {
                    if (ImGui::Selectable(emptyLabel, v.empty())) v.clear(), o.changed = true;
                    for (auto& m : kModels)
                        if (ImGui::Selectable(m.label, v == m.value)) v = m.value, o.changed = true;
                    ImGui::EndCombo();
                }
            };
            if (show("maxEffort")) {
                effortCombo("Réflexion maximale", o.settings.maxEffort, "Aucune limite");
            }
            if (show("workerModel")) {
                ImGui::SeparatorText("Agents (si l'orchestrateur ne précise rien)");
                const bool sonnet = o.settings.autoLead && std::find(o.settings.allowedModels.begin(), o.settings.allowedModels.end(),
                                                                     "sonnet") != o.settings.allowedModels.end();
                modelCombo("Modèle##agents", o.settings.defaultWorkerModel, sonnet ? "Automatique (Sonnet)" : "Celui de la conversation");
                help("workerModel");
                effortCombo("Réflexion##agents", o.settings.defaultWorkerEffort, "Celui de la conversation");
            }
            if (show("brain")) {
                ImGui::SeparatorText("Orchestrateur");
                modelCombo("Modèle##brain", o.settings.brainModel, "Celui de la conversation");
                effortCombo("Réflexion##brain", o.settings.brainEffort, "Celui de la conversation");
                help("brain");
            }
            if (show("selfModel")) {
                changedIf(ImGui::Checkbox("Il change lui-même de modèle selon la phase", &o.settings.brainSelfModel));
                help("selfModel");
            }
            if (query.empty()) {
                if (o.brainSpentUsd > 0) {
                    ImGui::TextDisabled("Dépensé par l'orchestrateur : %s sur %s (équivalent API)",
                                        util::formatUsd(o.brainSpentUsd).c_str(), util::formatUsd(o.spentUsd).c_str());
                }
                if (o.settings.allowedModels.size() < 4) {
                    ImGui::PushTextWrapPos(0);
                    ImGui::TextDisabled("Liste restreinte : une conversation sans modèle précisé utilisera le plus capable des "
                                        "modèles autorisés.");
                    ImGui::PopTextWrapPos();
                }
            }
            ui::endDisclosure();
        }
        endSection();
        if (section("exec", "Exécution", page::Group::Exec)) {
            if (section("team", "Équipe", page::Sub::Team)) {
                if (show("soloAgent")) {
                    ImGui::SetNextItemWidth(w);
                    const bool named = !o.settings.soloAgent.empty(), automatic = !named && o.settings.autoLead;
                    const std::string shown = named ? o.settings.soloAgent + " seul" : automatic ? "Automatique" : "Équipe complète";
                    if (ImGui::BeginCombo("Qui mène l'objectif", shown.c_str())) {
                        if (ImGui::Selectable("Automatique", automatic)) {
                            o.settings.soloAgent.clear();
                            o.settings.autoLead = true;
                            o.changed = true;
                        }
                        if (ImGui::Selectable("Équipe complète", !named && !automatic)) {
                            o.settings.soloAgent.clear();
                            o.settings.autoLead = false;
                            o.changed = true;
                        }
                        if (ws::Folder* proj = orchProjectFolder())
                            for (ws::Folder* ch : proj->agents()) {
                                if (o.isSuperAgent(ch->name)) continue;
                                if (ImGui::Selectable((ch->name + " seul").c_str(), o.settings.soloAgent == ch->name)) {
                                    o.settings.soloAgent = ch->name;
                                    o.changed = true;
                                }
                            }
                        ImGui::EndCombo();
                    }
                    help("soloAgent");
                }
                if (show("soloReview") && o.settings.autoLead && o.settings.soloAgent.empty()) {
                    bool review = o.settings.soloReviewTokens > 0;
                    if (ui::checkboxWrapped("L'agent relit son travail (gros objectif, ou ouvert)", &review)) {
                        o.settings.soloReviewTokens = review ? claude::kSoloReviewTokens : 0;
                        o.changed = true;
                    }
                    help("soloReview");
                }
                if (show("maxParallel")) {
                    ImGui::SetNextItemWidth(w);
                    changedIf(ui::sliderInt("Agents en parallèle", &o.settings.maxParallel, 1, 6));
                }
                if (show("newAgents")) {
                    changedIf(ImGui::Checkbox("L'orchestrateur peut proposer de nouveaux agents", &o.settings.allowNewAgents));
                    help("newAgents");
                }
                if (show("maxAgents")) {
                    if (o.settings.allowNewAgents) {
                        ImGui::SetNextItemWidth(w);
                        if (ImGui::InputInt("Agents au plus (0 = sans limite)", &o.settings.maxAgents)) {
                            o.settings.maxAgents = std::max(0, o.settings.maxAgents);
                            o.changed = true;
                        }
                    }
                }
                if (show("interrupts")) {
                    changedIf(ImGui::Checkbox("L'orchestrateur peut interrompre un agent", &o.settings.brainInterrupts));
                    help("interrupts");
                }
                if (show("browserAgents")) {
                    if (ws::Folder* proj = orchProjectFolder(); proj && !proj->agents().empty()) {
                        std::string head = "Agents équipés du navigateur (" + std::to_string(o.settings.browserAgents.size()) + ")###browserAgents";
                        if (!query.empty()) ImGui::SetNextItemOpen(true);
                        if (ImGui::TreeNode(head.c_str())) {
                            ImGui::PushTextWrapPos(0);
                            ImGui::TextDisabled("Ils reçoivent les outils Claude in Chrome (--chrome) : ouvrir une page, cliquer, lire la "
                                                "console, capturer. Il faut Chrome ouvert avec l'extension Claude. Cocher ou décocher "
                                                "relance la conversation de l'agent à sa prochaine tâche (cache relu une fois).");
                            ImGui::PopTextWrapPos();
                            for (ws::Folder* ch : proj->agents()) {
                                bool on = o.isBrowserAgent(ch->name);
                                if (ImGui::Checkbox((ch->name + "##br").c_str(), &on)) {
                                    auto& v = o.settings.browserAgents;
                                    v.erase(std::remove(v.begin(), v.end(), ch->name), v.end());
                                    if (on) v.push_back(ch->name);
                                    o.changed = true;
                                }
                            }
                            ImGui::TreePop();
                        }
                    }
                }
                if (show("superAgents")) {
                    if (ws::Folder* proj = orchProjectFolder(); proj && proj->agents().size() >= 3) {
                        std::string head = "Chefs d'équipe (" + std::to_string(o.settings.superAgents.size()) + ")###superAgents";
                        if (!query.empty()) ImGui::SetNextItemOpen(true);
                        if (ImGui::TreeNode(head.c_str())) {
                            ImGui::PushTextWrapPos(0);
                            ImGui::TextDisabled("Un chef d'équipe reçoit une mission de l'orchestrateur, la fait réaliser par sa "
                                                "sous-équipe, relit et fait corriger, puis rend un seul compte rendu. Il ne modifie "
                                                "rien lui-même. Utile quand un domaine de plusieurs agents enchaîne beaucoup "
                                                "d'allers-retours ; inutile dans une petite équipe (une conversation de plus).");
                            ImGui::PopTextWrapPos();
                            changedIf(ImGui::Checkbox("L'orchestrateur peut en proposer (avec votre accord)", &o.settings.allowSuperAgents));
                            ImGui::SetNextItemWidth(ui::fitItemWidth(160));
                            if (ui::sliderInt("Séries de comptes rendus par mission", &o.settings.superMaxRounds, 1, 20))
                                o.changed = true;
                            help("superRounds");
                            {
                                const char* models[] = {"haiku", "sonnet", "opus"};
                                int mi = 1;
                                for (int k = 0; k < 3; ++k)
                                    if (o.settings.superModel == models[k]) mi = k;
                                const char* labels[] = {"Haiku", "Sonnet", "Opus"};
                                ImGui::TextUnformatted("Modèle par défaut");
                                ImGui::SameLine();
                                if (ui::segmented("##supmodel", &mi, labels, 3)) {
                                    o.settings.superModel = models[mi];
                                    o.changed = true;
                                }
                            }
                            // Super agents existants : sous-équipe modifiable ; « Nommer » un thème super agent.
                            auto hasDef = [&](const std::string& n) {
                                for (auto& d : o.settings.superAgents)
                                    if (d.name == n) return true;
                                return false;
                            };
                            int removeAt = -1;
                            for (size_t si = 0; si < o.settings.superAgents.size(); ++si) {
                                auto& sa = o.settings.superAgents[si];
                                ImGui::PushID((int)si);
                                ImGui::Separator();
                                ImGui::PushFont(fontBold, 0.0f);
                                ImGui::TextUnformatted(sa.name.c_str());
                                ImGui::PopFont();
                                ImGui::SameLine();
                                if (o.activeMission(sa.name)) ImGui::TextDisabled("en mission");
                                else if (ui::chip("Retirer")) removeAt = (int)si;
                                for (ws::Folder* ch : proj->agents()) {
                                    if (ch->name == sa.name || hasDef(ch->name)) continue;
                                    std::string leader = o.leaderOf(ch->name);
                                    bool on = leader == sa.name;
                                    ImGui::BeginDisabled(!on && !leader.empty());
                                    std::string cl = ch->name + (!on && !leader.empty() ? "  (dirigé par " + leader + ")" : "") + "##t";
                                    if (ImGui::Checkbox(cl.c_str(), &on)) {
                                        auto& t = sa.team;
                                        t.erase(std::remove(t.begin(), t.end(), ch->name), t.end());
                                        if (on) t.push_back(ch->name);
                                        o.changed = true;
                                    }
                                    ImGui::EndDisabled();
                                }
                                ImGui::PopID();
                            }
                            if (removeAt >= 0) {
                                o.settings.superAgents.erase(o.settings.superAgents.begin() + removeAt);
                                o.changed = true;
                            }
                            // Faire d'un agent existant (ni dirigé, ni déjà super agent) un super agent.
                            ImGui::Separator();
                            ImGui::SetNextItemWidth(w);
                            if (ImGui::BeginCombo("##newsuper", "Faire d'un agent un chef d'équipe…")) {
                                for (ws::Folder* ch : proj->agents()) {
                                    if (hasDef(ch->name) || !o.leaderOf(ch->name).empty()) continue;
                                    if (ImGui::Selectable(ch->name.c_str())) {
                                        o.settings.superAgents.push_back({ch->name, {}});
                                        o.changed = true;
                                    }
                                }
                                ImGui::EndCombo();
                            }
                            help("superAgents");
                            ImGui::TreePop();
                        }
                    }
                }
                ui::endDisclosure();
            }
            endSection();
            if (section("follow", "Suivi", page::Sub::Follow)) {
                if (show("jobs")) {
                    changedIf(ImGui::Checkbox("Tâches de fond (commandes longues)", &o.settings.backgroundJobs));
                    help("jobs");
                    if (o.settings.backgroundJobs) {
                        ImGui::SetNextItemWidth(ui::fitItemWidth(160));
                        if (ui::sliderInt("Délai maximal par défaut", &o.settings.jobTimeoutHours, 1, 48, "%d h")) o.changed = true;
                    }
                }
                if (show("rolling")) {
                    changedIf(ImGui::Checkbox("Comptes rendus au fil de l'eau", &o.settings.rollingReports));
                    help("rolling");
                }
                if (show("visual")) {
                    changedIf(ImGui::Checkbox("Vérification visuelle (captures d'écran)", &o.settings.visualChecks));
                    help("visual");
                }
                if (show("maxCycles")) {
                    ImGui::SetNextItemWidth(w);
                    if (ImGui::InputInt("Étapes maximum (0 = illimité)", &o.settings.maxCycles)) {
                        o.settings.maxCycles = std::max(0, o.settings.maxCycles);
                        o.changed = true;
                    }
                }
                if (show("retry")) {
                    changedIf(ImGui::Checkbox("Relancer d'office un compte rendu vide", &o.settings.retryEmptyReports));
                    help("retry");
                }
                if (show("warnKb")) {
                    ImGui::SetNextItemWidth(w);
                    if (ui::sliderInt("Alerte : consignes chargées (CLAUDE.md…)", &o.settings.contextFileWarnKb, 0, 100,
                                         "%d Ko", 0, {"jamais", o.settings.contextFileWarnKb == 0}))
                        o.changed = true;
                    help("warnKb");
                }
                if (show("reportMax")) {
                    ImGui::SetNextItemWidth(w);
                    if (ui::sliderInt("Compte rendu transmis (max)", &o.settings.reportMaxChars, 1000, 8000, "%d caractères"))
                        o.changed = true;
                    help("reportMax");
                }
                if (show("maxCalls")) {
                    ImGui::SetNextItemWidth(w);
                    if (ui::sliderInt("Garde-fou : appels par tâche", &o.settings.maxCallsPerTask, 0, 400,
                                         "%d", 0, {"aucun", o.settings.maxCallsPerTask == 0}))
                        o.changed = true;
                    help("maxCalls");
                }
                if (show("taskContext")) {
                    int k = (int)(o.settings.taskContextLimit / 1000);
                    ImGui::SetNextItemWidth(w);
                    if (ui::sliderInt("Garde-fou : contexte d'une tâche", &k, 0, 800, "%d k jetons", 0, {"aucun", k == 0})) {
                        o.settings.taskContextLimit = (int64_t)k * 1000;
                        o.changed = true;
                    }
                }
                ui::endDisclosure();
            }
            endSection();
            if (section("rights", "Droits de l'orchestrateur", page::Sub::Rights)) {
                if (show("readOnly")) {
                    changedIf(ImGui::Checkbox("Orchestrateur en lecture seule (Read, Glob, Grep)", &o.settings.brainReadOnly));
                    help("readOnly");
                }
                if (show("editDocs")) {
                    ImGui::Indent();
                    ImGui::BeginDisabled(!o.settings.brainReadOnly || o.settings.isolation.enabled);
                    changedIf(ImGui::Checkbox("Il tient lui-même les documents de coordination (docs/)", &o.settings.brainEditDocs));
                    ImGui::EndDisabled();
                    help("editDocs");
                    ImGui::Unindent();
                }
                if (show("extraDirs")) {
                    // Dossiers lisibles en plus du projet (--add-dir), un par ligne.
                    std::string dirs;
                    for (auto& d : o.settings.brainExtraDirs) dirs += d + "\n";
                    ImGui::TextUnformatted("Dossiers qu'il peut lire en plus du projet (un par ligne)");
                    help("extraDirs");
                    if (ImGui::InputTextMultiline("##brainDirs", &dirs, ImVec2(-1, ImGui::GetTextLineHeight() * 2.6f))) {
                        o.settings.brainExtraDirs.clear();
                        for (const std::string& l : util::splitLines(dirs))
                            if (!util::trim(l).empty()) o.settings.brainExtraDirs.push_back(util::trim(l));
                        o.changed = true;
                    }
                    // Lectures accordées à sa demande : visibles et retirables.
                    int remove = 0;
                    for (const claude::AccessEntry& a : o.access.entries) {
                        if (a.state != claude::AccessState::Always && a.state != claude::AccessState::Objective) continue;
                        ImGui::PushID(a.id);
                        if (ui::smallButton("Retirer")) remove = a.id;
                        ImGui::SameLine();
                        ImGui::PushTextWrapPos(0.0f);
                        ImGui::TextUnformatted((a.path + (a.state == claude::AccessState::Always ? "  ·  toujours"
                                                                                                  : "  ·  cet objectif"))
                                                   .c_str());
                        ImGui::PopTextWrapPos();
                        ImGui::PopID();
                    }
                    if (remove && o.access.revoke(remove)) o.changed = true;
                }
                ui::endDisclosure();
            }
            endSection();
            if (section("isolation", "Isolation", page::Sub::Isolation)) {
                if (show("worktree")) {
                    changedIf(ImGui::Checkbox("Une copie de travail par agent", &o.settings.isolation.enabled));
                    help("worktree");
                }
                if (o.settings.isolation.enabled) {
                    ImGui::Indent();
                    if (show("verify")) {
                        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 22);
                        if (ImGui::InputTextWithHint("Vérification après fusion", "vide = CMake (build + ctest) si CMakeLists.txt",
                                                     &o.settings.isolation.verifyCommand))
                            o.changed = true;
                        help("verify");
                    }
                    if (show("setup")) {
                        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 22);
                        if (ImGui::InputTextWithHint("Préparation d'une copie neuve", "vide = aucune",
                                                     &o.settings.isolation.setupCommand))
                            o.changed = true;
                        help("setup");
                    }
                    if (show("shared")) {
                        {
                            // Dossiers partagés : édités comme une liste séparée par des virgules.
                            // Le texte saisi n'est appliqué qu'en quittant le champ (une virgule tapée ne doit pas disparaître).
                            static std::string shared;
                            static bool editing = false;
                            if (!editing) {
                                shared.clear();
                                for (auto& d : o.settings.isolation.sharedDirs) shared += (shared.empty() ? "" : ", ") + d;
                            }
                            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 22);
                            ImGui::InputTextWithHint("Dossiers partagés", "ex. _captures, docs/rapport/sortie", &shared);
                            editing = ImGui::IsItemActive();
                            if (ImGui::IsItemDeactivatedAfterEdit()) {
                                o.settings.isolation.sharedDirs.clear();
                                for (const std::string& p : util::split(shared, ','))
                                    if (!util::trim(p).empty()) o.settings.isolation.sharedDirs.push_back(util::trim(p));
                                o.changed = true;
                            }
                            help("shared");
                        }
                    }
                    if (show("fixRounds")) {
                        ImGui::SetNextItemWidth(w);
                        if (ui::sliderInt("Corrections renvoyées à l'agent", &o.settings.isolation.maxFixRounds, 0, 5))
                            o.changed = true;
                    }
                    if (show("autoResolve")) {
                        changedIf(ImGui::Checkbox("Résoudre les conflits simples (fusion union, vérifiée)", &o.settings.isolation.autoResolve));
                        help("autoResolve");
                    }
                    if (show("pushTarget")) {
                        changedIf(ImGui::Checkbox("Pousser la branche après chaque avance (git push)", &o.settings.isolation.pushTarget));
                    }
                    ImGui::Unindent();
                }
                ui::endDisclosure();
            }
            endSection();
            if (section("approvals", "Autorisations", page::Sub::Approvals)) {
                auto modeCombo = [&](const char* label, std::string& v) {
                    ImGui::SetNextItemWidth(w);
                    const char* cur = v.c_str();
                    for (auto& c : claude::permissionModeChoices())
                        if (v == c.value) cur = c.label;
                    if (ImGui::BeginCombo(label, cur)) {
                        for (auto& c : claude::permissionModeChoices()) {
                            if (ImGui::Selectable(c.label, v == c.value)) {
                                v = c.value;
                                o.changed = true;
                            }
                            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", c.help);
                        }
                        ImGui::EndCombo();
                    }
                };
                if (show("workerMode")) {
                    modeCombo("Mode des agents", o.settings.workerMode);
                }
                if (show("approvals")) {
                    // Ce que le mode des agents n'a pas tranché seul (fichier hors du dossier, commande jugée à confirmer…)
                    const char* items[] = {"Me demander", "Accepter les modifs", "Tout accepter"};
                    const char* ids[] = {"ask", "edits", "all"};
                    int cur = o.settings.agentApprovals == "ask" ? 0 : o.settings.agentApprovals == "all" ? 2 : 1;
                    ImGui::AlignTextToFramePadding();
                    ImGui::TextUnformatted("Demandes des agents");
                    ui::sameLineIfFits(ImGui::GetFontSize() * 22);
                    if (ui::segmented("##approvals", &cur, items, 3)) {
                        o.settings.agentApprovals = ids[cur];
                        o.changed = true;
                    }
                    help("approvals");
                }
                if (show("brainMode")) {
                    if (o.settings.brainReadOnly) {  // mode réellement appliqué (brainPermissionMode), réglage conservé
                        std::string forced = "dontAsk";
                        ImGui::BeginDisabled();
                        modeCombo("Mode de l'orchestrateur", forced);
                        ImGui::EndDisabled();
                    } else {
                        modeCombo("Mode de l'orchestrateur", o.settings.brainMode);
                    }
                    help("brainMode");
                }
                ui::endDisclosure();
            }
            endSection();
            if (section("git", "Git", page::Sub::Git)) {
                if (show("repoDir")) drawRepoDirField(*shownRun());
                if (show("agentGit")) {
                    static const char* const kGit[] = {"Ni commit ni push", "Commit", "Commit + push"};
                    int g = o.settings.agentGit == "push" ? 2 : o.settings.agentGit == "commit" ? 1 : 0;
                    ImGui::TextUnformatted("Git des agents");
                    help("agentGit");
                    ImGui::BeginDisabled(o.settings.isolation.enabled);
                    if (ui::segmented("##agentgit", &g, kGit, 3)) {
                        o.settings.agentGit = g == 2 ? "push" : g == 1 ? "commit" : "";
                        o.changed = true;
                    }
                    ImGui::EndDisabled();
                    if (o.settings.isolation.enabled)
                        ImGui::TextDisabled("Isolation active : ClaudeDesk committe et fusionne lui-même.");
                }
                if (o.settings.agentGit == "commit" || o.settings.isolation.enabled) {
                    if (show("publish")) {
                        static const char* const ids[] = {claude::kPublishAsk, claude::kPublishAuto, claude::kPublishNever};
                        static const char* const items[] = {"Me demander avant de publier", "Publier sans me demander",
                                                            "Ne jamais publier"};
                        int cur = o.settings.publish == ids[1] ? 1 : o.settings.publish == ids[2] ? 2 : 0;
                        if (ui::segmented("##publish", &cur, items, 3)) {
                            o.settings.publish = ids[cur];
                            changedIf(true);
                        }
                        help("publish");
                    }
                    if (o.settings.publish != claude::kPublishNever) {
                        ImGui::Indent();
                        if (show("createRemote")) {
                            changedIf(ImGui::Checkbox("Créer un dépôt GitHub privé s'il n'y en a pas", &o.settings.createRemote));
                            help("createRemote");
                        }
                        if (show("remoteName")) {
                            if (o.settings.createRemote) {
                                ImGui::SetNextItemWidth(220);
                                changedIf(ImGui::InputTextWithHint("Nom du dépôt", "nom du dossier de travail", &o.settings.remoteName));
                            }
                        }
                        ImGui::Unindent();
                    }
                }
                if (show("clean")) {
                    changedIf(ImGui::Checkbox("Aucune trace du pilotage dans le produit", &o.settings.cleanProduct));
                    help("clean");
                }
                if (show("steering")) {
                    if (o.settings.cleanProduct) {
                        ImGui::Indent();
                        std::string allowed;
                        for (auto& a : o.settings.steeringAllowed) allowed += (allowed.empty() ? "" : ", ") + a;
                        ImGui::SetNextItemWidth(-1);
                        if (ImGui::InputTextWithHint("##steeringAllowed", "Chemins où ces mentions sont permises", &allowed)) {
                            o.settings.steeringAllowed.clear();
                            for (const std::string& a : util::split(allowed, ','))
                                if (!util::trim(a).empty()) o.settings.steeringAllowed.push_back(util::trim(a));
                            o.changed = true;
                        }
                        if (ImGui::IsItemHovered())
                            ImGui::SetTooltip("Chemins où nommer les agents est normal (fiches d'agents, plan de pilotage),\n"
                                              "séparés par des virgules ; « ** » = tous les sous-dossiers.");
                        ImGui::Unindent();
                    }
                }
                if (show("noAttr")) {
                    changedIf(ImGui::Checkbox("Commits sans « Co-Authored-By »", &o.settings.noAttribution));
                    help("noAttr");
                }
                ui::endDisclosure();
            }
            endSection();
            ui::endDisclosure();
        }
        endSection();
        if (section("economy", "Économie", page::Group::Economy)) {
            drawLocalModesSettings(show);
            if (shows(page::Sub::Context)) ImGui::SeparatorText("Contexte");
            if (show("rotation")) {
                changedIf(ImGui::Checkbox("Alléger régulièrement le contexte (résumé + nouvelle conversation)", &o.settings.contextRotation));
                help("rotation");
            }
            if (show("recap")) {
                changedIf(ImGui::Checkbox("Résumés de l'équipe en fin de phase", &o.settings.recapOnPhaseEnd));
                help("recap");
            }
            // Seuils en milliers de jetons (k)
            auto kSlider = [&](const char* label, int64_t& v, int lo, int hi) {
                int k = (int)(v / 1000);
                ImGui::SetNextItemWidth(w);
                if (ui::sliderInt(label, &k, lo, hi, "%d k jetons")) {
                    v = (int64_t)k * 1000;
                    o.changed = true;
                }
            };
            if (show("rotateAt")) {
                ImGui::BeginDisabled(!o.settings.contextRotation);
                kSlider("Seuil de contexte", o.settings.rotateAtTokens, 40, 400);
                help("rotateAt");
                ImGui::EndDisabled();
            }
            if (show("rotateTasks")) {
                ImGui::BeginDisabled(!o.settings.contextRotation);
                ImGui::SetNextItemWidth(w);
                if (ui::sliderInt("Ou après N tâches par conversation", &o.settings.rotateAfterTasks, 0, 12,
                                     "%d", 0, {"jamais", o.settings.rotateAfterTasks == 0}))
                    o.changed = true;
                ImGui::EndDisabled();
            }
            if (show("rotateCold")) {
                ImGui::BeginDisabled(!o.settings.contextRotation);
                changedIf(ImGui::Checkbox("Repartir du résumé quand le cache a expiré", &o.settings.rotateWhenCold));
                help("rotateCold");
                ImGui::BeginDisabled(!o.settings.rotateWhenCold);
                kSlider("si le contexte dépasse##cold", o.settings.coldRotateTokens, 20, 300);
                ImGui::EndDisabled();
                ImGui::EndDisabled();
            }
            if (show("longCache")) {
                ImGui::BeginDisabled(!o.settings.contextRotation);
                changedIf(ImGui::Checkbox("Clé API : cache d'1 h pour l'orchestrateur", &o.settings.brainLongCache));
                help("longCache");
                ImGui::EndDisabled();
            }
            if (show("rotateSwitch")) {
                ImGui::BeginDisabled(!o.settings.contextRotation);
                changedIf(ImGui::Checkbox("Repartir du résumé avant de changer de modèle ou de réflexion", &o.settings.rotateOnSwitch));
                help("rotateSwitch");
                ImGui::BeginDisabled(!o.settings.rotateOnSwitch);
                kSlider("si le contexte dépasse##switch", o.settings.switchRotateTokens, 20, 300);
                ImGui::EndDisabled();
                ImGui::EndDisabled();
            }
            if (show("lean")) {
                changedIf(ImGui::Checkbox("Conversations allégées (outils utiles seulement, sans skills ni serveurs MCP)", &o.settings.leanAgents));
                help("lean");
            }
            ui::endDisclosure();
        }
        endSection();
    }
}

// Journal des décisions + questions passées.
void App::drawOrchestratorLog() {
    const auto& pal = ui::palette();
    AppOrchHost host(*this, *shownRun());
    auto& o = *orch_;
    ws::Folder* proj = orchProjectFolder();
    (void)proj;
    (void)pal;
    // --- Questions passées ---
    if (!o.qaHistory.empty()) {
        std::string hdr = "Questions et réponses (" + std::to_string(o.qaHistory.size()) + ")";
        if (ImGui::CollapsingHeader(hdr.c_str())) {
            ui::SelScope sel("##qasel");
            for (auto it = o.qaHistory.rbegin(); it != o.qaHistory.rend(); ++it) {
                ImGui::TextDisabled("%s", clockOf(it->time).c_str());
                ImGui::SameLine();
                ImGui::PushTextWrapPos(0);
                ui::plainText("❓ " + util::firstLine(it->question, 200), pal.warn);
                ui::plainText("→ " + util::truncateUtf8(it->answer, 400));
                ImGui::PopTextWrapPos();
                ImGui::Spacing();
            }
        }
    }

    // --- Journal ---
    ImGui::SeparatorText("Journal");
    ImGui::BeginChild("##orchlog", ImVec2(0, std::max(ImGui::GetContentRegionAvail().y, ImGui::GetFontSize() * 8)),
                      ImGuiChildFlags_Borders);
    if (o.log.empty()) ImGui::TextDisabled("Les décisions de l'orchestrateur et l'avancement des agents s'afficheront ici.");
    auto logSel = std::make_optional<ui::SelScope>("##logsel");  // un glisser prend plusieurs lignes
    for (auto& l : o.log) {
        ImGui::TextDisabled("%s", clockOf(l.time).c_str());
        ImGui::SameLine();
        ImGui::PushTextWrapPos(0);
        ui::plainText(l.text, l.important ? &pal.accent : nullptr);
        ImGui::PopTextWrapPos();
    }
    logSel.reset();
    if (ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 4) ImGui::SetScrollHereY(1.0f);
    ImGui::EndChild();
}

// Isolation des agents : où en est l'intégration (file, vérification) et la branche de l'humain.
void App::drawIntegrationLine() {
    const auto& pal = ui::palette();
    auto& in = orch_->integ;
    std::string tgt = in.target.empty() ? std::string("main") : in.target;
    ImGui::TextDisabled("Fusion :");
    ImGui::SameLine();
    if (in.repo == claude::Integrator::Repo::Error) {
        ImGui::TextColored(pal.err, "impossible — %s", in.repoError.c_str());
        return;
    }
    if (!in.ready()) {
        ImGui::TextDisabled("vérification du dépôt…");
        return;
    }
    int merging = 0, verifying = 0;
    for (auto& [n, l] : in.lanes) {
        merging += l.stage == claude::AgentStage::Merging;
        verifying += l.stage == claude::AgentStage::Verifying;
    }
    std::string s;
    if (!in.queue.empty()) s += std::to_string(in.queue.size()) + " en file de fusion · ";
    if (merging) s += "fusion en cours · ";
    if (verifying) s += "vérification en cours · ";
    ImGui::TextDisabled("%s", s.c_str());
    ImGui::SameLine(0, 0);
    if (in.pendingForTarget > 0) {
        std::string m = "« " + tgt + " » attend " + counted(in.pendingForTarget, "fusion", "fusions") +
                        (in.targetNote.empty() ? "" : " : " + in.targetNote);
        ImGui::TextColored(in.targetBlocked ? pal.err : pal.warn, "%s", m.c_str());
        ImGui::SameLine();
        if (ui::chip("Réessayer", &pal.link)) in.pokeTarget();
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("ClaudeDesk avance « %s » seul dès que votre arbre est propre (aucune modification\n"
                              "suivie non committée) et que vous êtes sur cette branche ; il réessaie toutes les 15 s.",
                              tgt.c_str());
    } else {
        ImGui::TextColored(pal.ok, "« %s » à jour", tgt.c_str());
    }
    if (ImGui::IsItemHovered() && in.pendingForTarget == 0)
        ImGui::SetTooltip("Copies de travail des agents (terme technique : worktree) : %s\nBranche de fusion : %s", in.worktreeRoot().c_str(),
                          in.integBranch.c_str());
}

// Statut d'un agent de l'équipe, d'après sa tâche du cycle et sa conversation.
App::AgentView App::agentView(const std::string& name) {
    const auto& pal = ui::palette();
    AgentView v;
    v.name = name;
    if (!orch_) return v;
    auto& o = *orch_;
    AppOrchHost host(*this, *shownRun());
    auto it = o.agentConv.find(name);
    v.convId = it != o.agentConv.end() ? it->second : std::string();
    // La tâche en cours prime ; sinon la plus récente (en file, ou terminée).
    for (auto& t : o.tasks)
        if (t.agent == name && !(v.task && v.task->sent && !v.task->done)) v.task = &t;
    claude::ParticipantStatus st = v.convId.empty() ? claude::ParticipantStatus{} : host.status(v.convId);
    v.status = st;
    const claude::AgentLane* lane = o.settings.isolation.enabled ? o.integ.findLane(name) : nullptr;
    const claude::OrchTask* t = v.task;
    auto spin = [&](const char* label, ImVec4 c) {
        v.label = label;
        v.color = c;
        v.working = true;
    };
    if (t && t->sent && !t->done && t->integrating && lane) {
        // Travail fini : intégration (commit, file de fusion, fusion, vérification)
        v.since = lane->since;
        switch (lane->stage) {
            case claude::AgentStage::Collecting: spin("Enregistre son travail (commit)", pal.link); break;
            case claude::AgentStage::Queued: {
                v.label = "En file de fusion", v.icon = "◌", v.color = pal.link;
                int pos = o.integ.queuePosition(name);
                v.detail = pos <= 1 ? "prochaine fusion" : counted(pos - 1, "fusion", "fusions") + " avant la sienne";
                break;
            }
            case claude::AgentStage::Merging: spin("Fusion dans orch/integration", pal.link); break;
            case claude::AgentStage::Branched:
                v.label = "Sur sa branche", v.icon = "◆", v.color = pal.link;
                v.detail = lane->workBranch + " (" + lane->commit + "), non fusionnée";
                break;
            case claude::AgentStage::Verifying:
                spin("Vérification : build + tests", pal.link);
                v.detail = lane->tests.empty() ? "toute la suite" : "tests : " + lane->tests;
                break;
            case claude::AgentStage::Conflict:
                v.label = "Conflit de fusion", v.icon = "⚠", v.color = pal.warn;
                v.detail = "correction renvoyée à l'agent — " + lane->detail;
                break;
            case claude::AgentStage::TestsFailed:
                v.label = "Tests rouges après fusion", v.icon = "⚠", v.color = pal.warn;
                v.detail = "fusion retirée, correction renvoyée à l'agent";
                break;
            default: v.label = "Fusion", v.icon = "◌", v.color = pal.link; break;
        }
    } else if (t && t->mission && t->sent && !t->done && t->stopNote.empty()) {
        // Super agent en mission : il réfléchit (tour en cours) ou attend les comptes rendus de sa sous-équipe.
        int subs = 0;
        for (auto& s : o.tasks)
            if (s.forParent && s.parent == name && !s.done) ++subs;
        if (st.needsHuman) v.label = "Vous attend", v.icon = "⚠", v.color = pal.warn, v.attention = true;
        else if (st.busy) spin("Dirige sa sous-équipe", pal.accent);
        else if (t->awaiting) v.label = "Attend sa sous-équipe", v.icon = "◌", v.color = pal.link, v.working = subs > 0;
        else v.label = "Mission interrompue (repartira à la reprise)", v.icon = "⏸", v.color = pal.warn;
        v.since = t->sentAt;
        v.detail = "mission · " + counted(t->subTasks, "sous-tâche", "sous-tâches") + ", " + std::to_string(subs) + " en cours · série " +
                   std::to_string(t->rounds) + "/" + std::to_string(o.settings.superMaxRounds);
    } else if (t && t->sent && !t->done && !t->stopNote.empty()) {
        spin("Interruption…", pal.warn);
        v.since = t->stopAt;
        v.detail = t->forced ? "processus arrêté" : t->stopNote;
    } else if (t && t->sent && !t->done) {
        if (st.needsHuman) v.label = "Vous attend", v.icon = "⚠", v.color = pal.warn, v.attention = true;
        else if (st.busy) {
            v.label = t->fixRounds > 0 ? "Corrige après fusion" : "Au travail", v.icon = "●", v.color = pal.accent,
            v.working = true;
            v.since = t->sentAt;
            if (t->fixRounds > 0)
                v.detail = t->lastFailure + " (" + std::to_string(t->fixRounds) + "/" +
                           std::to_string(o.settings.isolation.maxFixRounds) + ")";
            else if (t->isolated && lane)
                v.detail = "dans sa copie (" + (t->branch.empty() ? lane->branch : "expérience " + t->branch) + ")";
        } else v.label = "Interrompu (repartira à la reprise)", v.icon = "⏸", v.color = pal.warn;
    } else if (t && !t->done) {
        if (lane && lane->stage == claude::AgentStage::Preparing) {
            spin("Prépare sa copie de travail", pal.link);
            v.since = lane->since;
        } else {
            v.label = "En file", v.icon = "◌", v.color = pal.link;
        }
        if (v.detail.empty()) v.detail = t->waitReason;
    } else if (t && t->done && !t->stopNote.empty()) {
        v.label = t->stopBy == "orchestrateur" ? "Interrompu par l'orchestrateur" : "Interrompu à votre demande";
        v.icon = "✗", v.color = pal.warn;
        v.detail = t->stopNote;
    } else if (t && t->failed) {
        v.label = !t->integNote.empty() ? "Échec de fusion" : "Échec", v.icon = "✗", v.color = pal.err;
        if (!t->integNote.empty()) v.detail = "travail non fusionné (sauvegardé avant sa prochaine tâche)";
    } else if (t && util::startsWith(t->integNote, "**Intégration** : fusionnée")) {
        const std::string tgt = o.integ.target.empty() ? std::string("main") : o.integ.target;
        if (o.integ.pendingForTarget > 0) {
            v.label = "Intégré", v.icon = "✓", v.color = pal.ok;
            v.detail = "attend « " + tgt + " »" + (o.integ.targetNote.empty() ? "" : " : " + o.integ.targetNote);
        } else {
            v.label = "Intégré dans « " + tgt + " »", v.icon = "✓", v.color = pal.ok;
        }
        if (lane && !lane->commit.empty())
            v.detail = (v.detail.empty() ? "" : v.detail + " · ") + "commit " + lane->commit + " · " + lane->verifyNote;
    } else if (t && util::startsWith(t->integNote, "**Intégration** : aucune")) {
        v.label = "Terminé (aucune modification)", v.icon = "✓", v.color = pal.ok;
    } else if (t) {
        v.label = "Terminé", v.icon = "✓", v.color = pal.ok;
    } else if (st.busy) {
        v.label = "Occupé (hors orchestration)", v.icon = "●", v.color = pal.link;
    } else {
        v.label = "Au repos", v.icon = "·", v.color = pal.dim;
    }
    // Rôle dans la hiérarchie : super agent et sa sous-équipe.
    if (const claude::SuperAgentDef* sd = o.superAgent(name)) {
        std::string team;
        for (auto& m : sd->team) team += (team.empty() ? "" : ", ") + m;
        v.role = "Chef d'équipe · dirige " + team;
    } else if (std::string l = o.leaderOf(name); !l.empty()) {
        v.role = "Sous-équipe de " + l;
    }
    if (t && t->forParent && !t->done && v.detail.empty()) v.detail = "pour " + t->parent;
    return v;
}

// L'équipe : une carte par agent (statut, modèle, tâche du cycle, dernière action).
void App::drawOrchestratorTeam(bool compact) {
    if (!orch_) return;
    ws::Folder* proj = orchProjectFolder();
    if (!proj) return;
    const auto& pal = ui::palette();
    auto& o = *orch_;
    AppOrchHost host(*this, *shownRun());
    float fs = ImGui::GetFontSize();
    float avail = ImGui::GetContentRegionAvail().x;
    float gap = ImGui::GetStyle().ItemSpacing.x;
    float minW = compact ? fs * 13.5f : fs * 16.0f;
    int cols = std::max(1, (int)((avail + gap) / (minW + gap)));
    float cw = (avail - gap * (cols - 1)) / cols;
    float lh = ImGui::GetTextLineHeightWithSpacing();
    float ch = lh * (compact ? 5.4f : 7.0f) + ImGui::GetStyle().WindowPadding.y * 2;  // + ligne de détail
    // Les agents sans tâche ce cycle (au repos) ne prennent pas une carte chacun : une ligne de puces suffit.
    std::vector<ws::Folder*> idle;
    int k = 0;
    for (ws::Folder* chf : proj->agents()) {
        AgentView v = agentView(chf->name);
        // Tâche de fond à son nom : l'agent au repos n'est pas « terminé » ; au travail, la mention s'ajoute.
        if (const claude::BackgroundJob* job = app::runningJob(o.jobs, chf->name)) {
            const std::string since = util::humanDuration(std::max<int64_t>(0, util::nowUnix() - job->startedAt));
            if (v.working || v.attention) {
                v.detail = "+ tâche de fond · " + since + (v.detail.empty() ? "" : " · " + v.detail);
            } else {
                if (v.task && (v.task->failed || !v.task->stopNote.empty()))
                    v.detail = "avant : " + v.label + (v.detail.empty() ? "" : " · " + v.detail);
                v.label = "Tâche de fond", v.icon = "●", v.color = pal.accent, v.working = true;
                v.since = job->startedAt;
            }
        }
        if (!v.task && !v.working && !v.attention) {
            idle.push_back(chf);
            continue;
        }
        if (k % cols) ImGui::SameLine(0, gap);
        ImGui::PushID(k++);
        float glow = (v.attention || v.working) && settings_.animations ? ui::anim::pulse(v.attention ? 1.1f : 0.6f, (float)k) : 0.0f;
        if (glow > 0) ui::anim::markBusy();
        ImVec4 border = v.color;
        border.w = v.attention || v.working ? 0.55f + 0.45f * glow : 0.35f;
        ImGui::PushStyleColor(ImGuiCol_ChildBg, pal.cardBg);
        ImGui::PushStyleColor(ImGuiCol_Border, border);
        ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, ImGui::GetStyle().FrameRounding + 2);
        ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, v.attention || v.working ? 1.5f : 1.0f);
        ImGui::BeginChild("##agent", ImVec2(cw, ch), ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar);
        ImGui::PopStyleVar(2);
        ImGui::PopStyleColor(2);
        // Nom + arrêter (tâche en cours ou en file) + ouvrir
        const bool stoppable = o.canInterrupt(chf->name);
        const float btnPad = ImGui::GetStyle().FramePadding.x * 2;
        const float stopW = stoppable ? ImGui::CalcTextSize("Arrêter").x + btnPad + ImGui::GetStyle().ItemSpacing.x : 0.0f;
        const bool isSuper = o.isSuperAgent(chf->name);
        if (isSuper) {  // super agent : repère devant le nom (son rôle dans l'infobulle)
            ImGui::TextColored(pal.link, "◆");
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", v.role.c_str());
            ImGui::SameLine(0, fs * 0.3f);
        }
        ImGui::PushFont(fontBold, 0.0f);
        float nameW = ImGui::GetContentRegionAvail().x - ImGui::CalcTextSize("Ouvrir").x - btnPad - stopW - 8;
        const std::string name = ui::fitText(chf->name, nameW);
        ImGui::TextUnformatted(name.c_str());
        ImGui::PopFont();
        if (ImGui::IsItemHovered() && (!chf->notes.empty() || !v.role.empty())) {
            ImGui::BeginTooltip();
            ImGui::PushTextWrapPos(fs * 28);
            if (!v.role.empty()) ImGui::TextColored(pal.link, "%s", v.role.c_str());
            if (!chf->notes.empty()) ImGui::TextUnformatted(agentBrief(chf->notes).c_str());
            ImGui::PopTextWrapPos();
            ImGui::EndTooltip();
        }
        ImGui::SameLine(std::max(ImGui::GetCursorPosX(), ImGui::GetWindowContentRegionMax().x - ImGui::CalcTextSize("Ouvrir").x -
                                                               btnPad - stopW));
        if (stoppable) {
            ImGui::PushStyleColor(ImGuiCol_Text, pal.err);
            if (ImGui::SmallButton("Arrêter")) requestAgentStop(chf->name);
            ImGui::PopStyleColor();
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Interrompre la tâche de cet agent (les autres continuent).\n"
                                  "L'orchestrateur reçoit son compte rendu, marqué interrompu, avec votre raison.");
            ImGui::SameLine();
        }
        if (ImGui::SmallButton("Ouvrir")) {
            std::string id = v.convId.empty() ? host.openAgent(chf->name, {}) : v.convId;
            if (host.ensureOpen(id)) focusConversation(indexOfConversation(id));
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Afficher la conversation de cet agent dans le cockpit");
        // Statut
        if (v.working) {
            ui::spinner((float)now_, v.color);
            ImGui::SameLine();
        } else {
            ImGui::TextColored(v.color, "%s", v.icon);
            ImGui::SameLine();
        }
        std::string stl = v.label;
        int64_t since = v.since > 0 ? v.since : (v.working && v.task ? v.task->sentAt : 0);
        if (v.working && since > 0) stl += " · " + util::humanDuration(std::max<int64_t>(0, util::nowUnix() - since));
        ImGui::TextColored(v.color, "%s", stl.c_str());
        if (v.status.contextTokens > 0) {
            ImGui::SameLine();
            bool heavy = o.settings.contextRotation && o.settings.rotateAtTokens > 0 &&
                         v.status.contextTokens >= o.settings.rotateAtTokens;
            ImGui::TextColored(heavy ? pal.warn : pal.dim, "· contexte %s", claude::kTokens(v.status.contextTokens).c_str());
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Taille du contexte de sa conversation, relue à chaque appel API.\n"
                                  "Au-delà de %s, la prochaine tâche part dans une conversation neuve,\n"
                                  "avec le résumé de celle-ci (moins de contexte relu = moins de forfait).",
                                  claude::kTokens(o.settings.rotateAtTokens).c_str());
        }
        if (v.task && v.task->calls > 0) {
            ImGui::SameLine();
            bool guard = !v.task->guardNote.empty();
            // Même libellé que les comptes rendus (« 18 appels API · 35 outils »), raccourci si la carte est étroite.
            const std::string calls = claude::callsSummary(v.task->calls, v.task->tools);
            const float room = ImGui::GetContentRegionMax().x - ImGui::GetCursorPosX();
            ImGui::TextColored(guard ? pal.warn : pal.dim, "%s", ui::fitText("· " + calls, room).c_str());
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Cette tâche : %s · %s relus en cache · %s écrits · %s générés%s%s", calls.c_str(),
                                  claude::kTokens(v.task->cacheRead).c_str(), claude::kTokens(v.task->cacheWrite).c_str(),
                                  claude::kTokens(v.task->output).c_str(), guard ? "\nInterrompue : " : "",
                                  guard ? v.task->guardNote.c_str() : "");
        }
        if (v.task && (v.task->sent || v.task->done) && (!v.task->model.empty() || !v.task->effort.empty())) {
            ImGui::SameLine();
            std::string m = (v.task->model.empty() ? std::string("défaut") : v.task->model) + (v.task->effort.empty() ? "" : " · " + v.task->effort);
            ImGui::TextDisabled("(%s)", m.c_str());
        }
        // Détail de l'état (raison d'attente, file de fusion, tests lancés…), sur une ligne
        if (!v.detail.empty()) {
            const std::string d = ui::fitText(v.detail, ImGui::GetContentRegionAvail().x);
            ImGui::TextColored(pal.dim, "%s", d.c_str());
            if (d != v.detail && ImGui::IsItemHovered()) {
                ImGui::BeginTooltip();
                ImGui::PushTextWrapPos(fs * 35);
                ImGui::TextUnformatted(v.detail.c_str());
                ImGui::PopTextWrapPos();
                ImGui::EndTooltip();
            }
        }
        // Tâche du cycle
        ImGui::PushTextWrapPos(0);
        if (v.task) {
            std::string t = util::firstLine(claude::taskName(*v.task), compact ? 110 : 200);
            ui::plainText(t);
            if (ImGui::IsItemHovered()) {
                ImGui::BeginTooltip();
                ImGui::PushTextWrapPos(fs * 35);
                ImGui::TextUnformatted(util::truncateUtf8(v.task->task, 1500).c_str());
                if (v.task->done && !v.task->report.empty()) {
                    ImGui::Separator();
                    ImGui::TextUnformatted(util::truncateUtf8(v.task->report, 1500).c_str());
                }
                ImGui::PopTextWrapPos();
                ImGui::EndTooltip();
            }
        } else if (const claude::BackgroundJob* job = app::runningJob(o.jobs, chf->name)) {
            ui::plainText(util::firstLine(job->command, compact ? 110 : 200));
        } else {
            ImGui::TextDisabled("Pas de tâche à cette étape.");
        }
        ImGui::PopTextWrapPos();
        // Dernière action de l'agent
        if (!compact && !v.convId.empty())
            for (auto& oc : open_)
                if (oc->session->localId == v.convId) {
                    auto& es = oc->session->entries;
                    for (auto it = es.rbegin(); it != es.rend(); ++it) {
                        if (it->kind == claude::EntryKind::User) break;
                        if (it->kind == claude::EntryKind::ToolUse && it->parentToolUseId.empty()) {
                            ImGui::TextColored(pal.dim, "› %s", util::truncateUtf8(it->text, 70).c_str());
                            break;
                        }
                    }
                }
        ImGui::EndChild();
        ImGui::PopID();
    }
    if (!idle.empty()) {
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("Au repos (%d)", (int)idle.size());
        for (ws::Folder* f : idle) {
            ImGui::PushID(f->name.c_str());
            ui::sameLineIfFits(ui::buttonWidth(f->name.c_str()));
            if (ui::chip(f->name.c_str(), &pal.dim)) {
                AgentView v = agentView(f->name);
                std::string id = v.convId.empty() ? host.openAgent(f->name, {}) : v.convId;
                if (host.ensureOpen(id)) focusConversation(indexOfConversation(id));
            }
            if (ImGui::IsItemHovered()) {
                ImGui::BeginTooltip();
                ImGui::TextUnformatted("Pas de tâche à cette étape. Clic : ouvrir sa conversation.");
                if (!f->notes.empty()) {
                    ImGui::Separator();
                    ImGui::PushTextWrapPos(fs * 28);
                    ImGui::TextUnformatted(agentBrief(f->notes).c_str());
                    ImGui::PopTextWrapPos();
                }
                ImGui::EndTooltip();
            }
            ImGui::PopID();
        }
    }
    (void)o;
}

// La discussion du cerveau, intégrée à la page (et nulle part ailleurs).
void App::drawOrchestratorDiscussion() {
    OrchUiState& ui = orchUi();
    const auto& pal = ui::palette();
    if (!orch_ || orch_->brainConvId.empty()) {
        ImGui::Dummy(ImVec2(0, ImGui::GetFontSize()));
        ImGui::TextColored(pal.dim, "La discussion avec l'orchestrateur apparaîtra ici dès le démarrage.");
        ImGui::TextWrapped("Vous y verrez son raisonnement, les tâches qu'il confie à l'équipe, ses questions et son bilan. "
                           "Vous pourrez aussi lui écrire directement : précision, changement de cap, priorité…");
        return;
    }
    AppOrchHost host(*this, *shownRun());
    host.ensureOpen(orch_->brainConvId);
    OpenConversation* oc = host.find(orch_->brainConvId);
    if (!oc) {
        ImGui::TextColored(pal.warn, "Conversation de l'orchestrateur introuvable.");
        return;
    }
    // Bascule vers une conversation neuve (rotation de contexte) : elle doit se voir, pas seulement se lire.
    const std::string& id = oc->session->localId;
    if (!ui.brainShown.empty() && ui.brainShown != id && oc->meta.continues == ui.brainShown) {
        ui.brainSwitchedAt = now_;
        ui.showPrevRecap = false;
        oc->scrollToBottom = true;
        oc->focusEditor = true;
        toast("Orchestrateur : la discussion continue dans une nouvelle conversation (suite résumée de la précédente).");
    }
    ui.brainShown = id;
    // Récap en cours avant de repartir à neuf (votre message retenu, ou compte rendu de l'équipe) : on est encore
    // sur l'ancienne conversation, qui va être remplacée.
    bool preparing = orch_->brainRotating() || (orch_->chatRotationPending() && rotating_.count(id) > 0);
    if (orchForcePreparing_) {
        preparing = true;
        if (ui.heldChat.empty())
            ui.heldChat.push_back({id, "Peux-tu ajouter au rapport une section sur la consommation ?", {}, now_ - 14});
    }
    if (preparing && ui.rotateSince < 0) ui.rotateSince = now_;
    if (!preparing) ui.rotateSince = -1;
    drawBrainRotationBanner(*oc, preparing);
    // En pause, l'orchestrateur répond quand même et peut écrire « je confie ceci à 01 » : rappeler que rien ne part.
    if (orch_->state == claude::OrchState::Paused && !orch_->draining()) {
        ImGui::PushTextWrapPos(0);
        ImGui::TextColored(pal.warn, orch_->cyclesExhausted()
                                         ? "⏸ Plus aucune étape disponible : l'orchestrateur vous répond, mais les tâches qu'il "
                                           "annonce ne partiront qu'à la reprise."
                                         : "⏸ Orchestration en pause : l'orchestrateur vous répond, mais les tâches qu'il "
                                           "annonce ne partiront qu'à la reprise.");
        ImGui::PopTextWrapPos();
    }
    ImGui::PushID(id.c_str());
    if (preparing) ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * 0.55f);  // l'ancienne s'efface
    drawConversation(*oc);
    if (preparing) ImGui::PopStyleVar();
    ImGui::PopID();
}

void App::drawBrainRotationBanner(OpenConversation& oc, bool preparing) {
    OrchUiState& ui = orchUi();
    const auto& pal = ui::palette();
    const float fs = ImGui::GetFontSize();
    const std::string& prevId = oc.meta.continues;
    if (!preparing && prevId.empty()) return;

    // Mise en évidence : pendant le récap, et ~20 s après la bascule (ou tant que la conversation neuve est vide).
    double sinceSwitch = ui.brainSwitchedAt < 0 ? 1e9 : now_ - ui.brainSwitchedAt;
    bool fresh = !preparing && (sinceSwitch < 20.0 || oc.session->entries.empty() || !ui.heldChat.empty());

    if (!preparing && !fresh) {
        // Rappel discret et permanent : cette conversation est la suite d'une autre.
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(pal.dim, "↻ Suite de la conversation %s (résumée dans son contexte)", prevId.substr(0, 8).c_str());
        ImGui::SameLine();
        if (ImGui::SmallButton(ui.showPrevRecap ? "Masquer le résumé" : "Résumé")) ui.showPrevRecap = !ui.showPrevRecap;
        ImGui::SameLine();
        if (ImGui::SmallButton("Ouvrir la précédente")) {
            AppOrchHost h(*this, *shownRun());
            if (h.ensureOpen(prevId)) focusConversation(indexOfConversation(prevId));
        }
    } else {
        const ImVec4 c = preparing ? pal.warn : pal.ok;
        float glow = 0.5f + 0.5f * std::sin((float)now_ * 4.0f);
        if (preparing || sinceSwitch < 6.0) ui::anim::markBusy();
        float pulse = preparing ? 0.55f + 0.45f * glow : sinceSwitch < 6.0 ? 0.6f + 0.4f * glow : 0.8f;
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(c.x, c.y, c.z, 0.10f));
        ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(c.x, c.y, c.z, pulse));
        ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, ImGui::GetStyle().FrameRounding + 3);
        ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 2.0f);
        ImGui::BeginChild("##brainrot", ImVec2(0, 0),
                          ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_AlwaysUseWindowPadding);
        ImGui::PopStyleVar(2);
        ImGui::PopStyleColor(2);
        ImGui::PushTextWrapPos(0.0f);
        if (preparing) {
            ui::spinner((float)now_, c);
            ImGui::SameLine();
            ImGui::PushFont(fontBold, ImGui::GetStyle().FontSizeBase * 1.15f);
            ImGui::TextColored(c, "Nouvelle conversation en préparation");
            ImGui::PopFont();
            ImGui::SameLine();
            double since = ui.heldChat.empty() ? ui.rotateSince : ui.heldChat.front().since;
            ImGui::TextColored(pal.dim, "· résumé en cours depuis %s",
                               util::humanDuration((int64_t)std::max(0.0, now_ - since)).c_str());
            ImGui::TextUnformatted("Le contexte de l'orchestrateur est froid (cache expiré) ou trop chargé : cette conversation "
                                   "est résumée, puis la discussion continuera dans une conversation neuve qui reçoit ce résumé. "
                                   "Ce qui est affiché en dessous est l'ancienne conversation : la réponse n'y arrivera pas.");
        } else {
            ImGui::PushFont(fontBold, ImGui::GetStyle().FontSizeBase * 1.15f);
            ImGui::TextColored(c, "↻ Nouvelle conversation");
            ImGui::PopFont();
            ImGui::SameLine();
            ImGui::TextColored(pal.dim, "· suite de %s, résumée dans son contexte (notes du projet et objectif rappelés)",
                               prevId.substr(0, 8).c_str());
        }
        if (!ui.heldChat.empty()) {
            ImGui::TextColored(pal.accent, preparing ? "Votre message partira dans la nouvelle conversation dès qu'elle sera prête :"
                                                     : "Votre message part dès que l'orchestrateur est disponible :");
            for (auto& m : ui.heldChat)
                ImGui::TextColored(pal.dim, "   « %s »", util::firstLine(m.text, 160).c_str());
        }
        if (!preparing) {
            if (ImGui::SmallButton(ui.showPrevRecap ? "Masquer le résumé" : "Voir le résumé de la précédente"))
                ui.showPrevRecap = !ui.showPrevRecap;
            ImGui::SameLine();
            if (ImGui::SmallButton("Ouvrir la précédente")) {
                AppOrchHost h(*this, *shownRun());
                if (h.ensureOpen(prevId)) focusConversation(indexOfConversation(prevId));
            }
        }
        ImGui::PopTextWrapPos();
        ImGui::EndChild();
    }
    if (ui.showPrevRecap && !preparing && !prevId.empty()) {
        auto [folder, meta] = workspace_.findConversation(prevId);
        std::string recap = meta ? util::trim(meta->recap) : std::string();
        ImGui::BeginChild("##prevrecap", ImVec2(0, std::min(fs * 12, ImGui::GetContentRegionAvail().y * 0.4f)),
                          ImGuiChildFlags_Borders);
        ImGui::PushTextWrapPos(0.0f);
        if (recap.empty()) ImGui::TextDisabled("Résumé de la conversation précédente indisponible.");
        else ui::plainText(recap);
        ImGui::PopTextWrapPos();
        ImGui::EndChild();
    }
    ImGui::Spacing();
}

void App::drawOrchestratorPage() {
    const auto& pal = ui::palette();
    float fs = ImGui::GetFontSize();

    // Projet choisi dans la liste : affiché en début d'image, pour qu'une page ne mêle jamais deux orchestrations.
    if (!orchPick_.empty()) {
        loadOrchestrator(workspace_.findFolderByPath(util::pathFromUtf8(orchPick_)));
        orchPick_.clear();
    }
    // Projet par défaut : celui sélectionné dans l'arbre, sinon le dernier orchestré.
    if (!orch_) {
        ws::Folder* sel = workspace_.findFolderByPath(util::pathFromUtf8(selectedFolder_));
        if (sel) sel = sel->project();
        if (sel && sel->name != "Divers") loadOrchestrator(sel);
        else autoLoadOrchestrator();
    }

    // --- En-tête ---
    // Orchestration lancée : une ligne. Avant le départ : choix du projet, puis de quoi lancer.
    const bool launched = orch_ && orchProjectFolder() && orch_->state != claude::OrchState::Idle;
    const bool finished = launched && orch_->state == claude::OrchState::Finished;
    if (!launched) {
        drawOrchestratorProjectCombo(fs * 16);
        ui::helpMarker("Donnez un objectif : ClaudeDesk le mène à votre place. Chaque thème (dossier) du projet est un\n"
                       "agent. Le plus souvent, un seul agent fait tout, du plan au contrôle : c'est le moins cher.\n"
                       "L'orchestrateur ne se réveille que si cet agent échoue ou se dit bloqué.\n"
                       "Pour qu'il dirige toujours l'équipe : Réglages › Exécution › Équipe, « Qui mène l'objectif ».\n"
                       "Arrêt sur une question pour vous, le budget, le nombre d'étapes ou les limites d'usage.");
    }
    ws::Folder* proj = orchProjectFolder();

    if (!orch_ || !proj) {
        ImGui::Spacing();
        ImGui::TextWrapped("Choisissez un projet dont les thèmes sont des agents (ex. « E7 Twin »). "
                           "ClaudeDesk confie l'objectif à celui qui convient.");
        return;
    }
    if (proj->agents().empty())
        ImGui::TextColored(pal.warn, "Ce projet n'a aucun thème : créez un dossier par agent (avec son rôle dans les notes).");

    if (launched) {
        AppOrchHost host(*this, *shownRun());
        const bool sub = orch_->subscription;
        drawOrchestratorHeaderLine(sub);
        // La question suit la ligne ; sa hauteur est bornée (défilement au-delà).
        if (orch_->state == claude::OrchState::WaitingHuman) drawRunQuestion(orchProject_);
        else if (orch_->cyclesExhausted() || orch_->directivesWaiting()) drawOrchestratorStalledNote();
        drawRunAccess(orchProject_);
        drawRunPublish(orchProject_);
        drawOrchestratorHeaderNotes();
        // Demandes en attente : visibles quel que soit l'onglet ; rien à traiter, rien d'affiché.
        drawOrchestratorRequests();
        ImGui::Separator();
    } else {
        drawRunPublish(orchProject_);
        drawOrchestratorRequests();
        drawOrchestratorRest();
        ImGui::Separator();
    }
    if (finished) {
        if (!orch_->finalSummary.empty()) drawOrchestratorBilan();
        drawOrchestratorRest();
        ImGui::Separator();
    }

    // --- Corps : panneau de gauche (équipe / réglages / journal) + discussion à droite ---
    ImVec2 avail = ImGui::GetContentRegionAvail();
    bool wide = avail.x > fs * 62;
    const bool talk = !orch_->brainConvId.empty();
    bool showDisc = orchShowDiscussion_;
    orchShowDiscussion_ = false;
    bool showBilan = orchShowBilan_;
    orchShowBilan_ = false;
    bool showPilotage = orchShowPilotage_;
    orchShowPilotage_ = false;
    auto tabFlags = [&](bool sel) { return sel ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None; };
    bool wantSettings = orchSettingsTab_ >= 0;
    auto leftTabs = [&](bool withDiscussion) {
        if (!ImGui::BeginTabBar("##orchpage")) return;
        // Terminée, le bilan est déjà en tête : son onglet ne s'ouvre qu'à la demande et se referme.
        if (showBilan) orchBilanOpen_ = true;
        if (!orch_->finalSummary.empty() && (!finished || orchBilanOpen_) &&
            ImGui::BeginTabItem("Bilan ✓", finished ? &orchBilanOpen_ : nullptr, tabFlags(showBilan))) {
            ImGui::BeginChild("##bilanscroll");
            ui::MdStyle md{fontUi, fontBold, fontMono, settings_.wrapCode, fontItalic};
            ui::renderMarkdown(ui::parseMarkdown(orch_->finalSummary), md, 889000);
            ImGui::EndChild();
            ImGui::EndTabItem();
        }
        if (orch_->settings.localModes.active() &&
            ImGui::BeginTabItem("Pilotage", nullptr, tabFlags(showPilotage))) {
            ImGui::BeginChild("##pilotscroll");
            drawPilotage();
            ImGui::EndChild();
            ImGui::EndTabItem();
        }
        std::string team = "Équipe (" + std::to_string(proj->agents().size()) + ")";
        if (ImGui::BeginTabItem(team.c_str(), nullptr, tabFlags(false))) {
            ImGui::BeginChild("##teamscroll");
            if (launched || orch_->cycle > 0 || !orch_->jobs.empty()) drawOrchestratorActivity();
            drawOrchestratorTeam(false);
            ImGui::EndChild();
            ImGui::EndTabItem();
        }
        if (settings_.artifactPreviews) {
            refreshOrchResults();
            const int n = orchResults_.toSee;
            std::string results = (n ? "Résultats (" + std::to_string(n) + ")" : std::string("Résultats")) + "###results";
            if (ImGui::BeginTabItem(results.c_str(), nullptr, tabFlags(orchOpenResults_ || (optPanel_ == "orchestrator:resultats" && now_ < optAfter_ - 1)))) {
                ImGui::BeginChild("##resultsscroll");
                drawOrchestratorArtifacts();
                ImGui::EndChild();
                ImGui::EndTabItem();
            }
        }
        orchOpenResults_ = false;
        if (withDiscussion && talk && ImGui::BeginTabItem("Discussion", nullptr, tabFlags(showDisc))) {
            drawOrchestratorDiscussion();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Réglages", nullptr, tabFlags(wantSettings))) {
            ImGui::BeginChild("##settingsscroll");
            drawOrchestratorSettings();
            ImGui::EndChild();
            ImGui::EndTabItem();
        }
        // Orchestration lancée : le journal s'ouvre depuis le menu « … » et se referme.
        if (orchShowJournal_) orchJournalOpen_ = true;
        if (!launched || orchJournalOpen_) {
            std::string journal = orch_->log.empty() ? std::string("Journal") : "Journal (" + std::to_string(orch_->log.size()) + ")";
            if (ImGui::BeginTabItem((journal + "###journal").c_str(), launched ? &orchJournalOpen_ : nullptr,
                                    tabFlags(orchShowJournal_))) {
                drawOrchestratorLog();
                ImGui::EndTabItem();
            }
        }
        orchShowJournal_ = false;
        ImGui::EndTabBar();
    };
    if (!talk && !launched) {
        // Rien à lire avant le premier démarrage : une ligne, pas la moitié de la page.
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextDisabled("La discussion avec l'orchestrateur s'ouvrira au démarrage : vous pourrez lui écrire.");
        ImGui::PopTextWrapPos();
    }
    // Sous un formulaire haut, les onglets gardent une hauteur lisible : la page défile.
    const float bodyH = launched && !finished ? 0.0f : std::max(ImGui::GetContentRegionAvail().y, fs * 14);
    if (wide && talk) {
        // Séparation gauche / discussion glissable (double-clic : 42 %)
        const float minW = fs * 18, maxW = std::max(minW, avail.x - fs * 26);
        float leftW = std::clamp(settings_.orchLeftFrac * avail.x, minW, maxW);
        ImGui::BeginChild("##orchleft", ImVec2(leftW, bodyH));
        leftTabs(false);
        ImGui::EndChild();
        ImGui::SameLine(0, 0);
        if (ui::splitter("##orchsplitV", false, &leftW, minW, maxW, std::clamp(avail.x * 0.42f, minW, maxW)))
            settings_.orchLeftFrac = leftW / avail.x;
        ImGui::SameLine(0, 0);
        ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(pal.accent.x, pal.accent.y, pal.accent.z, 0.45f));
        ImGui::BeginChild("##orchright", ImVec2(0, bodyH), ImGuiChildFlags_Borders);
        ImGui::PopStyleColor();
        ImGui::PushFont(fontBold, 0.0f);
        ImGui::TextColored(pal.accent, "Discussion avec l'orchestrateur");
        ImGui::PopFont();
        ImGui::SameLine();
        ui::helpMarker("Son raisonnement, ses tâches pour l'équipe, ses questions ; vous pouvez lui écrire.");
        drawOrchestratorDiscussion();
        ImGui::EndChild();
    } else {
        ImGui::BeginChild("##orchbody", ImVec2(0, bodyH));
        leftTabs(talk);
        ImGui::EndChild();
    }
}

}  // namespace app
