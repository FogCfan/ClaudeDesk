// Barre de menus, barre d'état, fenêtres d'aide et journal.
#include <array>
#include <cmath>

#include <SDL3/SDL.h>
#include <imgui.h>
#include <imgui_internal.h>

#include "app/App.h"
#include "claude/Models.h"
#include "ui/Anim.h"
#include "ui/Theme.h"
#include "util/Paths.h"
#include "util/Strings.h"

namespace app {

void App::drawMenuBar() {
    OpenConversation* oc = active();
    claude::ClaudeSession* s = oc ? oc->session.get() : nullptr;
    if (!ImGui::BeginMainMenuBar()) return;
    {
        ImVec2 p = ImGui::GetWindowPos(), sz = ImGui::GetWindowSize();
        menuBarRect_[0] = p.x, menuBarRect_[1] = p.y, menuBarRect_[2] = p.x + sz.x, menuBarRect_[3] = p.y + sz.y;
        // Icône de l'application en tête de la barre (elle déplace la fenêtre, comme le reste de la barre de titre).
        titleDrag_[0][0] = titleDrag_[0][1] = titleDrag_[1][0] = titleDrag_[1][1] = 0;
        if (SDL_Texture* icon = appIconTexture()) {
            float pad = std::round(sz.y * 0.08f), side = sz.y - 2 * pad;
            ImVec2 at(ImGui::GetCursorScreenPos().x, p.y + pad);
            ImGui::GetWindowDrawList()->AddImage((ImTextureID)(intptr_t)icon, at, ImVec2(at.x + side, at.y + side));
            ImGui::SetCursorScreenPos(ImVec2(at.x + side + ImGui::GetStyle().ItemSpacing.x, ImGui::GetCursorScreenPos().y));
            titleDrag_[0][0] = p.x;
            titleDrag_[0][1] = at.x + side;
        }
    }
    if (ImGui::BeginMenu("Fichier")) {
        if (ImGui::MenuItem("Nouvelle conversation", "Ctrl+N")) newConversation(nullptr);
        if (ImGui::MenuItem("Nouveau projet…")) openNewProject_ = true;
        if (ImGui::MenuItem("Concevoir un projet avec le Designer…", "Ctrl+4")) page_ = 3;
        if (ImGui::MenuItem("Reprendre un projet Claude…")) openResume();
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Toutes les discussions d'un projet, leur historique, et une équipe d'agents pour continuer");
        if (ImGui::MenuItem("Importer une seule session…")) {
            showHistory_ = true;
            histProjects_ = claude::listHistoryProjects();
        }
        // Transfert entre machines : projet + fichiers modifiés par les agents + sessions Claude Code (TransferPanel.cpp)
        if (ImGui::BeginMenu("Exporter un projet", !workspace_.projects().empty())) {
            for (auto& p : workspace_.projects())
                if (ImGui::MenuItem(p->name.c_str())) openProjectExport(p.get());
            ImGui::EndMenu();
        }
        if (ImGui::IsItemHovered() && !ImGui::IsPopupOpen("Exporter un projet", ImGuiPopupFlags_AnyPopupId))
            ImGui::SetTooltip("Archive .zip pour continuer le projet sur une autre machine");
        if (ImGui::MenuItem("Importer un projet…")) openProjectImport();
        ImGui::Separator();
        if (ImGui::MenuItem("Tout enregistrer", "Ctrl+S")) {
            saveAll();
            settings_.save(settingsPath_);
        }
        if (ImGui::MenuItem("Exporter la conversation (Markdown)", nullptr, false, oc != nullptr)) exportMarkdown(*oc);
        if (ImGui::MenuItem("Ouvrir le dossier des projets")) util::openInShell(util::pathToUtf8(workspace_.root()));
        ImGui::Separator();
        {
            WorkSummary w = workSummary();
            if (ImGui::BeginMenu("Arrêter les agents", w.any() || w.orchRunning)) {
                drawStopAgentsItems();
                ImGui::EndMenu();
            }
        }
        if (ImGui::MenuItem("Quitter", "Alt+F4")) requestQuit();
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Session", s != nullptr)) {
        bool busy = s->state == claude::SessionState::Busy;
        if (ImGui::MenuItem("Interrompre", "Échap", false, busy)) s->interrupt();
        if (ImGui::MenuItem("Redémarrer la session")) s->restart();
        ImGui::Separator();
        if (ImGui::MenuItem("Compacter le contexte (/compact)")) {
            oc->draft = "/compact";
            sendDraft(*oc);
        }
        if (ImGui::MenuItem("Occupation du contexte (/context)")) {
            oc->draft = "/context";
            sendDraft(*oc);
        }
        if (ImGui::MenuItem("Générer le récap", "Ctrl+Maj+R")) requestRecap(s->localId);
        if (ImGui::MenuItem("Copier la dernière réponse", "Ctrl+Maj+C")) {
            for (auto it = s->entries.rbegin(); it != s->entries.rend(); ++it)
                if (it->kind == claude::EntryKind::Assistant && it->parentToolUseId.empty()) {
                    ImGui::SetClipboardText(it->text.c_str());
                    break;
                }
        }
        if (ImGui::MenuItem("Copier l'identifiant de session", nullptr, false, !s->claudeSessionId.empty()))
            ImGui::SetClipboardText(s->claudeSessionId.c_str());
        if (ImGui::MenuItem("Reprendre dans le terminal", nullptr, false, !s->claudeSessionId.empty())) {
            std::string cmd = "claude --resume " + s->claudeSessionId;
            ImGui::SetClipboardText(cmd.c_str());
            toast("Commande copiée : " + cmd);
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Fermer l'onglet", "Ctrl+W")) closeConversation(active_);
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Configuration")) {
        if (s) {
            if (ImGui::BeginMenu("Modèle")) {
                std::string chosen;
                if (drawModelPickerItems(s, s->config.model, chosen)) s->setModel(chosen);
                ImGui::EndMenu();
            }
            if (ImGui::BeginMenu("Effort")) {
                for (auto& c : claude::effortChoices())
                    if (ImGui::MenuItem(c.label, nullptr, s->config.effort == c.value)) {
                        claude::SessionConfig cfg = s->config;
                        cfg.effort = c.value;
                        s->applyConfig(cfg);
                    }
                ImGui::EndMenu();
            }
            if (ImGui::BeginMenu("Mode de permission")) {
                for (auto& c : claude::permissionModeChoices())
                    if (ImGui::MenuItem(c.label, nullptr, s->config.permissionMode == c.value)) s->setPermissionMode(c.value);
                ImGui::EndMenu();
            }
            ImGui::Separator();
        }
        const char* tabs[] = {"Modèle et effort…", "Mode…", "Outils…", "Instructions…", "Avancé…", "Général…",
                              "Performances et énergie…", "Apparence…"};
        for (int i = 0; i < 8; ++i)
            if (ImGui::MenuItem(tabs[i], i == 0 ? "Ctrl+," : nullptr)) {
                showConfig_ = true;
                configTab_ = i;
                ImGui::SetWindowFocus("Configuration");
            }
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Affichage")) {
        ImGui::MenuItem("Projets", nullptr, &showWorkspace_);
        ImGui::MenuItem("Inspecteur", nullptr, &showInspector_);
        ImGui::MenuItem("Usage", nullptr, &showUsage_);
        ImGui::MenuItem("Configuration", nullptr, &showConfig_);
        if (ImGui::MenuItem("Compte Claude et connexion…")) openLogin();
        ImGui::MenuItem("Journal du CLI", nullptr, &showLog_);
        ImGui::Separator();
        if (ImGui::MenuItem("Cockpit", "Ctrl+1", page_ == 0 && !dash_)) page_ = 0;
        if (ImGui::MenuItem("Tableau de bord des conversations", "Ctrl+2", page_ == 1 || dash_)) {
            if (dash_) SDL_RaiseWindow(dash_->window);
            else page_ = 1;
        }
        if (ImGui::MenuItem("Tableau de bord dans une fenêtre séparée", "Ctrl+Maj+D", dash_ != nullptr)) {
            if (dash_) closeDashboardWindow();
            else openDashboardWindow();
        }
        if (ImGui::MenuItem("Orchestrateur (agents automatiques)", "Ctrl+3", page_ == 2)) page_ = 2;
        if (ImGui::MenuItem("Designer (concevoir un projet et son équipe)", "Ctrl+4", page_ == 3)) page_ = 3;
        if (ImGui::MenuItem("Comptes d'IA, budgets et abonnements", "Ctrl+5", page_ == 4)) page_ = 4;
        ImGui::Separator();
        if (ImGui::BeginMenu("Mode d'énergie")) {
            for (int m : {EnergyAuto, EnergyPerformance, EnergyBalanced, EnergySaver}) {
                if (ImGui::MenuItem(energyModeLabel(m), nullptr, settings_.energyMode == m)) setEnergyMode(m);
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", energyModeSummary(m));
            }
            if (settings_.energyMode == EnergyCustom) ImGui::MenuItem("Personnalisé", nullptr, true, false);
            ImGui::Separator();
            if (ImGui::MenuItem("Réglages détaillés…")) showConfig_ = true, configTab_ = 6;
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("Thème")) {
            const char* themes[] = {"Sombre", "Clair", "Crépuscule"};
            for (int i = 0; i < 3; ++i)
                if (ImGui::MenuItem(themes[i], nullptr, settings_.theme == i)) {
                    settings_.theme = i;
                    applyTheme();
                }
            ImGui::EndMenu();
        }
        if (ImGui::MenuItem("Agrandir le texte", "Ctrl++")) {
            settings_.fontSize = std::min(32.0f, settings_.fontSize + 1);
            ImGui::GetStyle().FontSizeBase = settings_.fontSize;
        }
        if (ImGui::MenuItem("Réduire le texte", "Ctrl+-")) {
            settings_.fontSize = std::max(11.0f, settings_.fontSize - 1);
            ImGui::GetStyle().FontSizeBase = settings_.fontSize;
        }
        ImGui::MenuItem("Afficher la réflexion", nullptr, &settings_.showThinking);
        ImGui::MenuItem("Déplier les outils", nullptr, &settings_.expandTools);
        ImGui::MenuItem("Retour à la ligne dans le code", nullptr, &settings_.wrapCode);
        ImGui::Separator();
        if (ImGui::MenuItem("Réinitialiser la disposition")) {
            resetLayout_ = true;
            showWorkspace_ = showInspector_ = showUsage_ = showConfig_ = true;
        }
        ImGui::MenuItem("Démo ImGui (debug)", nullptr, &showDemo_);
        ImGui::EndMenu();
    }
    bool aideOpen = ImGui::BeginMenu("Aide");
    {
        ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
        aideMenuRect_[0] = a.x, aideMenuRect_[1] = a.y, aideMenuRect_[2] = b.x, aideMenuRect_[3] = b.y;
    }
    if (aideOpen) {
        if (showGuideReminder_) {  // ouvrir le menu Aide répond au rappel
            showGuideReminder_ = false;
            reminderFadeOut_ = now_;
        }
        ImGui::MenuItem("Guide de démarrage", "Maj+F1", &showGuide_);
        if (ImGui::MenuItem("Visite guidée de l'interface")) startTour();
        if (ImGui::MenuItem("Créer / ouvrir le projet exemple")) createExampleProject();
        ImGui::Separator();
        ImGui::MenuItem("Raccourcis clavier", "F1", &showShortcuts_);
        ImGui::MenuItem("Journal du CLI", nullptr, &showLog_);
        ImGui::MenuItem("À propos", nullptr, &showAbout_);
        ImGui::EndMenu();
    }
    drawPageSwitch();
    const float dragFrom = ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x;
    const float controlsW = windowControlsWidth();

    // À droite : choix de la facturation (cockpit, quand une clé API existe) + rappel de l'usage
    // (session de 5 h avec l'abonnement, crédit / dépenses avec la clé API).
    const float lhR = ImGui::GetTextLineHeight();
    const bool showSwitch = page_ == 0 && billingSwitchVisible();
    const float gapR = ImGui::GetFontSize();
    float ringW = 0;
    const claude::RateWindow* fiveW = apiBilling() ? nullptr : usage_.find("five_hour");
    char fiveBuf[32] = "";
    if (apiBilling()) {
        ringW = lhR + ImGui::GetStyle().ItemInnerSpacing.x + ImGui::CalcTextSize(apiMenuText().c_str()).x;
    } else if (fiveW) {
        std::snprintf(fiveBuf, sizeof fiveBuf, "%d %%", (int)(fiveW->current(util::nowUnix()) * 100 + 0.5));
        ringW = lhR + ImGui::GetStyle().ItemInnerSpacing.x + ImGui::CalcTextSize(fiveBuf).x;
    }
    const float rightW = ringW + (showSwitch ? billingSwitchWidth() + (ringW > 0 ? gapR : 0) : 0);
    float dragTo = ImGui::GetWindowPos().x + ImGui::GetWindowWidth() - controlsW;
    if (rightW > 0) {
        const float x = std::max(ImGui::GetCursorPosX() + gapR,
                                 ImGui::GetWindowWidth() - controlsW - rightW - ImGui::GetStyle().WindowPadding.x - 6);
        ImGui::SameLine(x);
        dragTo = ImGui::GetWindowPos().x + x - gapR * 0.5f;
    }
    titleDrag_[1][0] = dragFrom;
    titleDrag_[1][1] = std::max(dragFrom, dragTo);
    if (showSwitch) {
        drawBillingSwitch();
        if (ringW > 0) ImGui::SameLine(0, gapR);
    }
    if (apiBilling()) drawApiMenuRing();
    if (auto* w = fiveW) {
        const double used = w->current(util::nowUnix());
        // Mini anneau + pourcentage, à la manière d'un indicateur de barre d'état (clic : panneau Usage)
        const char* buf = fiveBuf;
        float lh = lhR;
        ImGui::BeginGroup();
        ui::miniRing((float)used, lh * 0.9f, "##mb5h");
        ImGui::SameLine(0, ImGui::GetStyle().ItemInnerSpacing.x);
        ImGui::TextUnformatted(buf);
        ImGui::EndGroup();
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Session de 5 h : %s utilisés%s\nClic : panneau Usage", buf,
                              w->resetsAt > util::nowUnix()
                                  ? (" · repart à 0 dans " + util::humanDuration(w->resetsAt - util::nowUnix())).c_str()
                                  : "");
        if (ImGui::IsItemClicked()) showUsage_ = true;
    }
    if (controlsW > 0) {
        ImVec2 p = ImGui::GetWindowPos(), sz = ImGui::GetWindowSize();
        drawWindowControls(p.x + sz.x, p.y, p.y + sz.y);
    }
    ImGui::EndMainMenuBar();
}

float App::windowControlsWidth() const {
    return customTitleBar_ ? 3 * std::round(46 * dpiScale_) : 0;
}

// Réduire / agrandir-restaurer / fermer, à droite de la barre de menus (barre de titre intégrée, Windows).
void App::drawWindowControls(float barX1, float barY0, float barY1) {
    const float bw = std::round(46 * dpiScale_), h = barY1 - barY0;
    const float s = std::round(5 * dpiScale_);                  // demi-côté des glyphes (10 px à 100 %)
    const float th = std::max(1.0f, std::round(dpiScale_));     // épaisseur des traits
    const bool maxed = SDL_GetWindowFlags(window_) & SDL_WINDOW_MAXIMIZED;
    const char* tips[3] = {"Réduire", maxed ? "Restaurer" : "Agrandir", "Fermer"};
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float x = barX1 - 3 * bw;
    for (int i = 0; i < 3; ++i, x += bw) {
        ImGui::SetCursorScreenPos(ImVec2(x, barY0));
        ImGui::PushID(i);
        const bool clicked = ImGui::InvisibleButton("##fenetre", ImVec2(bw, h));
        ImGui::PopID();
        const bool hov = ImGui::IsItemHovered(), held = ImGui::IsItemActive();
        if (hov) ImGui::SetItemTooltip("%s", tips[i]);
        if (hov || held)
            dl->AddRectFilled(ImVec2(x, barY0), ImVec2(x + bw, barY1),
                              i == 2 ? IM_COL32(232, 17, 35, held ? 190 : 255)
                                     : ImGui::GetColorU32(held ? ImGuiCol_ButtonActive : ImGuiCol_ButtonHovered));
        const ImU32 c = i == 2 && (hov || held) ? IM_COL32_WHITE : ImGui::GetColorU32(ImGuiCol_Text);
        const float cx = std::floor(x + bw * 0.5f) + 0.5f, cy = std::floor(barY0 + h * 0.5f) + 0.5f;
        if (i == 0) {
            dl->AddLine(ImVec2(cx - s, cy), ImVec2(cx + s, cy), c, th);
        } else if (i == 1 && !maxed) {
            dl->AddRect(ImVec2(cx - s, cy - s), ImVec2(cx + s, cy + s), c, 0, 0, th);
        } else if (i == 1) {  // restaurer : deux fenêtres décalées
            const float o = std::round(2 * dpiScale_);
            dl->AddRect(ImVec2(cx - s, cy - s + o), ImVec2(cx + s - o, cy + s), c, 0, 0, th);
            dl->AddPolyline(std::array<ImVec2, 4>{ImVec2(cx - s + o, cy - s + o), ImVec2(cx - s + o, cy - s),
                                                 ImVec2(cx + s, cy - s), ImVec2(cx + s, cy + s - o)}.data(),
                            4, c, 0, th);
            dl->AddLine(ImVec2(cx + s, cy + s - o), ImVec2(cx + s - o, cy + s - o), c, th);
        } else {
            dl->AddLine(ImVec2(cx - s, cy - s), ImVec2(cx + s, cy + s), c, th);
            dl->AddLine(ImVec2(cx - s, cy + s), ImVec2(cx + s, cy - s), c, th);
        }
        if (clicked) {
            if (i == 0) SDL_MinimizeWindow(window_);
            else if (i == 1) maxed ? SDL_RestoreWindow(window_) : SDL_MaximizeWindow(window_);
            else requestQuit();
        }
    }
}

void App::drawStatusBar() {
    const auto& pal = ui::palette();
    float h = ImGui::GetFrameHeight();
    ImGuiWindowFlags flags = ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_MenuBar;
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(8, 2));
    if (ImGui::BeginViewportSideBar("##status", ImGui::GetMainViewport(), ImGuiDir_Down, h, flags)) {
        ImVec2 p = ImGui::GetWindowPos(), sz = ImGui::GetWindowSize();
        statusBarRect_[0] = p.x, statusBarRect_[1] = p.y, statusBarRect_[2] = p.x + sz.x, statusBarRect_[3] = p.y + sz.y;
        if (ImGui::BeginMenuBar()) {
            OpenConversation* oc = active();
            if (oc) {
                auto& s = *oc->session;
                ImVec4 c = s.state == claude::SessionState::Busy ? pal.warn
                           : s.state == claude::SessionState::Idle ? pal.ok
                                                                   : pal.dim;
                ImGui::TextColored(c, "●");
                ImGui::TextUnformatted(claude::stateLabel(s.state));
                if (s.state == claude::SessionState::Busy) {
                    ImGui::TextDisabled("%s", util::humanDuration((int64_t)(now_ - s.turnStartTime)).c_str());
                    if (!s.statusText.empty()) ImGui::TextDisabled("%s", util::truncateUtf8(s.statusText, 50).c_str());
                }
                ImGui::Separator();
                // En clair et en français : « Sonnet 5.5 · effort moyen · mode auto »
                std::string model = claude::modelDisplayName(!s.activeModel.empty() ? s.activeModel : s.config.model);
                ImGui::TextUnformatted(model.c_str());
                for (auto& c : claude::effortChoices())
                    if (!s.config.effort.empty() && c.value == s.config.effort) ImGui::TextDisabled("effort %s", util::toLower(c.label).c_str());
                for (auto& c : claude::permissionModeChoices())
                    if (c.value == s.config.permissionMode) ImGui::TextDisabled("mode %s", util::toLower(c.label).c_str());
                ImGui::Separator();
                if (s.stats.contextWindow > 0)
                    ImGui::TextDisabled("contexte %d %%", (int)(100.0 * s.stats.contextTokens / s.stats.contextWindow));
                ImGui::TextDisabled("%s", util::formatUsd(s.stats.costUsd).c_str());
                if (s.restartPending) ImGui::TextColored(pal.warn, "redémarrage en attente");
            } else {
                ImGui::TextDisabled("Aucune conversation ouverte");
            }
            if (!jobs_.empty()) {
                ImGui::Separator();
                ImGui::TextColored(pal.accent, "%d tâche(s) de fond", (int)jobs_.size());
            }
            // Orchestration en cours : un clic ouvre sa fenêtre ; une question clignote.
            if (orch_ && orch_->state != claude::OrchState::Idle) {
                ImGui::Separator();
                bool question = orch_->state == claude::OrchState::WaitingHuman;
                float blink = question ? 0.55f + 0.45f * (float)std::sin(now_ * 4.0) : 1.0f;
                if (question) ui::anim::markBusy();
                ImVec4 c = question ? pal.warn : orch_->running() ? pal.accent : pal.dim;
                c.w *= blink;
                std::string label = question ? "❓ L'orchestrateur vous pose une question"
                                             : std::string("Orchestrateur : ") + (orch_->brainPaused() ? "en pause jusqu'à la prochaine session" : claude::orchStateLabel(orch_->state)) +
                                                   " · cycle " + std::to_string(orch_->cycle);
                ImGui::PushStyleColor(ImGuiCol_Text, c);
                if (ImGui::Selectable(label.c_str(), false, ImGuiSelectableFlags_None, ImGui::CalcTextSize(label.c_str()))) {
                    page_ = 2;
                }
                ImGui::PopStyleColor();
            }
            if (claudeExe_.empty()) {
                ImGui::Separator();
                ImGui::TextColored(pal.err, "Claude Code introuvable");
            } else {
                drawAuthStatusBadge();
            }
            // Mode d'énergie économe : rappel discret (un clic ouvre les réglages)
            if (energyApplied_ == EnergySaver || energyApplied_ == EnergyBalanced) {
                ImGui::Separator();
                std::string e = std::string(energyApplied_ == EnergySaver ? "Économie d'énergie" : "Énergie : équilibré") +
                                (onBattery_ ? " · sur batterie" : "");
                ImGui::PushStyleColor(ImGuiCol_Text, energyApplied_ == EnergySaver ? pal.ok : pal.dim);
                if (ImGui::Selectable(e.c_str(), false, ImGuiSelectableFlags_None, ImGui::CalcTextSize(e.c_str())))
                    showConfig_ = true, configTab_ = 6;
                ImGui::PopStyleColor();
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Mode d'énergie : %s\nCliquez pour le changer.", energyModeLabel(settings_.energyMode));
            }
            if (settings_.showFps) {
                char buf[96];
                std::snprintf(buf, sizeof buf, "%.0f i/s · %.1f ms · %s", ImGui::GetIO().Framerate,
                              1000.0f / std::max(1.0f, ImGui::GetIO().Framerate), rendererName_.c_str());
                ImGui::SameLine(std::max(ImGui::GetCursorPosX() + 10, ImGui::GetWindowWidth() - ImGui::CalcTextSize(buf).x - 16));
                ImGui::TextDisabled("%s", buf);
            }
            ImGui::EndMenuBar();
        }
    }
    ImGui::End();
    ImGui::PopStyleVar();
}

void App::drawShortcutsWindow() {
    ImGui::SetNextWindowSize(ImVec2(ImGui::GetFontSize() * 30, 0), ImGuiCond_Appearing);
    if (!ImGui::Begin("Raccourcis clavier", &showShortcuts_, ImGuiWindowFlags_NoDocking)) {
        ImGui::End();
        return;
    }
    drawShortcutTables();
    ImGui::End();
}

void App::drawShortcutTables() {
    auto section = [](const char* title, std::initializer_list<std::pair<const char*, const char*>> items) {
        ImGui::SeparatorText(title);
        if (ImGui::BeginTable(title, 2, ImGuiTableFlags_SizingStretchProp)) {
            for (auto& [k, v] : items) {
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                ImGui::TextColored(ui::palette().accent, "%s", k);
                ImGui::TableSetColumnIndex(1);
                ImGui::TextUnformatted(v);
            }
            ImGui::EndTable();
        }
    };
    section("Éditeur", {{"Entrée", "Envoyer (réglable)"},
                        {"Maj+Entrée / Ctrl+Entrée", "Nouvelle ligne"},
                        {"Ctrl+C / X / V", "Copier / couper / coller"},
                        {"Ctrl+Z / Ctrl+Y", "Annuler / rétablir"},
                        {"Ctrl+A", "Tout sélectionner"},
                        {"Ctrl+← / →", "Mot précédent / suivant"},
                        {"Maj+flèches, souris", "Sélectionner"},
                        {"Double-clic", "Sélectionner un mot"},
                        {"Ctrl+Retour arrière", "Effacer le mot"},
                        {"Ctrl+↑ / ↓", "Messages précédents (historique)"},
                        {"/", "Commandes (Tab ou Entrée pour compléter)"},
                        {"Glisser-déposer", "Joindre une image / un fichier"}});
    section("Conversations", {{"Ctrl+N", "Nouvelle conversation"},
                              {"Ctrl+W", "Fermer l'onglet"},
                              {"Ctrl+PgSuiv / PgPréc", "Onglet suivant / précédent"},
                              {"Échap", "Interrompre Claude"},
                              {"Ctrl+F", "Rechercher dans la conversation"},
                              {"Ctrl+L", "Aller à l'éditeur"},
                              {"Ctrl+Maj+C", "Copier la dernière réponse"},
                              {"Ctrl+Maj+R", "Générer le récap"},
                              {"Alt+A / Alt+T / Alt+R", "Autoriser / toujours / refuser"}});
    section("Pages", {{"Ctrl+1", "Cockpit (page principale)"},
                      {"Ctrl+2", "Tableau de bord des conversations"},
                      {"Ctrl+3", "Orchestrateur"},
                      {"Ctrl+4", "Designer"},
                      {"Ctrl+5", "Comptes d'IA, budgets et abonnements"},
                      {"Ctrl+Maj+D", "Tableau de bord dans une fenêtre séparée"}});
    section("Application", {{"Ctrl+S", "Tout enregistrer"},
                            {"Ctrl+,", "Configuration"},
                            {"Ctrl++ / Ctrl+- / Ctrl+0", "Taille du texte"},
                            {"Ctrl+molette", "Taille du texte"},
                            {"F1", "Raccourcis clavier"},
                            {"Maj+F1", "Guide de démarrage"}});
}

void App::drawAboutWindow() {
    if (!ImGui::Begin("À propos", &showAbout_, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoDocking)) {
        ImGui::End();
        return;
    }
    ImGui::PushFont(fontBold, ImGui::GetStyle().FontSizeBase * 1.4f);
    ImGui::TextColored(ui::palette().accent, "ClaudeDesk 0.1");
    ImGui::PopFont();
    ImGui::TextUnformatted("Interface de bureau C++ (SDL3 + Dear ImGui) pour Claude Code.");
    ImGui::TextDisabled("Pilote « claude -p » en stream-json : vos réglages, outils, MCP et CLAUDE.md s'appliquent.");
    ImGui::Separator();
    ImGui::Text("Claude Code : %s", claudeExe_.empty() ? "introuvable" : claudeExe_.c_str());
    if (auto* oc = active(); oc && !oc->session->cliVersion.empty()) ImGui::Text("Version : %s", oc->session->cliVersion.c_str());
    ImGui::Text("Dossier des projets : %s", util::pathToUtf8(workspace_.root()).c_str());
    ImGui::Text("Réglages : %s", settingsPath_.c_str());
    ImGui::Text("Dear ImGui %s", IMGUI_VERSION);
    ImGui::End();
}

void App::drawLogWindow() {
    if (!ImGui::Begin("Journal", &showLog_)) {
        ImGui::End();
        return;
    }
    OpenConversation* oc = active();
    if (!oc) {
        ImGui::TextDisabled("Aucune conversation active.");
        ImGui::End();
        return;
    }
    auto& log = oc->session->stderrLog;
    if (ImGui::SmallButton("Effacer")) log.clear();
    ImGui::SameLine();
    if (ImGui::SmallButton("Copier")) {
        std::string all;
        for (auto& l : log) all += l + "\n";
        ImGui::SetClipboardText(all.c_str());
    }
    ImGui::SameLine();
    ImGui::TextDisabled("Sortie d'erreur du processus Claude Code (%zu lignes)", log.size());
    ImGui::BeginChild("##log", ImVec2(0, 0), ImGuiChildFlags_Borders, ImGuiWindowFlags_HorizontalScrollbar);
    ImGui::PushFont(fontMono, ImGui::GetStyle().FontSizeBase * 0.84f);
    for (auto& l : log) ImGui::TextUnformatted(l.c_str());
    ImGui::PopFont();
    if (ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 5) ImGui::SetScrollHereY(1.0f);
    ImGui::EndChild();
    ImGui::End();
}

}  // namespace app
