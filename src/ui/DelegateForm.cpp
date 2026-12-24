// Formulaire « Déléguer » du tableau de bord : projet, résultat voulu, budget, puis le lancement de la page
// Orchestrateur. Rien n'est écrit dans le projet avant « Démarrer » (règles : app/DashModel).
#include <algorithm>
#include <cfloat>

#include <SDL3/SDL.h>

#include <imgui.h>
#include <imgui_internal.h>  // InputTextEx : champ multiligne avec exemple grisé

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
    ui::plainText(text, color);
    ImGui::PopTextWrapPos();
}

int growString(ImGuiInputTextCallbackData* data) {
    if (data->EventFlag == ImGuiInputTextFlags_CallbackResize) {
        auto* s = static_cast<std::string*>(data->UserData);
        s->resize((size_t)data->BufTextLen);
        data->Buf = s->data();
    }
    return 0;
}

}  // namespace

// Champ du résultat voulu : Échap sort du champ (ou ferme le formulaire) sans annuler la saisie, qu'ImGui
// remettrait sinon dans son état d'avant.
bool App::launchObjectiveField(const char* id, std::string& text, float width, int lines, bool focus,
                              const char* hint) {
    const std::string before = text;
    const bool changed = ui::withMic(id, width, [&](float w) {
        if (focus) ImGui::SetKeyboardFocusHere();
        return ImGui::InputTextEx(id, hint, text.data(), (int)text.capacity() + 1,
                                  ImVec2(w, ImGui::GetTextLineHeight() * lines),
                                  static_cast<ImGuiInputTextFlags>(ImGuiInputTextFlags_Multiline) | ImGuiInputTextFlags_WordWrap |
                                      ImGuiInputTextFlags_CallbackResize,
                                  growString, &text);
    });
    if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
        text = before;
        return false;
    }
    return changed;
}

App::ObjectiveEdit App::drawObjectiveEditor(const char* id, ObjectiveView& v, claude::ProjectKind kind, LastRun last,
                                            float width, int lines, bool focus) {
    const auto& pal = ui::palette();
    ObjectiveEdit edit = ObjectiveEdit::None;
    ImGui::PushID(id);
    static const char* const kModes[] = {"Écrire un objectif", "Me proposer des améliorations"};
    int mode = v.suggest ? 1 : 0;
    if (ui::segmented("mode", &mode, kModes, 2)) {
        v.suggest = mode == 1;
        edit = ObjectiveEdit::Mode;
    }
    const std::string hint = v.suggest              ? "Sur quoi ? Laissez vide pour tout le projet"
                             : last == LastRun::None ? "Exemple : " + exampleObjective(kind)
                                                     : std::string();
    // Un identifiant par mode : la saisie en cours d'un champ ne passe pas dans l'autre.
    if (edit == ObjectiveEdit::None &&
        launchObjectiveField(v.suggest ? "##precision" : "##objectif", v.text, width, v.suggest ? 2 : lines, focus,
                             hint.empty() ? nullptr : hint.c_str()))
        edit = ObjectiveEdit::Text;
    if (v.fromLast) {
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled(v.suggest ? "Précision du dernier lancement" : "Objectif du dernier lancement");
        ui::sameLineIfFits(ui::buttonWidth("Effacer"));
        if (ui::chip("Effacer", &pal.link)) {
            v.text.clear();
            ImGui::ClearActiveID();
            edit = ObjectiveEdit::Text;
        }
    } else if (!v.previous.empty()) {
        if (ui::chip(v.suggest ? "Reprendre la précision précédente" : "Reprendre l'objectif précédent", &pal.link)) {
            v.text = v.previous;
            edit = ObjectiveEdit::Text;
        }
        if (ImGui::IsItemHovered()) {
            ImGui::BeginTooltip();
            ImGui::PushTextWrapPos(ImGui::GetFontSize() * 30);
            ImGui::TextUnformatted(util::truncateUtf8(v.previous, 600).c_str());
            ImGui::PopTextWrapPos();
            ImGui::EndTooltip();
        }
    }
    ImGui::PopID();
    return edit;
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
    if (f) {
        std::error_code ec;
        const std::string cwd = f->effectiveCwd();
        c.folderOk = !cwd.empty() && std::filesystem::is_directory(util::pathFromUtf8(cwd), ec);
        c.agents = f->agents().size();
    }
    return c;
}

// Lancement, commun au formulaire et au champ du tableau de bord. `budget` : le budget du brouillon.
bool App::launchOrchestration(ws::Folder* f, const std::string& objective, const DelegateDraft& budget,
                              std::string& error) {
    if (!f) {
        error = "Choisissez un projet.";
        return false;
    }
    const OrchVerdict v = orchLaunch(util::pathToUtf8(f->path), objective, &budget);
    if (!v.ok) error = v.reason;
    return v.ok;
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
    std::string sel = feed_.open.empty() ? dashQueue_.selected() : feed_.open;
    if (dashQueue_.has(sel)) sel = sel.substr(0, sel.find('\n'));
    for (auto& w : works)
        if (w.key == sel && !w.project.empty()) wanted.push_back(w.project);
    if (const int i = indexOfConversation(sel); i >= 0)
        if (ws::Folder* f = projectOf(folderOf(*open_[i]))) wanted.push_back(util::pathToUtf8(f->path));
    wanted.push_back(orchProject_);

    delegate_.project = delegateDefault(wanted, projects);
    delegate_.open = delegate_.appearing = true;
    delegate_.detached = detached;
    delegate_.combo = delegate_.fromField = false;
    delegate_.error.clear();
    // Sans projet : la description déjà commencée dans le Designer n'est pas perdue.
    if (projects.empty()) {
        DelegateDraft& d = delegate_.drafts[""];
        if (!d.typed) d.objective = designer_.req.description;
    }
    delegateRefresh();
}

void App::closeDelegateForm() {
    delegate_.open = false;
    if (!delegate_.fromField) return;
    feed_.draft = takeFromForm(delegate_.drafts[delegate_.project]);
    ws::Folder* shown = feedProject();  // `feed_.project` filtre aussi la liste : changé seulement s'il le faut
    if (!shown || util::pathToUtf8(shown->path) != delegate_.project) feed_.project = delegate_.project;
    feed_.seen.clear();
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
    delegate_.block = delegateBlockFor(delegate_.project, draft, delegate_.preview);
}

std::string App::delegateBlockFor(const std::string& project, const DelegateDraft& draft, DelegatePreview& preview) {
    ws::Folder* f = workspace_.findFolderByPath(util::pathFromUtf8(project));
    LaunchCheck c = launchCheckFor(f);
    if (f) {
        const claude::Orchestrator* live = orchEngine(project);
        preview = delegatePreview(f->path, live ? live->toJson().dump() : std::string());
        c.ownActive = preview.state != claude::OrchState::Idle && preview.state != claude::OrchState::Finished;
        c.unreadable = preview.unreadable;
        const ObjectiveView view = objectiveView(preview.settings, draft, preview.last);
        c.objective = view.text;
        c.suggest = view.suggest;
    }
    return delegateBlock(c, orchCanLaunch(project, c.suggest ? "-" : c.objective));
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
    DelegateDraft draft = delegate_.drafts[delegate_.project];
    const ObjectiveView view = objectiveView(delegate_.preview.settings, draft, delegate_.preview.last);
    draft.suggest = view.suggest;
    if (!launchOrchestration(f, view.text, draft, delegate_.error)) return;
    delegate_.drafts.erase(delegate_.project);
    delegate_.open = false;
    dashReadSaved();
    if (delegate_.fromField) feed_.mode = feed_.filter = 0;
    feed_.open = "orch:" + delegate_.project;
    dashFeed_ = false;
}

// Budget du brouillon du projet choisi (`delegate_.project`) : niveau, résumé et barres « Personnalisé ».
void App::drawDelegateBudget() {
    const claude::OrchestratorSettings& s = delegate_.preview.settings;
    DelegateDraft& draft = delegate_.drafts[delegate_.project];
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
                    if (delegate_.fromField)  // comme au champ : la saisie suit le projet choisi
                        handToForm(delegate_.drafts[path], takeFromForm(delegate_.drafts[delegate_.project]));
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
        const LastRun last = delegate_.preview.last;
        label(fontBold, last == LastRun::Finished ? "Que faut-il obtenir ensuite ?" : "Que faut-il obtenir ?");
        ImGui::SameLine();
        ui::helpMarker(kObjectiveHelp);
        ObjectiveView view = objectiveView(s, draft, last);
        const auto kind = claude::projectKindFromId(f ? f->projectKind : s.projectKind);
        const ObjectiveEdit edit = drawObjectiveEditor("##delegue", view, kind, last, 0, 4, appearing);
        if (edit == ObjectiveEdit::Mode) {
            draft.suggest = view.suggest;
            changed = true;
        } else if (edit == ObjectiveEdit::Text) {
            if (view.suggest) draft.focus = view.text;
            else {
                draft.objective = view.text;
                draft.typed = true;
            }
            changed = true;
        }

        label(fontBold, "Combien dépenser ?");
        drawDelegateBudget();

        ImGui::Spacing();
        const size_t team = f ? f->agents().size() : 0;
        const std::string summary =
            std::to_string(team) + (team > 1 ? " équipiers" : " équipier") + ", demandes des agents : " +
            (s.agentApprovals == "ask"   ? "me demander"
             : s.agentApprovals == "all" ? "tout accepter"
                                         : "accepter les modifs");
        if (ui::beginDisclosure("autres", "Autres choix", summary.c_str())) {
            settings = ui::chip("Tous les réglages", &pal.link);
            ui::endDisclosure();
        }
    }

    const bool proposing =
        !noProject && objectiveView(delegate_.preview.settings, delegate_.drafts[delegate_.project], delegate_.preview.last).suggest;
    ImGui::Spacing();
    if (!noProject) ImGui::TextDisabled("Vous pourrez arrêter à tout moment.");
    if (changed) delegateRefresh();
    const bool blocked = !delegate_.block.empty();
    ImGui::BeginDisabled(blocked);
    ui::pushAccentButton();
    go = ImGui::Button(noProject ? "Préparer" : proposing ? "Proposer" : "Démarrer");
    ui::popAccentButton();
    ImGui::EndDisabled();
    ImGui::SameLine();
    cancel |= ImGui::Button("Annuler");
    if (blocked) besideOrBelow(delegate_.block, pal.warn);
    else if (!delegate_.error.empty()) besideOrBelow(delegate_.error, pal.warn);

    if (cancel) closeDelegateForm();
    else if ((go || chord) && !blocked) noProject ? delegatePrepare() : delegateStart();
    else if (settings) {
        if (orchLoad(delegate_.project)) {
            closeDelegateForm();
            orchSettingsTab_ = 1;  // « Objectif et budget » ouvert
            openOrchestratorPage(false);
        }
    }
    if (!delegate_.open) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

}  // namespace app
