#pragma once
// Application ClaudeDesk : fenêtre SDL3 + Dear ImGui (docking), onglets de
// conversations, panneaux d'usage / configuration / espace de travail.
#include <deque>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#include <imgui.h>

#include "app/StepModel.h"
#include "app/PaletteModel.h"
#include "app/Settings.h"
#include "app/VersionSwitch.h"
#include "app/OrchResults.h"
#include "app/OrchSettingsModel.h"
#include "claude/Artifacts.h"
#include "claude/Auth.h"
#include "claude/ChildEnv.h"
#include "claude/ClaudeSession.h"
#include "claude/CliUpdate.h"
#include "claude/Designer.h"
#include "claude/History.h"
#include "claude/LocalRuntime.h"
#include "claude/OneShot.h"
#include "app/DashModel.h"
#include "app/Schedule.h"
#include "app/DashSaved.h"
#include "claude/OrchRuns.h"
#include "ui/PublishCard.h"
#include "claude/Orchestrator.h"
#include "claude/ProjectKind.h"
#include "claude/UsageTracker.h"
#include "providers/Hub.h"
#include "ui/Markdown.h"
#include "ui/Preview.h"
#include "ui/VideoPlayer.h"
#include "workspace/Workspace.h"

struct SDL_Window;
struct SDL_Renderer;
struct SDL_Texture;
struct SDL_Tray;
struct SDL_TrayEntry;
struct ImFont;
struct ImGuiContext;

namespace app {

struct TransferUi;  // TransferPanel.cpp
struct ResumeUi;    // ResumePanel.cpp
struct ReviewUi;    // ReviewPanel.cpp

// Vues de la fenêtre « Importer » : choix de la source, discussions de cet ordinateur, export claude.ai, projet ClaudeDesk.
enum class ImportView { Home, Claude, Chat, Archive };

// Cache de rendu d'une entrée (markdown analysé + hauteur mesurée).
struct EntryCache {
    double appear = -1;   // 0 : à animer à la première apparition ; >0 : instant d'apparition ; -1 : pas d'animation
    size_t textLen = (size_t)-1;
    bool streaming = false;
    std::vector<ui::MdBlock> blocks;
    float height = 0, width = 0;
    // Discussion de l'orchestrateur : réponse découpée en texte libre / directives (cartes).
    size_t segLen = (size_t)-1;
    std::vector<claude::TextSegment> segs;
    std::vector<std::vector<ui::MdBlock>> segBlocks;
};

// Polices d'un contexte ImGui (chaque fenêtre système a son propre atlas).
struct FontSet {
    ImFont* italic = nullptr;
    ImFont* ui = nullptr;
    ImFont* bold = nullptr;
    ImFont* mono = nullptr;
};

// Deuxième fenêtre système (tableau de bord détaché) : son propre contexte ImGui.
struct SecondaryWindow {
    SDL_Window* window = nullptr;
    SDL_Renderer* renderer = nullptr;
    ImGuiContext* ctx = nullptr;
    FontSet fonts;
    bool closeRequested = false;
    int themeApplied = -1;
    int fontRendererApplied = -1;
};

// Une ligne « travail » : orchestration (chargée ou seulement enregistrée) ou conversation.
struct DashWork {
    std::string key, project;  // project : chemin du projet de l'orchestration
    std::string name, info, state, tail;
    const char* icon = "·";
    int tone = 0;  // 0 au repos, 1 travaille, 2 attend, 3 fini, 4 erreur
};

// Journal d'activité, toutes conversations confondues (tableau de bord).
enum class ActivityKind { Info, Tool, Attention, Done, Error };
struct ActivityEvent {
    int64_t time = 0;
    std::string convId;
    std::string title;
    std::string text;
    ActivityKind kind = ActivityKind::Info;
};

// Résultats d'un tour (images, documents…), affichés sous sa dernière entrée (ArtifactsView.cpp).
struct TurnArtifacts {
    std::vector<claude::Artifact> items;
    int last = -1;
    size_t sig = 0;
    double at = -1e9;
    bool final = false;    // relevé après la fin du tour : ordre figé, seuls les fichiers supprimés en sortent
    bool reports = false;  // discussion d'orchestration : jamais de vignettes sous les tours
    int toSee = -1;        // discussion d'orchestration : résultats « À voir » du tour (-1 : pas compté)
    uint64_t toSeeRev = 0;  // tri pour lequel il a été compté
    std::vector<claude::Artifact> shown;  // tour fini d'une conversation ordinaire : « À voir », en ordre d'arrivée
    int work = 0;                         // ses fichiers de travail
    uint64_t sortRev = 0;                 // choix pris en compte
};

struct ConversationSort {  // résultats triés d'une conversation, refaits quand la liste des fichiers change
    std::string sig;
    std::vector<claude::SortedArtifact> files;
};

struct OpenConversation {
    std::unique_ptr<claude::ClaudeSession> session;
    std::string folderPath;            // dossier de l'espace de travail (UTF-8)
    ws::ConversationMeta meta;         // récap, statut, épingle…
    bool injectContext = true;
    // Onglet fermé alors qu'un agent de l'orchestrateur y travaille : la conversation continue sans onglet
    // (l'orchestrateur la suit toujours) ; elle revient si on la rouvre, et se libère une fois inutile.
    bool hiddenTab = false;

    // Éditeur
    std::string draft;
    float scrollKeys = 0;  // défilement demandé au clavier en lecture
    std::vector<claude::ImageAttachment> attachments;
    bool focusEditor = true;
    bool cursorToEnd = false;
    std::string replaceDraft;          // remplacement demandé du texte de l'éditeur (via callback)
    bool hasReplace = false;
    int historyIndex = -1;
    float editorHeight = 130.0f;
    float quickBarHeight = 0;           // hauteur mesurée de la barre sous le fil (puces qui passent à la ligne)
    float permPanelHeight = 0;
    int slashSelection = 0;

    // Vue
    int hoveredEntry = -1;
    float scrollTarget = 1e9f;          // défilement fluide : position visée
    float scrollSetLast = -1;           // dernière position imposée (détecte la barre de défilement)
    bool scrollInit = false;
    bool scrollToBottom = true;
    bool stickToBottom = true;
    std::string search;
    bool showSearch = false;
    bool focusSearch = false;
    std::set<int> selectable;          // entrées affichées en mode « sélection de texte » (clés < 0 : « tout afficher » des outils)
    ui::TextSelection textSel;         // sélection à la souris dans le rendu des messages (owner = index de l'entrée)
    bool hasTextSelection() const { return !selectable.empty() && *selectable.rbegin() >= 0; }
    void clearTextSelection() { selectable.erase(selectable.lower_bound(0), selectable.end()); }
    std::set<int> expanded;            // outils / réflexions dépliés
    std::set<int> collapsedOverride;   // outils repliés alors que « tout déplier » est actif
    std::vector<EntryCache> cache;
    std::map<int, TurnArtifacts> turnArtifacts;  // clé : première entrée du tour
    double lastSave = 0;
    bool wasBusy = false;

    // Tableau de bord
    size_t seenEntries = (size_t)-1;   // pour le journal d'activité (-1 : pas encore initialisé)
    size_t seenPermissions = 0;

    std::set<std::string> touched;     // fichiers modifiés par la conversation (App::touchedCount)
    size_t touchedAt = 0;              // entrées déjà lues

    std::vector<claude::Artifact> allArtifacts;  // toute la conversation (galerie), les plus récents d'abord
    double allArtifactsAt = -1e9;
    size_t allArtifactsSig = 0;

    // Permission / question en cours d'édition
    std::string denyReason;
    std::unordered_map<std::string, std::string> answers;        // question -> réponse
    std::unordered_map<std::string, std::string> otherAnswers;   // question -> texte « Autre »
    ConversationSort sortedResults;
};
// Arrête les sessions au repos (elles reprennent au prochain message) ; vrai s'il reste un tour en cours (LoginPanel.cpp).
bool restartIdleSessions(std::vector<std::unique_ptr<OpenConversation>>& open);

struct Toast {
    std::string text;
    double until;
    bool error;
    double start = 0;
    bool inPage = false, inDetached = false;  // demande annoncée déjà affichée : page, fenêtre détachée
};

// PermissionPanel.cpp : résumé d'une ligne d'une autorisation, et ce que « Toujours autoriser » ajouterait ("" sans).
std::string requestSummary(const claude::PermissionRequest& p);
std::string requestAlways(const claude::PermissionRequest& p);

class App {
public:
    int run(int argc, char** argv);
    // Redessine pendant le redimensionnement en direct (boucle modale de Windows), appelé depuis un event watch SDL.
    // Tick : minuteur de la boucle modale (dessine toujours) ; Resize : nouvelle taille (dessine si elle change) ;
    // Move : fenêtre déplacée (dessine à la cadence choisie).
    enum class LiveEvent { Tick, Resize, Move };
    void onLiveResize(uint32_t windowId, LiveEvent kind);
    // Barre de titre intégrée : zone sous le pointeur (SDL_HitTestResult), appelée par SDL_SetWindowHitTest.
    int titleHitTest(SDL_Window* win, int x, int y) const;

private:
    // --- Cycle de vie ---
    bool init();
    void shutdown();
    FontSet loadFonts();
    void applyFontLoader(bool force);
    void applyVSync();
    void restartApp();
    void useFonts(const FontSet& f);
    void applyTheme();
    void frame();
    bool inFrame_ = false;
    int drawnW_ = 0, drawnH_ = 0;  // taille (pixels) de la dernière image dessinée
    uint64_t frameStartNs_ = 0;    // début de la dernière image (cadence pendant un déplacement)
    void buildDefaultLayout(unsigned int dockId);
    void processAsyncResults();

    // --- Palette de commandes (ui/CommandPalette.cpp ; recherche : app/PaletteModel) ---
    struct PaletteState {
        bool request = false, open = false, appearing = false, scroll = false, noMatch = false, restore = false;
        std::string query;
        std::vector<palette::Item> items, shown;  // tout, construit à l'ouverture ; lignes affichées
        std::vector<int> results;
        int selected = 0;
        std::vector<std::string> recent;          // entrées choisies pendant cette session
        unsigned int focusItem = 0;               // où était le clavier avant l'ouverture
        std::string focusWindow;
    } palette_;
    void openPalette(const std::string& query = {});
    void buildPaletteItems();
    void searchPalette();
    void drawPalette();
    void paletteDelegate(const std::string& text);
    void paletteShowFolder(const std::string& path);

    // --- Panneaux (ui/*.cpp) ---
    void drawMenuBar();                       // AppMenus.cpp
    void drawStatusBar();                     // AppMenus.cpp
    void drawShortcutsWindow();               // AppMenus.cpp
    void drawAboutWindow();                   // AppMenus.cpp
    void drawLogWindow();                     // AppMenus.cpp
    void drawNewProjectPopup();               // WorkspacePanel.cpp
    // Importer (ResumePanel.cpp) : UNE fenêtre pour toutes les sources. Toute entrée « Importer » passe par openImport.
    void openImport(ImportView view = ImportView::Home, bool intoFolder = false);
    bool importArchive(const std::string& zip);  // reconnaît l'archive (projet ClaudeDesk, export claude.ai) ; faux sinon
    void loadChatExport(const std::string& file);
    void drawImportHome();
    // Transfert de projets entre machines (TransferPanel.cpp, moteur workspace/ProjectTransfer) : fenêtre « Exporter le
    // projet » (analyse puis archive .zip en arrière-plan), et formulaire d'une archive dans la fenêtre « Importer ».
    // `autoPath` / `autoStart` : tests (--panel export:<zip>, import!:<zip>), sans boîte de dialogue ni clic.
    void openProjectExport(ws::Folder* project, const std::string& autoPath = {});
    void openProjectImport(const std::string& zip = {}, bool autoStart = false);
    void drawTransferWindow();
    void drawProjectImportForm(bool& open);
    void finishProjectImport();
    // Reprendre un projet mené dans l'application Claude (ResumePanel.cpp, moteur workspace/ProjectResume) : discussions,
    // historique rédigé par Claude, puis équipe proposée par le Designer. `project` : revenir sur un projet déjà importé.
    void openResume(ws::Folder* project = nullptr);
    bool resumeBusy() const;
    void tickResume();
    void resumeImport();
    void resumePrepare();
    void resumeUnderstand(bool skipFailed);
    void resumeStop(const std::string& why);
    bool resumeAsk(const std::string& label, const std::string& id, const std::string& model, const std::string& prompt,
                   std::function<void(claude::OneShot&)> done);
    void resumeExport(const std::string& dir);
    void resumeTeam();
    void drawResumeWindow();
    void drawResumeSources();
    void drawResumeHistory();
    void drawResumeTeam();
    void setupResumeTest();
    void drawWorkspacePanel();                // WorkspacePanel.cpp
    void drawProjectsBody();                  // contenu de Projets (panneau ancré ou volet en fenêtre étroite)
    void drawProjectsOverlay();               // WorkspacePanel.cpp : Projets par-dessus, fenêtre étroite
    void drawSelectionBar();                  // « Reprendre » et « Détails » sous l'arbre, Inspecteur fermé
    bool narrow() const;                      // App.cpp : fenêtre principale trop étroite pour Projets ancré
    bool projectsCollapsed() const;           // Projets replié en bouton
    void drawFolderNode(ws::Folder* f);       // WorkspacePanel.cpp
    // Ligne d'une conversation. Session d'une suite : `session` = son rang (1 = la plus ancienne) sur `sessions` ;
    // la dernière d'une suite se déplie sur les sessions précédentes : renvoie true si dépliée (TreePop à faire).
    // `label` remplace le titre affiché. Renvoie false (sans TreePop à faire) si la conversation a été supprimée.
    bool drawConversationItem(ws::Folder* f, ws::ConversationMeta& m, int session = 0, int sessions = 0,
                              const std::string& label = {});
    // Une discussion (suite de sessions) : la session actuelle, dépliable sur les précédentes. Renvoie false si le
    // dossier a changé pendant le dessin (suppression, déplacement) : arrêter l'itération.
    bool drawChain(ws::Folder* f, const ws::ConversationChain& c, const std::string& label = {});
    // Projet orchestré : le nœud « Orchestrateur » et, en dessous, ses agents (thèmes) puis sa discussion.
    void drawOrchestratorNode(ws::Folder* project);
    void openProjectOrchestrator(ws::Folder* project);
    void drawInspector();                     // WorkspacePanel.cpp
    void drawMoveMenu(const std::string& convId, ws::Folder* f);
    // Panneau Projets : icônes, fichiers, explorateur du dossier de travail (WorkspacePanel.cpp)
    void drawWorkDirNode(ws::Folder* project);
    void drawDirListing(const std::string& dir, int depth);
    void drawFileItem(const std::string& path, ws::Folder* owner);  // owner : dossier de projet (null = dossier de travail)
    void drawFileInspector();
    void drawIconLegend();
    void addFilesTo(const std::string& folderPath, const std::vector<std::string>& files);
    bool dropOnProjects(float x, float y, const std::string& file);  // fichier lâché sur un dossier du panneau Projets
    bool projectOrchestrated(const ws::Folder* project);
    bool isAgentFolder(const ws::Folder* f);
    bool isBrainConversation(const ws::Folder* f, const ws::ConversationMeta& m);
    struct DirEntry {
        std::string name, path;
        bool dir = false;
    };
    struct DirListing {
        double time = -1e9;
        std::vector<DirEntry> entries;
        bool truncated = false;
    };
    std::map<std::string, DirListing> dirCache_;
    std::map<std::string, std::pair<double, bool>> orchFileCache_;  // projet → (vérifié à, a un _orchestrateur.json)
    struct DropZone {
        float x0, y0, x1, y1;
        std::string folder;
    };
    std::vector<DropZone> dropZones_;   // zones des dossiers du panneau Projets à la dernière image
    float projectsRect_[4] = {0, 0, 0, 0};
    std::string selectedFile_;          // fichier sélectionné (chemin UTF-8)
    std::string selectedFileOwner_;     // dossier de projet qui le contient ("" = dossier de travail)
    void drawConversationArea();              // ConversationView.cpp
    void drawConversation(OpenConversation& oc, bool reading = false);  // reading : fil et demandes, sans saisie
    StepState step_;          // StepPage.cpp
    void openStepPanel();
    void setSimpleMode(bool on);
    bool stepPageShown();
    void drawStepPage();
    void leaveStepPage(int page);
    void drawStepAnswer(std::string& keys);  // StepFlows.cpp
    void drawStepReply(std::string& keys);
    void drawStepGive(std::string& keys);
    void drawStepResults();
    void stepNextQuestion(OpenConversation& oc, const claude::PermissionRequest& p);
    // Contrôles avant départ, communs au formulaire « Déléguer » et aux écrans à une chose (lit le disque).
    std::string delegateBlockFor(const std::string& project, const DelegateDraft& draft, DelegatePreview& preview);
    void drawEntry(OpenConversation& oc, int index, float width);
    void drawToolEntry(OpenConversation& oc, int index, float width);
    void drawPromptEditor(OpenConversation& oc); // PromptEditor.cpp
    void drawQuickBar(OpenConversation& oc);     // PromptEditor.cpp
    void drawSlashPopup(OpenConversation& oc, const std::string& prefix);
    void drawWelcome();                       // ConversationView.cpp
    void drawUsagePanel();                    // UsagePanel.cpp
    void drawConfigWindow();                  // ConfigPanel.cpp
    void drawPermissionPanel(OpenConversation& oc);  // PermissionPanel.cpp
    // Options du tableau de bord : raccourcis Alt+A/T/R écrits sur les boutons, commande affichée en entier
    // (six lignes au plus).
    // Une demande en attente, réglable sur place (autorisation, question ou plan) : page Orchestrateur, tableau de
    // bord. `req` est une copie : répondre retire la demande de la session.
    void drawPendingRequest(OpenConversation& oc, const claude::PermissionRequest& req, const std::string& who,
                            bool dashboard = false);
    void answerRequest(OpenConversation& oc, const std::string& requestId, bool allow, bool always = false,
                       const std::string& reason = {});
    void drawRequestDetail(const claude::PermissionRequest& req);
    void drawQuestionFields(OpenConversation& oc, const claude::PermissionRequest& req);
    void sendQuestionAnswers(OpenConversation& oc, const claude::PermissionRequest& req);
    void demoRequests();  // --panel orchestrator:demandes / dashboard:demandes : demandes inventées (captures)
    void demoSeveral();   // --panel dashboard|a-vous|orchestrator:plusieurs : deux orchestrations inventées
    void drawPageSwitch();                    // Dashboard.cpp
    void drawFeedComposer(bool detached);     // FeedPage.cpp : le champ « Demander | Déléguer » du tableau de bord
    void feedSend(OpenConversation* target);  // nul : nouvelle discussion
    bool hasProject();  // hors « Divers » : ce à quoi un travail délégué peut aller
    ws::Folder* feedProject();                // projet visé par le champ
    void drawFeedDelegate(bool detached);     // « Déléguer » : budget, contrôles et « Démarrer »
    void drawFeedTeam(ws::Folder* f, bool detached);  // équipe du projet et « Plus de réglages… »
    void closeDelegateForm();                 // sans démarrer : la saisie revient au champ
    void drawDelegateBudget();                // budget du brouillon (formulaire et fil)
    // Puce « modèle, réflexion, mode » (PromptEditor.cpp) : celle de la discussion `oc`, sinon les choix de la prochaine.
    void drawSettingsChip(OpenConversation* oc, NextChoices* next, bool beside);
    void drawBypassConfirm(OpenConversation* oc, NextChoices* next);
    std::string pendingBypass_;               // conversation ("+" : la prochaine) qui attend la confirmation « Tout autoriser »
    struct FeedState {
        int filter = 0, mode = 0;  // Tout · À traiter · En cours · Résultats ; Demander | Déléguer
        std::string project;       // chemin UTF-8, "" : tous
        std::string open;          // élément déplié (un seul)
        std::string draft;
        NextChoices next;
        bool focus = false, scrollToOpen = false;
        bool older = false;              // « Plus anciens » déplié
        float composerH = 120, openY = -1;
        std::vector<std::string> order;  // ordre des discussions, figé tant qu'un élément est déplié
        bool keys = false, reveal = false;  // liste parcourue au clavier ; ligne à ramener à l'écran
        std::string cursor, seen;        // ligne visée au clavier ; brouillon de travail déjà contrôlé
        std::map<std::string, std::string> titles;  // discussions sans titre : début du premier message
    } feed_;
    bool feedCard_ = false;   // formulaire du chef de projet dans une carte du tableau de bord : « Précisions » replié
    bool feedEmbed_ = false;  // conversation dépliée au tableau de bord : sans éditeur ni demandes (champ du bas, cartes)
    void drawDashboard(bool detached);        // Dashboard.cpp
    // Formulaire « Déléguer » (DelegateForm.cpp).
    void openDelegateForm(bool detached, const std::vector<DashWork>& works);
    void drawDelegateForm(bool detached);
    void delegateStart();    // « Démarrer »
    void delegatePrepare();  // sans projet : « Préparer » (Designer)
    struct DelegateState {
        bool open = false, detached = false, appearing = false, combo = false;
        bool fromField = false;  // ouvert par « Plus de réglages… » : la saisie revient au champ
        std::string project;  // chemin UTF-8, "" sans projet
        std::string error;    // refus du lancement, après le clic
        std::map<std::string, DelegateDraft> drafts;
        DelegatePreview preview;
        std::string block;
        double readAt = -10;
    } delegate_;
    // Lancement : champs et règle communs au formulaire et à la page Orchestrateur au repos (DelegateForm.cpp).
    bool launchObjectiveField(const char* id, std::string& text, float width, int lines, bool focus,
                              const char* hint = nullptr);
    // Choix « Écrire / Proposer », champ et reprise de l'ancien texte (page, réglages et « Déléguer »).
    enum class ObjectiveEdit { None, Mode, Text };
    ObjectiveEdit drawObjectiveEditor(const char* id, ObjectiveView& v, claude::ProjectKind kind, LastRun last,
                                      float width, int lines, bool focus);
    void keepObjective(const ObjectiveView& v, ObjectiveEdit edit);  // page Orchestrateur et ses réglages
    // `current` : niveau coché, 4 = « Personnalisé ». Rend le choix fait à cette image, sinon -1.
    int launchBudgetCombo(const claude::OrchestratorSettings& s, int current, float width, bool* open = nullptr);
    int budgetIndex(const claude::OrchestratorSettings& s, bool custom) const;
    double budgetRemaining(const claude::OrchestratorSettings& s) const;  // part du quota encore libre, -1 inconnue
    std::string budgetHint(const claude::OrchestratorSettings& s, bool custom) const;
    // Barres du budget « Personnalisé », sur une copie des réglages. `live` : orchestration en cours (compteurs),
    // sinon vue d'avant le départ. Vrai si `s` a changé ; `released` : fin du geste (enregistrer) ; `typing` : saisie.
    bool drawBudgetCustom(claude::OrchestratorSettings& s, const claude::Orchestrator* live, float width, bool& released,
                          bool* typing = nullptr);
    std::map<std::string, claude::BudgetChoice> budgetChoice_;  // par projet, en mémoire pour la session
    LaunchCheck launchCheckFor(ws::Folder* project);
    bool launchOrchestration(ws::Folder* project, const std::string& objective, const DelegateDraft& budget,
                             std::string& error);
    // Page au repos : blocage relu au plus une fois par seconde, refus du dernier clic.
    struct RestState {
        std::string project, error;
        LaunchCheck check;
        claude::OrchVerdict verdict;  // refus des orchestrations (dépôt ou modèle local pris)
        double readAt = -10;
        bool custom = false;  // barres affichées ; figé tant que la souris est tenue (un glisser ne doit pas sauter)
    } rest_;
    bool subscriptionBilling() const;  // abonnement ou API : la règle du moteur, aussi pour le formulaire
    void delegateRefresh();  // relit le projet choisi et la raison de blocage
    // Seul point de passage entre le tableau de bord et les orchestrations / conversations.
    void dashCollect(std::vector<DashRequest>& requests, std::vector<DashWork>& works);
    std::map<std::string, std::pair<std::string, std::string>> dashTeam();  // conversation → {orchestration, nom}
    std::vector<DashRequest> dashRequests();  // source unique des demandes en attente (DashModel::listRequests)
    // Ligne « À vous » (RequestBar.cpp) : en haut des pages, hauteur fixe.
    void drawRequestBar();
    void drawRequestDrawer();
    std::vector<DashRequest> barRequests();   // celles qui ne sont pas déjà sous les yeux
    void scriptRequestBar();                  // --panel a-vous:clics (captures)
    ImVec4 barHit_[2] = {};                   // bouton principal et premier choix, visés par ce test
    int barScriptStep_ = 0;
    double barScriptAt_ = 0;
    void answerFromBar(const DashRequest& r, const std::string& choice);
    // Lectures hors du projet demandées (AccessCard.cpp) ; `only` : une seule demande, 0 : toutes.
    void drawRunAccess(const std::string& id, int only = 0);
    bool orchDecideAccess(const std::string& id, int accessId, claude::AccessState choice);
    void demoAccess();  // --panel dashboard:acces | orchestrator:acces (captures)
    void drawRunQuestion(const std::string& id);  // formulaire de la question d'une orchestration donnée
    std::map<std::string, std::string> askError_;  // réponse refusée : la raison, par orchestration
    // Carte de publication (PublishCard.cpp), la même sur la page Orchestrateur, le volet « Voir » et le tableau.
    void drawRunPublish(const std::string& id);
    bool publishListedFor(const std::string& id, const claude::Orchestrator& e);
    bool orchPublish(const std::string& id, PublishChoice choice, const std::string& shown);  // OrchestratorPanel.cpp
    std::map<std::string, PublishCardState> publishUi_;
    void demoPublish(const std::string& cas);  // --panel publier:<cas> (captures)
    void demoAuthorization();                  // --panel autorisation (captures)
    void demoStandingRule();                   // --panel consigne (captures)
    void dashReadSaved(bool wait = false);  // orchestrations enregistrées, relues en tâche de fond (`wait` : attendre)
    void dashFillSaved();                   // dashSaved_ d'après les valeurs connues
    void drawDashOrchestration(const DashWork& w, bool detached, bool actionsOnRow);
    // Ouvrir, Interrompre, Pause, Reprendre : `conv` pour une discussion, `orch` pour un travail délégué.
    void drawDashActions(const std::vector<RowAction>& actions, const std::string& conv, const std::string& orch,
                         bool detached);
    void dashTalkState(const OpenConversation& oc, int& tone, const char*& icon, std::string& side);
    void drawDashTalkInfo(OpenConversation& oc, bool detached, bool actionsOnRow);
    void drawDashPermission(OpenConversation& oc, const DashRequest& r, bool inert);
    std::string feedTitle(const std::string& id);  // titre d'une discussion qui n'en a pas
    void drawActivityFeed();
    void drawShortcutTables();                // AppMenus.cpp
    // Page « Orchestrateur » (OrchestratorPanel.cpp)
    void drawOrchestratorPage();
    void drawOrchestratorRest();              // avant le départ, et après la fin : de quoi lancer
    void drawOrchestratorBilan();             // orchestration terminée : le bilan, en tête
    bool orchBilanOpen_ = false;              // son onglet, ouvert par « Tout lire »
    void drawOrchestratorProjectCombo(float width);
    void drawOrchestratorHeaderLine(bool subscription);   // orchestration lancée : en-tête sur une ligne
    void drawOrchestratorHeaderNotes();  // sous la ligne et la question : alertes
    void drawOrchestratorActivity();
    void drawBackgroundJobs();          // équipe, intégration, dernier événement
    bool integrationBlocked() const;
    void drawOrchestratorBudgetCard(bool subscription, bool withBar = true);
    void drawBudgetGauge(double fraction, double tolerance, float width, float height);
    // Session de 5 h du compte (0 → 100 %) : usage hors orchestration, part de l'orchestration, budget alloué, plafond.
    // Repères déplaçables de la barre de session (carte Budget) : valeurs demandées pendant le glisser, en part de la
    // fenêtre de 5 h (-1 : inchangée) ; released = bouton relâché (enregistrer).
    struct SessionBarEdit {
        double budgetEnd = -1, tolEnd = -1, ceiling = -1;  // positions sur la barre (part de la fenêtre)
        double others = 0;                                  // usage hors orchestration affiché par la barre
        bool released = false;
        // ENTRÉE (posée par l'appelant) : le budget est limité, même si son allocation vaut 0 parce
        // qu'un repère épinglé a été dépassé. Sans cela, la barre n'affichait plus aucun repère de
        // budget et il devenait impossible de le redéplacer.
        bool limited = false;
        bool any() const { return budgetEnd >= 0 || tolEnd >= 0 || ceiling >= 0; }
    };
    void drawSessionBar(double used, double base, double spent, double allowance, double tolerance, double ceiling,
                        float width, float height, SessionBarEdit* edit = nullptr, bool compact = false);
    // Applique un glisser de la barre aux réglages (part de session, tolérance, plafond). roomBase : usage à partir
    // duquel la part est calculée (windowBase en cours d'orchestration, usage actuel avant le départ).
    void applySessionBarEdit(const SessionBarEdit& e, double roomBase, double allowance, double tolerance);
    // Dernière barre interactive dessinée (test « --panel orchestrator:glisser:<repère>:<valeur> »)
    struct SessionBarGeom {
        float x0 = 0, y = 0, w = 0;
        double budget = -1, tol = -1, ceiling = -1;
    } sessionBarGeom_;
    void scriptSessionBarDrag();
    // --panel selection : glisser simulé (événements ImGui) sur la réponse d'exemple, puis clic droit.
    void scriptTextSelection();
    ImVec4 scriptSelBox_{0, 0, 0, 0};  // rectangle de la réponse d'exemple (image précédente)
    void scriptProjectsClick();  // --panel projets:clic : clics simulés sur une conversation avec badge
    ImVec4 scriptBadgeBox_{0, 0, 0, 0};
    void scriptDesignerExchangeTest();  // --panel designer:echange-cache
    void drawOrchestratorPauseNote();  // pause décidée par l'orchestrateur (@@PAUSE)
    // Plus aucun cycle disponible, ou travail confié pendant une pause : rien ne part tant qu'on ne reprend pas.
    void drawOrchestratorStalledNote();
    void drawCycleCounter();  // « cycle 18 / 20 », en alerte au dernier cycle
    void drawOrchestratorSettings();
    void drawRepoDirField(claude::OrchRun& run);
    void drawRepoAdvice(claude::OrchRun& run, bool start);
    // Modes d'économie (LocalModesPanel.cpp) : choix du mode, carte « Pilotage », réglages ; bilan de l'orchestration.
    void drawLocalModesChoice(bool settingsLink = true);
    void drawPilotage();
    void drawPilotageBody(int64_t now);
    void drawLocalModesSettings(const std::function<bool(const char*)>& show);
    std::string economyReportText();
    void drawOrchestratorLog();
    void drawOrchestratorTeam(bool compact);
    void drawOrchestratorDiscussion();
    bool drawBrainEntry(OpenConversation& oc, int index, float width);  // ConversationView.cpp
    void drawGuideWindow();                   // Tutorial.cpp
    void drawTour();                          // Tutorial.cpp
    void drawWelcomeModal();                  // Tutorial.cpp
    void drawGuideReminder();                 // Tutorial.cpp
    void resetPreferences();
    void createExampleProject();              // Tutorial.cpp
    void startTour();

    // --- Résultats : aperçus dans le fil, visionneuse, galerie (ArtifactsView.cpp) ---
    struct ArtifactViewer {
        bool open = false, focus = false, source = false;
        std::vector<claude::Artifact> list;
        int index = 0;
        std::string convId;            // conversation d'où il vient (« Joindre »)
        float zoom = 0;                // 0 : ajustée à la fenêtre
        float panX = 0, panY = 0;
        bool autoplay = false;         // vidéo ou son : ouvert par un clic, il démarre seul
    };
    ui::PreviewStore previews_;
    ArtifactViewer viewer_;
    ui::VideoPlayer player_;           // vidéo ou son de la visionneuse
    ImVec4 playerTrack_;               // piste de lecture (tests)
    void scriptPlayer();
    void drawPlayer(const claude::Artifact& a, const ui::PreviewImage* poster);
    std::string galleryConv_;          // galerie ouverte sur cette conversation ("" : fermée)
    int galleryFilter_ = 0;
    claude::ArtifactSortInput conversationSortInput(const OpenConversation& oc);  // projet et choix (lit le disque)
    const std::vector<claude::SortedArtifact>& sortedConversationArtifacts(OpenConversation& oc);
    claude::ArtifactContext artifactContext(const OpenConversation& oc);
    const std::vector<claude::Artifact>& turnArtifacts(OpenConversation& oc, int first, int last);
    const std::vector<claude::Artifact>& conversationArtifacts(OpenConversation& oc);
    void drawTurnArtifacts(OpenConversation& oc, int first, int last, float width);
    // Vignette cliquable (ouvre la visionneuse sur `list`[index]) ; clic droit : actions sur le fichier.
    void drawArtifactTile(const std::vector<claude::Artifact>& list, int index, float w, float h, const std::string& convId);
    void drawArtifactGrid(const std::vector<claude::Artifact>& list, const std::string& convId, int maxItems = 0);
    bool drawInlineImage(const std::string& alt, const std::string& url, const std::string& dir, const std::string& convId);
    void drawMediaRow(const std::vector<std::string>& paths, const std::string& convId);
    void drawArtifactMenu(const claude::Artifact& a, const std::string& convId);
    void openArtifact(const std::vector<claude::Artifact>& list, int index, const std::string& convId);
    void saveArtifactAs(const claude::Artifact& a);
    void drawArtifactViewer();
    void drawArtifactGallery();
    // Page Orchestrateur, onglet « Résultats » : « À voir » et historique, triés (conversations fermées comprises).
    struct OrchResults {
        std::string project, sig;  // projet lu ; empreinte des entrées du dernier tri
        claude::ArtifactSortInput in;
        std::vector<claude::SortedArtifact> sorted;
        std::vector<claude::ArtifactHistoryGroup> history;
        std::vector<claude::ArtifactTask> tasks;
        uint64_t tasksRev = 0;
        std::set<std::string> brainIds, toSeeKeys;  // discussions du projet ; clés « À voir » en minuscules
        std::string convId;                         // conversation qui reçoit « Joindre au prochain message »
        double at = -1e9;
        int toSee = 0;
    };
    void refreshOrchResults();
    bool orchResultsFor(const std::string& convId);  // discussion d'orchestration du projet affiché ?
    void openOrchResults();
    void drawOrchestratorArtifacts();
    struct FileArtifacts {
        int64_t updated = -1;
        ConversationResults data;
    };
    std::map<std::string, FileArtifacts> fileArtifacts_;  // conversations fermées, lues en arrière-plan une par une
    std::future<ConversationResults> fileArtifactsJob_;
    std::string fileArtifactsJobId_;
    int64_t fileArtifactsJobStamp_ = 0;
    OrchResults orchResults_;
    uint64_t orchChoicesRev_ = 1;
    int orchArtifactsFilter_ = 0, orchArtifactsView_ = 0;
    bool orchOpenResults_ = false;
    const std::vector<claude::SortedArtifact>* tileSorted_ = nullptr;  // vignettes triées : raison et choix
    std::string tileChoiceKey_;                                        // choix demandé au clic droit, appliqué après le dessin
    claude::ArtifactChoice tileChoice_ = claude::ArtifactChoice::None;
    std::function<bool(const std::string&, const std::string&)> mdImage_;  // images des messages (ui::MdStyle::image)
    void setupArtifactTest();   // --panel artefacts[:visionneuse|:galerie|:doc|:tableau|:page]

    // --- Deuxième fenêtre ---
    void openDashboardWindow();
    void closeDashboardWindow();
    void dashboardFrame();

    // --- Actions ---
    // `focus` = false : ouverte en arrière-plan, sans changer l'onglet actif (orchestrateur).
    OpenConversation* newConversation(ws::Folder* folder, const std::string& cwdOverride = {}, bool focus = true);
    OpenConversation* openConversation(const std::string& id, bool focus = true);
    void closeConversation(int index);
    // Fermeture au début de la frame suivante : l'appelant (envoi d'un message, tick de l'orchestrateur) peut encore
    // tenir une référence sur l'ancienne conversation quand une rotation la remplace.
    void closeConversationLater(const std::string& id);
    void closeDeferredConversations();
    std::vector<std::string> closeLater_;
    bool orchKeepsAlive(const OpenConversation& oc) const;  // agent suivi par l'orchestrateur : jamais coupé
    int firstVisibleTab() const;
    void releaseHiddenTabs();
    double lastHiddenCheck_ = 0;

    // Signaux d'attention (Attention.cpp) : bouton de page ou onglet qui clignote quand sa section change d'état
    // hors de la vue. Clés : "page0".."page3", "tab:<id>".
    struct Flash {
        double start = 0;
        ImVec4 color;
        bool sticky = false;  // reste teinté jusqu'à ce qu'on regarde
    };
    struct AttnConv {
        size_t perms = 0;
        bool busy = false;
    };
    std::map<std::string, Flash> flashes_;
    std::map<std::string, AttnConv> attnConvs_;
    bool attnInit_ = false;
    size_t prevOrchPending_ = 0;
    bool prevDesignerBusy_ = false;
    void flash(const std::string& key, const ImVec4& color, bool sticky);
    void clearFlash(const std::string& key);
    ImVec4 flashColor(const std::string& key);  // w = intensité (0 : aucun signal)
    void tickAttention();
    void saveConversation(OpenConversation& oc, bool evenEmpty = false);  // evenEmpty : suite d'une rotation, encore vide
    void saveAll();
    void sendDraft(OpenConversation& oc);
    // Ctrl+V d'une image (capture d'écran, « Copier l'image ») dans une conversation : jointe au prochain message.
    bool pasteClipboardImage(OpenConversation& oc);
    // Vignettes des images jointes (PNG), créées à la demande ; libérées quand plus aucun brouillon ne les porte.
    struct AttachThumb {
        SDL_Texture* tex = nullptr;
        int w = 0, h = 0;
        bool failed = false;
    };
    std::map<std::string, AttachThumb> thumbs_;
    double thumbsSwept_ = 0;
    const AttachThumb* attachmentThumb(const claude::ImageAttachment& a);
    void sweepThumbs(bool all = false);
    // Icône de l'application (PNG embarqué, ui/AppIconData.h) en tête de la barre de menus.
    SDL_Texture* appIconTex_ = nullptr;
    bool appIconFailed_ = false;
    SDL_Texture* appIconTexture();
    // `remember` = false : ne pas ajouter le texte à l'historique des prompts (envois automatiques).
    bool sendText(OpenConversation& oc, const std::string& text, const std::vector<claude::ImageAttachment>& images = {},
                  bool remember = true);
    void pushActivity(const OpenConversation& oc, ActivityKind kind, const std::string& text);
    void focusConversation(int index);  // affiche la conversation dans le cockpit
    // onClaude : récap attendu (rotation de contexte d'une orchestration) → jamais sur un compte gratuit.
    void requestRecap(const std::string& convId, bool onClaude = false);
    void requestFolderRecap(ws::Folder* f);   // récaps manquants/périmés d'abord, puis synthèse
    void runFolderSynthesis(ws::Folder* f);
    void pumpFolderSyntheses();
    // Récaps (absents ou périmés) d'une liste de conversations, 3 à la fois, sans synthèse ni fermeture.
    void requestRecaps(const std::vector<std::string>& convIds);
    // Jamais fait, ou la conversation a avancé depuis.
    static bool needsRecap(const ws::ConversationMeta& m) {
        return m.messages >= 1 && (m.recap.empty() || m.recapTime < m.updated - 60);
    }
    struct FolderSynthesis {                  // synthèse en préparation : récaps à générer avant
        std::string path;                     // dossier (UTF-8) ; vide = simple lot de récaps (requestRecaps)
        std::deque<std::string> toStart;      // conversations dont le récap reste à lancer
        std::set<std::string> running;        // récaps en cours
        int total = 0;
        bool synthesize = true;               // une fois les récaps faits : synthèse du dossier
    };
    std::vector<FolderSynthesis> syntheses_;
    std::set<std::string> rotating_;          // orchestrateur : conversations dont le récap de rotation est lancé
    // « Repartir du récap » : récap (si absent ou périmé), puis conversation neuve dans le même dossier qui le reçoit
    // en contexte ; l'ancienne passe « terminée » et se ferme (elle reste dans l'espace de travail).
    void restartFromRecap(const std::string& convId);
    void pumpRestarts();                       // termine les « Repartir du récap » dont le récap est prêt
    // Conversation neuve qui succède à `convId` (même réglages, contexte cowork injecté) ; nullptr si impossible.
    OpenConversation* replaceConversation(const std::string& convId, ws::Folder* folder, const std::string& title);
    std::map<std::string, int64_t> restarting_;  // conversation → recapTime au lancement du récap
    bool restartPending(const std::string& convId) const { return restarting_.count(convId) > 0; }
    const FolderSynthesis* synthesisFor(const ws::Folder* f) const;
    void refreshUsage(bool silent = false);
    void autoRefreshUsage(bool atLaunch);    // actualise si la mesure est absente ou périmée
    void exportMarkdown(OpenConversation& oc);
    void attachFile(OpenConversation& oc, const std::string& path);
    void handleGlobalShortcuts();
    void toast(const std::string& text, bool error = false);
    void drawToastText(const Toast& t, float wrap, bool fade);  // wrap : 0 = bord de la fenêtre
    void wireSession(claude::ClaudeSession& s);
    ws::Folder* folderOf(const OpenConversation& oc);
    ws::Folder* defaultFolder();
    std::string contextFor(OpenConversation& oc);
    OpenConversation* active();
    void openFolderDialog(std::function<void(const std::string&)> cb, const std::string& start = {});
    void openFileDialog(std::function<void(const std::vector<std::string>&)> cb);
    // Boîte « Enregistrer sous » (`defaultPath` : dossier ou fichier proposé) et ouverture d'un seul fichier filtré.
    void saveFileDialog(std::function<void(const std::string&)> cb, const std::string& defaultPath, const char* filterName,
                        const char* filterPattern);
    void openOneFileDialog(std::function<void(const std::string&)> cb, const char* filterName, const char* filterPattern);

    // --- Orchestrateur (OrchestratorPanel.cpp) ---
    friend class AppOrchHost;
    struct AgentView {                       // un agent de l'équipe, vu depuis l'interface
        std::string name, convId, label;
        std::string detail;                  // deuxième ligne : raison d'attente, file de fusion, vérification…
        std::string role;                    // super agent (« dirige … ») ou membre d'une sous-équipe, "" sinon
        int64_t since = 0;                   // début de l'état affiché (durée), 0 = sans durée
        const char* icon = "·";
        ImVec4 color{0.5f, 0.5f, 0.5f, 1};
        bool working = false, attention = false;
        const claude::OrchTask* task = nullptr;
        claude::ParticipantStatus status;
    };
    AgentView agentView(const std::string& name);
    void drawIntegrationLine();               // isolation des agents : file de fusion, vérification, branche cible
    bool isOrchBrain(const std::string& convId) const;
    void openOrchestratorPage(bool discussion = false);
    void autoLoadOrchestrator();
    void tickOrchestrator();
    // Arrêt propre des agents (src/ui/StopAgents.cpp) : fenêtre de choix à la fermeture, menu Fichier › Arrêter les
    // agents, commande de l'orchestrateur. Interrupt : couper ; Finish : laisser finir la tâche en cours (à la
    // fermeture : fenêtre cachée jusqu'à la fin) ; Save : couper en gardant l'état, reprise au lancement suivant.
    enum class AgentStop { Interrupt, Finish, Save };
    struct WorkSummary {
        int orchTasks = 0;       // tâches d'agents en cours (ou en intégration)
        bool brainBusy = false;  // l'orchestrateur réfléchit
        int convs = 0;           // autres conversations en train de répondre
        bool orchRunning = false, draining = false;
        struct Project {  // une entrée par orchestration qui travaille
            std::string name;
            int tasks = 0;
            bool brainBusy = false;
        };
        std::vector<Project> projects;
        bool any() const { return orchTasks > 0 || brainBusy || convs > 0; }
    };
    WorkSummary workSummary() const;
    bool isOrchConversation(const std::string& id) const;
    void requestQuit();
    // --- Nouvelle version de l'application (app/VersionSwitch.h ; dessin : AppMenus.cpp) ---
    void initVersion();
    void tickVersion();
    float versionItemWidth(bool court) const;  // 0 : rien à montrer
    void drawVersionItem(bool court);
    void askRestart();                         // clic sur « Redémarrer »
    bool restartNow(bool interrupt);           // lance la bascule, puis ferme ; false : rien n'a été fermé
    void drawRestartDialog();
    void drawUpdateSetting();                  // réglage général (ConfigPanel.cpp)
    void stopAgents(AgentStop mode, bool closing, bool shownOnly = false);  // shownOnly : orchestration affichée
    void orchestratorStopAgents(AgentStop mode, bool closing, bool shownOnly = false, const std::string& only = {});
    void drawQuitDialog();
    void drawStopAgentsItems(bool shownOnly = false);
    // Interrompre UN agent (bouton « Arrêter » de sa carte, menu du panneau Projets, Fichier › Arrêter les agents) :
    // confirmation + raison facultative, transmise à l'orchestrateur avec le compte rendu (Orchestrator::interruptAgent).
    std::string stopNames(bool shownOnly);  // projets qu'un arrêt va toucher, « A, B »
    void requestAgentStop(const std::string& agent, const std::string& project = {});  // "" : celle affichée
    void drawAgentStopDialog();
    void orchestratorInterruptAgent(const std::string& project, const std::string& agent, const std::string& reason);
    // --- Orchestrations : interface des pages (OrchControl.cpp) ---
    // `id` = chemin du projet. Garder l'id d'une image à l'autre, jamais un pointeur ; hors de la page Orchestrateur,
    // ne pas lire orch_.
    using OrchSummary = claude::OrchSummary;
    using OrchPool = claude::OrchPool;
    using OrchVerdict = claude::OrchVerdict;
    const std::vector<OrchSummary>& orchList();  // questions d'abord, puis actives ; refaite une fois par image
    OrchPool orchPool() const;
    OrchVerdict orchCanLaunch(const std::string& id, const std::string& objective = {});  // sans effet
    OrchVerdict orchLaunch(const std::string& id, const std::string& objective,   // "" : l'objectif enregistré
                           const DelegateDraft* budget = nullptr);              // budget appliqué au lancement
    void orchShow(const std::string& id, bool discussion);
    void orchPause(const std::string& id, const std::string& reason = {});
    OrchVerdict orchResume(const std::string& id);
    void orchStop(const std::string& id, AgentStop mode);  // id vide : toutes
    OrchVerdict orchAnswer(const std::string& id, int questionSeq, const std::string& answer);
    void orchInterrupt(const std::string& id, const std::string& agent, const std::string& reason);
    void orchClose(const std::string& id);  // retire de la liste, si inactive ; le fichier reste
    claude::OrchForm* orchForm(const std::string& id);  // saisie de la réponse, gardée par orchestration
    claude::Orchestrator* orchEngine(const std::string& id);  // lecture détaillée ; nullptr si non chargée
    bool orchLoad(const std::string& id);                     // chargée et affichée, sans changer de page
    claude::LaunchFacts orchLaunchFacts(const std::string& id);
    std::string orchName(const std::string& id);
    std::vector<OrchSummary> orchList_;
    uint64_t orchListFrame_ = 0, orchFrame_ = 1;  // orchFrame_ : avancé par tickOrchestrator
    std::string orchConflictKey_, orchConflictReason_, orchConflictId_;  // conflit d'un projet non chargé (1 s)
    double orchConflictAt_ = -1e9;

    // Demandes d'autorisation des agents au travail : réponse d'office selon OrchestratorSettings::agentApprovals.
    // `only` : la conversation qui vient de recevoir une demande (réglée avant tout signal d'attente).
    void autoApproveAgents(OpenConversation* only = nullptr, claude::OrchRun* run = nullptr);
    // Participants de l'orchestration affichée (cerveau, agents), avec le nom à montrer.
    std::vector<std::pair<OpenConversation*, std::string>> orchestrationConversations();  // de celle affichée
    std::vector<std::pair<OpenConversation*, std::string>> orchestrationConversations(const claude::OrchRun& run);
    void drawOrchestratorRequests();          // zone « À traiter »
    void enterBackground();
    void leaveBackground(const std::string& why);
    void tickBackground();
    // Présence d'une instance sans fenêtre : verrou rafraîchi ; vrai si une nouvelle instance demande la fenêtre.
    bool beatPresence();
    void clearPresence();
    // --- Dupliquer, revenir avant un message (ConversationActions.cpp) ---
    std::string conversationActionBlocked(const OpenConversation& oc) const;  // "" : possible maintenant
    OpenConversation* duplicateConversation(const std::string& id);
    void askRewind(OpenConversation& oc, int entry);
    void conversationRewound(const std::string& id, const std::string& text, const std::string& error);
    void drawRewindDialog();
    std::string duplicateLater_;  // demandée pendant le dessin : faite à l'image suivante
    std::string rewindConv_;  // conversation dont la fenêtre « Revenir » est ouverte
    bool rewindFiles_ = true;
    // --- Relecture des modifications, commit et envoi (ReviewPanel.cpp) ---
    void openReview(OpenConversation& oc);
    void reloadReview();
    void setupReviewDemo();
    void tickReview();
    void drawReviewWindow();
    void drawReviewDiff();
    void drawReviewComments(OpenConversation& oc);
    void openReviewSend();
    void drawReviewSend(OpenConversation& oc);
    int touchedCount(OpenConversation& oc);
    std::shared_ptr<ReviewUi> review_;
    float reviewBottom_ = 0;
    // --- Tâches planifiées (SchedulePanel.cpp) ---
    void initSchedule();
    std::string scheduleBlocked(const ScheduledTask& t);
    bool runScheduled(const std::string& id);
    void tickSchedule();
    void drawSchedule();
    void drawScheduleForm();
    Schedule schedule_;
    std::string schedulePath_, scheduleClock_;
    ScheduledTask scheduleDraft_;
    bool showSchedule_ = false, scheduleEditing_ = false;
    double scheduleAt_ = -1e9;
    // --- Zone de notification (Tray.cpp) : la croix cache la fenêtre, ClaudeDesk continue ---
    void createTray();
    void destroyTray();
    void closeWindow();                       // croix de la fenêtre
    void showFromTray(bool quietly = false);  // quietly : réduite et clignotante, sans prendre le clavier
    int trayRequestCount();
    void tickTray();
    void tickLaunchResume();
    void tickCloseOption();
    // Une instance cachée (agents qui finissent) tourne sur ce dossier de données : elle est réveillée.
    static bool wakeBackgroundInstance(const std::string& dataDir);
    // Voie locale des modes d'économie (créée à la demande, pour le projet orchestré) ; nullptr en mode standard.
    claude::LocalLane* localLane();  // pour l'orchestration affichée
    claude::LocalLane* localLane(const claude::OrchRun& run);
    bool loadOrchestrator(ws::Folder* project);
    void showOrchestrator(const std::string& project);  // "" ou projet non chargé : aucune affichée
    void saveOrchestrator();  // celle affichée
    void saveOrchestrator(claude::OrchRun& run);
    claude::OrchRun* shownRun() const { return orchRuns_.find(orchProject_); }
    // Orchestration à qui appartient une conversation (nullptr : aucune).
    claude::OrchRun* orchRunOf(const std::string& convId) const { return orchRuns_.ownerOf(convId); }
    ws::Folder* orchFolder(const claude::OrchRun& run);
    std::string orchProjectDir(const claude::OrchRun& run);  // dossier de travail (vide : projet disparu)
    bool orchestratorStart();
    void orchestratorResume();
    void orchestratorResume(claude::OrchRun& run);
    void saveOrchestrations();       // l'affichée et celles qui ont changé
    void syncOpenOrchestrations();   // settings.json : réécrit quand la liste change
    void tickOrchestration(claude::OrchRun& run);
    // Répond à la question en attente (WaitingHuman) ; run nul : celle affichée.
    bool orchestratorAnswer(const std::string& answer, claude::OrchRun* run = nullptr);
    void orchestratorRefreshBrain(claude::OrchRun& run);  // prompt et outils du cerveau à jour avant un message direct de l'humain
    // Message direct au cerveau froid (cache expiré) ou trop chargé : retenu le temps du récap, puis envoyé à la
    // conversation neuve (Orchestrator::holdChatForRotation). Vrai si le message est retenu.
    bool orchestratorHoldChat(claude::OrchRun& run, OpenConversation& oc, const std::string& text,
                              const std::vector<claude::ImageAttachment>& images);
    void flushHeldBrainChat(const std::string& project);  // appelé par tickOrchestrator
    ws::Folder* orchProjectFolder();
    int indexOfConversation(const std::string& id) const;

    // --- Énergie (préréglages : App.cpp ; interface : ConfigPanel.cpp) ---
    void tickEnergy(bool force = false);      // source d'alimentation (mode automatique) et préréglage appliqué
    void setEnergyMode(int mode);             // choix de l'utilisateur (menu, carte)
    void drawEnergyPresets();                 // cartes de préréglages (ConfigPanel.cpp)
    int energyApplied_ = -1;                  // préréglage fixe actuellement appliqué (-1 : aucun / personnalisé)
    double energyChecked_ = -1e9;
    bool onBattery_ = false, hasBattery_ = false;
    int batteryPct_ = -1, batterySecs_ = -1;

    // --- Mises à jour de Claude Code (CliUpdatePanel.cpp) ---
    void tickCliUpdate();
    void checkCliUpdate(bool manual);
    void requestCliUpdate();                  // installe dès que rien ne travaille
    std::string cliUpdatePolicy() const;
    bool nothingRunning() const;
    void drawCliUpdateCard();
    void drawCliUpdateSettings();
    void setupCliUpdateTest();
    claude::CliUpdater cliUpdater_;
    int64_t cliCheckedAt_ = 0;                // dernière vérification (secondes Unix ; 0 = pas encore)
    double cliBusyAt_ = 0;                    // dernière image où quelque chose travaillait
    bool cliCheckManual_ = false, cliUpdateWanted_ = false, cliUpdateFailed_ = false;
    std::string cliUpdateDismissed_;          // version remise à plus tard (jusqu'au prochain lancement)

    // --- Connexion au compte Claude (LoginPanel.cpp) ---
    void checkAuth();                         // `claude auth status` en arrière-plan
    void tickAuth();                          // suit la vérification et la connexion en cours
    void drawLoginWindow();
    void openLogin(const std::string& reason = {});
    void startLogin(bool console);            // `claude auth login` dans une fenêtre de terminal
    void onAuthError(claude::ClaudeSession& s);
    // Modèles : abonnement du compte (« pro », « max »… ; "" inconnu), refus d'un modèle (hors abonnement…),
    // familles utilisables. Voir claude/Models.h.
    std::string accountPlan() const;
    void onModelRefused(claude::ClaudeSession& s);
    void onUsageLimit(claude::ClaudeSession& s);
    void orchestratorLimitReached(claude::OrchRun& run, const std::string& win);  // OrchestratorPanel.cpp
    bool modelUsable(const std::string& model) const { return settings_.modelAccess.usable(model, accountPlan()); }
    void drawModelRefusedCard(OpenConversation& oc, int index, float width);  // ConversationView.cpp
    void drawModelCards(std::string& model, claude::ClaudeSession* s);         // ConfigPanel.cpp
    // Éléments d'un menu / d'une liste de modèles (barre rapide, menu Configuration) : défaut, les quatre familles
    // avec leur accès, puis les versions figées. Renvoie true et remplit `chosen` quand un modèle est choisi.
    bool drawModelPickerItems(claude::ClaudeSession* s, const std::string& current, std::string& chosen);
    void drawEffortSelector(std::string& effort, claude::ClaudeSession* s);  // ConfigPanel.cpp
    void drawPermissionCards(std::string& mode);                              // ConfigPanel.cpp
    // Sections de la Configuration (ConfigPanel.cpp)
    void drawConfigTools(claude::ClaudeSession* s);
    void drawConfigInstructions(OpenConversation* oc);
    void drawConfigAdvanced(claude::ClaudeSession* s);
    void drawConfigGeneral();
    void drawConfigAppearance();
    void drawConfigPerformance();
    // Réglages enregistrés d'eux-mêmes quand ils changent (plus de bouton « Enregistrer les préférences »)
    void autosaveSettings();
    std::string settingsSnapshot_;
    double settingsCheckedAt_ = 0;
    // Polices : rechargement complet (changement de police), entre deux images.
    bool fontFamilyReloadPending_ = false;
    void reloadFontFamilies();
    void onLoggedIn();
    bool orchManages(const std::string& convId) const;  // conversation reprise par l'orchestrateur lui-même
    std::vector<OpenConversation*> authFailedConversations(bool excludeOrch);
    int resendAuthFailed();                   // renvoie les messages restés sans réponse ; renvoie leur nombre
    void drawAuthErrorCard(OpenConversation& oc, int index, float width);  // ConversationView.cpp
    void drawAuthStatusBadge();               // barre d'état (AppMenus.cpp)
    claude::AuthStatus auth_;
    std::unique_ptr<claude::AuthChecker> authCheck_;
    double authLastCheck_ = -1e9;
    bool authProblem_ = false;                // un envoi a échoué faute de connexion depuis la dernière connexion réussie
    std::string authReason_;                  // message d'erreur qui a ouvert la fenêtre
    bool showLogin_ = false, focusLogin_ = false;
    std::unique_ptr<claude::TerminalProcess> loginTerm_;
    double loginStartedAt_ = -1;              // < 0 : aucune connexion en cours
    int64_t loginBaseline_ = 0;               // expiresAt avant la connexion (détecte une connexion neuve)
    std::string loginBaselineEmail_;
    bool loginJustSucceeded_ = false;
    bool loginTermExited_ = false;            // la fenêtre de terminal s'est fermée (connexion finie ou abandonnée)
    std::string loginError_;
    // Facturation : abonnement Claude ou clé API (claude/ChildEnv.h ; LoginPanel.cpp)
    claude::AuthMode authMode() const { return claude::authModeFromId(settings_.authMode); }
    void applyAuthMode();                     // environnement des processus claude d'après settings_.authMode
    void setAuthMode(claude::AuthMode m);     // + revérifie la connexion, relance les sessions inactives
    void setStoredApiKey(const std::string& key);
    std::string effectiveApiKey() const;      // clé qu'utiliserait le mode « Clé API » (enregistrée, sinon héritée)
    void drawApiKeyEditor();                  // enregistrer / changer / supprimer la clé (Configuration › Général)
    // Dépenses avec une clé API (claude/ApiBudget.h ; BillingPanel.cpp)
    bool apiBilling() const;                  // la facturation en service est une clé API (claude auth status)
    bool billingSwitchVisible() const;        // une clé API existe : le choix Abonnement / Clé API a un sens
    void recordApiSpend(double usd);          // + alertes, pause de l'orchestrateur au plafond
    claude::ApiLimitState apiLimitState() const;
    bool apiOverrideActive() const;           // « Envoyer quand même » : plafonds ignorés jusqu'à minuit
    // Plafond atteint : retient le message et ouvre la fenêtre de choix ; false = ne pas envoyer maintenant.
    bool apiSendAllowed(OpenConversation& oc, const std::string& text, const std::vector<claude::ImageAttachment>& images,
                        bool remember);
    void drawBillingSwitch();                 // barre du cockpit : Abonnement | Clé API
    void drawApiCreditSection();              // panneau Usage : crédit, jour, mois, plafonds
    void drawApiLimitWindow();
    void drawApiMenuRing();                   // barre de menu : anneau du crédit / plafond le plus proche
    std::string apiMenuText() const;          // « 20 % de 50 $ » ou « 1,20 $ auj. »
    float billingSwitchWidth() const;
    claude::ApiLimitLevel apiLevelNotified_ = claude::ApiLimitLevel::Ok;
    std::string apiReasonNotified_;
    int64_t apiOverrideDay_ = 0;              // début du jour (local) où « Envoyer quand même » a été choisi
    bool showApiLimit_ = false, focusApiLimit_ = false;
    std::string apiPendingConv_, apiPendingText_;
    std::vector<claude::ImageAttachment> apiPendingImages_;
    bool apiPendingRemember_ = true;
    double creditDraft_ = 0;
    std::string apiKey_, apiKeyPath_;         // clé enregistrée (api_key.bin, chiffrée)
    std::string apiKeyDraft_, apiKeyError_;
    bool apiKeyEditing_ = false;
    bool authRestartPending_ = false;         // des processus tournent encore avec l'ancienne facturation

    // --- Designer (DesignerPanel.cpp) : projet + équipe d'agents + orchestrateur conçus à partir d'une description ---
    // --- Comptes d'IA (src/providers, UI : src/ui/AccountsPanel.cpp) ---------------------------------------------
    // Plusieurs comptes et fournisseurs (Claude, gratuits, locaux, payants), passerelle locale, routage automatique
    // des tâches selon la disponibilité et le coût, abonnements. Page 4 « Comptes » (Ctrl+5).
    void initAccounts();
    void tickAccounts();
    // Bascules sur Claude en attente (passerelle sans compte disponible) : appliquées juste après la lecture des
    // processus, AVANT l'orchestrateur — sinon il voit l'agent au repos sans tour terminé et clôt sa tâche en échec
    // pendant que Claude refait le travail (vu le 16/12 sur AIDGE MountAIn : compte rendu perdu, tâche relancée).
    void applyPendingFallbacks();
    bool fallbackPending(const std::string& localId) const;
    std::vector<claude::EnvOverride> sessionEnvironment(claude::ClaudeSession& s);
    prov::RouteRequest routeRequestFor(const OpenConversation& oc) const;
    void setConversationAccount(OpenConversation& oc, const std::string& account);  // choix manuel ("" = auto)
    void onProviderUnavailable(claude::ClaudeSession& s);
    bool accountTurnFinished(claude::ClaudeSession& s);  // false = coût fictif (passerelle) : pas une dépense API
    void routeOneShot(claude::OneShot& j, prov::Role role, const std::string& model, bool confidential);
    bool oneShotFinished(claude::OneShot& j);            // idem pour les récaps, synthèses…
    bool moveOneShotToClaude(claude::OneShot& j, const std::string& why);  // appel servi ailleurs → relancé sur Claude
    void tickOneShotFallbacks();                          // OneShot::fallbackAfterSec dépassé → sur Claude
    void refreshAccountUsage(const std::string& accountId);
    bool folderConfidential(const ws::Folder* f) const;
    // Orchestrateur : choisit le compte d'une tâche (voie demandée, rôle) avant l'envoi ; relance la session si le
    // compte change. Compte servant (nom, gratuit ?) pour les comptes rendus ; note des voies pour le cerveau.
    // `avoid` : comptes à écarter du routage automatique (constatés sans commandes, pour une tâche qui en demande).
    void orchPrepareAccount(OpenConversation& oc, const std::string& lane, bool brain, const std::string& model,
                            const std::vector<std::string>& avoid = {}, bool claudeOnly = false);
    std::string orchAccountOf(const claude::ClaudeSession& s, bool* freeAccount, std::string* accountId = nullptr) const;
    std::string orchLanesNote();
    std::string sessionAccountLabel(const claude::ClaudeSession& s) const;
    void drawAccountsPage();
    void drawAccountsOverview(float width);
    void drawAccountsList(float width);
    void drawAccountCard(prov::Account& a, float width);
    void drawClaudeDefaultCard(float width);
    void drawAccountEditor();
    void drawAddAccount();
    void drawSubscriptions(float width);
    void drawRoutingSettings(float width);
    void drawAccountsJournal(float width);
    void drawAccountMenu(OpenConversation& oc);        // puce des réglages : compte de la conversation
    void drawAccountsUsageSection();                    // panneau Usage : comptes en une ligne chacun
    prov::Hub hub_;
    std::map<std::string, prov::RouteDecision> sessionRoutes_;  // conversation → dernière décision
    std::set<std::string> excellenceSessions_;  // processus démarrés avec l'environnement « Excellence »
    // Conversation de l'orchestration en qualité Excellence : compte Claude et Opus au minimum.
    bool claudeOnlySession(const std::string& id) const;
    int accountsTab_ = 0;                // 0 Vue d'ensemble, 1 Comptes, 2 Abonnements, 3 Routage, 4 Journal
    std::string accountEditing_;         // compte dont la fiche est ouverte
    std::string accountKeyDraft_, accountKeyError_;
    bool accountAdding_ = false;
    std::string accountModelFilter_;
    std::string subEditing_;             // abonnement en cours d'édition
    double accountsLastTick_ = 0;
    std::vector<std::string> pendingFallbacks_;  // conversations à renvoyer sur Claude (hors lecture du processus)

    void drawDesignerPage();
    // Carte de choix d'un type de projet (Designer, accueil) ; renvoie true au clic.
    bool drawKindCard(claude::ProjectKind k, bool selected, float width, float height);
    float kindCardHeight(float width);                 // hauteur commune des cartes pour cette largeur
    void openDesignerFor(claude::ProjectKind k);       // Designer, étape « Décrire », type présélectionné
    void askQuestion(const std::string& question);     // « Juste une question » : conversation dans Divers
    std::string designerQuestion_;
    void designerRun(bool refine);  // conception (ou questions de clarification), ou affinage de la conception actuelle
    void designerCancel();
    void designerCreate();          // projet cowork, thèmes, fichiers de départ, orchestrateur réglé
    void designerReset();
    bool designerBusy() const;
    std::string designerSuggestedCwd();
    void loadDesigner();
    void saveDesigner();
    claude::DesignerDraft designer_;
    std::string designerPath_;
    bool designerDirty_ = false;
    double designerSaved_ = 0;
    double designerStarted_ = 0;
    bool designerRefining_ = false;
    std::vector<std::string> designerActivity_;  // ce que fait Claude pendant la conception (une ligne par étape)
    std::string designerError_, designerRaw_, designerPlanText_;
    // Échange complet de la dernière conception (fenêtre « Échange avec Claude ») : demande, réflexion, réponse.
    struct DesignerBlock {
        int kind = 0;  // 0 réflexion, 1 réponse, 2 outil
        std::string text;
    };
    std::string designerPrompt_;
    std::vector<DesignerBlock> designerExchange_;
    int designerHeadPara_ = -1;     // paragraphe de réflexion affiché sur la dernière ligne d'activité
    bool designerLineTransient_ = false;  // la dernière ligne d'activité sera remplacée (« Réflexion… », compteur)
    void designerSay(const std::string& line, bool transient);
    bool designerShowExchange_ = false;
    bool designerRaiseExchange_ = false;  // « Voir l'échange » : ramener la fenêtre au premier plan (et la déplier)
    void openDesignerExchange() { designerShowExchange_ = designerRaiseExchange_ = true; }
    void drawDesignerExchange();
    bool designerConfirmReset_ = false;
    double designerConfirmAt_ = 0;
    int designerOpenRole_ = -1;     // fiche de rôle à déplier (agent ajouté)
    int designerFilePreview_ = 0;

    // --- Données ---
    SDL_Window* window_ = nullptr;
    SDL_Renderer* renderer_ = nullptr;
    bool running_ = true;
    bool showQuitDialog_ = false;
    std::unique_ptr<version::Suivi> version_;  // vide : pas de dépôt, ou version de développement
    version::Attente versionWait_;             // « Quand ils auront fini »
    bool showRestartDialog_ = false;
    std::string agentStopTarget_;   // agent à interrompre : fenêtre de confirmation ouverte tant qu'il est non vide
    std::string agentStopProject_;  // son projet : deux projets peuvent avoir un agent du même nom
    char agentStopReason_[400] = {};
    bool backgroundQuit_ = false;   // fenêtre cachée : fermeture quand les agents ont fini
    double lastBackgroundBeat_ = 0;
    SDL_Tray* tray_ = nullptr;
    SDL_TrayEntry* trayState_ = nullptr;  // ligne d'état du menu
    std::string trayText_;
    bool trayHidden_ = false;             // fenêtre cachée, ClaudeDesk continue jusqu'à « Quitter »
    bool trayOpen_ = false, trayQuit_ = false, trayFailed_ = false;
    int trayRequests_ = 0;                // demandes déjà connues quand la fenêtre est cachée
    double trayAt_ = -1e9;
    bool launchResumeDone_ = false;
    bool quietExit_ = false;        // instance cachée réveillée : on ne démarre pas
    std::string optClose_;          // test : --close interrompre|fond|sauver
    // test : --scenario <f.json> (Scenario.cpp)
    void tickScenario();
    std::string optOverflow_;  // --debordements <fichier.json> : relevé écrit avec la capture
    std::string optScenario_;
    int scenarioStep_ = 0;
    double scenarioSince_ = -1;
    std::string optDataDir_, optWorkspace_, optSend_, optScreenshot_, optCwd_;
    std::string optTitle_;                 // --titre : nom de cette instance dans le titre (outils/versions.py)
    std::string optEconomy_, optHorizon_;  // --mode slow|ultra_low, --horizon 4h (orchestration de démonstration)
    double optTarget_ = 0;                // --target 90 : plafond visé (ultra low) et plafond de 5 h de l'orchestration
    std::string optBudget_;               // --budget low|medium|high|max : niveau de budget de l'orchestration
    double optMaxWait_ = 120;             // --max-wait <s> : attente maximale de la capture après --after
    double optMargin_ = -1, optReserve_ = -1;  // --margin, --reserve : marge et réserve du pilote (points)
    bool orchShowPilotage_ = false;       // page Orchestrateur : sélectionner l'onglet « Pilotage »
    double optAfter_ = 3.0;
    std::string optPanel_;
    std::string optDesign_;        // --design "<description>" : lance le Designer (tests)
    std::string optOrchestrate_;   // --orchestrate "<objectif>" : lance l'orchestrateur sur le 1er projet
    bool optNoWait_ = false;
    ImGuiContext* mainCtx_ = nullptr;
    bool fontReloadPending_ = false;
    int vsyncApplied_ = -1;
    float displayHz_ = 60.0f;
    std::string rendererName_;
    int lastPage_ = 0;
    double pageFadeStart_ = -10;
    FontSet mainFonts_;
    std::unique_ptr<SecondaryWindow> dash_;

    // Pages : 0 = cockpit, 1 = tableau de bord des conversations, 2 = orchestrateur, 3 = designer
    int page_ = 0;
    DashQueue dashQueue_;
    std::string dashSearch_, dashSavedFor_ = "?";
    app::DashSavedStore dashStore_;
    std::vector<DashSaved> dashSaved_;
    int64_t dashSince_ = -1;          // dernier passage précédent (-1 : pas encore lu)
    bool dashNewsHidden_ = false, dashFeed_ = false;
    std::string barKey_, barDrawer_;          // demande sur la ligne « À vous », demande ouverte dans son volet
    double barSince_ = 0;                     // dernier changement de demande (boutons inactifs juste après)
    int barChoice_ = -1;
    double dashLostUntil_ = 0;        // « cette demande n'attend plus »
    int dashLastFrame_ = -10;
    std::deque<ActivityEvent> activity_;   // plus récent en tête
    uint64_t activitySeq_ = 0;             // nombre total d'entrées ajoutées (repère des « nouvelles »)
    uint64_t feedSeenSeq_ = 0;             // dernière entrée vue avec le fil tout en bas
    bool feedJump_ = false;                // ramener le fil tout en bas à la prochaine frame

    // Tutoriel
    int tourStep_ = -1;
    int tourEnteredStep_ = -1;
    bool showGuide_ = false;
    int guideSection_ = 0;
    bool showWelcomeModal_ = false;
    float editorRect_[4] = {0, 0, 0, 0};     // zone de l'éditeur (pour la visite guidée)
    float menuBarRect_[4] = {0, 0, 0, 0};
    // Barre de titre intégrée (Windows) : fenêtre sans bordure, la barre de menus en tient lieu.
    // Zones de la barre qui déplacent la fenêtre (x début, x fin), relevées à chaque image par drawMenuBar.
    bool customTitleBar_ = false;
    float titleDrag_[2][2] = {{0, 0}, {0, 0}};
    float windowControlsWidth() const;
    void drawWindowControls(float barX1, float barY0, float barY1);
    float statusBarRect_[4] = {0, 0, 0, 0};
    int editorRectFrame_ = -10;
    float aideMenuRect_[4] = {0, 0, 0, 0};
    bool showGuideReminder_ = false;
    double reminderStart_ = 0;
    double reminderFadeOut_ = -1;
    float dpiScale_ = 1.0f;
    double now_ = 0;
    double lastAutoUsage_ = -1e9;            // dernière actualisation automatique (horloge de l'app)
    bool windowFocused_ = true;

    Settings settings_;
    std::string settingsPath_, usagePath_, iniPath_;
    std::string claudeExe_;
    claude::UsageTracker usage_;
    ws::Workspace workspace_;

    std::vector<std::unique_ptr<OpenConversation>> open_;
    int active_ = -1;
    int selectTab_ = -1;
    std::vector<std::unique_ptr<claude::OneShot>> jobs_;
    std::deque<Toast> toasts_;

    // Sélection dans l'arbre
    std::string selectedFolder_;   // chemin UTF-8
    std::string selectedConv_;     // id
    std::string treeFilter_;
    std::string renameTarget_, renameBuffer_;
    bool renameIsFolder_ = false;

    // Fenêtres
    bool showWorkspace_ = true, showUsage_ = false, showConfig_ = false, showInspector_ = false;
    bool projectsPinned_ = false;   // rouvert exprès en fenêtre étroite : reste ancré
    bool projectsOverlay_ = false;  // volet Projets ouvert par-dessus (fenêtre étroite)
    bool projectsOverlayNew_ = false;
    bool tourSaved_ = false;        // la visite ouvre tous les panneaux puis les remet comme avant
    bool tourPanels_[4] = {};
    bool showLog_ = false, showShortcuts_ = false, showAbout_ = false;
    int configTab_ = -1;           // onglet à sélectionner dans Configuration
    bool openNewProject_ = false;
    bool resetLayout_ = false;
    std::shared_ptr<ResumeUi> resume_;      // fenêtre « Reprendre un projet Claude » (ResumePanel.cpp), créée à la demande
    std::shared_ptr<TransferUi> transfer_;  // fenêtre de transfert de projet (TransferPanel.cpp), créée à la demande

    // Orchestrations : plusieurs peuvent travailler. orchRuns_ possède celles chargées ; orch_ (non
    // propriétaire) et orchProject_ désignent celle qui est affichée et ne changent que par showOrchestrator.
    claude::OrchRuns orchRuns_;
    claude::Orchestrator* orch_ = nullptr;
    std::string orchPick_;  // projet choisi dans la liste, affiché à l'image suivante
    std::map<std::string, std::string> orchSavedWords_;  // liste des projets : état des non chargés, lu à l'ouverture
    bool orchRestored_ = false;  // liste enregistrée relue : elle peut être réécrite
    std::unique_ptr<claude::LocalRuntime> localRt_;
    // Isolation des agents (worktrees) : commandes git et de vérification, avec la chaîne de build dans le PATH.
    std::unique_ptr<claude::ProcessRunner> gitRunner_;
    claude::CommandRunner* gitRunner();  // modes slow / ultra low : serveur local, vérification, statistiques
    std::string dataDir_;          // dossier de données (settings.json, usage.json, local-modes/)
    std::string orchProject_;      // chemin UTF-8 du projet piloté
    bool orchShowDiscussion_ = false;
    // Rotation du cerveau, rendue visible dans la discussion : bandeau « en préparation » pendant le récap, puis
    // bandeau « nouvelle conversation » (suite de la précédente) une fois la bascule faite.
    bool orchForcePreparing_ = false;       // capture --panel orchestrator:rotation (rien n'est envoyé)
    void drawBrainRotationBanner(OpenConversation& oc, bool preparing);
    bool orchBudgetOpen_ = false;            // en-tête d'une ligne : détail du budget déplié
    bool orchShowJournal_ = false, orchJournalOpen_ = false;  // journal ouvert depuis le menu « … »
    bool orchShowBilan_ = false;             // page Orchestrateur : sélectionner l'onglet « Bilan »        // page Orchestrateur : afficher la discussion (onglet)
    // Option cliquée dans le fil de la discussion du cerveau (envoyée hors du rendu, voir tickOrchestrator).
    std::string orchQuickAnswer_, orchQuickAnswerConv_;
    struct HeldBrainChat {
        std::string convId;  // conversation du cerveau au moment de l'envoi
        std::string text;
        std::vector<claude::ImageAttachment> images;
        double since = 0;
    };
    // Saisie et affichage propres à une orchestration, rangés par projet (le formulaire de réponse est dans OrchRun).
    struct OrchUiState {
        std::vector<HeldBrainChat> heldChat;  // messages retenus pendant le récap du cerveau
        std::string brainShown;               // conversation du cerveau affichée à la frame précédente
        double rotateSince = -1;              // début du récap de rotation observé (-1 : aucun)
        double brainSwitchedAt = -1;          // moment de la dernière bascule vue (mise en évidence)
        bool showPrevRecap = false;           // récap de la conversation précédente déplié
        // Champ « Dossier du dépôt » : saisie en cours (appliquée à la sortie du champ) et état du disque en cache.
        std::string repoEdit, repoCheckedFor;
        orchpage::RepoAdvice repoAdvice;  // état du disque gardé en mémoire
        double repoCheckedAt = -10;
        bool repoEditing = false;
        std::string rulesEdit;      // « Consignes permanentes » : saisie en cours, appliquée à la sortie du champ
        bool rulesEditing = false;
        std::string rulesBase;      // consignes au début de la saisie
    };
    std::map<std::string, OrchUiState> orchUi_;
    OrchUiState& orchUi() { return orchUi_[orchProject_]; }  // de celle affichée
    int orchSettingsTab_ = -1;   // réglages à montrer (-1 : aucun ; 0 : la page ; 1 à 4 : un groupe ; 5 : Suivi)
    int orchGroupSeq_[4] = {}, orchFollowSeq_ = 0;  // un lien vers un groupe le rouvre
    std::string orchSettingsSearch_;                // « Chercher un réglage »
    bool economyOff_ = false;  // Excellence vient de désactiver un mode d'économie

    // Nouveau projet
    std::string npName_, npCwd_, npFolders_ = "Code, Infra, Docs, Idées";
    std::string npKind_ = "software";    // type du projet à créer (claude/ProjectKind)

    // Import d'historique

    // Configuration en cours d'édition (copie appliquée sur demande)
    claude::SessionConfig editConfig_;
    std::string editConfigOwner_ = "#";  // id de la conversation éditée ("" = défauts)
    std::string newRule_;

    // Résultats des boîtes de dialogue (appelées depuis un autre thread)
    std::mutex dialogMutex_;
    std::vector<std::function<void()>> dialogResults_;

public:
    // Polices accessibles aux fonctions de rendu
    ImFont* fontUi = nullptr;
    ImFont* fontBold = nullptr;
    ImFont* fontMono = nullptr;
    ImFont* fontItalic = nullptr;
};

}  // namespace app
