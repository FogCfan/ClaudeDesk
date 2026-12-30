// Zone centrale : onglets de conversations, fil des messages, outils.
#include <algorithm>
#include <cmath>

#include <imgui.h>
#include <imgui_internal.h>
#include <imgui_stdlib.h>

#include "util/Shortcuts.h"
#include "app/App.h"
#include "ui/Dictation.h"
#include "ui/Anim.h"
#include "ui/Icons.h"
#include "ui/Theme.h"
#include "util/Paths.h"
#include "util/Strings.h"

namespace app {

using claude::Entry;
using claude::EntryKind;
using json = nlohmann::json;

namespace {

// Réduit temporairement la zone de contenu à droite (marge interne des cartes).
struct RightMargin {
    ImGuiWindow* w;
    float savedWork, savedContent;
    explicit RightMargin(float m) : w(ImGui::GetCurrentWindow()) {
        savedWork = w->WorkRect.Max.x;
        savedContent = w->ContentRegionRect.Max.x;
        w->WorkRect.Max.x -= m;
        w->ContentRegionRect.Max.x -= m;
    }
    ~RightMargin() {
        w->WorkRect.Max.x = savedWork;
        w->ContentRegionRect.Max.x = savedContent;
    }
};

// Carte avec fond arrondi dessiné derrière le contenu.
struct Card {
    ImDrawListSplitter splitter;
    ImDrawList* dl;
    ImVec2 start;
    float width;
    ImVec4 color;
    float pad;
    bool accentBar;
    ImVec4 barColor;
    Card(float w, const ImVec4& c, bool bar = false, ImVec4 barCol = ImVec4(0, 0, 0, 0))
        : dl(ImGui::GetWindowDrawList()), width(w), color(c), accentBar(bar), barColor(barCol) {
        pad = ImGui::GetStyle().FramePadding.x + 2;
        splitter.Split(dl, 2);
        splitter.SetCurrentChannel(dl, 1);
        start = ImGui::GetCursorScreenPos();
        ImGui::BeginGroup();
        ImGui::Dummy(ImVec2(0, pad * 0.5f));
        ImGui::Indent(pad);
    }
    void end() {
        ImGui::Unindent(pad);
        ImGui::Dummy(ImVec2(0, pad * 0.3f));
        ImGui::EndGroup();
        ImVec2 endP(start.x + width, ImGui::GetItemRectMax().y);
        splitter.SetCurrentChannel(dl, 0);
        dl->AddRectFilled(start, endP, ui::col(color), 8.0f);
        if (accentBar)
            dl->AddRectFilled(start, ImVec2(start.x + 4, endP.y), ui::col(barColor.w > 0 ? barColor : ui::palette().accent), 8.0f,
                              ImDrawFlags_RoundCornersLeft);
        splitter.Merge(dl);
    }
};

// Raccourcit un chemin par la gauche pour tenir dans `maxW` pixels.
std::string ellipsizeLeft(const std::string& text, float maxW) {
    if (maxW <= 20) return "…";
    if (ImGui::CalcTextSize(text.c_str()).x <= maxW) return text;
    size_t start = 0;
    while (start < text.size()) {
        ++start;
        while (start < text.size() && ((unsigned char)text[start] & 0xC0) == 0x80) ++start;
        std::string t = "…" + text.substr(start);
        if (ImGui::CalcTextSize(t.c_str()).x <= maxW) return t;
    }
    return "…";
}

std::string clockTime(int64_t t) {
    if (!t) return {};
    std::string iso = util::isoFromUnix(t);
    return iso.size() >= 16 ? iso.substr(11, 5) : iso;
}

// Affiche un texte monospace limité à `maxLines` lignes.
void monoText(ImFont* mono, const std::string& text, int maxLines, bool* showAll, const ImVec4* color = nullptr) {
    ImGui::PushFont(mono, ImGui::GetStyle().FontSizeBase * 0.84f);
    if (color) ImGui::PushStyleColor(ImGuiCol_Text, *color);
    size_t cut = std::string::npos;
    int lines = 0;
    if (!showAll || !*showAll) {
        for (size_t i = 0; i < text.size(); ++i)
            if (text[i] == '\n' && ++lines >= maxLines) {
                cut = i;
                break;
            }
    }
    ui::selTextWrapped(std::string_view(text).substr(0, cut), ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x);
    if (color) ImGui::PopStyleColor();
    ImGui::PopFont();
    if (cut != std::string::npos && showAll) {
        size_t total = std::count(text.begin(), text.end(), '\n') + 1;
        if (ImGui::SmallButton(("Tout afficher (" + std::to_string(total) + " lignes)").c_str())) *showAll = true;
    }
}

void diffView(ImFont* mono, const std::string& oldS, const std::string& newS) {
    const auto& pal = ui::palette();
    ImGui::PushFont(mono, ImGui::GetStyle().FontSizeBase * 0.84f);
    ImGui::PushTextWrapPos(0.0f);
    int n = 0;
    for (auto& l : util::splitLines(oldS)) {
        if (++n > 40) break;
        ui::plainText("- " + l, pal.diffDel);
    }
    n = 0;
    for (auto& l : util::splitLines(newS)) {
        if (++n > 40) break;
        ui::plainText("+ " + l, pal.diffAdd);
    }
    ImGui::PopTextWrapPos();
    ImGui::PopFont();
}

}  // namespace

// ---------------------------------------------------------------------------

void App::drawConversationArea() {
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(6, 4));
    ImGui::Begin("Conversations", nullptr, ImGuiWindowFlags_NoCollapse);
    ImGui::PopStyleVar();
    if (settings_.panelsNote) {
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextColored(ui::palette().dim, "Usage, Inspecteur et Configuration s'ouvrent désormais à la demande (menu Affichage).");
        ImGui::PopTextWrapPos();
        ui::sameLineIfFits(ui::buttonWidth("Rouvrir") + ui::buttonWidth("Compris") + ImGui::GetStyle().ItemSpacing.x);
        if (ui::chip("Rouvrir", &ui::palette().link)) {
            showWorkspace_ = showInspector_ = showUsage_ = showConfig_ = true;
            settings_.panelsNote = false;
        }
        ImGui::SameLine();
        if (ui::chip("Compris", &ui::palette().dim)) settings_.panelsNote = false;
        ImGui::Separator();
    }
    int visible = 0;
    for (auto& oc : open_)
        if (!isOrchBrain(oc->session->localId) && !oc->hiddenTab) ++visible;
    if (projectsCollapsed()) {
        if (ui::chip("Projets", &ui::palette().link)) projectsOverlay_ = projectsOverlayNew_ = true;
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Ouvrir les projets et les conversations par-dessus");
        if (visible) ImGui::SameLine();
    }
    if (visible == 0) {
        drawWelcome();
        ImGui::End();
        return;
    }
    int closeIndex = -1;
    if (ImGui::BeginTabBar("##convtabs", ImGuiTabBarFlags_Reorderable | ImGuiTabBarFlags_FittingPolicyShrink |
                                             ImGuiTabBarFlags_TabListPopupButton)) {
        if (ImGui::TabItemButton(" + ", ImGuiTabItemFlags_Trailing | ImGuiTabItemFlags_NoTooltip)) newConversation(nullptr);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", util::shortcutText("Nouvelle conversation (Ctrl+N)").c_str());
        for (int i = 0; i < (int)open_.size(); ++i) {
            auto& oc = *open_[i];
            auto& s = *oc.session;
            if (isOrchBrain(s.localId)) continue;  // affichée dans la page « Orchestrateur »
            if (oc.hiddenTab) continue;            // onglet fermé, l'agent travaille encore (closeConversation)
            std::string label = util::truncateUtf8(s.title.empty() ? "Sans titre" : s.title, 32);
            if (s.state == claude::SessionState::Busy) label += "  ●";
            if (!s.permissions.empty()) label += "  ⚠";
            label += "###tab" + s.localId;
            bool openFlag = true;
            ImGuiTabItemFlags flags = 0;
            if (selectTab_ == i) flags |= ImGuiTabItemFlags_SetSelected;
            // Signal d'attention (Attention.cpp) : onglet teinté qui clignote — nouvelle conversation ouverte par
            // l'orchestrateur, décision attendue, réponse arrivée.
            int flashPushed = 0;
            if (ImVec4 f = flashColor("tab:" + s.localId); f.w > 0)
                for (ImGuiCol c : {ImGuiCol_Tab, ImGuiCol_TabDimmed}) {
                    ImVec4 base = ImGui::GetStyleColorVec4(c);
                    ImGui::PushStyleColor(c, ImVec4(base.x + (f.x - base.x) * f.w, base.y + (f.y - base.y) * f.w,
                                                    base.z + (f.z - base.z) * f.w, 1.0f));
                    ++flashPushed;
                }
            bool selected = ImGui::BeginTabItem(label.c_str(), &openFlag, flags);
            ImGui::PopStyleColor(flashPushed);
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) {
                ImGui::BeginTooltip();
                ImGui::TextUnformatted(s.title.c_str());
                if (auto* f = folderOf(oc)) ImGui::TextDisabled("%s", f->displayPath().c_str());
                ImGui::TextDisabled("%s", s.cwd.c_str());
                ImGui::EndTooltip();
            }
            bool closeOthers = false;
            if (ImGui::BeginPopupContextItem(("##tabctx" + s.localId).c_str())) {
                if (ImGui::MenuItem("Générer le résumé")) requestRecap(s.localId);
                if (ImGui::MenuItem("Exporter en Markdown")) exportMarkdown(oc);
                if (ImGui::MenuItem("Dupliquer")) duplicateLater_ = s.localId;
                if (ImGui::MenuItem("Redémarrer la session")) s.restart();
                ImGui::Separator();
                if (ImGui::MenuItem("Fermer", util::shortcutText("Ctrl+W").c_str())) closeIndex = i;
                if (ImGui::MenuItem("Fermer les autres")) closeOthers = true;
                ImGui::EndPopup();
            }
            if (selected) {
                active_ = i;
                ImGui::PushID(s.localId.c_str());
                drawConversation(oc);
                ImGui::PopID();
                ImGui::EndTabItem();
            }
            if (closeOthers) {
                std::string keep = s.localId;
                for (int k = (int)open_.size() - 1; k >= 0; --k)
                    if (open_[k]->session->localId != keep && !open_[k]->hiddenTab) closeConversation(k);
                for (int k = 0; k < (int)open_.size(); ++k)
                    if (open_[k]->session->localId == keep) active_ = k;
                break;
            }
            if (!openFlag) closeIndex = i;
        }
        selectTab_ = -1;
        ImGui::EndTabBar();
    }
    if (closeIndex >= 0) closeConversation(closeIndex);
    ImGui::End();
}

void App::drawWelcome() {
    const auto& pal = ui::palette();
    float w = ImGui::GetContentRegionAvail().x;
    ImGui::Dummy(ImVec2(0, ImGui::GetFontSize() * 2));
    const float fs = ImGui::GetFontSize();
    float colW = std::min(w - 40, fs * 52);
    ImGui::SetCursorPosX((w - colW) * 0.5f);
    ImGui::BeginGroup();
    ImGui::PushFont(fontBold, ImGui::GetStyle().FontSizeBase * 1.8f);
    ImGui::TextColored(pal.accent, "ClaudeDesk");
    ImGui::PopFont();
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + colW);
    ImGui::TextUnformatted("Votre espace de travail avec Claude : questions, idées, analyses, rapports, logiciels.");
    ImGui::PopTextWrapPos();
    ImGui::PopStyleColor();
    ImGui::Dummy(ImVec2(0, 10));

    // 1. Une question, tout de suite
    ImGui::PushFont(fontBold, 0.0f);
    ImGui::TextUnformatted("Une question ?");
    ImGui::PopFont();
    {
        static std::string quick;
        float bw = ui::buttonWidth("Demander") + ImGui::GetStyle().ItemSpacing.x;
        ImGui::SetNextItemWidth(colW - bw);
        bool enter = ui::withMic("##quickq", ImGui::CalcItemWidth(), [&](float w) {
            ImGui::SetNextItemWidth(w);
            return ImGui::InputTextWithHint("##quickq", "Posez-la ici, Claude répond aussitôt…", &quick,
                                            ImGuiInputTextFlags_EnterReturnsTrue);
        });
        ImGui::SameLine();
        ImGui::BeginDisabled(util::trim(quick).empty());
        if ((ImGui::Button("Demander") || enter) && !util::trim(quick).empty()) {
            askQuestion(quick);
            quick.clear();
        }
        ImGui::EndDisabled();
    }
    ImGui::Dummy(ImVec2(0, 8));

    // 2. Un projet, ou un autre départ : replié
    static bool showKinds = false, showOthers = false;
    {
        if (ImGui::Button("Laisser Claude choisir le type de projet")) openDesignerFor(claude::ProjectKind::Auto);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Démarrer un projet : décrivez-le, Claude organise l'équipe adaptée à sa nature");
        const char* kindsLabel = showKinds ? "Choisir un type de projet ▾###kinds" : "Choisir un type de projet ▸###kinds";
        ui::sameLineIfFits(ui::buttonWidth(kindsLabel));
        if (ImGui::Button(kindsLabel)) showKinds = !showKinds;
        const char* othersLabel = showOthers ? "Autres départs ▾###others" : "Autres départs ▸###others";
        ui::sameLineIfFits(ui::buttonWidth(othersLabel));
        if (ImGui::Button(othersLabel)) showOthers = !showOthers;
    }
    if (showKinds) {
        ImGui::Dummy(ImVec2(0, 6));
        std::vector<claude::ProjectKind> kinds;
        for (auto k : claude::allProjectKinds())
            if (k != claude::ProjectKind::Question && k != claude::ProjectKind::Auto) kinds.push_back(k);
        float gap = ImGui::GetStyle().ItemSpacing.x;
        int cols = colW > fs * 40 ? 3 : colW > fs * 24 ? 2 : 1;
        float cw = (colW - gap * (cols - 1)) / cols - 1;
        float ch = kindCardHeight(cw);
        for (size_t i = 0; i < kinds.size(); ++i) {
            if (i % cols) ImGui::SameLine(0, gap);
            if (drawKindCard(kinds[i], false, cw, ch)) openDesignerFor(kinds[i]);
        }
    }
    if (showOthers) {
        ImGui::Dummy(ImVec2(0, 6));
        bool first = true;
        auto start = [&](const char* label, const char* tip) {
            if (!first) ui::sameLineIfFits(ui::buttonWidth(label));
            first = false;
            const bool r = ImGui::Button(label);
            if (tip && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tip);
            return r;
        };
        ImGui::PushID("departs");
        if (start(util::shortcutText("Nouvelle conversation (Ctrl+N)").c_str(), "Dans le dossier sélectionné du panneau Projets (ou « Divers »)"))
            newConversation(nullptr);
        if (start("Projet sans Designer…", "Créer vous-même le projet : son type, son dossier, ses thèmes")) openNewProject_ = true;
        if (start("Importer…", "Reprendre vos discussions de Claude (application, terminal, claude.ai)\n"
                               "ou un projet ClaudeDesk venu d'un autre ordinateur"))
            openImport();
        if (start("Visite guidée", nullptr)) startTour();
        if (start("Guide de démarrage", nullptr)) showGuide_ = true;
        if (start("Projet exemple", nullptr)) createExampleProject();
        ImGui::PopID();
    }
    ImGui::Dummy(ImVec2(0, 12));

    // Discussions récentes, tous projets confondus : la session actuelle de chacune (les sessions résumées et
    // poursuivies ailleurs n'y figurent pas).
    struct Recent {
        ws::Folder* f;
        ws::ConversationMeta* m;
        int sessions;
    };
    std::vector<Recent> recent;
    std::function<void(ws::Folder*)> collect = [&](ws::Folder* f) {
        for (const auto& c : ws::conversationChains(*f)) recent.push_back({f, c.latest(), c.size()});
        for (auto& ch : f->children) collect(ch.get());
    };
    for (auto& p : workspace_.projects()) collect(p.get());
    std::sort(recent.begin(), recent.end(), [](auto& a, auto& b) { return a.m->updated > b.m->updated; });
    if (!recent.empty()) {
        ImGui::SeparatorText("Reprendre");
        for (size_t i = 0; i < recent.size() && i < 10; ++i) {
            auto [f, m, sessions] = recent[i];
            // Titres génériques de l'orchestrateur : on nomme plutôt l'agent ou le projet
            std::string title = m->title;
            if (title == "Tâches de l'orchestrateur" && isAgentFolder(f)) title = "Agent « " + f->name + " »";
            else if (isBrainConversation(f, *m)) title = "Orchestrateur de « " + f->name + " »";
            if (sessions > 1) title += "  ·  session " + std::to_string(sessions);
            ImGui::PushID((int)i);
            if (ImGui::Selectable(("##r" + m->id).c_str(), false, 0, ImVec2(colW, ImGui::GetTextLineHeight() * 2.1f))) {
                openConversation(m->id);
                ImGui::PopID();
                break;
            }
            ImGui::SameLine(ImGui::GetStyle().ItemSpacing.x);
            // Titre et emplacement se raccourcissent ; la date et le nombre de messages restent entiers.
            const float room = colW - ImGui::GetStyle().ItemSpacing.x * 2;
            const std::string rest = "  ·  " + util::humanDate(m->updated) + "  ·  " + std::to_string(m->messages) +
                                     (m->messages > 1 ? " messages" : " message");
            const std::string shownTitle = ui::fitText(title, room);
            const std::string where = ui::fitText(f->displayPath(), room - ImGui::CalcTextSize(rest.c_str()).x);
            const bool cut = shownTitle != title || where != f->displayPath();
            ImGui::BeginGroup();
            ImGui::TextUnformatted(shownTitle.c_str());
            ImGui::TextDisabled("%s%s", where.c_str(), rest.c_str());
            ImGui::EndGroup();
            if (cut && ImGui::IsItemHovered()) ImGui::SetTooltip("%s\n%s", title.c_str(), f->displayPath().c_str());
            ImGui::PopID();
        }
    }
    ImGui::Dummy(ImVec2(0, 12));
    ImGui::TextDisabled("Astuce : F1 affiche tous les raccourcis clavier.");
    ImGui::EndGroup();
}

void App::drawConversation(OpenConversation& oc, bool reading) {
    auto& s = *oc.session;
    const auto& pal = ui::palette();

    // Échap : retour au rendu normal des messages passés en mode « Sélectionner ». IsKeyPressed ignore le
    // propriétaire de la touche : ça marche aussi quand la zone de texte sélectionnable a le focus.
    if (oc.hasTextSelection() && ImGui::IsKeyPressed(ImGuiKey_Escape, false) &&
        ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows))
        oc.clearTextSelection();

    // --- En-tête : fil d'Ariane (projet › thème · dossier) à gauche, actions en puces plates à droite ---
    if (!reading) {
        const auto& pal2 = ui::palette();
        ws::Folder* f = folderOf(oc);
        float startX = ImGui::GetCursorPosX();
        float avail = ImGui::GetContentRegionAvail().x;
        bool recapRunning = false;
        for (auto& j : jobs_)
            if (j->target == s.localId && !j->finished()) recapRunning = true;
        bool restarting = restartPending(s.localId);
        bool busy = s.state == claude::SessionState::Busy || s.state == claude::SessionState::Starting;
        const char* searchLabel = oc.showSearch ? "Rechercher ×###search" : "Rechercher###search";
        const char* moreLabel = recapRunning ? "Résumé…###convmore" : restarting ? "↻ Repart…###convmore" : "…###convmore";
        const bool orchResults = settings_.artifactPreviews && orchResultsFor(s.localId);  // « À voir » seulement
        int results = orchResults ? orchResults_.toSee : 0;  // « À voir » seulement, comme dans la fenêtre ouverte
        bool hasResults = results > 0;
        if (settings_.artifactPreviews && !orchResults) {
            for (const claude::SortedArtifact& a : sortedConversationArtifacts(oc)) results += a.toSee;
            hasResults = !sortedConversationArtifacts(oc).empty();
        }
        const std::string resultsLabel = (results ? "Résultats (" + std::to_string(results) + ")" : std::string("Résultats")) + "###results";
        float sp = ImGui::GetStyle().ItemSpacing.x * 0.5f;
        float bw = ui::buttonWidth(searchLabel) + ui::buttonWidth(moreLabel) + sp +
                   (hasResults ? ui::buttonWidth(resultsLabel.c_str()) + sp : 0.0f);
        const int touched = touchedCount(oc);
        const std::string reviewLabel = "Modifications (" + std::to_string(touched) + ")###relire";
        const bool review = touched > 0 && bw + ui::buttonWidth(reviewLabel.c_str()) + sp <= avail;
        if (review) bw += ui::buttonWidth(reviewLabel.c_str()) + sp;
        // Le fil d'Ariane prend ce qui reste, raccourci par la gauche
        float room = avail - bw - ImGui::GetFontSize();
        std::string where = f ? f->displayPath() : "Non classée";
        std::string crumb = where + "  ·  " + s.cwd;
        ImGui::AlignTextToFramePadding();
        if (room > ImGui::GetFontSize() * 3) {
            std::string shown = ImGui::CalcTextSize(crumb.c_str()).x <= room ? crumb
                                : ImGui::CalcTextSize(where.c_str()).x <= room ? where
                                                                                 : ellipsizeLeft(where, room);
            ImGui::TextColored(pal2.dim, "%s", shown.c_str());
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("%s\n%s\nClic : ouvrir le dossier de travail", where.c_str(), s.cwd.c_str());
            if (ImGui::IsItemClicked()) util::openInShell(s.cwd);
            ImGui::SameLine(startX + std::max(0.0f, avail - bw));
        } else {
            ImGui::SetCursorPosX(startX + std::max(0.0f, avail - bw));
        }
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(sp, ImGui::GetStyle().ItemSpacing.y));
        if (review) {
            if (ui::chip(reviewLabel.c_str(), &pal2.link)) openReview(oc);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Relire ce que Claude a changé, lui renvoyer des remarques, faire le commit");
            ImGui::SameLine();
        }
        if (hasResults) {
            if (ui::chip(resultsLabel.c_str(), &pal2.link)) {
                if (orchResults) openOrchResults();
                else galleryConv_ = galleryConv_ == s.localId ? std::string() : s.localId;
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Images, documents et pages produits dans cette conversation");
            ImGui::SameLine();
        }
        if (ui::chip(searchLabel, &pal2.dim)) oc.focusSearch = oc.showSearch = !oc.showSearch;
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Filtrer les messages de la conversation");
        ImGui::SameLine();
        if (ui::chip(moreLabel, &pal2.dim)) ImGui::OpenPopup("##convmorepop");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Résumé, repartir du résumé, exporter");
        ImGui::PopStyleVar();
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImGui::GetStyle().ItemSpacing);
        if (ImGui::BeginPopup("##convmorepop")) {
            if (ImGui::MenuItem(recapRunning ? "Résumé en cours…" : "Générer le résumé", util::shortcutText("Ctrl+Maj+R").c_str(), false, !recapRunning))
                requestRecap(s.localId);
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                ImGui::SetTooltip("Résume cette conversation : le résumé est gardé et donné aux NOUVELLES conversations du\n"
                                  "même dossier. Celle-ci continue telle quelle.%s",
                                  oc.meta.recapTime > 0 ? ("\nDernier résumé : " + util::humanDate(oc.meta.recapTime)).c_str() : "");
            if (ImGui::MenuItem("↻ Repartir du résumé", nullptr, false, !restarting && !busy)) restartFromRecap(s.localId);
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                ImGui::SetTooltip("Remet le contexte à zéro. Une conversation neuve reçoit le résumé de celle-ci (mêmes\n"
                                  "modèle, réflexion et mode) ; celle-ci devient une session précédente.%s",
                                  busy ? "\n\nDisponible à la fin du tour en cours." : "");
            if (ImGui::MenuItem("Relire les modifications")) openReview(oc);
            const std::string blocked = conversationActionBlocked(oc);
            if (ImGui::MenuItem("Dupliquer la conversation", nullptr, false, blocked.empty())) duplicateLater_ = s.localId;
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                ImGui::SetTooltip("%s", blocked.empty() ? "Une copie avec toute la mémoire de l'échange, pour essayer une autre piste.\nL'originale ne change pas."
                                                        : blocked.c_str());
            if (ImGui::MenuItem("Exporter en Markdown")) exportMarkdown(oc);
            ImGui::EndPopup();
        }
        ImGui::PopStyleVar();
    }
    if (oc.showSearch && !reading) {
        ImGui::SetNextItemWidth(-1);
        if (oc.focusSearch) ImGui::SetKeyboardFocusHere();
        oc.focusSearch = false;
        ImGui::InputTextWithHint("##search", "Filtrer les messages… (Échap pour fermer)", &oc.search);
        if (ImGui::IsItemActive() && ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            oc.showSearch = false;
            oc.search.clear();
        }
    }

    // Zone basse (panneau étroit, page Orchestrateur…) : l'éditeur ne prend jamais plus de 35 % de la hauteur, pour
    // que le fil reste lisible. La hauteur choisie par l'utilisateur est rendue dès que la place revient.
    const float userEditorH = oc.editorHeight;
    const float editorCap = std::max(ImGui::GetFontSize() * 3, ImGui::GetContentRegionAvail().y * 0.35f);
    const bool editorCapped = oc.editorHeight > editorCap;
    if (editorCapped) oc.editorHeight = editorCap;
    struct RestoreEditorH {
        OpenConversation& oc;
        float user, cap;
        bool capped;
        ~RestoreEditorH() {
            if (capped && oc.editorHeight == cap) oc.editorHeight = user;  // pas redimensionné à la main entre-temps
        }
    } restoreEditorH{oc, userEditorH, editorCap, editorCapped};

    // --- Hauteur réservée en bas : permissions + barre rapide + éditeur ---
    float lineH = ImGui::GetFrameHeightWithSpacing();
    float bottom = reading ? 0.0f : oc.editorHeight + (oc.quickBarHeight > 0 ? oc.quickBarHeight : lineH * 1.4f) + 10;
    if (feedEmbed_) bottom = 1;  // dans le fil : pas d'éditeur, seulement les demandes
    if (!s.permissions.empty())
        bottom += oc.permPanelHeight > 0 ? oc.permPanelHeight
                                         : std::min(ImGui::GetContentRegionAvail().y * 0.55f, ImGui::GetFontSize() * 20);
    else
        oc.permPanelHeight = 0;

    // Défilement fluide : la molette fixe une cible, la vue y glisse en douceur.
    bool smoothScroll = settings_.smoothScroll && settings_.animations;
    // En lecture, les touches de défilement agissent sans que le fil ait le focus.
    if (reading && !ImGui::GetIO().WantTextInput) {
        const float step = ImGui::GetContentRegionAvail().y * 0.85f;
        if (ImGui::IsKeyPressed(ImGuiKey_PageUp)) oc.scrollKeys -= step;
        if (ImGui::IsKeyPressed(ImGuiKey_PageDown)) oc.scrollKeys += step;
    }
    ImGui::BeginChild("##messages", ImVec2(0, -bottom), ImGuiChildFlags_None,
                      smoothScroll ? ImGuiWindowFlags_NoScrollWithMouse : ImGuiWindowFlags_None);
    float scrollMax = ImGui::GetScrollMaxY();
    if (smoothScroll) {
        ImGuiIO& io = ImGui::GetIO();
        float cur = ImGui::GetScrollY();
        // La barre de défilement a été déplacée à la souris : la cible suit.
        if (oc.scrollSetLast >= 0 && std::fabs(cur - oc.scrollSetLast) > 1.5f) oc.scrollTarget = cur;
        if (ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) && io.MouseWheel != 0 && !io.KeyCtrl) {
            oc.scrollTarget = std::clamp(oc.scrollTarget, 0.0f, scrollMax) - io.MouseWheel * ImGui::GetTextLineHeightWithSpacing() * 4.5f;
            oc.scrollTarget = std::clamp(oc.scrollTarget, 0.0f, scrollMax);
        }
        if (ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows) && !io.WantTextInput) {
            float page = ImGui::GetWindowHeight() * 0.85f;
            if (ImGui::IsKeyPressed(ImGuiKey_PageDown)) oc.scrollTarget = std::min(scrollMax, std::min(oc.scrollTarget, scrollMax) + page);
            if (ImGui::IsKeyPressed(ImGuiKey_PageUp)) oc.scrollTarget = std::max(0.0f, std::min(oc.scrollTarget, scrollMax) - page);
            if (ImGui::IsKeyPressed(ImGuiKey_Home)) oc.scrollTarget = 0;
            if (ImGui::IsKeyPressed(ImGuiKey_End)) oc.scrollTarget = 1e9f;
        }
    }
    if (reading && oc.scrollKeys != 0) {
        const float to = std::clamp(ImGui::GetScrollY() + oc.scrollKeys, 0.0f, scrollMax);
        ImGui::SetScrollY(to);
        oc.scrollTarget = to, oc.scrollSetLast = -1, oc.scrollKeys = 0;
    }
    bool atBottom = smoothScroll ? oc.scrollTarget >= scrollMax - 30 : ImGui::GetScrollY() >= scrollMax - 30;
    float width = ImGui::GetContentRegionAvail().x;
    if (oc.cache.size() != s.entries.size()) {
        size_t old = oc.cache.size();
        oc.cache.resize(s.entries.size());
        // Les messages qui arrivent pendant la session apparaissent en fondu (pas ceux chargés du disque).
        if (old > 0)
            for (size_t k = old; k < oc.cache.size(); ++k) oc.cache[k].appear = 0;
    }
    ImGui::Dummy(ImVec2(0, 4));
    int shown = 0;
    int hoveredNow = -1;
    int64_t lastMinute = -1;  // horodatage à la minute
    int turnFirst = 0;        // première entrée du tour en cours de dessin
    for (int i = 0; i < (int)s.entries.size(); ++i) {
        const Entry& e = s.entries[i];
        if (e.kind == EntryKind::User && e.parentToolUseId.empty() && i > turnFirst) {  // fin du tour précédent
            drawTurnArtifacts(oc, turnFirst, i - 1, width);
            turnFirst = i;
        }
        if (!e.parentToolUseId.empty()) continue;  // affichées sous l'outil Task correspondant
        // Anciennes conversations : le CLI répétait l'erreur d'authentification comme une réponse de Claude, juste
        // avant l'erreur elle-même (affichée en carte) → on ne la montre pas deux fois.
        if (e.kind == EntryKind::Assistant && !e.streaming && i + 1 < (int)s.entries.size() &&
            s.entries[i + 1].kind == EntryKind::Error && s.entries[i + 1].text == e.text && claude::isAuthErrorText(e.text))
            continue;
        if (e.kind == EntryKind::Thinking && (!settings_.showThinking || (e.text.empty() && !e.streaming))) continue;
        if (!oc.search.empty() && !util::containsInsensitive(e.text, oc.search) &&
            !util::containsInsensitive(e.toolResult, oc.search))
            continue;
        ++shown;
        // En-tête « Claude » au début de chaque réponse (après un message de l'utilisateur).
        bool claudeHeader = false;
        if (e.kind != EntryKind::User && e.kind != EntryKind::System && e.kind != EntryKind::Error && oc.search.empty()) {
            int prev = i - 1;
            while (prev >= 0 && (!s.entries[prev].parentToolUseId.empty() ||
                                 (s.entries[prev].kind == EntryKind::Thinking && s.entries[prev].text.empty())))
                --prev;
            claudeHeader = prev >= 0 && s.entries[prev].kind == EntryKind::User;
        }
        // Horodatage à la minute : un repère chaque fois que la minute change (rien tant qu'elle ne change pas,
        // même si une réponse met plusieurs minutes à s'écrire). Les messages de l'utilisateur et l'en-tête
        // « Claude » portent déjà l'heure.
        if (oc.search.empty() && e.time > 0) {
            int64_t minute = e.time / 60;
            if (minute != lastMinute) {
                if (!claudeHeader && e.kind != EntryKind::User) {
                    ImDrawList* dl = ImGui::GetWindowDrawList();
                    std::string lbl = clockTime(e.time);
                    ImGui::PushFont(fontUi, ImGui::GetStyle().FontSizeBase * 0.8f);
                    ImVec2 p0 = ImGui::GetCursorScreenPos();
                    ImVec2 ts = ImGui::CalcTextSize(lbl.c_str());
                    float y = p0.y + ts.y * 0.55f;
                    float lead = ImGui::GetFontSize() * 1.2f;
                    dl->AddLine(ImVec2(p0.x, y), ImVec2(p0.x + lead, y), ui::col(pal.dim, 0.45f), 1.0f);
                    ImGui::SetCursorScreenPos(ImVec2(p0.x + lead + 6, p0.y));
                    ImGui::TextColored(ImVec4(pal.dim.x, pal.dim.y, pal.dim.z, 0.9f), "%s", lbl.c_str());
                    float x2 = ImGui::GetItemRectMax().x + 6;
                    dl->AddLine(ImVec2(x2, y), ImVec2(std::max(x2, p0.x + width - 8), y), ui::col(pal.dim, 0.18f), 1.0f);
                    ImGui::PopFont();
                }
                lastMinute = minute;
            }
        }
        if (claudeHeader) {
            ImGui::PushFont(fontBold, 0.0f);
            ImGui::TextColored(pal.accent, "Claude");
            ImGui::PopFont();
            ImGui::SameLine();
            ImGui::TextDisabled("%s", clockTime(e.time).c_str());
        }
        EntryCache& c = oc.cache[i];
        // Saut des entrées hors écran (hauteur connue) : la liste reste fluide même très longue.
        ImVec2 p = ImGui::GetCursorScreenPos();
        if (c.height > 0 && c.width == width && !e.streaming && c.textLen == e.text.size() &&
            !ImGui::IsRectVisible(p, ImVec2(p.x + width, p.y + c.height))) {
            ImGui::Dummy(ImVec2(width, c.height));
            continue;
        }
        ImGui::PushID(i);
        // Fondu + léger glissement à l'apparition
        float appearT = 1.0f;
        if (settings_.animations && c.appear >= 0) {
            if (c.appear == 0) c.appear = now_;
            appearT = ui::anim::easeOutCubic((float)((now_ - c.appear) / (0.35 / settings_.animSpeed)));
            if (appearT >= 1.0f) c.appear = -1;
            else ui::anim::markBusy();
        }
        float slide = (1.0f - appearT) * ImGui::GetFontSize() * 0.8f;
        if (appearT < 1.0f) ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * std::max(0.02f, appearT));
        if (slide > 0.5f) ImGui::Indent(slide);
        ImGui::BeginGroup();
        ui::selBegin(&oc.textSel, i);
        drawEntry(oc, i, width - slide);
        if (ui::selEnd()) toast("Sélection copiée.");
        ImGui::EndGroup();
        if (i == 0 && optPanel_ == "selection") {
            ImVec2 mn = ImGui::GetItemRectMin(), mx = ImGui::GetItemRectMax();
            scriptSelBox_ = ImVec4(mn.x, mn.y, mx.x, mx.y);
        }
        if (slide > 0.5f) ImGui::Unindent(slide);
        if (appearT < 1.0f) ImGui::PopStyleVar();
        c.height = ImGui::GetItemRectSize().y;
        c.width = width;
        if (e.kind == EntryKind::User || e.kind == EntryKind::Assistant) {
            ImVec2 gMin = ImGui::GetItemRectMin(), gMax = ImGui::GetItemRectMax();
            bool sel = oc.selectable.count(i) > 0;
            const char* selLbl = sel ? "Rendu (Échap)" : "Sélectionner";
            float bw2 = ImGui::CalcTextSize("Copier").x + ImGui::CalcTextSize(selLbl).x +
                        ImGui::GetStyle().FramePadding.x * 4 + ImGui::GetStyle().ItemSpacing.x + 10;
            // Bord droit réel : le groupe d'une carte « Vous » ne mesure que la largeur de son texte.
            float right = std::max(gMax.x, gMin.x + width - slide);
            gMax.x = right;
            // Réponse de Claude : boutons juste AU-DESSUS du message, pour ne pas masquer sa première ligne.
            // Carte « Vous » : dans le coin droit de sa ligne d'en-tête (« Vous hh:mm »), qui est vide.
            // La zone de survol inclut la bande des boutons, sinon ils disparaîtraient quand on va cliquer dessus.
            float btnH = ImGui::GetFontSize();  // SmallButton : pas de marge verticale
            bool above = e.kind != EntryKind::User;
            ImVec2 bMin = above ? ImVec2(right - bw2, gMin.y - btnH - 1) : ImVec2(right - bw2 - 6, gMin.y + 6);
            ImVec2 bMax(bMin.x + bw2, bMin.y + btnH + 1);
            bool hov = (ImGui::IsMouseHoveringRect(gMin, gMax) || ImGui::IsMouseHoveringRect(bMin, bMax)) &&
                       ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
            if (hov) hoveredNow = i;
            if (hov || sel) {
                ImVec2 saved = ImGui::GetCursorScreenPos();
                ImGui::SetCursorScreenPos(bMin);
                ImGui::SetNextItemAllowOverlap();
                if (ImGui::SmallButton("Copier")) {
                    ImGui::SetClipboardText(e.text.c_str());
                    toast("Copié dans le presse-papiers.");
                }
                ImGui::SameLine();
                ImGui::SetNextItemAllowOverlap();
                if (ImGui::SmallButton(selLbl)) {
                    if (sel) oc.selectable.erase(i);
                    else oc.selectable.insert(i);
                }
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("%s", util::shortcutText(sel ? "Revenir au rendu normal du message (Échap)"
                                          : "Affiche le texte brut (Markdown) du message.\n"
                                            "Pour copier un passage du rendu : glissez la souris dessus, puis Ctrl+C\n"
                                            "(double-clic : un mot, triple-clic : un paragraphe, Ctrl+A : tout le message).").c_str());
                ImGui::SetCursorScreenPos(saved);
            }
            // Clic droit n'importe où sur le message (ouvert à la main : le dernier élément est souvent un bouton de
            // la barre de survol, BeginPopupContextItem s'y accrocherait au lieu du message)
            if (hov && ImGui::IsMouseReleased(ImGuiMouseButton_Right)) ImGui::OpenPopup("##entryctx");
            if (ImGui::BeginPopup("##entryctx")) {
                if (oc.textSel.owner == i && oc.textSel.active() && ImGui::MenuItem("Copier la sélection", util::shortcutText("Ctrl+C").c_str())) {
                    ImGui::SetClipboardText(oc.textSel.text.c_str());
                    toast("Sélection copiée.");
                }
                if (ImGui::MenuItem("Copier le message")) ImGui::SetClipboardText(e.text.c_str());
                if (ImGui::MenuItem("Sélectionner le texte", nullptr, oc.selectable.count(i) > 0)) {
                    if (oc.selectable.count(i)) oc.selectable.erase(i);
                    else oc.selectable.insert(i);
                }
                if (e.kind == EntryKind::User && ImGui::MenuItem("Réutiliser dans l'éditeur")) {
                    oc.draft = e.text;
                    oc.replaceDraft = e.text;
                    oc.hasReplace = true;
                    oc.focusEditor = true;
                    oc.cursorToEnd = true;
                }
                if (e.kind == EntryKind::User && !orchManages(s.localId)) {
                    const std::string blocked = conversationActionBlocked(oc);
                    if (ImGui::MenuItem("Revenir avant ce message…", nullptr, false, blocked.empty())) askRewind(oc, i);
                    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                        ImGui::SetTooltip("%s", blocked.empty() ? "Retire ce message et la suite, et remet les fichiers modifiés si vous le voulez."
                                                                : blocked.c_str());
                }
                if (ImGui::MenuItem("Copier toute la conversation (Markdown)"))
                    ImGui::SetClipboardText(claude::transcriptToMarkdown(s.entries, 0).c_str());
                ImGui::EndPopup();
            }
        }
        ImGui::PopID();
    }
    if (!s.entries.empty()) drawTurnArtifacts(oc, turnFirst, (int)s.entries.size() - 1, width);
    oc.hoveredEntry = hoveredNow;
    if (!oc.search.empty() && shown == 0) ImGui::TextDisabled("Aucun message ne contient « %s ».", oc.search.c_str());
    if (s.entries.empty()) {
        ImGui::Dummy(ImVec2(0, ImGui::GetFontSize() * 2));
        ImGui::TextColored(pal.accent, "Nouvelle conversation");
        // Tout passe à la ligne : un chemin ou une phrase ne sort pas d'une fenêtre étroite.
        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
        ImGui::PushTextWrapPos(0.0f);
        ImGui::Text("Dossier de travail : %s", s.cwd.c_str());
        if (auto* f = folderOf(oc)) {
            ImGui::Text("Rangée dans : %s", f->displayPath().c_str());
            if (oc.injectContext) {
                std::string ctx = workspace_.buildContext(f, s.localId);
                ImGui::Text("Mémoire du projet injectée : %s caractères (notes, synthèses et résumés du dossier).",
                                    util::humanTokens((int64_t)ctx.size()).c_str());
            }
        }
        ImGui::Dummy(ImVec2(0, 8));
        ImGui::Text("Écrivez votre message en bas. Glissez-déposez des fichiers ou des images dans la fenêtre pour les joindre.");
        ImGui::PopTextWrapPos();
        ImGui::PopStyleColor();
    }

    // Indicateur d'activité
    if (s.state == claude::SessionState::Busy || s.state == claude::SessionState::Starting) {
        ImGui::Dummy(ImVec2(0, 2));
        ui::spinner((float)now_, pal.accent);
        ImGui::SameLine();
        double el = now_ - s.turnStartTime;
        std::string st = s.statusText.empty() ? "Claude travaille…" : s.statusText;
        if (s.thinkingTokens > 0) st += "  (" + util::humanTokens(s.thinkingTokens) + " jetons de réflexion)";
        ImGui::TextColored(pal.dim, "%s  ·  %s", st.c_str(), util::humanDuration((int64_t)el).c_str());
        if (s.queuedMessages > 0) {
            ImGui::SameLine();
            ImGui::TextColored(pal.warn, "· %d message(s) en file", s.queuedMessages);
        }
        if (!reading) {
            ImGui::SameLine();
            if (ImGui::SmallButton("Interrompre (Échap)")) s.interrupt();
        }
    }
    ImGui::Dummy(ImVec2(0, 6));

    bool follow = oc.scrollToBottom || (atBottom && s.state == claude::SessionState::Busy);
    if (smoothScroll) {
        if (!oc.scrollInit) {  // ouverture : on se place directement en bas, sans animation
            ImGui::SetScrollHereY(1.0f);
            oc.scrollTarget = 1e9f;
            oc.scrollInit = true;
            oc.scrollSetLast = -1;
        } else {
            if (follow) oc.scrollTarget = 1e9f;  // suit le bas pendant que Claude écrit
            float tgt = std::clamp(oc.scrollTarget, 0.0f, scrollMax);
            float cur = ImGui::GetScrollY();
            float k = 1.0f - std::exp(-16.0f * ui::anim::dt());
            float nv = cur + (tgt - cur) * k;
            if (std::fabs(tgt - nv) < 0.6f) nv = tgt;
            else ui::anim::markBusy();
            if (nv != cur) ImGui::SetScrollY(nv);
            oc.scrollSetLast = nv;
        }
    } else if (follow) {
        ImGui::SetScrollHereY(1.0f);
    }
    oc.scrollToBottom = false;
    ImVec2 msgMin = ImGui::GetWindowPos(), msgSize = ImGui::GetWindowSize();
    ImGui::EndChild();
    // Bouton flottant « revenir en bas », dessiné par-dessus le fil.
    if (!atBottom) {
        ImVec2 saved = ImGui::GetCursorPos();
        const char* lbl = "  ↓  ";
        ImVec2 sz = ImGui::CalcTextSize(lbl);
        ImGui::SetCursorScreenPos(ImVec2(msgMin.x + msgSize.x - sz.x - 40, msgMin.y + msgSize.y - sz.y - 24));
        ImGui::SetNextItemAllowOverlap();
        if (ImGui::Button(lbl)) oc.scrollToBottom = true;
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Aller en bas");
        ImGui::SetCursorPos(saved);
    }

    if (feedEmbed_) return;
    if (reading) {
        drawPermissionPanel(oc);
        return;
    }
    // Séparateur redimensionnable entre le fil et l'éditeur
    {
        ImGui::InvisibleButton("##split", ImVec2(-1, 6));
        if (ImGui::IsItemHovered() || ImGui::IsItemActive()) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
        if (ImGui::IsItemActive())
            oc.editorHeight = std::clamp(oc.editorHeight - ImGui::GetIO().MouseDelta.y, ImGui::GetFontSize() * 3,
                                         ImGui::GetMainViewport()->Size.y * 0.6f);
        ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
        float mid = (a.y + b.y) * 0.5f;
        ImGui::GetWindowDrawList()->AddLine(ImVec2(a.x + (b.x - a.x) * 0.45f, mid), ImVec2(a.x + (b.x - a.x) * 0.55f, mid),
                                            ui::col(pal.dim, 0.6f), 2);
    }
    drawPermissionPanel(oc);
    drawPromptEditor(oc);
}

void App::drawEntry(OpenConversation& oc, int i, float width) {
    auto& s = *oc.session;
    const Entry& e = s.entries[i];
    const auto& pal = ui::palette();
    EntryCache& cache = oc.cache[i];
    mdImage_ = [this, &s](const std::string& alt, const std::string& url) { return drawInlineImage(alt, url, s.cwd, s.localId); };
    ui::MdStyle md{fontUi, fontBold, fontMono, settings_.wrapCode, fontItalic, &mdImage_};
    if (!oc.selectable.count(i) && isOrchBrain(s.localId) && drawBrainEntry(oc, i, width)) return;

    switch (e.kind) {
        case EntryKind::User: {
            ImGui::Dummy(ImVec2(0, 2));
            Card card(width, pal.userBg, true);
            {
                RightMargin rm(card.pad);
                ImGui::PushFont(fontBold, 0.0f);
                ImGui::TextColored(pal.accent, "Vous");
                ImGui::PopFont();
                ImGui::SameLine();
                ImGui::TextDisabled("%s", clockTime(e.time).c_str());
                if (e.attachments > 0) {
                    ImGui::SameLine();
                    ui::badge((std::to_string(e.attachments) + " image(s)").c_str(), pal.link);
                }
                if (oc.selectable.count(i)) {
                    ui::selectableText("##sel", e.text, ImGui::GetContentRegionAvail().x);
                } else {
                    // Rendu Markdown, comme les réponses (tâches de l'orchestrateur, messages collés…) ;
                    // les retours à la ligne d'un message ordinaire sont conservés.
                    if (cache.textLen != e.text.size()) {
                        cache.blocks = ui::parseMarkdown(e.text);
                        cache.textLen = e.text.size();
                    }
                    ui::renderMarkdown(cache.blocks, md, i);
                }
                drawMediaRow(e.media, s.localId);
            }
            card.end();
            ImGui::Dummy(ImVec2(0, 2));
            break;
        }
        case EntryKind::Assistant: {
            if (cache.textLen != e.text.size() || cache.streaming != e.streaming) {
                cache.blocks = ui::parseMarkdown(e.text);
                cache.textLen = e.text.size();
                cache.streaming = e.streaming;
            }
            ImGui::Indent(4);
            {
                RightMargin rm(8);
                if (oc.selectable.count(i)) {
                    ui::selectableText("##sel", e.text, ImGui::GetContentRegionAvail().x);
                } else {
                    ui::renderMarkdown(cache.blocks, md, i);
                    if (e.streaming) {
                        ImGui::SameLine(0, 4);
                        ImVec4 cc = pal.accent;
                        cc.w = 0.3f + 0.7f * ui::anim::pulse(1.4f);
                        ImGui::TextColored(cc, "▍");
                    }
                }
            }
            ImGui::Unindent(4);
            break;
        }
        case EntryKind::Thinking: {
            bool open = oc.expanded.count(i) > 0;
            ImGui::PushStyleColor(ImGuiCol_Text, pal.dim);
            std::string label = std::string(open ? "▾ " : "▸ ") + "Réflexion" +
                                (e.text.empty() ? (e.streaming ? "…" : " (contenu non transmis)")
                                                : "  · " + util::humanTokens((int64_t)e.text.size() / 4) + " jetons");
            if (ImGui::Selectable(label.c_str(), false, 0, ImVec2(0, 0))) {
                if (open) oc.expanded.erase(i);
                else oc.expanded.insert(i);
            }
            if (open && !e.text.empty()) {
                ImGui::Indent(14);
                ui::selTextWrapped(e.text, ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x);
                ImGui::Unindent(14);
            }
            ImGui::PopStyleColor();
            break;
        }
        case EntryKind::ToolUse:
            drawToolEntry(oc, i, width);
            break;
        case EntryKind::System:
        case EntryKind::Error: {
            if (e.kind == EntryKind::Error && claude::isAuthErrorText(e.text)) {
                drawAuthErrorCard(oc, i, width);
                break;
            }
            if (e.kind == EntryKind::Error && claude::isModelRefusalText(e.text)) {
                drawModelRefusedCard(oc, i, width);
                break;
            }
            ImGui::PushStyleColor(ImGuiCol_Text, e.kind == EntryKind::Error ? pal.err : pal.dim);
            ImGui::PushTextWrapPos(0.0f);
            ui::plainText((e.kind == EntryKind::Error ? "⚠ " : "• ") + e.text);
            ImGui::PopTextWrapPos();
            ImGui::PopStyleColor();
            break;
        }
    }
}

// Message refusé faute de connexion : au lieu de l'erreur brute du CLI, une carte qui dit quoi faire
// (se reconnecter, puis renvoyer le message), avec l'erreur d'origine repliée.
void App::drawAuthErrorCard(OpenConversation& oc, int i, float width) {
    auto& s = *oc.session;
    const Entry& e = s.entries[i];
    const auto& pal = ui::palette();
    const int64_t now = util::nowUnix();
    // Dernier échec de la conversation (aucun message envoyé depuis) : c'est lui qu'on peut renvoyer.
    bool latest = true;
    for (size_t j = (size_t)i + 1; j < s.entries.size(); ++j)
        if (s.entries[j].kind == EntryKind::User ||
            (s.entries[j].kind == EntryKind::Error && claude::isAuthErrorText(s.entries[j].text)))
            latest = false;
    bool connected = !authProblem_ && auth_.usable(now) && loginStartedAt_ < 0;
    bool busy = s.state == claude::SessionState::Busy || s.state == claude::SessionState::Starting;

    ImGui::Dummy(ImVec2(0, 2));
    Card card(width, pal.cardBg, true, latest && !connected ? pal.warn : pal.dim);
    {
        RightMargin rm(card.pad);
        ImGui::PushFont(fontBold, 0.0f);
        ImGui::TextColored(latest && !connected ? pal.warn : pal.dim, "Message non traité : connexion à Claude nécessaire");
        ImGui::PopFont();
        ImGui::SameLine();
        ImGui::TextDisabled("%s", clockTime(e.time).c_str());
        if (latest) {
            ImGui::PushTextWrapPos(0.0f);
            if (orchManages(s.localId)) {
                ImGui::TextUnformatted(connected ? "Vous êtes de nouveau connecté : l'orchestrateur renvoie lui-même ce message."
                                                 : "Claude Code n'a pas pu vous identifier (connexion expirée ou refusée). "
                                                   "L'orchestrateur est en pause : il renverra ce message une fois "
                                                   "que vous serez reconnecté.");
            } else if (connected) {
                ImGui::TextUnformatted(("Vous êtes de nouveau connecté" +
                                        (auth_.email.empty() ? std::string() : " (" + auth_.email + ")") +
                                        ". Renvoyez le message pour obtenir la réponse.")
                                           .c_str());
            } else {
                ImGui::TextUnformatted("Claude Code n'a pas pu vous identifier : votre connexion a expiré ou n'est plus "
                                       "valide. Rien n'est perdu ; reconnectez-vous, puis renvoyez le message.");
            }
            ImGui::PopTextWrapPos();
            ImGui::Spacing();
            if (!connected) {
                ImGui::PushStyleColor(ImGuiCol_Button, pal.accent);
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, 1, 1, 1));
                if (ImGui::Button(("Se reconnecter…##auth" + std::to_string(i)).c_str())) openLogin(e.text);
                ImGui::PopStyleColor(2);
            } else if (!orchManages(s.localId)) {
                ImGui::BeginDisabled(busy);
                ImGui::PushStyleColor(ImGuiCol_Button, pal.accent);
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, 1, 1, 1));
                if (ImGui::Button(("↻ Renvoyer le message##auth" + std::to_string(i)).c_str())) s.resendLast();
                ImGui::PopStyleColor(2);
                ImGui::EndDisabled();
            }
        } else {
            ImGui::TextDisabled("Connexion rétablie depuis.");
        }
        ImGui::PushStyleColor(ImGuiCol_Text, pal.dim);
        if (ImGui::TreeNode(("Message de Claude Code##autherr" + std::to_string(i)).c_str())) {
            ImGui::PushTextWrapPos(0.0f);
            ui::plainText(e.text);
            ImGui::PopTextWrapPos();
            ImGui::TreePop();
        }
        ImGui::PopStyleColor();
    }
    card.end();
    ImGui::Dummy(ImVec2(0, 2));
}

// Message refusé à cause du modèle (Fable hors abonnement Pro…) : l'explication, et un bouton par modèle utilisable
// qui change de modèle et renvoie le message.
void App::drawModelRefusedCard(OpenConversation& oc, int i, float width) {
    auto& s = *oc.session;
    const Entry& e = s.entries[i];
    const auto& pal = ui::palette();
    bool latest = true;
    for (size_t j = (size_t)i + 1; j < s.entries.size(); ++j)
        if (s.entries[j].kind == EntryKind::User || s.entries[j].kind == EntryKind::Assistant) latest = false;
    bool busy = s.state == claude::SessionState::Busy || s.state == claude::SessionState::Starting;
    bool credits = e.text.find("crédits d'usage") != std::string::npos;

    ImGui::Dummy(ImVec2(0, 2));
    Card card(width, pal.cardBg, true, latest ? pal.warn : pal.dim);
    {
        RightMargin rm(card.pad);
        ImGui::PushFont(fontBold, 0.0f);
        ImGui::TextColored(latest ? pal.warn : pal.dim, "%s",
                           credits ? "Message non traité : modèle hors abonnement" : "Message non traité : modèle indisponible");
        ImGui::PopFont();
        ImGui::SameLine();
        ImGui::TextDisabled("%s", clockTime(e.time).c_str());
        ImGui::PushTextWrapPos(0.0f);
        ui::plainText(e.text);
        ImGui::PopTextWrapPos();
        if (latest && orchManages(s.localId)) {
            ImGui::TextDisabled("L'orchestrateur renvoie la tâche avec un modèle de votre abonnement.");
        } else if (latest) {
            ImGui::Spacing();
            ImGui::BeginDisabled(busy);
            bool first = true;
            for (auto it = claude::modelFamilies().rbegin(); it != claude::modelFamilies().rend(); ++it) {
                const claude::ModelFamily& f = *it;
                if (!modelUsable(f.alias) || claude::findModelFamily(s.modelRefusedName) == &f) continue;
                std::string label = "↻ " + claude::familyLabel(f) + "##refused" + f.alias + std::to_string(i);
                if (!first) ui::sameLineIfFits(ui::buttonWidth(label.c_str()));
                if (first) {
                    ImGui::PushStyleColor(ImGuiCol_Button, pal.accent);
                    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, 1, 1, 1));
                }
                bool go = ImGui::Button(label.c_str());
                if (first) ImGui::PopStyleColor(2);
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("Passer à %s (%s) et renvoyer le message.", claude::familyLabel(f).c_str(), f.tagline);
                if (go) {
                    s.setModel(f.alias);
                    s.resendLast();
                }
                first = false;
            }
            ImGui::EndDisabled();
        }
    }
    card.end();
    ImGui::Dummy(ImVec2(0, 2));
}

// Discussion de l'orchestrateur : messages de ClaudeDesk repliés, directives en cartes.
// Renvoie false pour laisser le rendu normal (message écrit par l'utilisateur, outils…).
bool App::drawBrainEntry(OpenConversation& oc, int i, float width) {
    auto& s = *oc.session;
    const Entry& e = s.entries[i];
    const auto& pal = ui::palette();
    EntryCache& cache = oc.cache[i];
    ui::MdStyle md{fontUi, fontBold, fontMono, settings_.wrapCode, fontItalic, &mdImage_};
    const int expandKey = 1000000 + i * 64;  // plage réservée dans oc.expanded

    if (e.kind == EntryKind::User) {
        std::string title = claude::orchestratorMessageTitle(e.text);
        bool answer = util::startsWith(util::trim(e.text), "# Réponse de l'humain");
        if (title.empty() && !answer) return false;
        ImGui::Dummy(ImVec2(0, 2));
        if (answer) {
            Card card(width, pal.userBg, true, pal.warn);
            ImGui::PushFont(fontBold, 0.0f);
            ImGui::TextColored(pal.warn, "Vous — réponse à sa question");
            ImGui::PopFont();
            ImGui::SameLine();
            ImGui::TextDisabled("%s", clockTime(e.time).c_str());
            std::string body = util::trim(e.text);
            body = body.substr(std::min(body.size(), body.find('\n') == std::string::npos ? body.size() : body.find('\n')));
            util::replaceAll(body, "Poursuis et donne tes directives.", "");
            ImGui::PushTextWrapPos(0.0f);
            ui::renderMarkdown(ui::parseMarkdown(util::trim(body)), md, expandKey);
            ImGui::PopTextWrapPos();
            card.end();
        } else {
            bool open = oc.expanded.count(expandKey) > 0;
            Card card(width, pal.cardBg, true, pal.link);
            ImGui::TextColored(pal.link, "ClaudeDesk → orchestrateur");
            ImGui::SameLine();
            ImGui::TextDisabled("%s", clockTime(e.time).c_str());
            ImGui::PushFont(fontBold, 0.0f);
            ImGui::TextUnformatted(title.c_str());
            ImGui::PopFont();
            ImGui::SameLine();
            if (ImGui::SmallButton(open ? "Masquer" : "Afficher le message")) {
                if (open) oc.expanded.erase(expandKey);
                else oc.expanded.insert(expandKey);
            }
            if (open) {
                ImGui::PushStyleColor(ImGuiCol_Text, pal.dim);
                ui::renderMarkdown(ui::parseMarkdown(e.text), md, expandKey + 1);
                ImGui::PopStyleColor();
            }
            card.end();
        }
        ImGui::Dummy(ImVec2(0, 2));
        return true;
    }
    if (e.kind != EntryKind::Assistant) return false;

    if (cache.segLen != e.text.size()) {
        cache.segs = claude::splitDirectiveSegments(e.text);
        cache.segBlocks.clear();
        for (auto& sg : cache.segs) {
            std::string body = sg.body;
            // Cases « [ ] » des choix proposés : le rendu Markdown ne les connaît pas.
            util::replaceAll(body, "- [ ] ", "- ☐ ");
            util::replaceAll(body, "- [x] ", "- ☑ ");
            util::replaceAll(body, "- [X] ", "- ☑ ");
            cache.segBlocks.push_back(ui::parseMarkdown(body));
        }
        cache.segLen = e.text.size();
    }
    const claude::OrchRun* run = orchRunOf(s.localId);  // la question en attente est celle de sa conversation
    bool pending = run && run->engine.state == claude::OrchState::WaitingHuman;
    ImGui::Indent(4);
    for (size_t k = 0; k < cache.segs.size(); ++k) {
        const claude::TextSegment& sg = cache.segs[k];
        ImGui::PushID((int)k);
        if (sg.kind == claude::TextSegment::Text) {
            RightMargin rm(8);
            ui::renderMarkdown(cache.segBlocks[k], md, expandKey + 2 + (int)k);
        } else if (sg.kind == claude::TextSegment::Delegate) {
            claude::Directives d = claude::parseDirectives("@@DELEGUER " + sg.header + "\n@@FIN");
            std::string agent = d.delegations.empty() ? sg.header : d.delegations[0].agent;
            std::string params;
            if (!d.delegations.empty() && (!d.delegations[0].model.empty() || !d.delegations[0].effort.empty()))
                params = (d.delegations[0].model.empty() ? std::string("modèle par défaut") : d.delegations[0].model) +
                         (d.delegations[0].effort.empty() ? "" : " · réflexion " + d.delegations[0].effort);
            ImGui::Dummy(ImVec2(0, 2));
            Card card(width - 8, pal.cardBg, true, pal.link);
            ImGui::TextColored(pal.link, "→ Tâche confiée à");
            ImGui::SameLine();
            ImGui::PushFont(fontBold, 0.0f);
            ImGui::TextUnformatted(agent.c_str());
            ImGui::PopFont();
            ImGui::SameLine();
            if (!params.empty()) ui::badge(params.c_str(), claude::modelTier(params) >= 3 ? pal.warn : pal.dim);
            else ui::badge("modèle par défaut", pal.dim);
            if (params.empty() && ImGui::IsItemHovered())
                ImGui::SetTooltip("L'orchestrateur n'a pas choisi de modèle pour cette tâche : le modèle par défaut des\n"
                                  "agents a été appliqué. ClaudeDesk le lui rappelle dans le compte rendu suivant.");
            int key = expandKey + 32 + (int)k;
            bool open = oc.expanded.count(key) > 0;
            size_t lines = std::count(sg.body.begin(), sg.body.end(), '\n') + 1;
            if (open || lines <= 4) {
                RightMargin rm(card.pad);
                ui::renderMarkdown(cache.segBlocks[k], md, key);
            } else {
                std::string preview;
                int n = 0;
                for (auto& l : util::splitLines(sg.body)) {
                    if (n++ >= 3) break;
                    preview += l + "\n";
                }
                ImGui::PushStyleColor(ImGuiCol_Text, pal.dim);
                ImGui::PushTextWrapPos(0.0f);
                ui::plainText(util::trim(preview));
                ImGui::PopTextWrapPos();
                ImGui::PopStyleColor();
            }
            if (lines > 4 && ImGui::SmallButton(open ? "Réduire" : ("Voir toute la tâche (" + std::to_string(lines) + " lignes)").c_str())) {
                if (open) oc.expanded.erase(key);
                else oc.expanded.insert(key);
            }
            card.end();
        } else if (sg.kind == claude::TextSegment::Job) {
            const claude::JobRequest job = claude::parseJobBlock(sg.header, sg.body);
            const std::string who = job.agent.empty() ? std::string("racine du projet") : job.agent;
            ImGui::Dummy(ImVec2(0, 2));
            Card card(width - 8, pal.cardBg, true, pal.link);
            ImGui::TextColored(pal.link, "→ Tâche de fond ·");
            ImGui::PushFont(fontBold, 0.0f);
            ui::sameLineIfFits(ImGui::CalcTextSize(who.c_str()).x);
            ImGui::PushTextWrapPos(0.0f);
            ImGui::TextUnformatted(who.c_str());
            ImGui::PopTextWrapPos();
            ImGui::PopFont();
            const std::vector<std::string> lines = util::splitLines(job.command);
            const int key = expandKey + 32 + (int)k;
            const bool open = oc.expanded.count(key) > 0;
            std::string command = job.command;
            if (!open && lines.size() > 4) command = lines[0] + "\n" + lines[1] + "\n" + lines[2];
            ImGui::PushStyleColor(ImGuiCol_Text, pal.dim);
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - card.pad);
            ui::plainText(command);
            ImGui::PopTextWrapPos();
            ImGui::PopStyleColor();
            if (lines.size() > 4 && ImGui::SmallButton(open ? "Réduire" : ("Voir toute la commande (" +
                                                       std::to_string(lines.size()) + " lignes)").c_str())) {
                if (open) oc.expanded.erase(key);
                else oc.expanded.insert(key);
            }
            card.end();
        } else if (sg.kind == claude::TextSegment::Human) {
            ImGui::Dummy(ImVec2(0, 2));
            Card card(width - 8, ImVec4(pal.warn.x, pal.warn.y, pal.warn.z, 0.08f), true, pal.warn);
            ImGui::PushFont(fontBold, 0.0f);
            ImGui::TextColored(pal.warn, "❓ Question pour vous");
            ImGui::PopFont();
            if (pending && i + 1 >= (int)s.entries.size() - 1) {
                ImGui::SameLine();
                ImGui::TextDisabled("— répondez ci-dessous ou dans la carte en haut de la page");
            }
            {
                RightMargin rm(card.pad);
                ui::renderMarkdown(cache.segBlocks[k], md, expandKey + 40 + (int)k);
            }
            // Options cliquables dans le fil, pour la DERNIÈRE question seulement (rien de dit depuis).
            bool latest = true;
            for (int j = i + 1; j < (int)s.entries.size() && latest; ++j)
                if (s.entries[j].kind == EntryKind::User || s.entries[j].kind == EntryKind::Assistant) latest = false;
            claude::Directives qd;
            if (latest) qd = claude::parseDirectives("@@HUMAIN\n" + sg.body + "\n@@FIN");
            // Plusieurs questions : la carte en haut de la page permet de répondre à chacune.
            bool waitingMany = pending && run->engine.questions.size() > 1;
            if (latest && !waitingMany && qd.questions.size() == 1 && !qd.questions[0].options.empty()) {
                const claude::HumanQuestion& q = qd.questions[0];
                bool busy = s.state == claude::SessionState::Busy || s.state == claude::SessionState::Starting;
                ImGui::Dummy(ImVec2(0, 2));
                ImGui::TextDisabled("Répondre :");
                ImGui::BeginDisabled(busy || !orchQuickAnswer_.empty());
                for (size_t o = 0; o < q.options.size(); ++o) {
                    std::string label = util::truncateUtf8(q.options[o], 70) + "##qopt" + std::to_string(o);
                    ui::sameLineIfFits(ui::buttonWidth(label.c_str()));
                    if (ImGui::Button(label.c_str())) {
                        // Envoyé hors du rendu : l'envoi ajoute des entrées à la conversation qu'on parcourt.
                        std::string title = q.title.empty() ? util::firstLine(q.text, 140) : q.title;
                        orchQuickAnswer_ = pending ? "**" + title + "**\n" + q.options[o] : q.options[o];
                        orchQuickAnswerConv_ = s.localId;
                    }
                    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) && q.options[o].size() > 70)
                        ImGui::SetTooltip("%s", q.options[o].c_str());
                }
                ImGui::EndDisabled();
            }
            card.end();
        } else if (sg.kind == claude::TextSegment::Pause) {
            ImGui::Dummy(ImVec2(0, 2));
            Card card(width - 8, ImVec4(pal.link.x, pal.link.y, pal.link.z, 0.06f), true, pal.link);
            ImGui::PushFont(fontBold, 0.0f);
            ImGui::TextColored(pal.link, "⏸ Pause jusqu'à la réinitialisation de la limite de 5 h");
            ImGui::PopFont();
            ImGui::SameLine();
            ImGui::TextDisabled("— reprise automatique");
            {
                RightMargin rm(card.pad);
                ui::renderMarkdown(cache.segBlocks[k], md, expandKey + 60 + (int)k);
            }
            card.end();
        } else if (sg.kind == claude::TextSegment::NewAgent) {
            // Proposition de nouvel agent : jamais créé sans l'accord de l'humain (question dans la carte du haut).
            claude::Directives nd = claude::parseDirectives("@@NOUVEL_AGENT " + sg.header + "\n@@FIN");
            std::string name = nd.newAgents.empty() ? sg.header : nd.newAgents[0].name;
            bool waiting = false;
            if (pending)
                for (auto& a : run->engine.pendingAgents) waiting = waiting || a.name == name;
            ImGui::Dummy(ImVec2(0, 2));
            Card card(width - 8, ImVec4(pal.accent.x, pal.accent.y, pal.accent.z, 0.07f), true, pal.accent);
            ImGui::PushFont(fontBold, 0.0f);
            ImGui::TextColored(pal.accent, "+ Nouvel agent proposé :");
            ImGui::SameLine();
            ImGui::TextUnformatted(name.c_str());
            ImGui::PopFont();
            if (waiting) {
                ImGui::SameLine();
                ui::badge("en attente de votre accord", pal.warn);
            }
            {
                RightMargin rm(card.pad);
                ui::renderMarkdown(cache.segBlocks[k], md, expandKey + 64 + (int)k);
            }
            // Réponse rapide quand c'est la seule question en attente ; sinon, la carte du haut de la page.
            if (waiting && run->engine.questions.size() == 1) {
                bool busy = s.state == claude::SessionState::Busy || s.state == claude::SessionState::Starting;
                std::string title = run->engine.questions[0].title;
                ImGui::BeginDisabled(busy || !orchQuickAnswer_.empty());
                for (const std::string& label :
                     {claude::Orchestrator::agentAcceptLabel(name), claude::Orchestrator::agentRefuseLabel(name)}) {
                    ui::sameLineIfFits(ui::buttonWidth(label.c_str()));
                    if (ImGui::Button(label.c_str())) {
                        orchQuickAnswer_ = "**" + title + "**\n" + label;
                        orchQuickAnswerConv_ = s.localId;
                    }
                }
                ImGui::EndDisabled();
                ImGui::TextDisabled("Pour préciser ce que vous attendez de cet agent : « Autre » dans la carte en haut de la page.");
            } else if (waiting) {
                ImGui::TextDisabled("Répondez dans la carte en haut de la page.");
            }
            card.end();
        } else if (sg.kind == claude::TextSegment::LocalTask) {
            // Tâche typée des modes d'économie : id, type, fichiers, critère ; le JSON brut en infobulle.
            claude::LocalTask lt;
            std::string err;
            const bool okTask = claude::parseLocalTask(sg.header + "\n" + sg.body, lt, err);
            ImGui::Dummy(ImVec2(0, 2));
            Card card(width - 8, pal.cardBg, true, okTask ? pal.link : pal.err);
            if (!okTask) {
                ImGui::TextColored(pal.err, "Tâche typée illisible");
                ImGui::TextDisabled("%s", err.c_str());
            } else {
                ImGui::TextColored(pal.link, lt.isTestWriting() ? "✎ Tests" : "⚙ Tâche");
                ImGui::SameLine();
                ImGui::PushFont(fontBold, 0.0f);
                ImGui::TextUnformatted(lt.id.c_str());
                ImGui::PopFont();
                ImGui::SameLine();
                ui::badge(lt.type.c_str(), pal.dim);
                if (!lt.agent.empty()) {
                    ImGui::SameLine();
                    ImGui::TextDisabled("· %s", lt.agent.c_str());
                }
                ImGui::PushTextWrapPos(0.0f);
                ui::plainText(lt.goal);
                std::string files;
                for (auto& w : lt.write) files += (files.empty() ? "" : ", ") + w;
                if (!files.empty()) ImGui::TextDisabled("Écrit : %s", files.c_str());
                if (!lt.criterion.empty()) ImGui::TextDisabled("Critère : %s", lt.criterion.c_str());
                ImGui::PopTextWrapPos();
            }
            if (ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) && ImGui::IsItemHovered())
                ImGui::SetTooltip("%s", util::truncateUtf8(sg.body, 1500).c_str());
            card.end();
        } else if (sg.kind == claude::TextSegment::Standing) {
            ImGui::Dummy(ImVec2(0, 2));
            Card card(width - 8, ImVec4(pal.link.x, pal.link.y, pal.link.z, 0.06f), true, pal.link);
            ImGui::PushFont(fontBold, 0.0f);
            ImGui::TextColored(pal.link, "Consigne permanente notée");
            ImGui::PopFont();
            {
                RightMargin rm(card.pad);
                ui::renderMarkdown(cache.segBlocks[k], md, expandKey + 68 + (int)k);
            }
            card.end();
        } else if (sg.kind == claude::TextSegment::Access) {
            const claude::AccessAsk ask = claude::parseAccessAsk(sg.header + "\n" + sg.body);
            ImGui::Dummy(ImVec2(0, 2));
            Card card(width - 8, ImVec4(pal.link.x, pal.link.y, pal.link.z, 0.06f), true, pal.link);
            ImGui::PushFont(fontBold, 0.0f);
            ImGui::TextColored(pal.link, "Accès en lecture demandé");
            ImGui::PopFont();
            {
                RightMargin rm(card.pad);
                ImGui::PushTextWrapPos(0.0f);
                ImGui::TextUnformatted(ask.path.c_str());
                if (!ask.reason.empty()) ImGui::TextColored(pal.dim, "%s", ask.reason.c_str());
                ImGui::PopTextWrapPos();
            }
            card.end();
        } else if (sg.kind == claude::TextSegment::Wait) {
            ImGui::Dummy(ImVec2(0, 2));
            ImGui::TextColored(pal.dim, "⏳ Attend les comptes rendus des agents encore au travail");
            if (!sg.body.empty()) {
                RightMargin rm(8);
                ImGui::PushStyleColor(ImGuiCol_Text, pal.dim);
                ui::renderMarkdown(cache.segBlocks[k], md, expandKey + 56 + (int)k);
                ImGui::PopStyleColor();
            }
        } else {
            ImGui::Dummy(ImVec2(0, 2));
            Card card(width - 8, ImVec4(pal.ok.x, pal.ok.y, pal.ok.z, 0.08f), true, pal.ok);
            ImGui::PushFont(fontBold, 0.0f);
            ImGui::TextColored(pal.ok, "✓ Bilan final");
            ImGui::PopFont();
            {
                RightMargin rm(card.pad);
                ui::renderMarkdown(cache.segBlocks[k], md, expandKey + 48 + (int)k);
            }
            card.end();
        }
        ImGui::PopID();
    }
    if (e.streaming) {
        ImVec4 cc = pal.accent;
        cc.w = 0.3f + 0.7f * ui::anim::pulse(1.4f);
        ImGui::TextColored(cc, "▍");
    }
    ImGui::Unindent(4);
    return true;
}

void App::drawToolEntry(OpenConversation& oc, int i, float width) {
    auto& s = *oc.session;
    const Entry& e = s.entries[i];
    const auto& pal = ui::palette();
    bool running = !e.toolDone && (s.state == claude::SessionState::Busy);
    bool open = settings_.expandTools ? !oc.collapsedOverride.count(i) : oc.expanded.count(i) > 0;

    ImVec4 stateCol = running ? pal.warn : e.toolError ? pal.err : e.toolDone ? pal.ok : pal.dim;
    const char* stateIcon = running ? "◌" : e.toolError ? "✗" : e.toolDone ? "✓" : "·";
    ImGui::PushStyleColor(ImGuiCol_Header, ImVec4(0, 0, 0, 0));
    std::string label = "##tool";
    bool clicked = ImGui::Selectable(label.c_str(), false, ImGuiSelectableFlags_AllowOverlap, ImVec2(width - 8, 0));
    ImGui::PopStyleColor();
    ImGui::SameLine(ImGui::GetStyle().ItemSpacing.x + 2);
    ImGui::TextColored(pal.dim, "%s", open ? "▾" : "▸");
    ImGui::SameLine();
    ImGui::TextColored(stateCol, "%s", stateIcon);
    ImGui::SameLine();
    ImGui::PushFont(fontBold, 0.0f);
    ImGui::TextUnformatted(e.toolName.c_str());
    ImGui::PopFont();
    ImGui::SameLine();
    // Résumé « Création · …/fichier » : le libellé, déjà donné par le nom de l'outil, est retiré.
    const size_t cut = e.text.find(" · ");
    std::string detail = cut != std::string::npos ? e.text.substr(cut + std::string_view(" · ").size()) : "";
    ImGui::TextColored(pal.dim, "%s", detail.c_str());
    // Nombre d'actions d'un sous-agent
    if (e.toolName == "Task" || e.toolName == "Agent") {
        int sub = 0;
        for (auto& x : s.entries)
            if (x.parentToolUseId == e.toolUseId && x.kind == EntryKind::ToolUse) ++sub;
        if (sub) {
            ImGui::SameLine();
            ui::badge((std::to_string(sub) + " actions").c_str(), pal.link);
        }
    }
    if (clicked) {
        if (settings_.expandTools) {
            if (open) oc.collapsedOverride.insert(i);
            else oc.collapsedOverride.erase(i);
        } else {
            if (open) oc.expanded.erase(i);
            else oc.expanded.insert(i);
        }
    }
    if (!open) return;

    json input = json::parse(e.toolInput, nullptr, false);
    auto str = [&](const char* k) { return input.is_object() && input.contains(k) && input[k].is_string() ? input[k].get<std::string>() : std::string(); };
    Card card(width - 8, pal.cardBg);
    {
        RightMargin rm(card.pad);
        bool showAll = oc.selectable.count(-i - 1) > 0;  // clé négative : « tout afficher » des outils
        if (e.toolName == "Edit" || e.toolName == "MultiEdit") {
            ui::plainText(str("file_path"), pal.dim);
            if (input.contains("edits") && input["edits"].is_array()) {
                for (auto& ed : input["edits"])
                    diffView(fontMono, ed.value("old_string", ""), ed.value("new_string", ""));
            } else {
                diffView(fontMono, str("old_string"), str("new_string"));
            }
        } else if (e.toolName == "Write") {
            ui::plainText(str("file_path"), pal.dim);
            monoText(fontMono, str("content"), 25, &showAll, &pal.diffAdd);
        } else if (e.toolName == "Bash" || e.toolName == "PowerShell") {
            if (!str("description").empty()) ui::plainText(str("description"), pal.dim);
            monoText(fontMono, (e.toolName == "Bash" ? "$ " : "PS> ") + str("command"), 30, nullptr, &pal.codeText);
        } else if (e.toolName == "TodoWrite" && input.contains("todos")) {
            for (auto& t : input["todos"]) {
                std::string st = t.value("status", "");
                ImVec4 c = st == "completed" ? pal.ok : st == "in_progress" ? pal.warn : pal.dim;
                ImGui::TextColored(c, "%s", st == "completed" ? "☑" : st == "in_progress" ? "◐" : "☐");
                ImGui::SameLine();
                ImGui::PushTextWrapPos(0.0f);
                ui::plainText(t.value("content", ""));
                ImGui::PopTextWrapPos();
            }
        } else if (e.toolName == "Task" || e.toolName == "Agent") {
            ImGui::TextDisabled("Sous-agent : %s", str("subagent_type").empty() ? "général" : str("subagent_type").c_str());
            ImGui::PushTextWrapPos(0.0f);
            ui::plainText(util::truncateUtf8(str("prompt"), 1500));
            ImGui::PopTextWrapPos();
            ImGui::SeparatorText("Activité");
            for (auto& x : s.entries) {
                if (x.parentToolUseId != e.toolUseId) continue;
                if (x.kind == EntryKind::ToolUse)
                    ImGui::TextColored(x.toolError ? pal.err : pal.dim, "%s %s", x.toolError ? "✗" : "✓", x.text.c_str());
                else if (x.kind == EntryKind::Assistant && !x.text.empty()) {
                    ImGui::PushTextWrapPos(0.0f);
                    ui::plainText(util::truncateUtf8(x.text, 600));
                    ImGui::PopTextWrapPos();
                }
            }
        } else {
            monoText(fontMono, e.toolInput, 20, &showAll);
        }
        if (!e.toolResult.empty()) {
            ImGui::Dummy(ImVec2(0, 2));
            ImGui::TextColored(e.toolError ? pal.err : pal.dim, e.toolError ? "Erreur" : "Résultat");
            ImGui::SameLine();
            if (ImGui::SmallButton("Copier##res")) ImGui::SetClipboardText(e.toolResult.c_str());
            monoText(fontMono, e.toolResult, 14, &showAll, e.toolError ? &pal.err : nullptr);
        } else if (running) {
            ImGui::TextColored(pal.warn, "En cours…");
        }
        drawMediaRow(e.media, s.localId);
        if (e.toolName == "Read" && !e.toolError && claude::artifactHasPicture(claude::artifactKind(str("file_path"))))
            drawMediaRow({str("file_path")}, s.localId);
        if (showAll) oc.selectable.insert(-i - 1);
    }
    card.end();
}

}  // namespace app
