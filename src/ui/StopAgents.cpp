// Arrêt propre des agents : fenêtre de choix à la fermeture de ClaudeDesk quand des agents travaillent encore,
// menu Fichier › Arrêter les agents (pendant le fonctionnement), mode « fermé, les agents finissent en arrière-plan »
// et reprise au lancement suivant.
//
// Arrière-plan : la fenêtre est cachée, ClaudeDesk continue (processus claude, orchestrateur, intégration), puis se
// ferme quand tout est terminé. Il signale sa présence par <données>/arriere-plan.lock (rafraîchi toutes les 2 s) ;
// une nouvelle instance qui le trouve frais dépose <données>/arriere-plan.reveil et se ferme : l'instance cachée
// rouvre sa fenêtre. Le tout est lié au dossier de données : une instance de test (--data-dir) n'atteint jamais une
// autre instance.
#include <set>
#include <SDL3/SDL.h>
#include <imgui.h>

#include <algorithm>
#include <chrono>
#include <filesystem>

#include "util/Shortcuts.h"
#include "app/App.h"
#include "ui/Dictation.h"
#include "ui/Theme.h"
#include "util/Paths.h"
#include "util/Strings.h"

namespace fs = std::filesystem;

namespace app {

namespace {
const char* kLockFile = "arriere-plan.lock";
const char* kWakeFile = "arriere-plan.reveil";
const char* kContinueText =
    "_(Reprise : ta réponse précédente a été interrompue par la fermeture de ClaudeDesk. Reprends là où tu t'étais "
    "arrêté, sans refaire ce qui est déjà fait.)_";
constexpr double kLockFreshSeconds = 10.0;

bool sessionWorking(const claude::ClaudeSession& s) {
    return s.state == claude::SessionState::Busy || s.state == claude::SessionState::Starting;
}
}  // namespace

bool App::isOrchConversation(const std::string& id) const {
    const claude::OrchRun* run = orchRunOf(id);
    if (!run) return false;
    if (run->engine.brainConvId == id) return true;
    for (auto& t : run->engine.tasks)
        if (t.convId == id) return true;
    return false;
}

App::WorkSummary App::workSummary() const {
    WorkSummary w;
    std::set<std::string> busyBrains;  // projets dont le cerveau répond
    for (auto& oc : open_) {
        const auto& s = *oc->session;
        if (!sessionWorking(s)) continue;
        if (isOrchBrain(s.localId)) w.brainBusy = true, busyBrains.insert(orchRunOf(s.localId)->project);
        else if (!isOrchConversation(s.localId)) ++w.convs;
    }
    for (const claude::RunWork& r : orchRuns_.work()) {
        w.orchTasks += r.tasks;
        w.orchRunning = w.orchRunning || r.running;
        w.draining = w.draining || r.draining;
        const bool brain = busyBrains.count(r.project) > 0;
        if (!r.tasks && !brain) continue;
        const ws::Folder* f = const_cast<ws::Workspace&>(workspace_).findFolderByPath(util::pathFromUtf8(r.project));
        w.projects.push_back({f ? f->name : r.project, r.tasks, brain});
    }
    return w;
}

void App::requestQuit() {
    // Captures de test et arrière-plan : fermeture directe
    if ((!optScreenshot_.empty() && optPanel_ != "quitter") || backgroundQuit_) {
        running_ = false;
        return;
    }
    if (!workSummary().any()) {
        running_ = false;
        return;
    }
    showQuitDialog_ = true;
    if (trayHidden_) showFromTray();
    // Fermée depuis la barre des tâches alors que la fenêtre est réduite : on la montre pour poser la question.
    if (SDL_GetWindowFlags(window_) & SDL_WINDOW_MINIMIZED) SDL_RestoreWindow(window_);
    SDL_RaiseWindow(window_);
}

void App::stopAgents(AgentStop mode, bool closing, bool shownOnly) {
    // Noms à citer, relevés avant l'arrêt : seulement à plusieurs orchestrations chargées.
    const std::string names = orchRuns_.size() > 1 ? stopNames(shownOnly) : std::string();
    const std::string about = names.empty() ? std::string() : " (" + names + ")";
    // Depuis la page Orchestrateur, les conversations des autres projets ne sont pas touchées.
    std::set<const OpenConversation*> mine;
    if (shownOnly)
        for (auto& [oc, who] : orchestrationConversations()) mine.insert(oc);
    orchestratorStopAgents(mode, closing, shownOnly);
    int n = 0;
    for (auto& oc : open_) {
        auto& s = *oc->session;
        if (!sessionWorking(s) || isOrchConversation(s.localId)) continue;
        if (shownOnly && !mine.count(oc.get())) continue;
        ++n;
        if (mode == AgentStop::Finish) continue;
        s.interrupt();
        if (mode == AgentStop::Save) {
            if (closing) {
                auto& v = settings_.resumeConversations;
                if (std::find(v.begin(), v.end(), s.localId) == v.end()) v.push_back(s.localId);
            } else {
                s.addSystemNote("Réponse interrompue (agents suspendus) : envoyez « continue » pour reprendre.");
            }
        }
    }
    if (closing) {
        if (mode == AgentStop::Finish) {
            enterBackground();
        } else {
            saveAll();
            settings_.save(settingsPath_);
            running_ = false;
        }
        return;
    }
    switch (mode) {
        case AgentStop::Interrupt: toast("Agents interrompus" + about + "."); break;
        case AgentStop::Finish:
            toast((n ? "Les agents finissent leur réponse en cours ; aucune nouvelle tâche ne partira"
                     : "Les agents finissent leur tâche en cours ; l'orchestration se met ensuite en pause") +
                  about + ".");
            break;
        case AgentStop::Save: toast("Agents suspendus" + about + " : « Reprendre » relancera les tâches interrompues."); break;
    }
}

void App::enterBackground() {
    backgroundQuit_ = true;
    trayHidden_ = false;
    showQuitDialog_ = false;
    saveAll();
    settings_.save(settingsPath_);
    saveOrchestrations();
    if (dash_) SDL_HideWindow(dash_->window);
    SDL_HideWindow(window_);
    lastBackgroundBeat_ = -1e9;
    tickBackground();
}

void App::leaveBackground(const std::string& why) {
    backgroundQuit_ = false;
    clearPresence();
    SDL_ShowWindow(window_);
    if (dash_) SDL_ShowWindow(dash_->window);
    SDL_RestoreWindow(window_);
    SDL_RaiseWindow(window_);
    if (!why.empty()) toast(why);
}

void App::clearPresence() {
    std::error_code ec;
    fs::remove(util::pathFromUtf8(dataDir_) / kLockFile, ec);
}

bool App::beatPresence() {
    if (now_ - lastBackgroundBeat_ < 1.0) return false;
    const fs::path dir = util::pathFromUtf8(dataDir_);
    lastBackgroundBeat_ = now_;
    util::writeFileAtomic(dir / kLockFile, std::to_string((long long)util::nowUnix()) + "\n");
    std::error_code ec;
    return fs::remove(dir / kWakeFile, ec);
}

void App::tickBackground() {
    if (!backgroundQuit_) return;
    if (beatPresence()) {
        leaveBackground("ClaudeDesk était resté ouvert pour laisser finir les agents : fenêtre rouverte.");
        return;
    }
    // Un agent attend une autorisation ou une réponse : sans fenêtre, il attendrait indéfiniment.
    for (auto& oc : open_)
        if (!oc->session->permissions.empty()) {
            if (claude::OrchRun* run = orchRunOf(oc->session->localId)) showOrchestrator(run->project);
            leaveBackground("Un agent attend votre autorisation : fenêtre rouverte.");
            return;
        }
    if (!workSummary().any()) running_ = false;  // tout est fini : fermeture (shutdown supprime le verrou)
}

bool App::wakeBackgroundInstance(const std::string& dataDir) {
    const fs::path dir = util::pathFromUtf8(dataDir);
    std::error_code ec;
    auto t = fs::last_write_time(dir / kLockFile, ec);
    if (ec) return false;
    double age = std::chrono::duration<double>(fs::file_time_type::clock::now() - t).count();
    if (age < 0 || age > kLockFreshSeconds) return false;  // verrou périmé (plantage) : on démarre normalement
    util::writeFileAtomic(dir / kWakeFile, "1\n");
    return true;
}

void App::tickLaunchResume() {
    if (launchResumeDone_ || now_ < 2.0) return;
    launchResumeDone_ = true;
    // Les seules chargées : la plus récente et la liste enregistrée. La reprise a lieu au prochain tick.
    orchRuns_.queueLaunchResumes("Orchestration reprise là où elle avait été sauvegardée.");
    if (settings_.resumeConversations.empty()) return;
    auto ids = settings_.resumeConversations;
    settings_.resumeConversations.clear();
    settings_.save(settingsPath_);
    int n = 0;
    for (auto& id : ids) {
        OpenConversation* oc = openConversation(id, false);
        if (!oc || sessionWorking(*oc->session)) continue;
        oc->draft = kContinueText;
        sendDraft(*oc);
        ++n;
    }
    if (n) toast(std::to_string(n) + " conversation(s) interrompue(s) à la fermeture : reprise.");
}

// Trois choix, communs au menu, à la commande de l'orchestrateur et à la fenêtre de fermeture.
void App::drawStopAgentsItems(bool shownOnly) {
    WorkSummary w = workSummary();
    // L'arrêt général dit quels projets il touche.
    if (!shownOnly && orchRuns_.size() > 1)
        if (const std::string names = stopNames(false); !names.empty())
            ImGui::TextDisabled("Projets : %s", util::truncateUtf8(names, 60).c_str());
    if (ImGui::MenuItem("Interrompre maintenant", nullptr, false, w.any() || w.orchRunning)) stopAgents(AgentStop::Interrupt, false, shownOnly);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("Les réponses en cours sont coupées ; l'orchestration est arrêtée.");
    if (ImGui::MenuItem("Laisser finir, puis s'arrêter", nullptr, false, w.any() || w.orchRunning))
        stopAgents(AgentStop::Finish, false, shownOnly);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("Chaque agent termine sa tâche en cours (comptes rendus et fusion relevés) ;\n"
                          "aucune nouvelle tâche ne part. L'orchestration reste en pause : « Reprendre » continue.");
    if (ImGui::MenuItem("Suspendre (reprendre plus tard)", nullptr, false, w.any() || w.orchRunning))
        stopAgents(AgentStop::Save, false, shownOnly);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("Les réponses en cours sont coupées et l'état est gardé : « Reprendre » relance\n"
                          "chaque tâche interrompue là où elle en était.");

    // Un seul agent : ceux qui ont une tâche en cours ou en file (le menu général les prend dans tous les projets).
    struct One {
        std::string agent, project, label;
    };
    std::vector<One> stoppable;
    for (claude::OrchRun* run : orchRuns_.all()) {
        ws::Folder* pf = orchFolder(*run);
        if (!pf || (shownOnly && run->project != orchProject_)) continue;
        for (ws::Folder* ch : pf->agents())
            if (run->engine.canInterrupt(ch->name))
                stoppable.push_back({ch->name, run->project,
                                     !shownOnly && orchRuns_.size() > 1 ? ch->name + " — " + pf->name : ch->name});
    }
    if (ImGui::BeginMenu("Interrompre un agent", !stoppable.empty())) {
        for (size_t i = 0; i < stoppable.size(); ++i) {
            ImGui::PushID((int)i);
            if (ImGui::MenuItem(stoppable[i].label.c_str())) requestAgentStop(stoppable[i].agent, stoppable[i].project);
            ImGui::PopID();
        }
        ImGui::EndMenu();
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip(stoppable.empty() ? "Aucun agent n'a de tâche en cours ou en file."
                                            : "Coupe la tâche d'un seul agent ; les autres continuent et l'orchestrateur\n"
                                              "reçoit son compte rendu, marqué interrompu, avec votre raison.");
}

std::string App::stopNames(bool shownOnly) {
    std::string names;
    for (claude::OrchRun* run : orchRuns_.stopTargets()) {
        if ((shownOnly && run->project != orchProject_) || (!run->active() && !run->autoPaused())) continue;
        names += (names.empty() ? "" : ", ") + orchName(run->project);
    }
    if (shownOnly && names.empty() && !orchProject_.empty()) names = orchName(orchProject_);
    return names;
}

void App::requestAgentStop(const std::string& agent, const std::string& project) {
    agentStopTarget_ = agent;
    agentStopProject_ = project.empty() ? orchProject_ : project;
    agentStopReason_[0] = 0;
}

void App::drawAgentStopDialog() {
    if (agentStopTarget_.empty()) return;
    const char* kTitle = "Interrompre un agent";
    // Tâche finie (ou orchestration fermée) pendant que la fenêtre était ouverte : plus rien à interrompre.
    const claude::OrchRun* run = orchRuns_.find(agentStopProject_);
    if (!run || !run->engine.canInterrupt(agentStopTarget_)) {
        if (ImGui::IsPopupOpen(kTitle)) toast(agentStopTarget_ + " n'a plus de tâche à interrompre.");
        agentStopTarget_.clear();
        return;
    }
    const auto& pal = ui::palette();
    const float em = ImGui::GetFontSize();
    const claude::OrchTask* task = nullptr;  // la tâche en cours prime sur celles en file
    int queued = 0;
    for (auto& t : run->engine.tasks) {
        if (t.agent != agentStopTarget_ || t.done) continue;
        if (!t.sent) ++queued;
        if (!task || (t.sent && !task->sent)) task = &t;
    }
    if (!ImGui::IsPopupOpen(kTitle)) ImGui::OpenPopup(kTitle);
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x * 0.5f, vp->WorkPos.y + vp->WorkSize.y * 0.42f),
                            ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(std::min(em * 30, vp->WorkSize.x - 32), 0));
    bool open = true;
    if (!ImGui::BeginPopupModal(kTitle, &open, ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove)) {
        if (!open) agentStopTarget_.clear();
        return;
    }
    ImGui::PushFont(fontBold, ImGui::GetStyle().FontSizeBase * 1.15f);
    ImGui::TextWrapped("Interrompre %s ?", agentStopTarget_.c_str());
    ImGui::PopFont();
    ImGui::PushTextWrapPos(0);
    if (task) {
        ImGui::TextColored(task->sent ? pal.accent : pal.link, "%s", task->sent ? "Au travail" : "En file");
        ImGui::SameLine();
        ImGui::TextUnformatted(util::firstLine(claude::taskName(*task), 160).c_str());
    }
    std::string effect = task && task->sent
        ? std::string("Son tour est coupé. ") +
              (task->isolated ? "Son travail partiel n'est pas intégré : il est sauvegardé dans une branche orch/rejet/… "
                                "avant sa prochaine tâche."
                              : "Ses modifications partielles restent dans le dossier.")
        : std::string("La tâche est retirée de la file avant de partir.");
    if (queued > (task && !task->sent ? 1 : 0)) effect += " Ses autres tâches en file sont aussi annulées.";
    effect += " Les autres agents continuent ; l'orchestrateur reçoit le compte rendu, marqué interrompu, avec votre "
              "raison, et décide de la suite.";
    ImGui::TextColored(pal.dim, "%s", effect.c_str());
    ImGui::PopTextWrapPos();
    ImGui::Dummy(ImVec2(0, em * 0.2f));
    ImGui::TextUnformatted("Raison (facultative, transmise à l'orchestrateur)");
    if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
    bool typing = false;  // relevé dans le champ : l'élément suivant est le groupe champ + micro
    ui::withMic("##raison", 0, [&](float w) {
        bool changed = ImGui::InputTextMultiline("##raison", agentStopReason_, sizeof(agentStopReason_), ImVec2(w, em * 3.4f));
        typing = ImGui::IsItemFocused();
        return changed;
    });
    bool confirmKey = typing && ImGui::GetIO().KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Enter);
    ImGui::TextDisabled("%s", util::shortcutText("ex. « fausse piste, on garde le 320 × 320 » · Ctrl+Entrée pour valider").c_str());
    ImGui::Dummy(ImVec2(0, em * 0.2f));
    const float pad = ImGui::GetStyle().FramePadding.x * 2, sp = ImGui::GetStyle().ItemSpacing.x;
    const float bw1 = ImGui::CalcTextSize("Annuler").x + pad, bw2 = ImGui::CalcTextSize("Interrompre").x + pad;
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, ImGui::GetContentRegionAvail().x - bw1 - bw2 - sp));
    bool cancel = ImGui::Button("Annuler") || ImGui::IsKeyPressed(ImGuiKey_Escape);
    ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(pal.err.x, pal.err.y, pal.err.z, 0.75f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, pal.err);
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, 1, 1, 1));
    bool confirm = ImGui::Button("Interrompre") || confirmKey;
    ImGui::PopStyleColor(3);
    if (confirm) orchestratorInterruptAgent(agentStopProject_, agentStopTarget_, agentStopReason_);
    if (confirm || cancel) {
        agentStopTarget_.clear();
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
    if (!open) agentStopTarget_.clear();
}

void App::drawQuitDialog() {
    if (!showQuitDialog_) return;
    const auto& pal = ui::palette();
    const float em = ImGui::GetFontSize();
    WorkSummary w = workSummary();
    if (!w.any() && optPanel_ != "quitter") {  // tout s'est terminé pendant que la fenêtre était ouverte
        showQuitDialog_ = false;
        running_ = false;
        return;
    }
    if (!ImGui::IsPopupOpen("Fermer ClaudeDesk")) ImGui::OpenPopup("Fermer ClaudeDesk");
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x * 0.5f, vp->WorkPos.y + vp->WorkSize.y * 0.45f),
                            ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    const float width = std::min(em * 32, vp->WorkSize.x - 32);
    ImGui::SetNextWindowSize(ImVec2(width, 0));
    bool open = true;
    if (!ImGui::BeginPopupModal("Fermer ClaudeDesk", &open, ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove)) {
        if (!open) showQuitDialog_ = false;
        return;
    }
    ImGui::PushFont(fontBold, ImGui::GetStyle().FontSizeBase * 1.2f);
    ImGui::TextUnformatted("Des agents travaillent encore");
    ImGui::PopFont();
    // Ce qui tourne
    std::vector<std::string> lines;
    // Détail par projet dès que plusieurs orchestrations sont chargées.
    auto orchLine = [](std::string head, int tasks, bool brain) {
        if (tasks > 0) head += std::to_string(tasks) + (tasks > 1 ? " agents au travail" : " agent au travail");
        if (brain) head += std::string(tasks > 0 ? " · " : "") + "l'orchestrateur réfléchit";
        return head;
    };
    if (orchRuns_.size() > 1)
        for (auto& p : w.projects) lines.push_back(orchLine(p.name + " : ", p.tasks, p.brainBusy));
    else if (w.orchTasks > 0 || w.brainBusy)
        lines.push_back(orchLine("Orchestration : ", w.orchTasks, w.brainBusy));
    if (w.convs > 0)
        lines.push_back("Conversations : " + std::to_string(w.convs) + (w.convs > 1 ? " réponses en cours" : " réponse en cours"));
    if (lines.empty()) lines.push_back("Plus rien ne tourne.");
    for (auto& l : lines) ImGui::TextColored(pal.dim, "%s", l.c_str());
    ImGui::Dummy(ImVec2(0, em * 0.3f));

    // Choix en cartes : titre + explication
    auto choice = [&](const char* id, const char* title, const char* text, ImVec4 stripe) {
        const float pad = em * 0.6f, w2 = ImGui::GetContentRegionAvail().x;
        const float wrapW = w2 - pad * 2 - 4;
        ImFont* uf = fontUi ? fontUi : ImGui::GetFont();
        const float th = uf->CalcTextSizeA(ui::fontPx(em * 0.92f), FLT_MAX, wrapW, text).y;
        const float h = pad * 2 + ImGui::GetTextLineHeight() + em * 0.15f + th;
        ImVec2 p0 = ImGui::GetCursorScreenPos();
        bool clicked = ImGui::InvisibleButton(id, ImVec2(w2, h));
        bool hov = ImGui::IsItemHovered();
        ImDrawList* dl = ImGui::GetWindowDrawList();
        ImVec2 p1(p0.x + w2, p0.y + h);
        float rnd = ImGui::GetStyle().FrameRounding + 1;
        dl->AddRectFilled(p0, p1, ui::col(hov ? ImGui::GetStyleColorVec4(ImGuiCol_FrameBgHovered) : pal.cardBg), rnd);
        dl->AddRect(p0, p1, ui::col(hov ? stripe : ImGui::GetStyleColorVec4(ImGuiCol_Border)), rnd, 0, hov ? 1.5f : 1.0f);
        dl->AddRectFilled(p0, ImVec2(p0.x + 3, p1.y), ui::col(stripe), rnd, ImDrawFlags_RoundCornersLeft);
        dl->AddText(fontBold ? fontBold : uf, em, ImVec2(p0.x + pad + 4, p0.y + pad), ui::col(ImGui::GetStyleColorVec4(ImGuiCol_Text)), title);
        dl->AddText(uf, ui::fontPx(em * 0.92f), ImVec2(p0.x + pad + 4, p0.y + pad + ImGui::GetTextLineHeight() + em * 0.15f), ui::col(pal.dim),
                    text, nullptr, wrapW);
        ImGui::Dummy(ImVec2(0, em * 0.15f));
        return clicked;
    };
    AgentStop chosen{};
    bool pick = false;
    if (choice("##interrompre", "Interrompre les agents et fermer",
               "Les réponses en cours sont coupées et l'orchestration est arrêtée. Rien ne reprendra au prochain lancement.",
               pal.err))
        chosen = AgentStop::Interrupt, pick = true;
    if (choice("##fond", "Fermer et laisser les agents finir en arrière-plan",
               "La fenêtre se ferme, ClaudeDesk reste actif sans fenêtre : chaque agent termine sa tâche en cours "
               "(compte rendu, fusion), rien de nouveau ne part, puis ClaudeDesk se ferme. Le relancer rouvre la "
               "fenêtre.",
               pal.ok))
        chosen = AgentStop::Finish, pick = true;
    if (choice("##sauver", "Sauvegarder l'état et fermer",
               "Les agents sont interrompus, leur travail est gardé. Au prochain lancement, l'orchestration reprend "
               "d'elle-même les tâches interrompues et les conversations continuent leur réponse.",
               pal.link))
        chosen = AgentStop::Save, pick = true;
    ImGui::Dummy(ImVec2(0, em * 0.2f));
    float bw = ImGui::CalcTextSize("Annuler").x + ImGui::GetStyle().FramePadding.x * 2;
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - bw);
    bool cancel = ImGui::Button("Annuler") || ImGui::IsKeyPressed(ImGuiKey_Escape);
    if (pick || cancel) {
        showQuitDialog_ = false;
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
    if (!open) showQuitDialog_ = false;
    if (pick) stopAgents(chosen, true);
}

// Test sans souris : « --close interrompre|fond|sauver » applique le choix de fermeture dès que des agents
// travaillent (au plus tard 60 s après --after).
void App::tickCloseOption() {
    if (optClose_.empty() || now_ < optAfter_) return;
    if (!workSummary().any() && now_ < optAfter_ + 60) return;
    AgentStop m = optClose_ == "interrompre" ? AgentStop::Interrupt : optClose_ == "fond" ? AgentStop::Finish : AgentStop::Save;
    optClose_.clear();
    if (!workSummary().any()) {
        running_ = false;
        return;
    }
    stopAgents(m, true);
}

}  // namespace app
