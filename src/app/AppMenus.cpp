// Barre de menus, barre d'état, fenêtres d'aide et journal.
#include <array>
#include <cmath>
#include <cstdio>
#include <functional>

#include <SDL3/SDL.h>
#include <imgui.h>
#include <imgui_internal.h>

#include "util/Shortcuts.h"
#include "app/App.h"
#include "claude/Models.h"
#include "ui/NarrowFit.h"
#include "ui/Anim.h"
#include "ui/Theme.h"
#include "util/Paths.h"
#include "util/Strings.h"

namespace app {

namespace {
bool gVersionButtonOnly = false;  // barre de menus trop étroite : le bouton de version seul
float versionButtonWidth(const version::Suivi* v, bool waiting);
}  // namespace

void App::drawMenuBar() {
    OpenConversation* oc = active();
    claude::ClaudeSession* s = oc ? oc->session.get() : nullptr;
    if (!ImGui::BeginMainMenuBar()) return;
    if (step_.on && !step_.away) {  // mode simplifié avec barre de titre intégrée : déplacement et boutons seuls
        const ImVec2 p = ImGui::GetWindowPos(), sz = ImGui::GetWindowSize();
        menuBarRect_[0] = p.x, menuBarRect_[1] = p.y, menuBarRect_[2] = p.x + sz.x, menuBarRect_[3] = p.y + sz.y;
        titleDrag_[0][0] = p.x, titleDrag_[0][1] = p.x + sz.x - windowControlsWidth();
        titleDrag_[1][0] = titleDrag_[1][1] = 0;
        drawWindowControls(p.x + sz.x, p.y, p.y + sz.y);
        ImGui::EndMainMenuBar();
        return;
    }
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
    // Place qui manque (boutons de fenêtre, petite fenêtre) : les quatre menus passent sous « ≡ », les pages restent entières.
    const float spx = ImGui::GetStyle().ItemSpacing.x;
    float need = ImGui::GetCursorPosX() + windowControlsWidth() + ImGui::GetFontSize() * 5;  // espace, jauge, signaux
    for (const char* m : {"Fichier", "Session", "Affichage", "Aide"}) need += ImGui::CalcTextSize(m).x + spx * 2;
    // Largeur réelle des pages à l'image précédente (leurs signaux ● et ⚠ l'élargissent).
    static float pagesW = 0;
    float pagesNeed = 0;
    for (const char* p : {"Cockpit", "Tableau de bord", "Orchestrateur", "Designer", "Comptes"})
        pagesNeed += ImGui::CalcTextSize(p).x + ImGui::GetStyle().FramePadding.x * 2 + spx;
    need += std::max(pagesNeed, pagesW);
    // Nouvelle version : libellé long si la place le permet, sinon le bouton seul.
    const float shortV = versionItemWidth(true), longV = versionItemWidth(false);
    const float gapV = shortV > 0 ? ImGui::GetFontSize() : 0;
    const bool compact = need + shortV + gapV > ImGui::GetWindowWidth();
    float taken = need + gapV;
    if (compact) {
        for (const char* m : {"Fichier", "Session", "Affichage", "Aide"}) taken -= ImGui::CalcTextSize(m).x + spx * 2;
        taken += ImGui::CalcTextSize("≡").x + spx * 2;
    }
    bool shortVersion = taken + longV > ImGui::GetWindowWidth();
    const bool burger = compact && ImGui::BeginMenu("≡###burger");
    if (compact) {
        ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
        aideMenuRect_[0] = a.x, aideMenuRect_[1] = a.y, aideMenuRect_[2] = b.x, aideMenuRect_[3] = b.y;
    }
    if (!compact || burger) {
    if (ImGui::BeginMenu("Fichier")) {
        if (ImGui::MenuItem("Nouvelle conversation", util::shortcutText("Ctrl+N").c_str())) newConversation(nullptr);
        if (ImGui::MenuItem("Nouveau projet…")) openNewProject_ = true;
        if (ImGui::MenuItem("Concevoir un projet avec le Designer…", util::shortcutText("Ctrl+4").c_str())) page_ = 3;
        if (ImGui::MenuItem("Tâches planifiées…")) showSchedule_ = true;
        if (ImGui::MenuItem("Importer…")) openImport();
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Discussions de Claude (application, terminal, claude.ai) ou projet d'un autre ordinateur");
        // Transfert entre machines : projet + fichiers modifiés par les agents + sessions Claude Code (TransferPanel.cpp)
        if (ImGui::BeginMenu("Exporter un projet", !workspace_.projects().empty())) {
            for (auto& p : workspace_.projects())
                if (ImGui::MenuItem(p->name.c_str())) openProjectExport(p.get());
            ImGui::EndMenu();
        }
        if (ImGui::IsItemHovered() && !ImGui::IsPopupOpen("Exporter un projet", ImGuiPopupFlags_AnyPopupId))
            ImGui::SetTooltip("Archive .zip pour continuer le projet sur une autre machine");
        ImGui::Separator();
        if (ImGui::MenuItem("Exporter la conversation (Markdown)", nullptr, false, oc != nullptr)) exportMarkdown(*oc);
        if (ImGui::MenuItem("Réglages…", util::shortcutText("Ctrl+,").c_str())) {
            showConfig_ = true, configTab_ = 0, page_ = 0;
            ImGui::SetWindowFocus("Configuration");
        }
        ImGui::Separator();
        {
            WorkSummary w = workSummary();
            if (ImGui::BeginMenu("Arrêter les agents", w.any() || w.orchRunning)) {
                drawStopAgentsItems();
                ImGui::EndMenu();
            }
        }
        if (ImGui::MenuItem("Quitter", settings_.closeToTray ? "" : util::shortcutText("Alt+F4").c_str())) requestQuit();
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Session", s != nullptr)) {
        bool busy = s->state == claude::SessionState::Busy;
        if (ImGui::MenuItem("Interrompre", "Échap", false, busy)) s->interrupt();
        if (ImGui::MenuItem("Redémarrer la session")) s->restart();
        ImGui::Separator();
        if (ImGui::MenuItem("Résumer le début de la discussion (/compact)")) {
            oc->draft = "/compact";
            sendDraft(*oc);
        }
        if (ImGui::MenuItem("Occupation du contexte (/context)")) {
            oc->draft = "/context";
            sendDraft(*oc);
        }
        if (ImGui::MenuItem("Générer le résumé", util::shortcutText("Ctrl+Maj+R").c_str())) requestRecap(s->localId);
        if (ImGui::MenuItem("Copier la dernière réponse", util::shortcutText("Ctrl+Maj+C").c_str())) {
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
        if (ImGui::MenuItem("Relire les modifications…")) openReview(*oc), page_ = 0;
        if (ImGui::MenuItem("Dupliquer la conversation", nullptr, false, conversationActionBlocked(*oc).empty()))
            duplicateLater_ = s->localId;
        ImGui::Separator();
        if (ImGui::MenuItem("Fermer l'onglet", util::shortcutText("Ctrl+W").c_str())) closeConversation(active_);
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Affichage")) {
        const std::string paletteKeys = util::shortcutText("Ctrl+K");
        if (ImGui::MenuItem("Palette de commandes…", paletteKeys.c_str())) palette_.query.clear(), palette_.request = true;
        if (ImGui::MenuItem("Mode simplifié", nullptr, step_.on)) setSimpleMode(!step_.on);
        ImGui::Separator();
        const bool projects = showWorkspace_ && !projectsCollapsed();
        if (ImGui::MenuItem("Projets", nullptr, projects)) {
            showWorkspace_ = projectsPinned_ = !projects;
            projectsOverlay_ = false;
            page_ = 0;
        }
        ImGui::MenuItem("Inspecteur", nullptr, &showInspector_);
        ImGui::MenuItem("Usage", nullptr, &showUsage_);
        ImGui::MenuItem("Configuration", nullptr, &showConfig_);
        ImGui::Separator();
        if (ImGui::MenuItem("Cockpit", util::shortcutText("Ctrl+1").c_str(), page_ == 0 && !dash_)) page_ = 0;
        if (ImGui::MenuItem("Tableau de bord des conversations", util::shortcutText("Ctrl+2").c_str(), page_ == 1 || dash_)) {
            if (dash_) SDL_RaiseWindow(dash_->window);
            else page_ = 1;
        }
        if (ImGui::MenuItem("Tableau de bord dans une fenêtre séparée", util::shortcutText("Ctrl+Maj+D").c_str(), dash_ != nullptr)) {
            if (dash_) closeDashboardWindow();
            else openDashboardWindow();
        }
        if (ImGui::MenuItem("Orchestrateur (agents automatiques)", util::shortcutText("Ctrl+3").c_str(), page_ == 2)) page_ = 2;
        if (ImGui::MenuItem("Designer (concevoir un projet et son équipe)", util::shortcutText("Ctrl+4").c_str(), page_ == 3)) page_ = 3;
        if (ImGui::MenuItem("Comptes d'IA, budgets et abonnements", util::shortcutText("Ctrl+5").c_str(), page_ == 4)) page_ = 4;
        ImGui::Separator();
        if (ImGui::MenuItem("Réinitialiser la disposition")) {
            resetLayout_ = true;
            showWorkspace_ = true;
            showInspector_ = showUsage_ = showConfig_ = false;
        }
        ImGui::EndMenu();
    }
    bool aideOpen = ImGui::BeginMenu("Aide");
    {
        ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
        if (!compact) aideMenuRect_[0] = a.x, aideMenuRect_[1] = a.y, aideMenuRect_[2] = b.x, aideMenuRect_[3] = b.y;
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
    if (burger) ImGui::EndMenu();
    }
    const float pagesFrom = ImGui::GetCursorPosX();
    drawPageSwitch();
    pagesW = ImGui::GetItemRectMax().x - ImGui::GetWindowPos().x - pagesFrom;
    const float dragFrom = ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x;
    const float controlsW = windowControlsWidth();

    // À droite : choix de la facturation (cockpit, quand une clé API existe) + rappel de l'usage
    // (session de 5 h avec l'abonnement, crédit / dépenses avec la clé API).
    const float lhR = ImGui::GetTextLineHeight();
    bool showSwitch = page_ == 0 && billingSwitchVisible();
    float gapR = ImGui::GetFontSize();
    float ringW = 0;
    const claude::RateWindow* fiveW = apiBilling() ? nullptr : usage_.find("five_hour");
    char fiveBuf[32] = "";
    if (apiBilling()) {
        ringW = lhR + ImGui::GetStyle().ItemInnerSpacing.x + ImGui::CalcTextSize(apiMenuText().c_str()).x;
    } else if (fiveW) {
        std::snprintf(fiveBuf, sizeof fiveBuf, "%d %%", (int)(fiveW->current(util::nowUnix()) * 100 + 0.5));
        ringW = narrow() ? lhR : lhR + ImGui::GetStyle().ItemInnerSpacing.x + ImGui::CalcTextSize(fiveBuf).x;
    }
    // Ce qui ne tient pas cède la place, le moins utile d'abord ; le bouton de version reste entier.
    float versionW = shortVersion ? shortV : longV;
    bool ringText = !narrow(), showRing = true, versionText = true;
    const float room = ImGui::GetWindowWidth() - controlsW - ImGui::GetStyle().WindowPadding.x - 6 -
                       ImGui::GetCursorPosX() - spx;
    auto usageWidth = [&] {
        const float r = showRing ? ringW : 0;
        return r + (showSwitch ? billingSwitchWidth() + (r > 0 ? gapR : 0) : 0);
    };
    auto rightWidth = [&] {
        const float u = usageWidth();
        return u + (versionW > 0 ? versionW + (u > 0 ? gapR : 0) : 0);
    };
    if (rightWidth() > room && versionW > 0 && !shortVersion) shortVersion = true, versionW = shortV;
    if (rightWidth() > room && ringText && fiveW) ringText = false, ringW = lhR;
    if (rightWidth() > room) gapR = spx;
    if (rightWidth() > room) showSwitch = false;  // reste dans Configuration
    if (rightWidth() > room) showRing = false;
    if (rightWidth() > room && versionW > 0) {
        const float button = versionButtonWidth(version_.get(), versionWait_.active);
        if (button > 0) versionText = false, versionW = button;
    }
    const float usageW = usageWidth();
    const float rightW = rightWidth();
    float dragTo = ImGui::GetWindowPos().x + ImGui::GetWindowWidth() - controlsW;
    if (rightW > 0) {
        float x = std::max(ImGui::GetCursorPosX() + spx,
                                 ImGui::GetWindowWidth() - controlsW - rightW - ImGui::GetStyle().WindowPadding.x - 6);
        // Au plus juste : la marge de droite se réduit plutôt que de couper le bouton.
        x = std::min(x, ImGui::GetWindowWidth() - controlsW - rightW - ImGui::GetStyle().WindowPadding.x - 1);
        ImGui::SameLine(x);
        dragTo = ImGui::GetWindowPos().x + x - gapR * 0.5f;
    }
    titleDrag_[1][0] = dragFrom;
    titleDrag_[1][1] = std::max(dragFrom, dragTo);
    if (versionW > 0) {
        gVersionButtonOnly = !versionText;
        drawVersionItem(shortVersion);
        if (usageW > 0) ImGui::SameLine(0, gapR);
    }
    if (showSwitch) {
        drawBillingSwitch();
        if (ringW > 0) ImGui::SameLine(0, gapR);
    }
    if (apiBilling() && showRing) drawApiMenuRing();
    if (auto* w = showRing ? fiveW : nullptr) {
        const double used = w->current(util::nowUnix());
        // Mini anneau + pourcentage, à la manière d'un indicateur de barre d'état (clic : panneau Usage)
        const char* buf = fiveBuf;
        float lh = lhR;
        ImGui::BeginGroup();
        ui::miniRing((float)used, lh * 0.9f, "##mb5h");
        if (ringText) {
            ImGui::SameLine(0, ImGui::GetStyle().ItemInnerSpacing.x);
            ImGui::TextUnformatted(buf);
        }
        ImGui::EndGroup();
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Limite de 5 h : %s utilisés%s\nClic : panneau Usage", buf,
                              w->resetsAt > util::nowUnix()
                                  ? (" · repart à 0 dans " + util::humanDuration(w->resetsAt - util::nowUnix())).c_str()
                                  : "");
        if (ImGui::IsItemClicked()) showUsage_ = true, page_ = 0;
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
            else closeWindow();
        }
    }
}

// --- Nouvelle version de l'application ----------------------------------------------------------
// Un seul élément dans la barre du haut ; rien quand il n'y a rien à dire.
namespace {
struct VersionItem {
    std::string text;              // vide : bouton seul
    const char* button = nullptr;  // nullptr : texte seul
    bool primary = false, warning = false;
};

VersionItem versionItem(const version::Suivi* v, bool waiting, bool shortForm) {
    VersionItem it;
    if (!v) return it;
    const version::Affichage a = v->affichage();
    if (waiting) {
        it.text = shortForm ? "En attente" : "Redémarrage à la fin des agents";
        it.button = "Annuler";
    } else if (a == version::Affichage::Disponible) {
        if (!shortForm) it.text = "Nouvelle version";
        it.button = "Préparer";
    } else if (a == version::Affichage::Preparation) {
        it.text = "Préparation…";
    } else if (a == version::Affichage::Prete) {
        if (!shortForm) it.text = "Nouvelle version prête";
        it.button = "Redémarrer";
        it.primary = true;
    } else if (a == version::Affichage::Echec) {
        it.text = shortForm ? "⚠" : "⚠ " + util::truncateUtf8(v->message(), 48);
        it.button = "Réessayer";
        it.warning = true;
    }
    return it;
}

float versionButtonWidth(const version::Suivi* v, bool waiting) {
    const VersionItem it = versionItem(v, waiting, true);
    return it.button ? ImGui::CalcTextSize(it.button).x + ImGui::GetStyle().FramePadding.x * 2 : 0;
}
}  // namespace

float App::versionItemWidth(bool shortForm) const {
    const VersionItem it = versionItem(version_.get(), versionWait_.active, shortForm);
    float w = it.text.empty() ? 0 : ImGui::CalcTextSize(it.text.c_str()).x;
    if (it.button)
        w += ImGui::CalcTextSize(it.button).x + ImGui::GetStyle().FramePadding.x * 2 +
             (w > 0 ? ImGui::GetStyle().ItemSpacing.x : 0);
    return w;
}

void App::drawVersionItem(bool shortForm) {
    VersionItem it = versionItem(version_.get(), versionWait_.active, shortForm);
    if (gVersionButtonOnly && it.button) it.text.clear();  // le détail reste dans l'infobulle
    const auto& pal = ui::palette();
    ImGui::BeginGroup();
    if (!it.text.empty()) {
        ImGui::TextColored(it.warning ? pal.warn : pal.dim, "%s", it.text.c_str());
        if (it.button) ImGui::SameLine();
    }
    bool clicked = false;
    if (it.button) {
        if (it.primary) {
            ImGui::PushStyleColor(ImGuiCol_Button, pal.accentFill);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, pal.accentFillHover);
            ImGui::PushStyleColor(ImGuiCol_Text, pal.onAccent);
        }
        ImGui::PushID("##version");
        clicked = ImGui::SmallButton(it.button);
        ImGui::PopID();
        if (it.primary) ImGui::PopStyleColor(3);
    }
    ImGui::EndGroup();
    if (ImGui::IsItemHovered()) {
        std::string tip = versionWait_.active ? "Redémarrera quand conversations et agents auront fini."
                          : it.warning         ? version_->message()
                                               : std::string("Nouvelle version de ClaudeDesk");
        if (!version_->nouveautes().empty()) tip += "\n\n" + util::truncateUtf8(version_->nouveautes(), 700);
        ImGui::BeginTooltip();
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 28);
        ImGui::TextUnformatted(tip.c_str());
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
    if (!clicked) return;
    if (versionWait_.active) {
        versionWait_.annuler();
    } else if (version_->affichage() == version::Affichage::Prete) {
        askRestart();
    } else {
        std::string error;
        if (!version_->preparer(now_, &error)) toast("Préparation impossible : " + error);
    }
}

void App::initVersion() {
    // --panel version:<cas> : états inventés (captures). version:redemarrer:<dépôt> : essai de la bascule réelle sur un
    // dépôt jetable (faux lanceur).
    if (optPanel_.rfind("version:", 0) == 0) {
        const std::string what = optPanel_.substr(8);
        if (what.rfind("redemarrer:", 0) == 0) {
            const fs::path repo = util::pathFromUtf8(what.substr(11));
            version_ = std::make_unique<version::Suivi>(repo, repo / "build" / "lanceur" / "application" / "ClaudeDesk",
                                                        false);
            return;
        }
        version::Bascule b{version::Etat::Prete, "exemple", "Nouvelle version prête.", ""};
        if (what == "disponible") b.etat = version::Etat::Rien, b.commit.clear();
        if (what == "preparation") b.etat = version::Etat::Preparation;
        if (what == "echec")
            b.etat = version::Etat::Echec, b.message = "La compilation de la nouvelle version a échoué.";
        version_ = version::Suivi::invente(b, "- barre de budget visible dans l'en-tête\n- plusieurs orchestrations",
                                           "exemple");
        showRestartDialog_ = what == "agents";
        if (what == "attente") versionWait_.demarrer();
        if (what == "reglage") showConfig_ = true, configTab_ = 5;
        return;
    }
#ifdef NDEBUG
    // Version de développement (Debug, données à part) : jamais de proposition.
    if (!optDataDir_.empty()) return;
    const char* base = SDL_GetBasePath();
    if (!base) return;
    const fs::path dir = util::pathFromUtf8(base);
    const fs::path repo = version::trouverDepot(dir);
#ifdef _WIN32
    const char* name = "ClaudeDesk.exe";
#else
    const char* name = "ClaudeDesk";
#endif
    if (!repo.empty()) version_ = std::make_unique<version::Suivi>(repo, dir / name);
#endif
}

void App::tickVersion() {
    if (!version_) return;
    static double measured = -1e9;
    static bool battery = false;
    if (now_ - measured >= 30) {
        measured = now_;
        int secs = 0, pct = 0;
        battery = SDL_GetPowerInfo(&secs, &pct) == SDL_POWERSTATE_ON_BATTERY;
    }
    version_->suivre(now_, settings_.prepareUpdates && !battery);
    if (optPanel_.rfind("version:redemarrer:", 0) == 0) {  // essai : le clic, deux secondes après l'ouverture
        static bool done = false;
        if (!done && now_ > 2 && version_->affichage() == version::Affichage::Prete) done = true, askRestart();
    }
    if (backgroundQuit_) versionWait_.annuler();  // la fenêtre est fermée : plus de redémarrage
    if (versionWait_.active &&
        versionWait_.suivre(now_, workSummary().any(), version_->affichage() == version::Affichage::Prete))
        restartNow(false);
}

void App::askRestart() {
    if (workSummary().any()) showRestartDialog_ = true;
    else restartNow(false);
}

bool App::restartNow(bool interrupt) {
    showRestartDialog_ = false;
    versionWait_.annuler();
    std::string error;
    if (!version_ || !version_->basculer(&error)) {
        toast("Redémarrage impossible : " + error + ". ClaudeDesk reste ouvert.");
        return false;
    }
    // Chemins de fermeture habituels : « Sauvegarder l'état et fermer » si des agents travaillent encore.
    if (interrupt && workSummary().any()) stopAgents(AgentStop::Save, true);
    else requestQuit();
    return true;
}

void App::drawRestartDialog() {
    if (!showRestartDialog_) return;
    const auto& pal = ui::palette();
    const float em = ImGui::GetFontSize();
    const char* title = "Redémarrer ClaudeDesk";
    if (!ImGui::IsPopupOpen(title)) ImGui::OpenPopup(title);
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x * 0.5f, vp->WorkPos.y + vp->WorkSize.y * 0.45f),
                            ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(std::min(em * 30, vp->WorkSize.x - 32), 0));
    bool open = true;
    if (!ImGui::BeginPopupModal(title, &open, ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove)) {
        if (!open) showRestartDialog_ = false;
        return;
    }
    const WorkSummary w = workSummary();
    const bool example = optPanel_ == "version:agents";
    const int tasks = example ? 2 : w.orchTasks, convs = example ? 1 : w.convs;
    const bool brain = !example && w.brainBusy, busy = example || w.any();
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextUnformatted(busy ? "Du travail est en cours." : "Plus rien ne tourne.");
    if (tasks > 0) ImGui::TextColored(pal.dim, "%d %s au travail", tasks, tasks > 1 ? "agents" : "agent");
    if (brain) ImGui::TextColored(pal.dim, "L'orchestrateur réfléchit");
    if (convs > 0) ImGui::TextColored(pal.dim, "%d %s en cours", convs, convs > 1 ? "réponses" : "réponse");
    if (busy) {
        ImGui::Spacing();
        ImGui::TextColored(pal.dim, "« Maintenant » les interrompt : le travail est gardé et reprend au redémarrage.");
    }
    ImGui::PopTextWrapPos();
    ImGui::Spacing();
    auto primary = [&](const char* label) {
        ImGui::PushStyleColor(ImGuiCol_Button, pal.accentFill);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, pal.accentFillHover);
        ImGui::PushStyleColor(ImGuiCol_Text, pal.onAccent);
        const bool r = ImGui::Button(label);
        ImGui::PopStyleColor(3);
        return r;
    };
    bool wait = false, now = false;
    if (busy) {
        wait = primary("Quand ils auront fini");
        ui::sameLineIfFits(ui::buttonWidth("Maintenant"));
        now = ImGui::Button("Maintenant");
    } else {
        now = primary("Redémarrer");
    }
    ui::sameLineIfFits(ui::buttonWidth("Annuler"));
    const bool cancel = ImGui::Button("Annuler") || ImGui::IsKeyPressed(ImGuiKey_Escape);
    if (wait || now || cancel || !open) {
        showRestartDialog_ = false;
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
    if (wait) versionWait_.demarrer();
    if (now) restartNow(true);
}

void App::drawUpdateSetting() {
    if (!version_) return;  // pas de dépôt : la fonction n'existe pas
    ui::fitSeparator("Nouvelles versions de ClaudeDesk");
    ui::checkboxWrapped("Préparer les nouvelles versions en arrière-plan", &settings_.prepareUpdates,
                        "Compilation en priorité basse, jamais sur batterie. Le redémarrage attend toujours votre clic.");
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
            // Les éléments sont préparés puis dessinés : quand la place manque, le moins utile (`drop` le plus grand)
            // disparaît d'abord. « Non connecté » et l'orchestration (drop 0) restent, raccourcis s'il le faut.
            struct Item {
                int group, drop;
                float w;
                std::function<void()> draw;
                bool shown = true;
            };
            std::vector<Item> items;
            auto width = [](const std::string& t) { return ImGui::CalcTextSize(t.c_str()).x; };
            auto text = [&](int group, int drop, const std::string& t, ImVec4 col) {
                items.push_back({group, drop, width(t), [t, col] { ImGui::TextColored(col, "%s", t.c_str()); }});
            };
            const ImVec4 fg = ImGui::GetStyleColorVec4(ImGuiCol_Text);
            const ImVec4 grey = ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled);
            OpenConversation* oc = active();
            if (oc) {
                auto& s = *oc->session;
                ImVec4 c = s.state == claude::SessionState::Busy ? pal.warn
                           : s.state == claude::SessionState::Idle ? pal.ok
                                                                   : pal.dim;
                text(0, 20, "●", c);
                text(0, 20, claude::stateLabel(s.state), fg);
                if (s.state == claude::SessionState::Busy) {
                    text(0, 70, util::humanDuration((int64_t)(now_ - s.turnStartTime)), grey);
                    if (!s.statusText.empty()) text(0, 80, util::truncateUtf8(s.statusText, 50), grey);
                }
                // En clair et en français : « Sonnet 5.5 · effort moyen · mode auto »
                text(1, 40, claude::modelDisplayName(!s.activeModel.empty() ? s.activeModel : s.config.model), fg);
                for (auto& c : claude::effortChoices())
                    if (!s.config.effort.empty() && c.value == s.config.effort)
                        text(1, 55, "réflexion " + util::toLower(c.label), grey);
                for (auto& c : claude::permissionModeChoices())
                    if (c.value == s.config.permissionMode) text(1, 60, "mode " + util::toLower(c.label), grey);
                if (s.stats.contextWindow > 0)
                    text(2, 50,
                         "contexte " + std::to_string((int)(100.0 * s.stats.contextTokens / s.stats.contextWindow)) + " %",
                         grey);
                text(2, 65, util::formatUsd(s.stats.costUsd), grey);
                if (s.restartPending) text(2, 30, "redémarrage en attente", pal.warn);
            } else {
                text(0, 20, "Aucune conversation ouverte", grey);
            }
            if (!jobs_.empty()) text(3, 45, std::to_string(jobs_.size()) + " tâche(s) de fond", pal.accent);
            // Orchestration en cours : un clic ouvre sa fenêtre ; une question clignote. À plusieurs actives, leur
            // nombre seulement.
            const auto& runs = orchList();
            const int active = activeOrchestrations(runs);
            const OrchSummary* s = nullptr;  // celle qui pose une question, sinon celle de la page
            for (auto& it : runs)
                if (active > 1 ? it.questions > 0 : it.shown) {
                    s = &it;
                    break;
                }
            const claude::Orchestrator* e = s ? orchEngine(s->id) : nullptr;
            int orchItem = -1;
            std::string orchLabel, orchShort;
            if (active > 1 || (e && e->state != claude::OrchState::Idle)) {
                const bool question = e && e->state == claude::OrchState::WaitingHuman;
                float blink = question ? 0.55f + 0.45f * (float)std::sin(now_ * 4.0) : 1.0f;
                if (question) ui::anim::markBusy();
                ImVec4 c = question ? pal.warn : active > 1 || e->running() ? pal.accent : pal.dim;
                c.w *= blink;
                if (active > 1) {
                    orchLabel = (question ? "❓ " : "") + std::to_string(active) + " orchestrations actives";
                    orchShort = orchLabel;
                } else if (question) {
                    orchLabel = "❓ L'orchestrateur vous pose une question";
                    orchShort = "❓ Question pour vous";
                } else {
                    const std::string bg = app::onlyJobsStatus(*e, util::nowUnix());
                    orchShort = e->brainPaused() ? "en pause jusqu'à la réinitialisation"
                                : !bg.empty()    ? bg
                                : e->awaitsAccess() ? "Attend votre accord de lecture"
                                : *e->publishWaitLabel() ? e->publishWaitLabel()
                                                 : claude::orchStateLabel(e->state);
                    orchLabel = "Orchestrateur : " + orchShort + " · étape " + std::to_string(e->cycle);
                }
                orchItem = (int)items.size();
                items.push_back({4, 0, width(orchLabel), [this, &orchLabel, c, question, s, active] {
                    ImGui::PushStyleColor(ImGuiCol_Text, c);
                    if (ImGui::Selectable(orchLabel.c_str(), false, ImGuiSelectableFlags_None,
                                          ImGui::CalcTextSize(orchLabel.c_str()))) {
                        if (s && question) orchShow(s->id, false);
                        else page_ = 2;
                    }
                    ImGui::PopStyleColor();
                    if (active > 1 && question && ImGui::IsItemHovered())
                        ImGui::SetTooltip("%s vous pose une question", s->name.c_str());
                }});
            }
            // Connexion : le badge est dessiné par drawAuthStatusBadge, sa largeur est prévue ici.
            int authItem = -1;
            bool authShort = false, disconnected = false;
            if (claudeExe_.empty()) {
                text(5, 0, "Claude Code introuvable", pal.err);
            } else {
                const int64_t now = util::nowUnix();
                std::string badge;
                if (loginStartedAt_ >= 0) {
                    badge = "Connexion à Claude en cours…";
                } else if (authProblem_ || (auth_.known && !auth_.usable(now))) {
                    badge = "⚠ Non connecté à Claude — cliquez pour vous connecter";
                    disconnected = true;
                } else if (auth_.usable(now) && auth_.expiresAt > 0) {
                    if (auth_.expiresAt - now < 3 * 86400)  // même seuil que LoginPanel
                        badge = "Connexion Claude : expire dans " + util::humanDuration(auth_.expiresAt - now);
                }
                if (!badge.empty()) {
                    authItem = (int)items.size();
                    items.push_back({5, 0, width(badge), [this, &authShort, &pal] {
                        if (!authShort) {
                            drawAuthStatusBadge();
                            return;
                        }
                        ImGui::PushStyleColor(ImGuiCol_Text, pal.err);
                        if (ImGui::Selectable("⚠ Non connecté", false, ImGuiSelectableFlags_None,
                                              ImGui::CalcTextSize("⚠ Non connecté")))
                            openLogin();
                        ImGui::PopStyleColor();
                        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Ouvre la fenêtre « Connexion à Claude »");
                    }});
                }
            }
            // Mode d'énergie économe : rappel discret (un clic ouvre les réglages)
            if (energyApplied_ == EnergySaver || energyApplied_ == EnergyBalanced) {
                std::string label = std::string(energyApplied_ == EnergySaver ? "Économie d'énergie" : "Énergie : équilibré") +
                                    (onBattery_ ? " · sur batterie" : "");
                const ImVec4 col = energyApplied_ == EnergySaver ? pal.ok : pal.dim;
                items.push_back({6, 90, width(label), [this, label, col] {
                    ImGui::PushStyleColor(ImGuiCol_Text, col);
                    if (ImGui::Selectable(label.c_str(), false, ImGuiSelectableFlags_None,
                                          ImGui::CalcTextSize(label.c_str())))
                        showConfig_ = true, configTab_ = 6;
                    ImGui::PopStyleColor();
                    if (ImGui::IsItemHovered())
                        ImGui::SetTooltip("Mode d'énergie : %s\nCliquez pour le changer.", energyModeLabel(settings_.energyMode));
                }});
            }

            const float spacing = ImGui::GetStyle().ItemSpacing.x;
            const float room = ImGui::GetWindowWidth() - ImGui::GetCursorPosX() - ImGui::GetStyle().WindowPadding.x;
            auto total = [&] {
                float w = 0;
                int group = -1;
                for (const Item& i : items) {
                    if (!i.shown) continue;
                    if (group >= 0) w += spacing + (i.group != group ? 1 + spacing : 0);  // trait entre les groupes
                    group = i.group;
                    w += i.w;
                }
                return w;
            };
            while (total() > room) {
                Item* worst = nullptr;
                for (Item& i : items)
                    if (i.shown && i.drop > 0 && (!worst || i.drop >= worst->drop)) worst = &i;
                if (!worst) break;
                worst->shown = false;
            }
            if (total() > room && orchItem >= 0) {
                orchLabel = orchShort;
                items[orchItem].w = width(orchLabel);
            }
            if (total() > room && authItem >= 0 && disconnected) {
                authShort = true;
                items[authItem].w = width("⚠ Non connecté");
            }
            if (total() > room && orchItem >= 0) {
                orchLabel = ui::fitText(orchLabel, items[orchItem].w - (total() - room));
                items[orchItem].w = width(orchLabel);
            }
            int group = -1;
            for (int i = 0; i < (int)items.size(); ++i) {
                if (!items[i].shown) continue;
                // drawAuthStatusBadge trace lui-même son trait
                if (group >= 0 && items[i].group != group && !(i == authItem && !authShort)) ImGui::Separator();
                group = items[i].group;
                items[i].draw();
            }
            if (settings_.showFps) {
                char buf[96];
                std::snprintf(buf, sizeof buf, "%.0f i/s · %.1f ms · %s", ImGui::GetIO().Framerate,
                              1000.0f / std::max(1.0f, ImGui::GetIO().Framerate), rendererName_.c_str());
                const float x = ImGui::GetWindowWidth() - ImGui::CalcTextSize(buf).x - 16;
                if (x >= ImGui::GetCursorPosX() + 10) {
                    ImGui::SameLine(x);
                    ImGui::TextDisabled("%s", buf);
                }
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
        // Trop étroit pour les deux colonnes sur une ligne : largeurs partagées et texte à la ligne.
        float keys = 0, texts = 0;
        for (auto& [k, v] : items) {
            keys = std::max(keys, ImGui::CalcTextSize(util::shortcutText(k).c_str()).x);
            texts = std::max(texts, ImGui::CalcTextSize(v).x);
        }
        const bool narrow = ImGui::GetContentRegionAvail().x < keys + texts + ImGui::GetStyle().CellPadding.x * 4;
        if (ImGui::BeginTable(title, 2, narrow ? ImGuiTableFlags_SizingStretchSame : ImGuiTableFlags_SizingStretchProp)) {
            for (auto& [k, v] : items) {
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                if (narrow) ImGui::PushTextWrapPos(0.0f);
                ImGui::TextColored(ui::palette().accent, "%s", util::shortcutText(k).c_str());
                if (narrow) ImGui::PopTextWrapPos();
                ImGui::TableSetColumnIndex(1);
                if (narrow) ImGui::PushTextWrapPos(0.0f);
                ImGui::TextUnformatted(v);
                if (narrow) ImGui::PopTextWrapPos();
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
                              {"Ctrl+Maj+M", "Dicter dans le champ actif"},
                              {"Ctrl+Maj+C", "Copier la dernière réponse"},
                              {"Ctrl+Maj+R", "Générer le résumé"},
                              {"Alt+A / Alt+T / Alt+R", "Autoriser / toujours / refuser"}});
    section("Pages", {{"Ctrl+1", "Cockpit (page principale)"},
                      {"Ctrl+2", "Tableau de bord des conversations"},
                      {"Ctrl+3", "Orchestrateur"},
                      {"Ctrl+4", "Designer"},
                      {"Ctrl+5", "Comptes d'IA, budgets et abonnements"},
                      {"Ctrl+Maj+D", "Tableau de bord dans une fenêtre séparée"}});
    section("Application", {
                            {"Ctrl+K", "Palette de commandes (tout chercher)"},
                            {"Ctrl+S", "Tout enregistrer"},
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
    {
        ui::SelScope sel("##logsel");  // un glisser prend plusieurs lignes
        for (auto& l : log) ui::plainText(l, nullptr, false);
    }
    ImGui::PopFont();
    if (ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 5) ImGui::SetScrollHereY(1.0f);
    ImGui::EndChild();
    ImGui::End();
}

}  // namespace app
