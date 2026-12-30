// Palette de commandes (Ctrl+K, Cmd+K sous macOS) : contenu et affichage. Recherche : app/PaletteModel.
#include <algorithm>

#include <SDL3/SDL.h>
#include <imgui.h>
#include <imgui_internal.h>
#include <imgui_stdlib.h>

#include "util/Shortcuts.h"
#include "app/ClickProbe.h"
#include "app/App.h"
#include "app/OrchSettingsModel.h"
#include "claude/Models.h"
#include "ui/Theme.h"
#include "util/Paths.h"
#include "util/Strings.h"

namespace app {

namespace {
constexpr const char* kPopupName = "##palette";

const char* groupName(orchpage::Group g) {
    switch (g) {
        case orchpage::Group::Goal: return "Objectif et budget";
        case orchpage::Group::Models: return "Modèles";
        case orchpage::Group::Exec: return "Exécution";
        case orchpage::Group::Economy: return "Économie";
    }
    return "";
}

// Une ligne : libellé, précision (ou raison du blocage) en gris, nature et raccourci à droite.
bool row(const palette::Item& it, bool selected, float height) {
    const auto& pal = ui::palette();
    const ImGuiStyle& st = ImGui::GetStyle();
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const float width = ImGui::GetContentRegionAvail().x;
    ImGui::PushID(it.id.c_str());
    const bool clicked = ImGui::Selectable("##row", selected, ImGuiSelectableFlags_NoAutoClosePopups, ImVec2(width, height));
    app::probe::name(it.label.c_str());  // essais de vrais clics : la ligne est dessinée à la main
    ImGui::PopID();
    const bool blocked = !it.blocked.empty();
    const std::string side = blocked ? it.blocked : it.detail;
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
        ImGui::SetTooltip("%s%s%s", it.label.c_str(), side.empty() ? "" : "\n", side.c_str());

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float pad = st.ItemSpacing.x;
    const float y = at.y + (height - ImGui::GetTextLineHeight()) * 0.5f;
    const std::string keys = util::shortcutText(it.shortcut);
    const char* kind = it.id == palette::kAskId || it.id == palette::kDelegateId ? "" : palette::kindName(it.kind);
    float right = at.x + width - pad;
    auto put = [&](const char* text) {
        if (!*text) return;
        right -= ImGui::CalcTextSize(text).x;
        dl->AddText(ImVec2(right, y), ui::col(pal.dim), text);
        right -= pad * 2;
    };
    put(keys.c_str());
    put(kind);
    float x = at.x + pad;
    auto clipped = [&](const std::string& text, const ImVec4& color) {
        if (right - x < ImGui::GetFontSize() * 2) return;
        const ImVec2 size = ImGui::CalcTextSize(text.c_str());
        ImGui::PushStyleColor(ImGuiCol_Text, color);
        ImGui::RenderTextEllipsis(dl, ImVec2(x, y), ImVec2(right, y + size.y), right, text.c_str(),
                                  text.c_str() + text.size(), &size);
        ImGui::PopStyleColor();
        x += std::min(size.x, right - x) + pad * 2;
    };
    clipped(it.label, blocked ? pal.dim : ImGui::GetStyleColorVec4(ImGuiCol_Text));
    clipped(side, blocked ? pal.warn : pal.dim);
    return clicked;
}
}  // namespace

void App::openPalette(const std::string& query) {
    if (palette_.open || ImGui::GetTopMostPopupModal()) return;  // une fenêtre attend déjà une réponse
    ImGuiContext& g = *ImGui::GetCurrentContext();
    // Seul un champ de saisie est réactivé ensuite : réactiver un bouton l'actionnerait.
    palette_.focusItem = g.ActiveId && g.InputTextState.ID == g.ActiveId ? g.ActiveId : 0;
    palette_.focusWindow = g.NavWindow ? g.NavWindow->Name : "";
    palette_.restore = false;
    palette_.query = query;
    palette_.selected = 0;
    palette_.open = palette_.appearing = true;
    buildPaletteItems();
    searchPalette();
}

void App::searchPalette() {
    palette_.results = palette::rank(palette_.items, palette_.query, palette_.recent);
    palette_.shown.clear();
    for (int i : palette_.results) palette_.shown.push_back(palette_.items[i]);
    palette_.noMatch = palette_.shown.empty();
    if (palette_.noMatch) {
        const std::string text = util::trim(palette_.query);
        for (palette::Item& it : palette::fallbacks(text)) {
            if (it.id == palette::kAskId)
                it.run = [this, text] {
                    OpenConversation* oc = newConversation(defaultFolder());
                    if (!oc) return;
                    oc->draft = text;
                    oc->cursorToEnd = true;
                    focusConversation(indexOfConversation(oc->session->localId));
                };
            else
                it.run = [this, text] { paletteDelegate(text); };
            palette_.shown.push_back(std::move(it));
        }
    }
    palette_.selected = 0;
    palette_.scroll = true;
}

// Formulaire « Déléguer » (il vit sur le tableau de bord), prérempli et non lancé.
void App::paletteDelegate(const std::string& text) {
    std::vector<DashRequest> requests;
    std::vector<DashWork> works;
    dashCollect(requests, works);
    if (dash_) SDL_RaiseWindow(dash_->window);
    else page_ = 1;
    openDelegateForm(dash_ != nullptr, works);
    if (text.empty()) return;
    DelegateDraft& d = delegate_.drafts[delegate_.project];
    d.objective = d.typed && !d.objective.empty() ? d.objective + "\n" + text : text;
    d.typed = true;
    d.suggest = false;
    delegateRefresh();
}

void App::buildPaletteItems() {
    using palette::Item;
    using palette::Kind;
    auto& items = palette_.items;
    items.clear();
    auto add = [&](Kind kind, std::string id, std::string label, std::function<void()> run) -> Item& {
        Item it;
        it.kind = kind;
        it.id = std::move(id);
        it.label = std::move(label);
        it.run = std::move(run);
        items.push_back(std::move(it));
        return items.back();
    };
    auto with = [](Item& it, const char* shortcut, const char* keywords, int suggest = 0) {
        it.shortcut = shortcut;
        it.keywords = keywords;
        it.suggest = suggest;
    };
    OpenConversation* oc = active();
    claude::ClaudeSession* s = oc ? oc->session.get() : nullptr;
    const std::string none = s ? "" : "Aucune conversation affichée.";
    const std::string convId = s ? s->localId : std::string();
    // La conversation visée est retrouvée au moment d'agir : elle a pu se fermer entre-temps.
    auto onConv = [this, convId](std::function<void(OpenConversation&)> f) {
        return std::function<void()>([this, convId, f] {
            if (const int i = indexOfConversation(convId); i >= 0) f(*open_[i]);
        });
    };

    // Pages
    with(add(Kind::Page, "page:cockpit", "Cockpit", [this] { page_ = 0; }), "Ctrl+1", "conversations discussion accueil");
    with(add(Kind::Page, "page:dashboard", "Tableau de bord", [this] {
             if (dash_) SDL_RaiseWindow(dash_->window);
             else page_ = 1;
         }), "Ctrl+2", "travaux demandes suivi", 60);
    with(add(Kind::Page, "page:orchestrator", "Orchestrateur", [this] { openOrchestratorPage(); }), "Ctrl+3",
         "agents automatiques équipe", 59);
    with(add(Kind::Page, "page:designer", "Designer", [this] { page_ = 3; }), "Ctrl+4", "concevoir projet équipe");
    with(add(Kind::Page, "page:accounts", "Comptes", [this] { page_ = 4; }), "Ctrl+5", "ia budgets abonnements fournisseurs");
    with(add(Kind::Page, "page:detached", "Tableau de bord dans une fenêtre séparée", [this] {
             if (dash_) closeDashboardWindow();
             else openDashboardWindow();
         }), "Ctrl+Maj+D", "détacher deuxième écran");

    // Panneaux et fenêtres
    with(add(Kind::Panel, "panel:projects", "Projets", [this] {
             page_ = 0;
             showWorkspace_ = projectsPinned_ = true;
             projectsOverlay_ = false;
         }), "", "arbre dossiers");
    with(add(Kind::Panel, "panel:inspector", "Inspecteur", [this] { page_ = 0, showInspector_ = true; }), "", "détails notes");
    with(add(Kind::Panel, "panel:usage", "Usage", [this] { page_ = 0, showUsage_ = true; }), "", "quota limites consommation");
    with(add(Kind::Panel, "panel:log", "Journal du CLI", [this] { page_ = 0, showLog_ = true; }), "", "erreurs log");
    with(add(Kind::Panel, "panel:shortcuts", "Raccourcis clavier", [this] { showShortcuts_ = true; }), "F1", "touches aide");
    with(add(Kind::Panel, "panel:guide", "Guide de démarrage", [this] { showGuide_ = true; }), "Maj+F1", "aide mode d'emploi");
    with(add(Kind::Panel, "panel:tour", "Visite guidée de l'interface", [this] { startTour(); }), "", "aide tutoriel");
    with(add(Kind::Panel, "panel:about", "À propos", [this] { showAbout_ = true; }), "", "version");

    // Actions
    with(add(Kind::Action, "new", "Nouvelle conversation", [this] {
             newConversation(nullptr);
             page_ = 0;
         }), "Ctrl+N", "discussion question chat", 90);
    with(add(Kind::Action, "delegate", "Déléguer un travail", [this] { paletteDelegate({}); }), "",
         "confier délégation objectif agents lancer orchestration", 89);
    with(add(Kind::Action, "newProject", "Nouveau projet…", [this] { openNewProject_ = true; }), "", "créer dossier");
    with(add(Kind::Action, "schedule", "Tâches planifiées", [this] { showSchedule_ = true; }), "",
         "programmer horaire récurrent automatique chaque jour");
    with(add(Kind::Action, "import", "Importer…", [this] { openImport(); }), "", "reprendre claude.ai terminal archive zip");
    with(add(Kind::Action, "saveAll", "Tout enregistrer", [this] {
             saveAll();
             settings_.save(settingsPath_);
             toast("Enregistré.");
         }), "Ctrl+S", "sauvegarder");
    with(add(Kind::Action, "usageRefresh", "Actualiser l'usage", [this] { refreshUsage(false); }), "", "quota mesure");
    with(add(Kind::Action, "resetLayout", "Réinitialiser la disposition", [this] {
             page_ = 0;
             resetLayout_ = showWorkspace_ = true;
             showInspector_ = showUsage_ = showConfig_ = false;
         }), "", "panneaux fenêtres");
    with(add(Kind::Action, "simple", "Mode simplifié", [this] { setSimpleMode(true); }), "",
         "accessible grands caractères clavier une chose à la fois");
    with(add(Kind::Action, "quit", "Quitter", [this] { requestQuit(); }), settings_.closeToTray ? "" : "Alt+F4", "fermer l'application");

    auto convAction = [&](const char* id, const char* label, const char* shortcut, const char* keywords,
                          const std::string& blocked, std::function<void(OpenConversation&)> f) {
        Item& it = add(Kind::Action, id, label, onConv(std::move(f)));
        with(it, shortcut, keywords);
        it.blocked = blocked;
    };
    const bool busy = s && s->state == claude::SessionState::Busy;
    convAction("interrupt", "Interrompre Claude", "Échap", "arrêter stop", !s ? none : busy ? "" : "Claude ne répond pas.",
               [](OpenConversation& c) { c.session->interrupt(); });
    convAction("restart", "Redémarrer la session", "", "relancer", none,
               [](OpenConversation& c) { c.session->restart(); });
    convAction("compact", "Résumer le début de la discussion (/compact)", "", "compacter contexte mémoire", none, [this](OpenConversation& c) {
        c.draft = "/compact";
        sendDraft(c);
    });
    convAction("recap", "Générer le résumé", "Ctrl+Maj+R", "récap récapitulatif", none,
               [this](OpenConversation& c) { requestRecap(c.session->localId); });
    convAction("copyLast", "Copier la dernière réponse", "Ctrl+Maj+C", "presse-papiers", none, [this](OpenConversation& c) {
        for (auto it = c.session->entries.rbegin(); it != c.session->entries.rend(); ++it)
            if (it->kind == claude::EntryKind::Assistant && it->parentToolUseId.empty()) {
                ImGui::SetClipboardText(it->text.c_str());
                toast("Dernière réponse copiée.");
                break;
            }
    });
    convAction("review", "Relire les modifications", "", "diff différences commentaires commit push envoyer pull request git", none,
               [this](OpenConversation& c) { page_ = 0, openReview(c); });
    convAction("duplicate", "Dupliquer la conversation", "", "copie bifurquer fork autre piste",
               !s ? none : conversationActionBlocked(*oc), [this](OpenConversation& c) { duplicateConversation(c.session->localId); });
    convAction("export", "Exporter la conversation (Markdown)", "", "enregistrer fichier", none,
               [this](OpenConversation& c) { exportMarkdown(c); });
    convAction("close", "Fermer l'onglet", "Ctrl+W", "conversation", none,
               [this](OpenConversation& c) { closeConversation(indexOfConversation(c.session->localId)); });

    // Modèle et effort de la conversation affichée
    for (const auto& f : claude::modelFamilies()) {
        const std::string alias = f.alias;
        Item& it = add(Kind::Action, "model:" + alias, "Modèle : " + claude::familyLabel(f),
                       onConv([alias](OpenConversation& c) { c.session->setModel(alias); }));
        it.keywords = "changer de modèle " + alias;
        it.blocked = !s ? none : modelUsable(alias) ? "" : "Modèle non inclus dans votre abonnement.";
    }
    for (const auto& ch : claude::effortChoices()) {
        const std::string value = ch.value;
        Item& it = add(Kind::Action, "effort:" + value, std::string("Réflexion : ") + ch.label,
                       onConv([value](OpenConversation& c) {
                           claude::SessionConfig cfg = c.session->config;
                           cfg.effort = value;
                           c.session->applyConfig(cfg);
                       }));
        it.keywords = "changer effort";
        it.blocked = none;
    }
    static const char* themes[] = {"sombre", "clair", "crépuscule"};
    for (int i = 0; i < 3; ++i) {
        Item& it = add(Kind::Action, "look:" + std::to_string(i), std::string("Apparence : thème ") + themes[i], [this, i] {
            settings_.theme = i;
            applyTheme();
            for (auto& o : open_) o->cache.clear();
        });
        it.keywords = "changer couleurs";
    }

    // Sections de la Configuration (mêmes rangs que ConfigPanel.cpp)
    static const std::pair<const char*, const char*> sections[] = {
        {"Modèle", "réflexion effort style"},
        {"Mode", "permissions autorisations plan"},
        {"Outils", "autorisations mcp"},
        {"Instructions", "consignes permanentes prompt système"},
        {"Avancé", "dossiers budget ligne de commande"},
        {"Général", "claude code projets comportement facturation clé api mises à jour"},
        {"Performances", "énergie fluidité carte graphique animations"},
        {"Apparence", "thème police taille du texte densité messages"},
    };
    for (int i = 0; i < (int)std::size(sections); ++i) {
        Item& it = add(Kind::Setting, "config:" + std::to_string(i), std::string("Configuration : ") + sections[i].first,
                       [this, i] {
                           showConfig_ = true, configTab_ = i, page_ = 0;
                           ImGui::SetWindowFocus("Configuration");
                       });
        with(it, i == 0 ? "Ctrl+," : "", sections[i].second, i == 0 ? 50 : 0);
    }

    // Réglages de l'orchestrateur (catalogue de la page)
    for (const orchpage::Entry& e : orchpage::entries()) {
        const std::string label = e.label;
        Item& it = add(Kind::Setting, std::string("orch:") + e.id, label, [this, label] {
            openOrchestratorPage();
            orchSettingsTab_ = 0;
            orchSettingsSearch_ = label;
        });
        it.detail = std::string("Orchestrateur › ") + groupName(e.group);
        it.keywords = orchpage::searchText(e);
        if (!orch_) it.blocked = "Ouvrez d'abord un projet sur la page Orchestrateur.";
    }

    // Projets, thèmes et agents, conversations
    std::vector<std::pair<int64_t, Item>> convs;
    std::set<std::string> listed;
    std::function<void(ws::Folder&, const std::string&)> walk = [&](ws::Folder& f, const std::string& where) {
        for (const auto& chain : ws::conversationChains(f)) {
            const ws::ConversationMeta& m = *chain.latest();
            Item it;
            it.kind = Kind::Conversation;
            it.id = "conv:" + m.id;
            it.label = m.title.empty() ? "Sans titre" : m.title;
            it.detail = where;
            const std::string id = m.id;
            it.run = [this, id] {
                if (OpenConversation* c = openConversation(id); c && !isOrchBrain(id))
                    focusConversation(indexOfConversation(c->session->localId));
            };
            listed.insert(m.id);
            convs.push_back({m.updated, std::move(it)});
        }
        for (auto& child : f.children) {
            const std::string path = util::pathToUtf8(child->path);
            bool agent = false;
            if (ws::Folder* p = child->project(); p && !child->archive && projectOrchestrated(p))
                for (ws::Folder* a : p->agents()) agent |= a == child.get();
            Item& it = add(agent ? Kind::Agent : Kind::Theme, "folder:" + path, child->name,
                           [this, path] { paletteShowFolder(path); });
            it.detail = where;
            walk(*child, where + " › " + child->name);
        }
    };
    for (auto& p : workspace_.projects()) {
        const std::string path = util::pathToUtf8(p->path);
        add(Kind::Project, "folder:" + path, p->name, [this, path] { paletteShowFolder(path); });
        if (projectOrchestrated(p.get())) {
            Item& it = add(Kind::Page, "orchpage:" + path, "Orchestrateur de " + p->name, [this, path] {
                if (ws::Folder* f = workspace_.findFolderByPath(util::pathFromUtf8(path))) openProjectOrchestrator(f);
            });
            it.keywords = "agents équipe discussion";
        }
        if (p->name != "Divers") {
            Item& it = add(Kind::Action, "exportProject:" + path, "Exporter le projet " + p->name, [this, path] {
                if (ws::Folder* f = workspace_.findFolderByPath(util::pathFromUtf8(path))) openProjectExport(f);
            });
            it.keywords = "archive zip transfert autre ordinateur";
        }
        walk(*p, p->name);
    }
    // Conversations ouvertes pas encore enregistrées
    for (auto& o : open_) {
        const std::string id = o->session->localId;
        if (o->hiddenTab || listed.count(id) || isOrchBrain(id)) continue;
        Item it;
        it.kind = Kind::Conversation;
        it.id = "conv:" + id;
        it.label = o->session->title.empty() ? "Sans titre" : o->session->title;
        it.detail = "ouverte";
        it.run = [this, id] { focusConversation(indexOfConversation(id)); };
        convs.push_back({util::nowUnix(), std::move(it)});
    }
    // Les plus récentes d'abord (à note égale) ; les trois premières sont proposées d'emblée.
    std::stable_sort(convs.begin(), convs.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    int suggest = 80;
    for (auto& [when, it] : convs) {
        if (suggest > 77 && "conv:" + convId != it.id) it.suggest = suggest--;
        items.push_back(std::move(it));
    }
}

// Projet, thème ou agent : montré dans le panneau Projets, avec l'Inspecteur.
void App::paletteShowFolder(const std::string& path) {
    page_ = 0;
    selectedFolder_ = path;
    selectedConv_.clear();
    selectedFile_.clear();
    showWorkspace_ = showInspector_ = true;
    if (projectsCollapsed()) projectsOverlay_ = projectsOverlayNew_ = true;
}

void App::drawPalette() {
    if (palette_.restore) {  // l'image d'après la fermeture : le clavier revient là où il était
        palette_.restore = false;
        if (ImGuiWindow* w = ImGui::FindWindowByName(palette_.focusWindow.c_str()); w && w->WasActive)
            ImGui::FocusWindow(w);
        if (palette_.focusItem) {
            ImGui::ActivateItemByID(palette_.focusItem);
            ImGui::GetCurrentContext()->NavNextActivateFlags =
                ImGuiActivateFlags_PreferInput | ImGuiActivateFlags_TryToPreserveState;
        }
    }
    if (palette_.request) {
        palette_.request = false;
        openPalette(palette_.query);
    }
    if (!palette_.open) return;
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    const float fs = ImGui::GetFontSize();
    const float width = std::min(fs * 42, vp->WorkSize.x - fs * 2);
    ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + (vp->WorkSize.x - width) * 0.5f, vp->WorkPos.y + fs * 2));
    ImGui::SetNextWindowSize(ImVec2(width, 0));
    if (palette_.appearing) ImGui::OpenPopup(kPopupName);
    if (!ImGui::BeginPopupModal(kPopupName, nullptr,
                                ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                                    ImGuiWindowFlags_NoSavedSettings)) {
        palette_.open = false;  // fermée par une autre fenêtre
        return;
    }
    if (palette_.appearing || !ImGui::IsAnyItemActive()) ImGui::SetKeyboardFocusHere();
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::InputTextWithHint("##q", "Page, projet, conversation, commande, réglage…", &palette_.query)) searchPalette();

    const int count = (int)palette_.shown.size();
    int run = -1;
    if (ImGui::IsKeyPressed(ImGuiKey_DownArrow)) palette_.selected = palette::step(palette_.selected, 1, count), palette_.scroll = true;
    if (ImGui::IsKeyPressed(ImGuiKey_UpArrow)) palette_.selected = palette::step(palette_.selected, -1, count), palette_.scroll = true;
    if (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false)) run = palette_.selected;

    if (palette_.noMatch) ImGui::TextDisabled("Aucun résultat.");
    const float rowH = ImGui::GetTextLineHeight() + ImGui::GetStyle().FramePadding.y * 2;
    const float step = rowH + ImGui::GetStyle().ItemSpacing.y;
    const float listH = std::min(step * std::max(count, 1), std::max(step * 3, vp->WorkSize.y * 0.6f));
    if (count && ImGui::BeginChild("##results", ImVec2(0, listH), ImGuiChildFlags_None, ImGuiWindowFlags_NoNav)) {
        const bool moved = ImGui::GetIO().MouseDelta.x != 0 || ImGui::GetIO().MouseDelta.y != 0;
        for (int i = 0; i < count; ++i) {
            if (row(palette_.shown[i], i == palette_.selected, rowH)) run = i;
            if (moved && ImGui::IsItemHovered()) palette_.selected = i;
            if (palette_.scroll && i == palette_.selected) ImGui::SetScrollHereY(i == 0 ? 0.0f : 0.5f);
        }
        palette_.scroll = false;
    }
    if (count) ImGui::EndChild();

    std::function<void()> action;
    bool close = ImGui::IsKeyPressed(ImGuiKey_Escape, false) ||
                 (!palette_.appearing && ImGui::IsMouseClicked(0) &&
                  !ImGui::IsWindowHovered(ImGuiHoveredFlags_RootAndChildWindows | ImGuiHoveredFlags_AllowWhenBlockedByActiveItem));
    if (close) palette_.restore = true;
    else if (run >= 0 && run < count && palette_.shown[run].blocked.empty()) {
        action = palette_.shown[run].run;
        const std::string& id = palette_.shown[run].id;
        if (id != palette::kAskId && id != palette::kDelegateId) palette::remember(palette_.recent, id);
        close = true;
    }
    if (close) {
        ImGui::CloseCurrentPopup();
        palette_.open = false;
    }
    palette_.appearing = false;
    ImGui::EndPopup();
    if (action) action();  // hors de la palette : l'action peut ouvrir sa propre fenêtre
}

}  // namespace app
