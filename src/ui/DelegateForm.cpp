// Formulaire « Déléguer » du tableau de bord : projet, résultat voulu, budget, puis le lancement de la page
// Orchestrateur. Rien n'est écrit dans le projet avant « Commencer » (règles : app/DashModel).
#include <algorithm>
#include <cfloat>

#include <SDL3/SDL.h>

#include <imgui.h>
#include <imgui_stdlib.h>

#include "app/App.h"
#include "ui/Dictation.h"
#include "ui/Theme.h"
#include "util/Paths.h"
#include "util/Strings.h"

namespace app {

namespace {

const char* const kPopup = "Déléguer un travail###deleguer";

ws::Folder* projectOf(ws::Folder* f) {
    while (f && !f->isProject) f = f->parent;
    return f;
}

void label(ImFont* bold, const char* text) {
    ImGui::Spacing();
    ImGui::PushFont(bold, 0.0f);
    ImGui::TextUnformatted(text);
    ImGui::PopFont();
}

// Texte à la suite s'il tient sur la ligne, sinon à la ligne.
void besideOrBelow(const std::string& text, const ImVec4& color) {
    ui::sameLineIfFits(ImGui::CalcTextSize(text.c_str()).x);
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextColored(color, "%s", text.c_str());
    ImGui::PopTextWrapPos();
}

}  // namespace

// Champ du résultat voulu : Échap sort du champ (ou ferme le formulaire) sans annuler la saisie, qu'ImGui
// remettrait sinon dans son état d'avant.
bool App::launchObjectiveField(const char* id, std::string& text, float width, int lines, bool focus) {
    const std::string before = text;
    const bool changed = ui::withMic(id, width, [&](float w) {
        if (focus) ImGui::SetKeyboardFocusHere();
        return ImGui::InputTextMultiline(id, &text, ImVec2(w, ImGui::GetTextLineHeight() * lines),
                                         ImGuiInputTextFlags_WordWrap);
    });
    if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
        text = before;
        return false;
    }
    return changed;
}

// Liste des budgets : les quatre niveaux et « Personnalisé » (4).
int App::launchBudgetCombo(const claude::OrchestratorSettings& s, int current, float width, bool* open) {
    const bool sub = claude::Orchestrator::resolveSubscription(s, subscriptionBilling());
    const double rem = budgetRemaining(s);
    int picked = -1;
    const std::string shown = current > 3 ? std::string("Personnalisé")
                                          : claude::budgetPresetLabel(claude::kBudgetPresets[current], sub);
    ImGui::SetNextItemWidth(width);
    if (ImGui::BeginCombo("##budget", shown.c_str())) {
        if (open) *open = true;
        for (int i = 0; i < 4; ++i) {
            const auto p = claude::kBudgetPresets[i];
            if (ImGui::Selectable(claude::budgetPresetLabel(p, sub), i == current)) picked = i;
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", claude::budgetPresetSummary(p, sub, rem).c_str());
        }
        if (ImGui::Selectable("Personnalisé", current == 4)) picked = 4;
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Régler vous-même le budget avec les barres.");
        ImGui::EndCombo();
    }
    return picked;
}

int App::budgetIndex(const claude::OrchestratorSettings& s, bool custom) const {
    for (int i = 0; !custom && i < 4; ++i)
        if (claude::budgetPresetMatches(s, claude::kBudgetPresets[i])) return i;
    return 4;
}

double App::budgetRemaining(const claude::OrchestratorSettings& s) const {
    const claude::RateWindow* five = usage_.find("five_hour");
    return five ? std::max(0.0, (s.usagePause > 0 ? s.usagePause : 1.0) - five->current(util::nowUnix())) : -1.0;
}

// Résumé du budget choisi, en une ligne.
std::string App::budgetHint(const claude::OrchestratorSettings& s, bool custom) const {
    const bool sub = claude::Orchestrator::resolveSubscription(s, subscriptionBilling());
    const int i = budgetIndex(s, custom);
    if (i > 3) {
        const claude::RateWindow* five = usage_.find("five_hour");
        return claude::budgetCustomSummary(s, sub, five ? five->current(util::nowUnix()) : -1.0);
    }
    return util::firstLine(claude::budgetPresetSummary(claude::kBudgetPresets[i], sub, budgetRemaining(s)), 200);
}

// Ce que la règle de blocage lit du projet (dont un accès disque) ; l'objectif et l'état restent à remplir.
LaunchCheck App::launchCheckFor(ws::Folder* f) {
    LaunchCheck c;
    c.claudeFound = !claudeExe_.empty();
    c.hasProject = f != nullptr;
    if (orch_ && orch_->running() && orchProjectFolder() && orchProjectFolder() != f)
        c.runningName = orchProjectFolder()->name;
    if (f) {
        std::error_code ec;
        const std::string cwd = f->effectiveCwd();
        c.folderOk = !cwd.empty() && std::filesystem::is_directory(util::pathFromUtf8(cwd), ec);
        c.agents = f->agents().size();
    }
    return c;
}

// Lancement, commun à « Commencer » et « Démarrer ». `budget` : le budget du brouillon.
bool App::launchOrchestration(ws::Folder* f, const std::string& objective, const DelegateDraft& budget,
                              std::string& error) {
    if (!loadOrchestrator(f)) {
        error = "Ce projet n'a pas pu être chargé.";
        return false;
    }
    orch_->settings.objective = objective;
    applyDraftBudget(orch_->settings, budgetChoice_[util::pathToUtf8(f->path)], budget);
    orch_->changed = true;
    if (!orchestratorStart()) {  // le moteur dit pourquoi dans son journal
        error = orch_->log.empty() ? "Le lancement a été refusé." : orch_->log.back().text;
        return false;
    }
    return true;
}

bool App::subscriptionBilling() const {
    if (auth_.known && auth_.loggedIn) return !auth_.apiKey();  // facturation réelle (auth status)
    return !usage_.subscription.empty() || usage_.find("five_hour") != nullptr;
}

void App::openDelegateForm(bool detached, const std::vector<DashWork>& works) {
    std::vector<std::string> projects, wanted;
    for (auto& p : workspace_.projects())
        if (p->name != "Divers") projects.push_back(util::pathToUtf8(p->path));
    // Projet de la ligne choisie (travail, discussion ou demande), sinon celui de l'orchestration affichée.
    std::string sel = dashQueue_.selected();
    if (dashQueue_.has(sel)) sel = sel.substr(0, sel.find('\n'));
    for (auto& w : works)
        if (w.key == sel && !w.project.empty()) wanted.push_back(w.project);
    if (const int i = indexOfConversation(sel); i >= 0)
        if (ws::Folder* f = projectOf(folderOf(*open_[i]))) wanted.push_back(util::pathToUtf8(f->path));
    wanted.push_back(orchProject_);

    delegate_.project = delegateDefault(wanted, projects);
    delegate_.open = delegate_.appearing = true;
    delegate_.detached = detached;
    delegate_.combo = false;
    delegate_.error.clear();
    // Sans projet : la description déjà commencée dans le Designer n'est pas perdue.
    if (projects.empty()) {
        DelegateDraft& d = delegate_.drafts[""];
        if (!d.typed) d.objective = designer_.req.description;
    }
    delegateRefresh();
}

void App::delegateRefresh() {
    delegate_.readAt = now_;
    delegate_.preview = {};
    const DelegateDraft& draft = delegate_.drafts[delegate_.project];
    if (delegate_.project.empty()) {
        delegate_.block = designerBusy()                        ? "Le Designer travaille déjà."
                          : util::trim(draft.objective).empty() ? "Décrivez le travail à préparer."
                                                                : "";
        return;
    }
    ws::Folder* f = workspace_.findFolderByPath(util::pathFromUtf8(delegate_.project));
    LaunchCheck c = launchCheckFor(f);
    if (f) {
        const claude::OrchRun* run = orchRuns_.find(delegate_.project);
        delegate_.preview = delegatePreview(f->path, run ? run->engine.toJson().dump() : std::string());
        c.ownActive = delegate_.preview.state != claude::OrchState::Idle &&
                      delegate_.preview.state != claude::OrchState::Finished;
        c.unreadable = delegate_.preview.unreadable;
        c.objective = delegateObjective(draft, delegate_.preview.settings.objective);
    }
    delegate_.block = launchBlock(c);
}

void App::delegatePrepare() {
    delegateRefresh();
    if (!delegate_.block.empty()) return;
    designer_.req.description = delegate_.drafts[""].objective;
    designer_.step = 0;
    designerDirty_ = true;
    page_ = 3;
    if (delegate_.detached) SDL_RaiseWindow(window_);
    delegate_.drafts.erase("");
    delegate_.open = false;
}

void App::delegateStart() {
    delegateRefresh();
    if (!delegate_.block.empty()) return;
    ws::Folder* f = workspace_.findFolderByPath(util::pathFromUtf8(delegate_.project));
    const DelegateDraft draft = delegate_.drafts[delegate_.project];
    const std::string objective = delegateObjective(draft, delegate_.preview.settings.objective);
    if (!launchOrchestration(f, objective, draft, delegate_.error)) return;
    delegate_.drafts.erase(delegate_.project);
    delegate_.open = false;
    dashReadSaved();
    dashQueue_.select("orch:" + delegate_.project);
    dashFeed_ = false;
}

void App::drawDelegateForm(bool detached) {
    if (!delegate_.open || delegate_.detached != detached) return;
    const auto& pal = ui::palette();
    const float fs = ImGui::GetFontSize();
    if (!ImGui::IsPopupOpen(kPopup)) ImGui::OpenPopup(kPopup);
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(std::min(fs * 38, vp->WorkSize.x - fs * 2), 0));
    ImGui::SetNextWindowSizeConstraints(ImVec2(0, 0), ImVec2(FLT_MAX, vp->WorkSize.y - fs * 2));
    if (!ImGui::BeginPopupModal(kPopup, nullptr,
                                ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoSavedSettings))
        return;
    if (now_ - delegate_.readAt > 1.0) delegateRefresh();
    const bool appearing = delegate_.appearing;
    delegate_.appearing = false;
    // Échap ferme d'abord la liste déroulée, puis le formulaire.
    const bool escape = ImGui::IsKeyPressed(ImGuiKey_Escape, false) && !delegate_.combo;
    delegate_.combo = false;
    const ImGuiIO& io = ImGui::GetIO();
    const bool chord = (io.KeyCtrl || io.KeySuper) &&
                       (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false));
    bool cancel = escape, go = false, settings = false, changed = false;
    const bool noProject = delegate_.project.empty();

    if (noProject) {
        DelegateDraft& draft = delegate_.drafts[""];
        label(fontBold, "Décrivez le travail");
        if (launchObjectiveField("##travail", draft.objective, 0, 4, appearing)) draft.typed = changed = true;
    } else {
        ws::Folder* f = workspace_.findFolderByPath(util::pathFromUtf8(delegate_.project));
        label(fontBold, "Pour quel projet ?");
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ImGui::BeginCombo("##projet", f ? f->name.c_str() : "")) {
            delegate_.combo = true;
            for (auto& p : workspace_.projects()) {
                if (p->name == "Divers") continue;
                const std::string path = util::pathToUtf8(p->path);
                ImGui::PushID(path.c_str());
                if (ImGui::Selectable(p->name.c_str(), path == delegate_.project)) {
                    delegate_.project = path;
                    delegate_.error.clear();
                    changed = true;
                }
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
        if (changed) delegateRefresh();

        const claude::OrchestratorSettings& s = delegate_.preview.settings;
        DelegateDraft& draft = delegate_.drafts[delegate_.project];
        label(fontBold, "Que faut-il obtenir ?");
        std::string text = delegateObjective(draft, s.objective);
        if (launchObjectiveField("##objectif", text, 0, 4, appearing)) {
            draft.objective = text;
            draft.typed = changed = true;
        }

        label(fontBold, "Combien dépenser ?");
        // Tout se passe sur une copie : le projet n'est écrit qu'au lancement.
        claude::OrchestratorSettings shown = draftSettings(s, draft);
        claude::BudgetChoice& kept = budgetChoice_[delegate_.project];
        claude::BudgetChoice choice{draft.preset < 0 && (draft.custom || kept.custom), kept.kept};
        const int picked =
            launchBudgetCombo(shown, budgetIndex(shown, choice.custom), -FLT_MIN, &delegate_.combo);
        if (picked >= 0 && picked < 4) {
            claude::chooseBudgetPreset(shown, choice, claude::kBudgetPresets[picked]);
            draft.preset = picked;
            draft.custom = false;
            draft.budget.reset();
        } else if (picked == 4) {
            claude::chooseCustomBudget(shown, choice);
            draft.preset = -1;
            draft.custom = true;
            draft.budget.reset();
            if (!claude::sameBudget(shown, s)) draft.budget = shown;
        }
        kept.kept = choice.kept;
        const bool custom = budgetIndex(shown, choice.custom) == 4;
        if (const std::string sum = budgetHint(shown, custom); !sum.empty()) {
            ImGui::PushTextWrapPos(0.0f);
            ImGui::TextDisabled("%s", sum.c_str());
            ImGui::PopTextWrapPos();
        }
        if (custom) {
            bool released = false, typing = false;
            if (drawBudgetCustom(shown, nullptr, ImGui::GetContentRegionAvail().x, released, &typing)) {
                draft.preset = -1;
                draft.custom = true;
                draft.budget = shown;
            }
            if (typing) delegate_.combo = true;  // Échap sort d'abord de la saisie
        }

        ImGui::Spacing();
        const size_t team = f ? f->agents().size() : 0;
        const std::string summary =
            std::to_string(team) + (team > 1 ? " équipiers" : " équipier") + ", demandes des agents : " +
            (s.agentApprovals == "ask"   ? "me demander"
             : s.agentApprovals == "all" ? "tout accepter"
                                         : "accepter les modifs");
        if (ui::beginDisclosure("autres", "Autres choix", summary.c_str())) {
            // Le moteur n'a qu'une orchestration en cours : pas de changement de projet pendant ce temps.
            const bool busy = orch_ && orch_->running() && orchProject_ != delegate_.project;
            ImGui::BeginDisabled(busy);
            settings = ui::chip("Tous les réglages", &pal.link);
            ImGui::EndDisabled();
            ui::endDisclosure();
        }
    }

    ImGui::Spacing();
    if (!noProject) ImGui::TextDisabled("Vous pourrez arrêter à tout moment.");
    if (changed) delegateRefresh();
    const bool blocked = !delegate_.block.empty();
    ImGui::BeginDisabled(blocked);
    ui::pushAccentButton();
    go = ImGui::Button(noProject ? "Préparer" : "Commencer");
    ui::popAccentButton();
    ImGui::EndDisabled();
    ImGui::SameLine();
    cancel |= ImGui::Button("Annuler");
    if (blocked) besideOrBelow(delegate_.block, pal.warn);
    else if (!delegate_.error.empty()) besideOrBelow(delegate_.error, pal.warn);

    if (cancel) delegate_.open = false;
    else if ((go || chord) && !blocked) noProject ? delegatePrepare() : delegateStart();
    else if (settings) {
        ws::Folder* f = workspace_.findFolderByPath(util::pathFromUtf8(delegate_.project));
        if ((orch_ && orchProject_ == delegate_.project) || loadOrchestrator(f)) {
            delegate_.open = false;
            orchSettingsTab_ = 1;  // « Objectif et budget » ouvert
            openOrchestratorPage(false);
        }
    }
    if (!delegate_.open) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

}  // namespace app
