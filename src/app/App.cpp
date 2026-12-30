#include "app/App.h"
#include "app/DemoPanels.h"
#include "claude/Process.h"
#include "ui/StepUi.h"
#include "app/ClickProbe.h"
#include "ui/OverflowProbe.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

#include <SDL3/SDL.h>
#include <imgui.h>
#include <imgui_impl_sdl3.h>
#include <imgui_impl_sdlrenderer3.h>
#include <imgui_internal.h>
#include <imgui_freetype.h>

#include "claude/CommandLine.h"
#include "ui/FontFallbacks.h"
#include "ui/Dictation.h"
#include "ui/Anim.h"
#include "ui/AppIconData.h"
#include "ui/Theme.h"
#include "util/Paths.h"
#include "util/Strings.h"
#include "workspace/ProjectTransfer.h"

namespace {
// Icône de l'application décodée depuis le PNG embarqué ; à libérer par SDL_DestroySurface.
SDL_Surface* loadAppIcon() {
    SDL_IOStream* io = SDL_IOFromConstMem(ui::kAppIconPng, ui::kAppIconPngSize);
    return io ? SDL_LoadPNG_IO(io, true) : nullptr;
}
}  // namespace

namespace app {

using json = nlohmann::json;

namespace {
SDL_HitTestResult SDLCALL titleHitTestCb(SDL_Window* win, const SDL_Point* pt, void* data) {
    return (SDL_HitTestResult) static_cast<const App*>(data)->titleHitTest(win, pt->x, pt->y);
}

// Redimensionnement en direct : voir App::init (relais vers App::onLiveResize).
bool SDLCALL liveResizeWatch(void* userdata, SDL_Event* ev) {
    auto* app = static_cast<App*>(userdata);
    using K = App::LiveEvent;
    if (ev->type == SDL_EVENT_WINDOW_EXPOSED && ev->window.data1 == 1) app->onLiveResize(ev->window.windowID, K::Tick);
    else if (ev->type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED) app->onLiveResize(ev->window.windowID, K::Resize);
    else if (ev->type == SDL_EVENT_WINDOW_MOVED) app->onLiveResize(ev->window.windowID, K::Move);
    return true;  // l'événement continue normalement vers la file
}
}  // namespace

// ---------------------------------------------------------------------------
// Boucle principale
// ---------------------------------------------------------------------------

int App::run(int argc, char** argv) {
    // Options (tests et automatisation) :
    //   --data-dir <dossier>      réglages / disposition ailleurs que dans %APPDATA%
    //   --workspace <dossier>     racine de l'espace de travail
    //   --send "<texte>"          ouvre une conversation et envoie ce message
    //   --screenshot <f.bmp>      capture la fenêtre puis quitte…
    //   --after <secondes>        …après ce délai (défaut 3 s ; avec --send : après la réponse)
    //   --size <L>x<H>            taille de la fenêtre (tests de mise en page étroite)
    //   --scenario <f.json>       essai sans souris : étapes d'orchestration (voir Scenario.cpp)
    //   --max-wait <s>            attente maximale du travail avant la capture (défaut 120 s)
    //   --mode slow|ultra_low, --target <pct>, --horizon 4h, --budget low|medium|high|max : orchestration
    //                             (avec --orchestrate ; --target = plafond visé ET plafond de la fenêtre de 5 h)
    int optW = 0, optH = 0;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        auto next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : ""; };
        if (a == "--data-dir") optDataDir_ = next();
        else if (a == "--workspace") optWorkspace_ = next();
        else if (a == "--send") optSend_ = next();
        else if (a == "--screenshot") optScreenshot_ = next();
        else if (a == "--after") optAfter_ = std::atof(next().c_str());
        else if (a == "--cwd") optCwd_ = next();
        else if (a == "--titre") optTitle_ = next();
        else if (a == "--panel") optPanel_ = next();
        else if (a == "--nowait") optNoWait_ = true;
        else if (a == "--orchestrate") optOrchestrate_ = next();
        else if (a == "--close") optClose_ = next();
        else if (a == "--scenario") optScenario_ = next();
        else if (a == "--debordements") optOverflow_ = next();
        else if (a == "--design") optDesign_ = next();
        else if (a == "--mode") optEconomy_ = next();
        else if (a == "--target") optTarget_ = std::atof(next().c_str());
        else if (a == "--horizon") optHorizon_ = next();
        else if (a == "--budget") optBudget_ = next();
        else if (a == "--max-wait") optMaxWait_ = std::atof(next().c_str());
        else if (a == "--margin") optMargin_ = std::atof(next().c_str());
        else if (a == "--reserve") optReserve_ = std::atof(next().c_str());
        else if (a == "--size") std::sscanf(next().c_str(), "%dx%d", &optW, &optH);
    }
    if (!init()) return quietExit_ ? 0 : 1;
    if (optW > 0 && optH > 0) SDL_SetWindowSize(window_, optW, optH);
    // --panel coller : conversation neuve, image du presse-papiers jointe comme par Ctrl+V (vignette dans la capture).
    if (optPanel_ == "coller")
        if (OpenConversation* oc = newConversation(nullptr, optCwd_)) pasteClipboardImage(*oc);
    // --panel selection : réponse d'exemple (paragraphe, liste, code, tableau) où un glisser simulé sélectionne.
    if (optPanel_ == "selection")
        if (OpenConversation* oc = newConversation(nullptr, optCwd_)) {
            auto& s = *oc->session;
            s.title = "Sélection de texte";
            claude::Entry a;
            a.kind = claude::EntryKind::Assistant;
            a.time = util::nowUnix();
            a.text = "La latence mesurée sur la carte est de **320 ms** en moyenne, et `331 ms` au plus.\n\n"
                     "- Détecteur 512 × 512 sur le cœur HP\n- Classifieur `fond12` sur le cœur HE\n\n"
                     "```bash\npython scripts/board/carte.py statut\npython scripts/board/lire_dual.py\n```\n\n"
                     "| Exigence | Cible | Valeur |\n|---|---|---|\n| REQ-003 | ≤ 1 000 ms | 320 ms |\n| REQ-006 | ≥ 1 img/s | 5,4 img/s |";
            s.entries.push_back(a);
        }
    if (optPanel_ == "acces-discussion") {  // demande de lecture écrite dans la discussion de l'orchestrateur
        ws::Folder* project = workspace_.createProject("Boutique en ligne", optCwd_);
        if (OpenConversation* oc = project && loadOrchestrator(project) ? newConversation(nullptr, optCwd_) : nullptr) {
            orch_->brainConvId = oc->session->localId;
            orch_->state = claude::OrchState::WaitingHuman;  // attend l'utilisateur : rien n'est envoyé à claude
            orch_->humanQuestion = "Puis-je lire ce rapport ?";
            orch_->cycle = 2;
            shownRun()->engaged = true;
            oc->session->title = "Orchestrateur";
            claude::Entry a;
            a.kind = claude::EntryKind::Assistant;
            a.time = util::nowUnix();
            a.text = "Il me manque le rapport d'audit pour découper la suite.\n\n"
                     "@@ACCES /Users/exemple/Documents/rapports/audit.md\nLire les points relevés sur le paiement.\n@@FIN";
            oc->session->entries.push_back(a);
            openOrchestratorPage(true);
        }
    }
    if (optPanel_.rfind("artefacts", 0) == 0) setupArtifactTest();
    if (optPanel_.rfind("dictee", 0) == 0) {  // --panel dictee[:accueil|:designer] : dictée simulée, micro jamais ouvert
        ui::simulateDictation("Ceci est un texte dicté, avec des accents : été, où, ça.", optPanel_ != "dictee");
        if (optPanel_ == "dictee:designer") page_ = 3;
        if (optPanel_ == "dictee")
            if (OpenConversation* oc = newConversation(nullptr, optCwd_)) {
                oc->draft = "Début du message. ";
                oc->focusEditor = true;
                ui::requestDictation();
            }
    }
    initVersion();
    if (optPanel_ == "quitter") showQuitDialog_ = true;  // fenêtre de fermeture (capture)
    // Connexion : --panel login (connexion expirée) | login:attente (connexion en cours) | login:ok | login:conv (carte)
    if (optPanel_.rfind("login", 0) == 0) {
        const std::string err = "Failed to authenticate: this login reached its time limit and cannot be renewed. Run "
                                "`claude auth login` to sign in again, or use `claude setup-token` and set "
                                "CLAUDE_CODE_OAUTH_TOKEN for unattended jobs";
        if (optPanel_ == "login:conv" || optPanel_ == "login:ok") {
            OpenConversation* oc = newConversation(nullptr, optCwd_);
            auto& s = *oc->session;
            claude::Entry u;
            u.kind = claude::EntryKind::User;
            u.text = "Problème, le bouton « Quitter » n'apparaît pas quand je lance l'application.";
            u.time = util::nowUnix();
            s.entries.push_back(u);
            s.addSystemNote(err, true);
            s.authFailed = true;
            s.title = "Bouton Quitter";
        }
        if (optPanel_ == "login:ok") {
            showLogin_ = loginJustSucceeded_ = true;
        } else if (optPanel_ == "login:attente") {
            showLogin_ = true;
            loginStartedAt_ = 0;
        } else {
            authProblem_ = true;
            if (optPanel_ == "login") openLogin(err);
            else authReason_ = err;
        }
    }
    if (optPanel_ == "shortcuts") showShortcuts_ = true;
    if (optPanel_.rfind("relecture", 0) == 0) setupReviewDemo();  // relecture[:envoi|:git] (« :git » lit --cwd)
    if (optPanel_.rfind("planifiees", 0) == 0) {                  // planifiees[:nouvelle] : exemples, jamais lancés
        showSchedule_ = true;
        ScheduledTask a, b;
        a.title = "Revue du matin", a.prompt = "Résume les commits d'hier et les tests en échec.";
        a.repeat = Repeat::Weekdays, a.minute = 8 * 60 + 30;
        b.title = "Dépendances à mettre à jour", b.prompt = "Liste les dépendances en retard.", b.repeat = Repeat::Weekly;
        schedule_.put(a, util::nowUnix());
        schedule_.put(b, util::nowUnix());
        schedule_.hold(schedule_.tasks.back().id, "attend votre connexion à Claude");
        scheduleDraft_ = a, scheduleClock_ = clockText(a.minute);
        scheduleEditing_ = optPanel_ == "planifiees:nouvelle";
    }
    if (optPanel_ == "retour")  // fenêtre « Revenir avant ce message », message sans suivi des fichiers
        if (OpenConversation* oc = newConversation(nullptr, optCwd_)) {
            for (const char* t : {"Ajoute une remise par ligne au panier.", "Arrondis le total au centime."}) {
                claude::Entry u, a;
                u.kind = claude::EntryKind::User, u.text = t;
                a.kind = claude::EntryKind::Assistant, a.text = "C'est fait.";
                u.time = a.time = util::nowUnix();
                oc->session->entries.push_back(u);
                oc->session->entries.push_back(a);
            }
            askRewind(*oc, 2);
        }
    // --panel palette[:<saisie>] : palette de commandes ouverte, champ éventuellement rempli.
    if (optPanel_ == "palette" || optPanel_.rfind("palette:", 0) == 0) {
        palette_.request = true;
        if (optPanel_.size() > 8) palette_.query = optPanel_.substr(8);
    }
    setupCliUpdateTest();
    setupResumeTest();
    if (optPanel_ == "newproject") openNewProject_ = true;
    // Transfert de projets : --panel export[:<archive.zip>] (premier projet ; avec un chemin, l'export part tout seul)
    // | import:<archive.zip> | import!:<archive.zip> (import lancé avec les choix proposés)
    if (optPanel_.rfind("export", 0) == 0 && !workspace_.projects().empty())
        openProjectExport(workspace_.projects().front().get(), optPanel_.size() > 7 ? optPanel_.substr(7) : std::string());
    if (optPanel_.rfind("import:", 0) == 0) openProjectImport(optPanel_.substr(7));
    if (optPanel_.rfind("import!:", 0) == 0) openProjectImport(optPanel_.substr(8), true);
    if (optPanel_ == "light") settings_.theme = 1, applyTheme();
    if (optPanel_.rfind("projets", 0) == 0) showWorkspace_ = true, projectsOverlay_ = projectsOverlayNew_ = true;
    if (optPanel_ == "projets:fichiers") showInspector_ = true;
    // Page d'ouverture ; les captures --panel et un message passé en ligne de commande gardent leur écran.
    if (optPanel_.empty() && optSend_.empty()) {
        dashReadSaved(true);
        std::vector<DashRequest> requests;
        std::vector<DashWork> works;
        dashCollect(requests, works);
        if (opensOnDashboard(requests.size(), dashSaved_.size() + orchRuns_.size(), open_.size())) page_ = 1;
    }
    openStepPanel();
    if (optPanel_ == "dashboard" || optPanel_.rfind("dashboard:", 0) == 0) page_ = 1;
    if (optPanel_ == "detached") openDashboardWindow();
    if (optPanel_.rfind("guide", 0) == 0) {
        showGuide_ = true;
        if (optPanel_.size() > 5) guideSection_ = std::atoi(optPanel_.c_str() + 5);
    }
    if (optPanel_ == "gfx") showConfig_ = true, configTab_ = 6, settings_.showFps = true;
    if (optPanel_.rfind("config", 0) == 0)  // config[:onglet]
        showConfig_ = true, configTab_ = optPanel_.size() > 7 ? std::atoi(optPanel_.c_str() + 7) : 0;
    if (optPanel_.rfind("tour", 0) == 0) {
        startTour();
        if (optPanel_.size() > 4) tourStep_ = std::atoi(optPanel_.c_str() + 4);
    }
    if (optPanel_ == "welcome") showWelcomeModal_ = true;
    if (optPanel_ == "attention") {  // test visuel des signaux d'attention (Attention.cpp)
        OpenConversation* a = newConversation(nullptr, {}, true);
        OpenConversation* b = newConversation(nullptr, {}, false);
        OpenConversation* c = newConversation(nullptr, {}, false);
        if (a && b && c) {
            a->session->title = "Conversation affichée";
            b->session->title = "Tâches de l'orchestrateur";
            c->session->title = "Décision attendue";
            attnInit_ = true;
            attnConvs_[a->session->localId] = {};
            attnConvs_[b->session->localId] = {};
            attnConvs_[c->session->localId] = {};
            flash("tab:" + b->session->localId, ui::palette().accent, true);
            flash("tab:" + c->session->localId, ui::palette().warn, true);
        }
        flash("page2", ui::palette().warn, true);
        flash("page3", ui::palette().ok, true);
    }
    // Test : changement de police à chaud (atlas reconstruit après le démarrage)
    if (optPanel_.rfind("police:", 0) == 0 && optPanel_ != "police:systeme")
        settings_.uiFont = optPanel_.substr(7), fontFamilyReloadPending_ = true;
    if (optPanel_ == "police:systeme") settings_.uiFont = "system", settings_.monoFont = "system", fontFamilyReloadPending_ = true;
    if (optPanel_ == "example") createExampleProject();
    if (optPanel_ == "synthesis")  // test : synthèse du premier projet (récaps manquants d'abord)
        for (auto& p : workspace_.projects())
            if (p->name != "Divers") {
                selectedFolder_ = util::pathToUtf8(p->path);
                requestFolderRecap(p.get());
                break;
            }
    autoLoadOrchestrator();  // orchestration du dernier projet piloté (sa discussion reste hors des onglets)
    // --panel comptes[:comptes|:abonnements|:routage|:journal|:ajout|:fiche] : page Comptes (onglet choisi).
    if (optPanel_.rfind("comptes", 0) == 0) {
        page_ = 4;
        static const char* tabs[] = {"apercu", "comptes", "abonnements", "routage", "journal"};
        for (int i = 0; i < 5; ++i)
            if (optPanel_ == std::string("comptes:") + tabs[i]) accountsTab_ = i;
        if (optPanel_ == "comptes:ajout") accountsTab_ = 1, accountAdding_ = true;
        if (optPanel_ == "comptes:fiche" && !hub_.book().accounts.empty())
            accountsTab_ = 1, accountEditing_ = hub_.book().accounts.front().id;
    }
    // --panel designer[:demo|:questions|:ajuster|:creer] : page Designer (demo = conception d'exemple, sans Claude).
    if (optPanel_.rfind("designer", 0) == 0) {
        page_ = 3;
        if (optPanel_ != "designer") {
            designer_.req.description = "Une application web de recettes avec planning de la semaine et liste de courses.";
            designer_.design = claude::demoDesign();
            designer_.step = 2;
        }
        // designer:doc = conception d'exemple d'un audit ; designer:type-<id> = étape « Décrire », type présélectionné
        if (optPanel_ == "designer:doc") {
            designer_.req.kind = "document";
            designer_.design = claude::demoDesign(claude::ProjectKind::Document);
        }
        if (optPanel_.rfind("designer:type-", 0) == 0) {
            designer_.req.kind = optPanel_.substr(14);
            designer_.step = 0;
        }
        if (optPanel_ == "designer:questions") {
            claude::DesignQuestion q;
            q.question = "L'application doit-elle gérer plusieurs utilisateurs ?";
            q.why = "Un compte par personne implique authentification et base partagée : un agent de plus.";
            q.options = {"Non, un seul utilisateur local", "Oui, avec comptes"};
            q.choice = 0;
            designer_.questions = {q};
            designer_.step = 1;
        }
        // designer:echange = fenêtre « Échange avec Claude » remplie d'un exemple (sans Claude)
        // designer:echange-cache = même chose, puis le scénario du bug (scriptDesignerExchangeTest) : autre page, retour,
        // clic dans la page — la fenêtre doit rester visible.
        if (optPanel_ == "designer:echange" || optPanel_ == "designer:echange-cache") {
            designerPrompt_ = claude::designPrompt(designer_.req);
            designerExchange_ = {{0, "I'm weighing how many agents the recipe app needs.\n\nThe planning and the shopping list "
                                     "share the same data, so one agent should own the storage layer."},
                                 {1, "```json\n{\"design\": {\"name\": \"Recettes\"}}\n```"}};
            designerShowExchange_ = true;
        }
        // designer:echange-long = même fenêtre avec un échange volumineux (test de fluidité : ~150 Ko de texte)
        if (optPanel_ == "designer:echange-long") {
            designerPrompt_ = claude::designPrompt(designer_.req);
            std::string think, answer = "```json\n{\n  \"agents\": [\n";
            for (int i = 0; i < 400; ++i) {
                think += "**Étape " + std::to_string(i) + "**\n\nJe compare les découpages possibles de l'équipe : un agent par couche, "
                         "ou un agent par fonctionnalité, en tenant compte des fichiers partagés et des tests.\n\n";
                answer += "    {\"name\": \"agent-" + std::to_string(i) + "\", \"role\": \"Construit et vérifie la partie " +
                          std::to_string(i) + " du projet, avec ses tests et sa documentation.\"},\n";
            }
            answer += "  ]\n}\n```";
            designerExchange_ = {{0, think}, {2, "Lecture : README.md"}, {1, answer}};
            designerShowExchange_ = true;
        }
        if (optPanel_.rfind("designer:creer", 0) == 0) {
            // Test : dépôt dans le dossier de test (à côté de l'espace de travail), jamais chez l'utilisateur.
            designer_.cwd = util::pathToUtf8(workspace_.root().parent_path() / "depot-test");
            designer_.step = 3;
            if (optPanel_ == "designer:creer!") designerCreate();  // création réelle, dans le dossier de test
        }
    }
    // --design "<description>" : lance une conception réelle (réglages du designer.json du dossier de données).
    if (!optDesign_.empty()) {
        page_ = 3;
        designer_.req.description = optDesign_;
        designer_.step = 0;
        designerRun(false);
    }
    if (optPanel_ == "usage:mesure") refreshUsage(false);  // capture : attend la mesure (voir la boucle)
    if (optPanel_ == "dashboard:demandes") {  // demandes inventées dans les cartes du tableau de bord
        for (auto& p : workspace_.projects())
            if (!orch_ && p->name != "Divers" && !p->agents().empty()) loadOrchestrator(p.get());
        demoRequests();
    }
    // --panel dashboard:deleguer[-saisi|-commencer] : formulaire « Déléguer » (vide, saisi, saisi puis « Démarrer »).
    if (optPanel_.rfind("dashboard:deleguer", 0) == 0) {
        std::vector<DashRequest> requests;
        std::vector<DashWork> works;
        dashReadSaved(true);
        dashCollect(requests, works);
        openDelegateForm(false, works);
        // Captures : une mesure de quota inventée, pour que les barres s'affichent.
        if (optPanel_ == "dashboard:deleguer-perso") {
            usage_.onRateLimitEvent(
                {{"rateLimitType", "five_hour"}, {"utilization", 0.31}, {"resetsAt", util::nowUnix() + 7200}});
            delegate_.drafts[delegate_.project].custom = true;
        }
        if (optPanel_ != "dashboard:deleguer") {
            DelegateDraft& d = delegate_.drafts[delegate_.project];
            d.objective = "Une page qui liste les recettes de la semaine, avec les tests qui passent.";
            d.typed = true;
            delegateRefresh();
        }
        // Après « Démarrer » : formulaire fermé et travail déplié, avec deux tâches inventées. En pause : rien ne part.
        if (optPanel_ == "dashboard:deleguer-commencer")
            if (ws::Folder* f = workspace_.findFolderByPath(util::pathFromUtf8(delegate_.project));
                f && f->agents().size() > 1 && loadOrchestrator(f)) {
                claude::OrchRun& run = *shownRun();
                claude::Orchestrator& o = run.engine;
                run.engaged = true;
                o.settings.setRunObjective(false, delegate_.drafts[delegate_.project].objective);
                o.state = claude::OrchState::Paused;
                o.pauseReason = "exemple : rien n'est lancé";
                o.cycle = 1;
                o.settings.budgetMode = "subscription";
                o.subscription = true;
                o.settings.sessionShare = 0.5;
                o.windowBase = 0.3;  // 35 % de la limite, comme le budget moyen à 30 % consommés
                for (int i = 0; i < 2; ++i) {
                    claude::OrchTask t;
                    t.agent = f->agents()[i]->name;
                    t.title = "Écrire une ligne dans le journal";
                    t.task = "Écris une ligne dans le journal.";
                    t.report = "Fait : la ligne est écrite.";
                    t.sent = t.done = true;
                    o.tasks.push_back(t);
                }
                o.log.push_back({util::nowUnix(), "Étape 1 : 2 tâche(s) confiée(s)."});
                delegate_.open = false;
                feed_.open = "orch:" + delegate_.project;
                dashFeed_ = false;
            }
    }
    // --panel a-vous[:voir|:clics] : les mêmes demandes inventées, vues depuis le cockpit (ligne « À vous »).
    if (optPanel_.rfind("a-vous", 0) == 0 && optPanel_.rfind("a-vous:plusieurs", 0) != 0) {
        for (auto& p : workspace_.projects())
            if (!orch_ && p->name != "Divers" && !p->agents().empty()) loadOrchestrator(p.get());
        demoRequests();
        for (auto& oc : open_)
            if (!oc->session->permissions.empty()) oc->hiddenTab = true;
        active_ = firstVisibleTab();
        if (optPanel_ == "a-vous:voir")
            if (const auto all = barRequests(); !all.empty()) barKey_ = barDrawer_ = all.front().key;
    }
    // --panel dashboard:plusieurs, a-vous:plusieurs[:voir] : deux projets inventés, deux orchestrations actives dont
    // une pose une question. Rien n'est lancé.
    if (optPanel_ == "dashboard:plusieurs" || optPanel_.rfind("a-vous:plusieurs", 0) == 0 ||
        optPanel_.rfind("orchestrator:plusieurs", 0) == 0)
        demoSeveral();
    if (optPanel_.rfind("publier:", 0) == 0) demoPublish(optPanel_.substr(8));
    if (optPanel_ == "autorisation") demoAuthorization();
    if (optPanel_ == "consigne") demoStandingRule();
    if (optPanel_ == "dashboard:acces" || optPanel_ == "orchestrator:acces") demoAccess();
    if (optPanel_ == "apilimit") showApiLimit_ = true;  // fenêtre « Limite de dépenses API » (capture)
    if (optPanel_ == "orchestrator:discussion") orchShowDiscussion_ = true;
    // --panel orchestrator[:budget|:modeles|:execution|:discussion] : ouvre la page (et un groupe des réglages).
    if (optPanel_.rfind("orchestrator", 0) == 0 || !optOrchestrate_.empty()) {
        if (optPanel_ == "orchestrator:reglages") orchSettingsTab_ = 0;
        if (optPanel_ == "orchestrator:budget") orchSettingsTab_ = 1;
        if (optPanel_ == "orchestrator:modeles") orchSettingsTab_ = 2;
        if (optPanel_ == "orchestrator:execution") orchSettingsTab_ = 3;
        if (optPanel_ == "orchestrator:economie") orchSettingsTab_ = 4;
        // --panel orchestrator:chercher:<mots> : les réglages filtrés.
        if (optPanel_.rfind("orchestrator:chercher:", 0) == 0) {
            orchSettingsTab_ = 0;
            orchSettingsSearch_ = optPanel_.substr(22);
        }
        if (optPanel_ == "orchestrator:pilotage") orchShowPilotage_ = true;
        // Bandeau « nouvelle conversation en préparation », avec un message retenu (jamais envoyé : flush bloqué).
        if (optPanel_ == "orchestrator:rotation") orchForcePreparing_ = true;
        page_ = 2;
        if (!orch_)
            for (auto& p : workspace_.projects())
                if (p->name != "Divers" && !p->agents().empty()) {
                    loadOrchestrator(p.get());
                    break;
                }
        if (optPanel_ == "orchestrator:demandes") demoRequests();
        // --panel orchestrator:perso, orchestrator:glisser:… : quota inventé, « Personnalisé » choisi pour le premier.
        if (optPanel_ == "orchestrator:perso" || optPanel_.rfind("orchestrator:glisser:", 0) == 0) {
            usage_.onRateLimitEvent(
                {{"rateLimitType", "five_hour"}, {"utilization", 0.31}, {"resetsAt", util::nowUnix() + 7200}});
            if (optPanel_ == "orchestrator:perso") budgetChoice_[orchProject_].custom = true;
        }
        // --panel orchestrator:ouvert : questions posées avant de commencer un objectif ouvert.
        if (orch_ && optPanel_ == "orchestrator:ouvert") {
            json j = orch_->toJson();
            j["state"] = "waitingHuman";
            j["lead"] = 4;
            j["humanQuestion"] = "1. Quand allez-vous noter vos dépenses : après chaque achat, ou en une fois le dimanche ?\n"
                                 "2. Payez-vous dans plusieurs monnaies ?\n3. Que ne voulez-vous surtout pas ?";
            orch_->fromJson(j);
            orch_->holdOpenQuestions(util::nowUnix());
        }
        // --panel orchestrator:encours[:budget] : orchestration d'exemple avec une question, sans rien lancer.
        // --panel orchestrator:absence : la même, « Ne pas déranger » actif et son choix ouvert.
        if (orch_ && (optPanel_.rfind("orchestrator:encours", 0) == 0 || optPanel_ == "orchestrator:absence")) {
            const int64_t t = util::nowUnix();
            usage_.onRateLimitEvent({{"rateLimitType", "five_hour"}, {"utilization", 0.41}, {"resetsAt", t + 7200}});
            auto& o = *orch_;
            o.state = claude::OrchState::WaitingHuman;
            o.cycle = 3;
            o.settings.maxCycles = 8;
            o.settings.sessionShare = 0.5;
            o.subscription = true;
            o.windowBase = 0.29;
            o.windowSpent = 0.12;
            o.spentUsd = 1.84;
            claude::HumanQuestion q;
            q.title = "Priorité de l'opérateur puissance";
            q.text = "Quelle priorité pour l'opérateur puissance ?";
            q.options = {"Plus haute que la multiplication", "Comme la multiplication"};
            o.questions = {q};
            if (optPanel_ == "orchestrator:absence") o.settings.quietUntil = claude::nextTimeOfDay(t, 8, 0);
            orchBudgetOpen_ = optPanel_ == "orchestrator:encours:budget";
        }
        // --panel orchestrator:jauge:<cas>[:detail] : barre de budget de l'en-tête, chiffres inventés (hors
        // orchestration 20 %, orchestration 9 %, plafond 98 %). Cas : sanslimite, limite, repere, depasse, plafond,
        // expiree, absente, api, apisanslimite.
        if (orch_ && optPanel_.rfind("orchestrator:jauge:", 0) == 0) {
            const std::string cas = optPanel_.substr(19, optPanel_.find(':', 19) - 19);
            const int64_t t = util::nowUnix();
            const double used = cas == "plafond" ? 0.99 : cas == "depasse" ? 0.45 : 0.29;
            usage_.windows.clear();
            if (cas != "absente")
                usage_.onRateLimitEvent({{"rateLimitType", "five_hour"}, {"utilization", used},
                                         {"resetsAt", cas == "expiree" ? t - 10 : t + 7200}});
            auto& o = *orch_;
            o.state = claude::OrchState::Paused;
            o.pauseReason = "mise en pause par vous";
            o.cycle = 3;
            o.settings.maxCycles = 8;
            settings_.orchUsageCeiling = 0.98;
            o.settings.usagePause = 0.98;
            o.settings.budgetTolerance = 0.2;
            o.settings.sessionShare = cas == "sanslimite" ? 0.0 : cas == "depasse" ? 0.2 : 0.4;
            if (cas == "repere") o.settings.budgetEnd = 0.6;
            const bool api = cas.rfind("api", 0) == 0;
            o.settings.budgetMode = api ? "api" : "subscription";
            o.subscription = !api;
            o.settings.maxCostUsd = cas == "api" ? 10.0 : 0.0;
            o.windowBase = cas == "plafond" ? 0.90 : 0.20;
            o.windowSpent = cas == "depasse" ? 0.25 : 0.09;
            o.spentUsd = 3.2;
            orchBudgetOpen_ = optPanel_.size() > 7 && optPanel_.compare(optPanel_.size() - 7, 7, ":detail") == 0;
        }
        // --panel orchestrator:pause / :termine / :bloque : les autres états, sans rien lancer.
        if (orch_ && (optPanel_ == "orchestrator:pause" || optPanel_ == "orchestrator:termine" ||
                      optPanel_ == "orchestrator:termine:selection")) {
            auto& o = *orch_;
            const bool done = optPanel_ != "orchestrator:pause";  // « :termine:selection » : glisser simulé dans le bilan
            o.state = done ? claude::OrchState::Finished : claude::OrchState::Paused;
            o.cycle = done ? 5 : 3;
            o.settings.maxCycles = 8;
            o.settings.sessionShare = 0.5;
            o.subscription = true;
            o.windowBase = 0.29;
            o.windowSpent = 0.12;
            o.spentUsd = 1.84;
            if (done)
                o.finalSummary = "**L'opérateur puissance est en place.**\n\n- `^` est plus prioritaire que la "
                                 "multiplication et s'associe à droite.\n- 6 tests ajoutés, tous verts.\n- Reste : "
                                 "documenter l'opérateur dans le README.";
            else
                o.pauseReason = "mise en pause par vous (les tours en cours se terminent)";
            if (!done) {
                // En pause (rien ne part) : deux tâches titrées, la première finie, la suivante en file avec sa raison.
                if (ws::Folder* pf = orchProjectFolder(); pf && pf->agents().size() > 1) {
                    claude::OrchTask first, queued;
                    first.agent = pf->agents()[0]->name;
                    first.title = "Analyse de l'opérateur puissance";
                    first.task = "Lire l'analyseur et proposer la priorité de l'opérateur puissance.";
                    first.sent = first.done = true;
                    queued.agent = pf->agents()[1]->name;
                    queued.title = "Documentation de l'opérateur";
                    queued.task = "Documenter l'opérateur puissance dans le README.";
                    queued.waitReason = "attend la fin de la tâche de " + first.agent + " (suite prévue)";
                    o.tasks = {first, queued};
                }
            }
        }
        if (orch_ && optPanel_ == "orchestrator:bloque") orch_->settings.objective.clear();
        if (optPanel_ == "orchestrator:detail") orchBudgetOpen_ = true;
        // --panel orchestrator:arreter : une tâche en file pour le premier agent, et la fenêtre « Interrompre un agent ».
        if (orch_ && optPanel_ == "orchestrator:arreter")
            if (ws::Folder* pf = orchProjectFolder(); pf && !pf->agents().empty()) {
                claude::OrchTask t;
                t.agent = pf->agents().front()->name;
                t.task = "Mesurer la latence de bout en bout sur la carte et rendre le tableau des temps.";
                orch_->tasks.push_back(t);
                requestAgentStop(t.agent);
            }
        // --mode slow|ultra_low [--target 90] [--horizon 4h] : mode d'économie de l'orchestration.
        if (orch_ && !optBudget_.empty()) claude::applyBudgetPreset(orch_->settings, claude::budgetPresetFromName(optBudget_));
        if (orch_ && !optEconomy_.empty()) {
            auto& lm = orch_->settings.localModes;
            orch_->settings.setEconomyMode(claude::economyModeFromId(optEconomy_));
            if (!optHorizon_.empty()) lm.ultraLow.pacing.horizon = optHorizon_;
            if (optMargin_ >= 0) lm.ultraLow.pacing.safetyMarginPct = optMargin_;
            if (optReserve_ >= 0) lm.ultraLow.pacing.orchestratorReservePct = optReserve_;
        }
        if (orch_ && optTarget_ > 0) {
            // Plafond de la démonstration : visé par le pilote (ultra low) ET plafond dur de la fenêtre de 5 h.
            orch_->settings.localModes.ultraLow.pacing.targetUsagePct = optTarget_;
            orch_->settings.usagePause = optTarget_ / 100.0;
            orch_->settings.sessionShare = 1.0;  // tout le restant sous ce plafond (pas 25 % du préréglage « bas »)
        } else if (orch_ && (optPanel_ == "orchestrator:pilotage" || optPanel_ == "orchestrator:economie")) {
            orch_->settings.setEconomyMode(claude::EconomyMode::UltraLow);  // capture : panneau rempli
            if (optPanel_ == "orchestrator:pilotage") {
                // Pilote démarré il y a 40 min à 30 %, mesure de 55 % il y a 2 min : courbe et état visibles.
                int64_t t = util::nowUnix();
                auto& pc = orch_->pacer;
                pc.settings = orch_->settings.localModes.ultraLow.pacing;
                pc.settings.horizon = "2h";
                pc.activate({0.30, t - 2400, t + 3 * 3600, 0.20}, t - 2400);
                pc.observe({0.55, t - 120, t + 3 * 3600, 0.22});
                orch_->lastPacer = pc.decide(t);
            }
        }
        if (orch_ && !optOrchestrate_.empty()) {
            // « - » : l'objectif et les réglages enregistrés dans _orchestrateur.json (banc des worktrees).
            if (optOrchestrate_ != "-") orch_->settings.setRunObjective(false, optOrchestrate_);
            if (optEconomy_.empty() && !optScreenshot_.empty())
                orch_->settings.maxCycles = std::min(orch_->settings.maxCycles, 4);  // captures : court
            orchestratorStart();
        }
    }
    // Accueil des nouveaux utilisateurs : 1er lancement → le guide s'ouvre ; lancements 2 à 11 → un rappel
    // animé indique où le retrouver ; ensuite plus rien (sauf réinitialisation).
    settings_.launchCount++;
    if (optPanel_ == "reminder") settings_.launchCount = std::max(2, settings_.launchCount);
    if (settings_.launchCount == 1) {
        showGuide_ = true;
        guideSection_ = 0;
        settings_.tutorialSeen = true;
    } else if (settings_.launchCount <= 11) {
        showGuideReminder_ = true;
    }
    settings_.save(settingsPath_);
    if (settings_.dashDetached && optPanel_.empty()) openDashboardWindow();
    autoRefreshUsage(true);  // mesure fraîche dès le lancement
    if (!optSend_.empty()) {
        OpenConversation* oc = newConversation(nullptr, optCwd_);
        oc->draft = optSend_;
        sendDraft(*oc);
    }
    int idleFrames = 0;
    uint64_t lastFrameNs = SDL_GetTicksNS();
    while (running_) {
        bool busy = !jobs_.empty() || !toasts_.empty() || ui::anim::busy() || tourStep_ >= 0 || probe::enabled();
        for (auto& oc : open_)
            if (oc->session->state == claude::SessionState::Busy || oc->session->state == claude::SessionState::Starting)
                busy = true;
        SDL_Event ev;
        bool gotEvent = false;
        auto handleEvent = [&](SDL_Event& ev) {
            gotEvent = true;
            // Chaque contexte ImGui ne retient que les événements de sa propre fenêtre.
            ImGui::SetCurrentContext(mainCtx_);
            ImGui_ImplSDL3_ProcessEvent(&ev);
            if (dash_) {
                ImGui::SetCurrentContext(dash_->ctx);
                ImGui_ImplSDL3_ProcessEvent(&ev);
                ImGui::SetCurrentContext(mainCtx_);
            }
            switch (ev.type) {
                case SDL_EVENT_QUIT: requestQuit(); break;
                case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
                    if (ev.window.windowID == SDL_GetWindowID(window_)) closeWindow();
                    else if (dash_ && ev.window.windowID == SDL_GetWindowID(dash_->window)) dash_->closeRequested = true;
                    break;
                case SDL_EVENT_WINDOW_FOCUS_GAINED: windowFocused_ = true; break;
                case SDL_EVENT_WINDOW_FOCUS_LOST: windowFocused_ = false; break;
                case SDL_EVENT_TEXT_EDITING:
                    ui::setComposition(ev.edit.text);
                    break;
                case SDL_EVENT_TEXT_INPUT:
                    ui::setComposition("");
                    break;
                case SDL_EVENT_DROP_FILE:
                    if (ev.drop.windowID == SDL_GetWindowID(window_)) {
                        // Archive d'un projet ClaudeDesk ou export de claude.ai : fenêtre « Importer »
                        if (ev.drop.data && importArchive(ev.drop.data)) break;
                        if (ev.drop.data && !dropOnProjects(ev.drop.x, ev.drop.y, ev.drop.data))
                            if (auto* oc = active()) attachFile(*oc, ev.drop.data);
                    }
                    break;
                default: break;
            }
        };
        // Mode économie : au repos, on attend les événements au lieu de redessiner en continu.
        if (settings_.ecoIdle && !busy && idleFrames > 4 && SDL_WaitEventTimeout(&ev, 250)) handleEvent(ev);
        while (SDL_PollEvent(&ev)) handleEvent(ev);
        idleFrames = gotEvent ? 0 : idleFrames + 1;
        if (dash_ && dash_->closeRequested) closeDashboardWindow();
        tickBackground();
        tickTray();
        tickCloseOption();
        tickScenario();
        if (fontReloadPending_) {
            applyFontLoader(true);
            fontReloadPending_ = false;
        }
        if (fontFamilyReloadPending_) {
            reloadFontFamilies();
            fontFamilyReloadPending_ = false;
        }
        applyVSync();
        if (trayHidden_ || (SDL_GetWindowFlags(window_) & SDL_WINDOW_MINIMIZED)) {
            now_ = SDL_GetTicks() / 1000.0;
            processAsyncResults();
            if (!trayHidden_) dashboardFrame();  // le tableau de bord détaché reste vivant
            // Réduite : on continue de lire les réponses de Claude, à cadence réduite si l'on économise l'énergie.
            float hz = trayHidden_ ? 10.0f
                       : settings_.ecoBackground ? (float)std::max(5, settings_.backgroundFps) : std::max(30.0f, displayHz_);
            SDL_DelayPrecise((uint64_t)(1e9 / hz));
            continue;
        }
        frame();
        // Cadence : limite choisie, ou 30 i/s en arrière-plan si demandé.
        {
            bool focused = windowFocused_ || (dash_ && (SDL_GetWindowFlags(dash_->window) & SDL_WINDOW_INPUT_FOCUS));
            int cap = settings_.fpsMode == 1 ? std::max(10, settings_.fpsCap) : 0;
            int bg = std::max(5, settings_.backgroundFps);
            if (!focused && settings_.ecoBackground) cap = cap ? std::min(cap, bg) : bg;
            if (cap > 0) {
                uint64_t target = 1000000000ull / (uint64_t)cap;
                uint64_t el = SDL_GetTicksNS() - lastFrameNs;
                if (el < target) SDL_DelayPrecise(target - el);
            }
            lastFrameNs = SDL_GetTicksNS();
        }
    }
    shutdown();
    return 0;
}

bool App::init() {
#ifdef _WIN32
    // Icône des fenêtres et de la barre des tâches : ressource 1 de l'exe (assets/icon/claudedesk.rc).
    SDL_SetHint(SDL_HINT_WINDOWS_INTRESOURCE_ICON, "1");
    SDL_SetHint(SDL_HINT_WINDOWS_INTRESOURCE_ICON_SMALL, "1");
#endif
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        SDL_Log("SDL_Init : %s", SDL_GetError());
        return false;
    }
    fs::path dataDir = optDataDir_.empty() ? util::appDataDir() : util::pathFromUtf8(optDataDir_);
    {
        std::error_code ec;
        fs::create_directories(dataDir, ec);
    }
    dataDir_ = util::pathToUtf8(dataDir);
    // ClaudeDesk déjà ouvert, sans fenêtre, le temps que ses agents finissent : on rouvre sa fenêtre au lieu de
    // démarrer une seconde instance sur les mêmes données.
    if (wakeBackgroundInstance(dataDir_)) {
        quietExit_ = true;
        SDL_Quit();
        return false;
    }
    settingsPath_ = util::pathToUtf8(dataDir / "settings.json");
    usagePath_ = util::pathToUtf8(dataDir / "usage.json");
    iniPath_ = util::pathToUtf8(dataDir / "layout.ini");
    {
        // Le panneau « Espace de travail » s'appelle désormais « Projets » : on garde sa place dans la disposition.
        std::string ini;
        if (util::readFile(dataDir / "layout.ini", ini) && ini.find("[Window][Espace de travail]") != std::string::npos) {
            util::replaceAll(ini, "[Window][Espace de travail]", "[Window][Projets]");
            util::writeFileAtomic(dataDir / "layout.ini", ini);
        }
    }
    settings_.load(settingsPath_);
    showWorkspace_ = settings_.panelProjects, showInspector_ = settings_.panelInspector;
    showUsage_ = settings_.panelUsage, showConfig_ = settings_.panelConfig;
    // Facturation (abonnement / clé API) : avant tout lancement de processus claude.
    apiKeyPath_ = util::pathToUtf8(dataDir / "api_key.bin");
    apiKey_ = claude::loadApiKey(apiKeyPath_);
    applyAuthMode();
    usage_.load(usagePath_);
    initAccounts();  // comptes d'IA, passerelle locale (avant toute conversation)
    designerPath_ = util::pathToUtf8(dataDir / "designer.json");
    loadDesigner();

    dpiScale_ = SDL_GetDisplayContentScale(SDL_GetPrimaryDisplay());
    if (dpiScale_ <= 0) dpiScale_ = 1.0f;
    SDL_WindowFlags winFlags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY | SDL_WINDOW_HIDDEN;
#ifdef _WIN32
    // Pas de barre de titre Windows : la barre de menus en tient lieu (déplacement, boutons, à la manière de VS Code).
    // SDL garde le cadre natif sous le capot : ancrage sur les bords, animations, Alt+Espace.
    customTitleBar_ = true;
    winFlags |= SDL_WINDOW_BORDERLESS;
#endif
    window_ = SDL_CreateWindow("ClaudeDesk", (int)(1480 * dpiScale_), (int)(920 * dpiScale_), winFlags);
    if (!window_) return false;
    if (customTitleBar_ && !SDL_SetWindowHitTest(window_, titleHitTestCb, this)) customTitleBar_ = false;
#ifndef _WIN32
    // Sous Windows, l'icône vient de la ressource de l'exe (SDL_HINT_WINDOWS_INTRESOURCE_ICON).
    if (SDL_Surface* icon = loadAppIcon()) {
        SDL_SetWindowIcon(window_, icon);
        SDL_DestroySurface(icon);
    }
#endif
    // Moteur de rendu GPU choisi (Direct3D 12/11, Vulkan, OpenGL…), sinon le meilleur disponible.
    if (!settings_.renderDriver.empty()) renderer_ = SDL_CreateRenderer(window_, settings_.renderDriver.c_str());
    if (!renderer_) renderer_ = SDL_CreateRenderer(window_, nullptr);
    if (!renderer_) return false;
    rendererName_ = SDL_GetRendererName(renderer_) ? SDL_GetRendererName(renderer_) : "?";
    if (const SDL_DisplayMode* dm = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(window_)); dm && dm->refresh_rate > 0)
        displayHz_ = dm->refresh_rate;
    applyVSync();
    previews_.init(renderer_, util::pathToUtf8(dataDir / "apercus"));
    SDL_SetWindowPosition(window_, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
    SDL_ShowWindow(window_);

    IMGUI_CHECKVERSION();
    mainCtx_ = ImGui::CreateContext();
    ImGui::SetCurrentContext(mainCtx_);
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable | ImGuiConfigFlags_NavEnableKeyboard;
    io.IniFilename = iniPath_.c_str();
    io.ConfigWindowsMoveFromTitleBarOnly = true;
    io.ConfigInputTextCursorBlink = true;
    io.ConfigDockingWithShift = false;
    ImGui_ImplSDL3_InitForSDLRenderer(window_, renderer_);
    ImGui_ImplSDLRenderer3_Init(renderer_);
    mainFonts_ = loadFonts();
    useFonts(mainFonts_);
    applyTheme();

    claude::setCliCatalog(settings_.cliCatalog);
    claudeExe_ = settings_.claudeExe.empty() ? claude::findClaudeExecutable() : settings_.claudeExe;
    if (app::isDemoPanel(optPanel_, !optSend_.empty() || !optOrchestrate_.empty() || !optDesign_.empty()))
        claude::Process::blockCalls(claudeExe_);
    fs::path root = !optWorkspace_.empty()             ? util::pathFromUtf8(optWorkspace_)
                    : settings_.workspaceRoot.empty() ? util::documentsDir() / "ClaudeDesk"
                                                      : util::pathFromUtf8(settings_.workspaceRoot);
    if (!workspace_.open(root)) toast("Impossible d'ouvrir le dossier des projets : " + util::pathToUtf8(root), true);
    if (claudeExe_.empty())
        toast("Claude Code introuvable : indiquez son chemin dans Configuration › Application.", true);

    initSchedule();
    // Réouvre les conversations de la dernière fois.
    for (auto& id : settings_.openTabs) openConversation(id);
    for (size_t i = 0; i < open_.size(); ++i)
        if (open_[i]->session->localId == settings_.activeTab) selectTab_ = (int)i;
    // Redimensionnement en direct : sous Windows, la boucle modale du système bloque notre boucle principale tant
    // que l'utilisateur tient le bord de la fenêtre (zones noires, contenu pas recalé). SDL envoie alors des
    // SDL_EVENT_WINDOW_EXPOSED (data1 = 1) qu'on peut traiter directement depuis un « event watch » : on y dessine.
    // Ces « tics » viennent d'un minuteur Windows (WM_TIMER), priorité la plus basse : tant que la souris bouge, ils
    // n'arrivent presque jamais, d'où des bandes noires en agrandissant. On dessine donc aussi au moment même où la
    // taille change (SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED, envoyé pendant WM_WINDOWPOSCHANGED, après que le moteur de
    // rendu SDL a redimensionné sa chaîne d'images). Même problème quand on DÉPLACE la fenêtre (même boucle modale) :
    // le minuteur seul plafonnait à 30–50 i/s, on dessine donc aussi sur SDL_EVENT_WINDOW_MOVED, à la cadence voulue.
    SDL_AddEventWatch(liveResizeWatch, this);
    return true;
}

void App::onLiveResize(uint32_t window, LiveEvent kind) {
    if (inFrame_ || !running_ || !mainCtx_) return;
    if (kind == LiveEvent::Resize && window == SDL_GetWindowID(window_)) {
        int w = 0, h = 0;
        SDL_GetWindowSizeInPixels(window_, &w, &h);
        if (w == drawnW_ && h == drawnH_) return;  // déjà dessinée à cette taille
    }
    if (kind == LiveEvent::Move) {
        // Un déplacement envoie un événement par mouvement de souris (jusqu'à 1000/s) : on dessine au rythme voulu,
        // pas à chaque fois. En VSync, Present attend déjà le rafraîchissement : la marge évite de sauter une image.
        uint64_t interval = 0;
        if (settings_.fpsMode == 0) interval = (uint64_t)(1e9 / std::max(30.0f, displayHz_) * 0.75);
        else if (settings_.fpsMode == 1) interval = 1000000000ull / (uint64_t)std::max(10, settings_.fpsCap);
        if (SDL_GetTicksNS() - frameStartNs_ < interval) return;
    }
    // Le contexte ImGui courant doit être celui de la fenêtre principale (frame() gère celui du tableau de bord).
    ImGui::SetCurrentContext(mainCtx_);
    frame();
}

// Nouvelle police choisie : atlas reconstruits (fenêtre principale et tableau de bord détaché), mises en page
// des messages recalculées.
void App::reloadFontFamilies() {
    ImGuiContext* prev = ImGui::GetCurrentContext();
    ImGui::SetCurrentContext(mainCtx_);
    mainFonts_ = loadFonts();
    if (dash_) {
        ImGui::SetCurrentContext(dash_->ctx);
        dash_->fonts = loadFonts();
    }
    ImGui::SetCurrentContext(prev ? prev : mainCtx_);
    useFonts(prev == mainCtx_ || !dash_ ? mainFonts_ : dash_->fonts);
    for (auto& o : open_) o->cache.clear();
}

// Toutes les 3 s : les réglages ont-ils changé depuis la dernière écriture ? (comparaison du JSON enregistré)
bool App::narrow() const { return ImGui::GetMainViewport()->WorkSize.x < 900 * dpiScale_; }

bool App::projectsCollapsed() const { return narrow() && !projectsPinned_ && tourStep_ < 0; }

void App::autosaveSettings() {
    if (!tourSaved_) {  // les panneaux ouverts sont retenus (sauf ceux que la visite guidée ouvre)
        settings_.panelProjects = showWorkspace_, settings_.panelInspector = showInspector_;
        settings_.panelUsage = showUsage_, settings_.panelConfig = showConfig_;
    }
    if (now_ - settingsCheckedAt_ < 3.0 || settingsPath_.empty()) return;
    settingsCheckedAt_ = now_;
    std::string cur = settings_.dump();
    if (settingsSnapshot_.empty()) {
        settingsSnapshot_ = cur;
        return;
    }
    if (cur != settingsSnapshot_) {
        settings_.save(settingsPath_);
        settingsSnapshot_ = cur;
    }
}

void App::useFonts(const FontSet& f) {
    fontItalic = f.italic ? f.italic : f.ui;
    fontUi = f.ui;
    fontBold = f.bold;
    fontMono = f.mono;
}

void App::applyVSync() {
    int want = settings_.fpsMode == 0 ? 1 : 0;
    if (want == vsyncApplied_ || !renderer_) return;
    SDL_SetRenderVSync(renderer_, want);
    vsyncApplied_ = want;
}

// Choisit le moteur de rendu des polices (FreeType ou stb_truetype) pour l'atlas du contexte courant.
void App::applyFontLoader(bool force) {
    auto apply = [&](ImFontAtlas* atlas) {
        const ImFontLoader* ft = ImGuiFreeType::GetFontLoader();
        const ImFontLoader* stb = ImFontAtlasGetFontLoaderForStbTruetype();
        const ImFontLoader* want = settings_.fontRenderer == 2 ? stb : ft;
        unsigned flags = ImGuiFreeTypeLoaderFlags_LoadColor;  // emoji en couleur
        if (settings_.fontRenderer == 0) flags |= ImGuiFreeTypeLoaderFlags_LightHinting;
        // 3 : hinting natif de la police (instructions TrueType), le plus net pour les polices bien « hintées »
        if (settings_.fontRenderer == 1) flags |= ImGuiFreeTypeLoaderFlags_NoHinting;
        atlas->FontLoaderFlags = flags;
        if (force && atlas->FontLoader == want) atlas->SetFontLoader(want == ft ? stb : ft);  // reconstruit les glyphes
        atlas->SetFontLoader(want);
    };
    if (!force) {
        apply(ImGui::GetIO().Fonts);
        return;
    }
    ImGuiContext* prev = ImGui::GetCurrentContext();
    ImGui::SetCurrentContext(mainCtx_);
    apply(ImGui::GetIO().Fonts);
    if (dash_) {
        ImGui::SetCurrentContext(dash_->ctx);
        apply(ImGui::GetIO().Fonts);
        dash_->fontRendererApplied = settings_.fontRenderer;
    }
    ImGui::SetCurrentContext(prev);
}

// Remet toutes les préférences à zéro (les conversations de l'espace de travail sont conservées).
void App::resetPreferences() {
    std::string root = settings_.workspaceRoot;
    settings_ = Settings();
    settings_.load("");  // valeurs par défaut (modèles de prompts…)
    settings_.workspaceRoot = root;
    settings_.save(settingsPath_);
    std::error_code ec;
    fs::remove(util::pathFromUtf8(iniPath_), ec);  // disposition des panneaux
    ImGui::GetIO().IniFilename = nullptr;          // ne pas la réécrire en quittant
    open_.clear();
    if (util::relaunchSelf()) running_ = false;
    else toast("Préférences réinitialisées : relancez ClaudeDesk.", false);
}

void App::restartApp() {
    saveAll();
    settings_.save(settingsPath_);
    if (util::relaunchSelf()) running_ = false;
    else toast("Relance impossible : redémarrez ClaudeDesk à la main.", true);
}

// Polices système par plateforme : premier fichier existant de chaque liste
// (`index` = numéro de face dans un .ttc), plus des polices de secours fusionnées
// pour les symboles et les écritures non latines.
namespace {
struct FontFile {
    const char* path;
    int index = 0;
};
// Polices fournies avec ClaudeDesk (assets/fonts, copiées dans fonts/ à côté de l'exécutable). Licence SIL OFL.
// Polices d'interface fournies : identifiant (Settings::uiFont), nom, fichiers (normal, gras, italique).
struct UiFontFamily {
    const char* id;
    const char* regular;
    const char* bold;
    const char* italic;
};
const UiFontFamily kUiFamilies[] = {
    {"plex", "IBMPlexSans-Regular.ttf", "IBMPlexSans-SemiBold.ttf", "IBMPlexSans-Italic.ttf"},
    {"noto", "NotoSans-Regular.ttf", "NotoSans-SemiBold.ttf", "NotoSans-Italic.ttf"},
    {"inter", "Inter-Regular.ttf", "Inter-SemiBold.ttf", "Inter-Italic.ttf"},
};
const UiFontFamily* findUiFontFamily(const std::string& id) {
    for (auto& f : kUiFamilies)
        if (id == f.id) return &f;
    return nullptr;  // "system"
}
std::string bundledFont(const char* file) {
    const char* base = SDL_GetBasePath();
    if (!base) return {};
    return std::string(base) + "fonts/" + file;
}
#if defined(_WIN32)
const FontFile kUi[] = {{"C:/Windows/Fonts/segoeui.ttf"}};
const FontFile kBold[] = {{"C:/Windows/Fonts/seguisb.ttf"}, {"C:/Windows/Fonts/segoeuib.ttf"}};  // semi-gras, comme VS Code
const FontFile kItalic[] = {{"C:/Windows/Fonts/segoeuii.ttf"}};
const FontFile kMono[] = {{"C:/Windows/Fonts/consola.ttf"}};
const FontFile kFallbacks[] = {{"C:/Windows/Fonts/seguisym.ttf"}, {"C:/Windows/Fonts/seguiemj.ttf"},
                               {"C:/Windows/Fonts/msyh.ttc"}};
#elif defined(__APPLE__)
// Arial : seule famille présente sur tous les macOS en fichiers séparés regular/gras/italique
// (SF Pro est une police variable dont FreeType ne charge que la graisse par défaut).
const FontFile kUi[] = {{"/System/Library/Fonts/Supplemental/Arial.ttf"}, {"/Library/Fonts/Arial.ttf"},
                        {"/System/Library/Fonts/SFNS.ttf"}};
const FontFile kBold[] = {{"/System/Library/Fonts/Supplemental/Arial Bold.ttf"}, {"/Library/Fonts/Arial Bold.ttf"}};
const FontFile kItalic[] = {{"/System/Library/Fonts/Supplemental/Arial Italic.ttf"},
                            {"/Library/Fonts/Arial Italic.ttf"}};
const FontFile kMono[] = {{"/System/Library/Fonts/Menlo.ttc", 0}, {"/System/Library/Fonts/SFNSMono.ttf"},
                          {"/System/Library/Fonts/Monaco.ttf"}};
// Apple Color Emoji (bitmaps sbix à tailles fixes) n'est pas fusionnée : rendu non fiable.
const FontFile kFallbacks[] = {{"/System/Library/Fonts/Apple Symbols.ttf"},
                               {"/System/Library/Fonts/Supplemental/Arial Unicode.ttf"},
                               {"/Library/Fonts/Arial Unicode.ttf"}};
#else
const FontFile kUi[] = {{"/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf"},
                        {"/usr/share/fonts/TTF/DejaVuSans.ttf"}};
const FontFile kBold[] = {{"/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf"},
                          {"/usr/share/fonts/TTF/DejaVuSans-Bold.ttf"}};
const FontFile kItalic[] = {{"/usr/share/fonts/truetype/dejavu/DejaVuSans-Oblique.ttf"},
                            {"/usr/share/fonts/TTF/DejaVuSans-Oblique.ttf"}};
const FontFile kMono[] = {{"/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf"},
                          {"/usr/share/fonts/TTF/DejaVuSansMono.ttf"}};
const FontFile kFallbacks[] = {{"/usr/share/fonts/truetype/noto/NotoSansSymbols2-Regular.ttf"}};
#endif
}  // namespace

FontSet App::loadFonts() {
    ImGuiIO& io = ImGui::GetIO();
    io.Fonts->Clear();
    applyFontLoader(false);
    auto exists = [](const char* p) {
        std::error_code ec;
        return fs::exists(util::pathFromUtf8(p), ec);
    };
    // `preferred` : police fournie, essayée avant les polices du système.
    auto addWithFallbacks = [&](auto& candidates, const std::string& preferred = {}) -> ImFont* {
        ImFont* f = nullptr;
        if (!preferred.empty() && exists(preferred.c_str())) {
            ImFontConfig cfg;
            cfg.RasterizerMultiply = settings_.fontWeight;
            f = io.Fonts->AddFontFromFileTTF(preferred.c_str(), settings_.fontSize, &cfg);
        }
        for (const FontFile& c : candidates) {
            if (f) break;
            if (!exists(c.path)) continue;
            ImFontConfig cfg;
            cfg.FontNo = c.index;
            cfg.RasterizerMultiply = settings_.fontWeight;
            if ((f = io.Fonts->AddFontFromFileTTF(c.path, settings_.fontSize, &cfg))) break;
        }
        if (!f) f = io.Fonts->AddFontDefault();
        // Secours fournis d'abord : icônes et signes ont le même dessin sur toutes les machines.
        for (const char* file : ui::kBundledFallbackFonts) {
            const std::string path = bundledFont(file);
            if (!exists(path.c_str())) continue;
            ImFontConfig merge;
            merge.MergeMode = true;
            io.Fonts->AddFontFromFileTTF(path.c_str(), settings_.fontSize, &merge);
        }
        for (const ui::GlyphRemap& r : ui::kGlyphRemaps) f->AddRemapChar((ImWchar)r.from, (ImWchar)r.to);
        for (const FontFile& fb : kFallbacks) {
            if (!exists(fb.path)) continue;
            ImFontConfig merge;
            merge.MergeMode = true;
            merge.FontNo = fb.index;
            io.Fonts->AddFontFromFileTTF(fb.path, settings_.fontSize, &merge);
        }
        return f;
    };
    FontSet set;
    const UiFontFamily* fam = findUiFontFamily(settings_.uiFont);
    set.ui = addWithFallbacks(kUi, fam ? bundledFont(fam->regular) : std::string());
    set.bold = addWithFallbacks(kBold, fam ? bundledFont(fam->bold) : std::string());
    set.mono = addWithFallbacks(kMono, settings_.monoFont == "jetbrains" ? bundledFont("JetBrainsMono.ttf") : std::string());
    set.italic = addWithFallbacks(kItalic, fam ? bundledFont(fam->italic) : std::string());
    io.FontDefault = set.ui;
    return set;
}

void App::applyTheme() {
    ui::applyTheme((ui::ThemeId)settings_.theme, dpiScale_ * settings_.uiScale, settings_.compactUi);
    ImGuiStyle& s = ImGui::GetStyle();
    s.FontSizeBase = settings_.fontSize;
    s.FontScaleDpi = dpiScale_;
    s.FontScaleMain = settings_.uiScale;
    s.AntiAliasedLines = s.AntiAliasedFill = s.AntiAliasedLinesUseTex = true;
    s.CurveTessellationTol = settings_.highQuality ? 0.5f : 1.25f;
    s.CircleTessellationMaxError = settings_.highQuality ? 0.12f : 0.30f;
}

int App::titleHitTest(SDL_Window* win, int x, int y) const {
    int w = 0, h = 0;
    SDL_GetWindowSize(win, &w, &h);
    if (!(SDL_GetWindowFlags(win) & (SDL_WINDOW_MAXIMIZED | SDL_WINDOW_FULLSCREEN))) {
        // Bords de redimensionnement (plus larges dans les coins).
        const int b = std::max(4, (int)std::lround(5 * dpiScale_)), c = b * 3;
        const bool l = x < b, r = x >= w - b, t = y < b, d = y >= h - b;
        const bool lc = x < c, rc = x >= w - c, tc = y < c, dc = y >= h - c;
        if ((t && lc) || (l && tc)) return SDL_HITTEST_RESIZE_TOPLEFT;
        if ((t && rc) || (r && tc)) return SDL_HITTEST_RESIZE_TOPRIGHT;
        if ((d && lc) || (l && dc)) return SDL_HITTEST_RESIZE_BOTTOMLEFT;
        if ((d && rc) || (r && dc)) return SDL_HITTEST_RESIZE_BOTTOMRIGHT;
        if (t) return SDL_HITTEST_RESIZE_TOP;
        if (d) return SDL_HITTEST_RESIZE_BOTTOM;
        if (l) return SDL_HITTEST_RESIZE_LEFT;
        if (r) return SDL_HITTEST_RESIZE_RIGHT;
    }
    if (y >= menuBarRect_[1] && y < menuBarRect_[3])
        for (const auto& z : titleDrag_)
            if (x >= z[0] && x < z[1]) return SDL_HITTEST_DRAGGABLE;
    return SDL_HITTEST_NORMAL;
}

SDL_Texture* App::appIconTexture() {
    if (!appIconTex_ && !appIconFailed_ && renderer_) {
        if (SDL_Surface* s = loadAppIcon()) {
            appIconTex_ = SDL_CreateTextureFromSurface(renderer_, s);
            SDL_DestroySurface(s);
        }
        if (appIconTex_) SDL_SetTextureScaleMode(appIconTex_, SDL_SCALEMODE_LINEAR);
        appIconFailed_ = !appIconTex_;
    }
    return appIconTex_;
}

void App::shutdown() {
    SDL_RemoveEventWatch(liveResizeWatch, this);
    settings_.openTabs.clear();
    for (auto& oc : open_)
        if (!oc->session->entries.empty() && !oc->hiddenTab) settings_.openTabs.push_back(oc->session->localId);
    if (auto* oc = active()) settings_.activeTab = oc->session->localId;
    bool detached = dash_ != nullptr;
    settings_.dashSeenAt = util::nowUnix();
    closeDashboardWindow();
    settings_.dashDetached = detached;
    saveOrchestrations();
    syncOpenOrchestrations();
    if (designerDirty_) saveDesigner();
    saveAll();
    // Les processus se terminent en parallèle (fils d'arrière-plan), puis on les attend tous.
    for (auto& oc : open_) oc->session->stop(false);
    open_.clear();
    claude::ClaudeSession::joinBackgroundStops();
    jobs_.clear();
    cliUpdater_.detach();
    if (backgroundQuit_ || trayHidden_) clearPresence();  // fermée sans fenêtre : le verrou de présence disparaît
    destroyTray();
    settings_.save(settingsPath_);
    usage_.save(usagePath_);
    hub_.shutdown();
    sweepThumbs(true);
    player_.close();
    previews_.shutdown();
    if (appIconTex_) SDL_DestroyTexture(appIconTex_);
    ImGui::SetCurrentContext(mainCtx_);
    ImGui_ImplSDLRenderer3_Shutdown();
    ImGui_ImplSDL3_Shutdown();
    ImGui::DestroyContext(mainCtx_);
    SDL_DestroyRenderer(renderer_);
    SDL_DestroyWindow(window_);
    SDL_Quit();
}

void App::frame() {
    // Pas de frame imbriquée : un « event watch » (redimensionnement en direct) peut se déclencher pendant le rendu.
    if (inFrame_) return;
    struct Guard {
        bool& f;
        explicit Guard(bool& b) : f(b) { f = true; }
        ~Guard() { f = false; }
    } guard(inFrame_);
    frameStartNs_ = SDL_GetTicksNS();
    SDL_GetWindowSizeInPixels(window_, &drawnW_, &drawnH_);
    now_ = SDL_GetTicks() / 1000.0;
    closeDeferredConversations();
    if (!duplicateLater_.empty()) duplicateConversation(std::exchange(duplicateLater_, {}));
    sweepThumbs();
    previews_.webPages = settings_.webPreviews;
    previews_.pump(now_);
    processAsyncResults();

    ImGui_ImplSDLRenderer3_NewFrame();
    ImGui_ImplSDL3_NewFrame();
    if (!optScreenshot_.empty()) scriptSessionBarDrag();
    if (!optScreenshot_.empty()) scriptTextSelection();
    if (!optScreenshot_.empty()) scriptDesignerExchangeTest();
    if (!optScreenshot_.empty()) scriptProjectsClick();
    if (!optScreenshot_.empty()) scriptPlayer();
    if (!optScreenshot_.empty()) scriptRequestBar();
    if (!optOverflow_.empty()) ui::overflow::watch();
    probe::feed();
    ImGui::NewFrame();
    ui::anim::newFrame(settings_.animations, settings_.animSpeed, true);

    const bool step = stepPageShown();
    if (!step) handleGlobalShortcuts();
    tickVersion();
    if (!step || customTitleBar_) drawMenuBar();  // barre de titre intégrée : boutons de fenêtre gardés
    if (!step) drawStatusBar();
    if (page_ == 1 && dash_) page_ = 0;  // tableau de bord déjà dans sa propre fenêtre
    if (!step) drawRequestBar();         // « À vous », sous la barre de menus
    // Fondu à l'arrivée sur une page
    if (page_ != lastPage_) {
        lastPage_ = page_;
        pageFadeStart_ = now_;
    }
    float pageAlpha = settings_.animations ? ui::anim::easeOutCubic((float)((now_ - pageFadeStart_) / (0.28 / settings_.animSpeed))) : 1.0f;
    if (pageAlpha < 1.0f) ui::anim::markBusy();
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, std::max(0.05f, pageAlpha));
    // Page « tableau de bord » : la disposition du cockpit est gardée en vie mais masquée.
    // Panneaux épurés (à la VS Code) : un seul × par panneau (sur son onglet), pas de menu « ▼ » ni de bouton de
    // fermeture du groupe à droite. Ces drapeaux se transmettent à tous les nœuds de la disposition.
    const ImGuiDockNodeFlags dockFlags = (ImGuiDockNodeFlags)(ImGuiDockNodeFlags_NoWindowMenuButton | ImGuiDockNodeFlags_NoCloseButton);
    ImGuiID dock = ImGui::DockSpaceOverViewport(0, nullptr, (page_ != 0 || step ? ImGuiDockNodeFlags_KeepAliveOnly : ImGuiDockNodeFlags_None) | dockFlags);
    {
        ImGuiDockNode* node = ImGui::DockBuilderGetNode(dock);
        static bool checked = false;
        if (page_ == 0 && !step && (resetLayout_ || (!checked && node && node->IsLeafNode() && node->Windows.Size == 0))) {
            buildDefaultLayout(dock);
            resetLayout_ = false;
        }
        if (page_ == 0 && !step) checked = true;
    }

    // Pages 1 à 3 : une fenêtre plein écran. Un clic dans la page, ou son retour à l'écran après un changement de page,
    // la ferait passer DEVANT les fenêtres flottantes (« Échange avec Claude », guide, journal, notifications…), qui
    // disparaîtraient derrière elle sans moyen de les faire revenir. La page reste donc tout au fond, juste devant
    // l'hôte du dockspace (sans NoBringToFrontOnFocus, qui la ferait passer derrière cet hôte).
    auto beginPage = [&](const char* id) {
        const ImGuiViewport* vp = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(vp->WorkPos);
        ImGui::SetNextWindowSize(vp->WorkSize);
        ImGui::Begin(id, nullptr,
                     ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                         ImGuiWindowFlags_NoDocking);
        ImGui::BringWindowToDisplayBack(ImGui::GetCurrentWindow());
        char host[40];  // nom de la fenêtre hôte que crée DockSpaceOverViewport (imgui.cpp)
        std::snprintf(host, sizeof host, "WindowOverViewport_%08X", vp->ID);
        if (ImGuiWindow* h = ImGui::FindWindowByName(host)) ImGui::BringWindowToDisplayBack(h);
    };
    if (step) {
        beginPage("##steppage");
        drawStepPage();
        ImGui::End();
    } else if (page_ == 1) {
        beginPage("##dashpage");
        drawDashboard(false);
        ImGui::End();
    } else if (page_ == 2) {
        beginPage("##orchpage");
        drawOrchestratorPage();
        ImGui::End();
    } else if (page_ == 3) {
        beginPage("##designpage");
        drawDesignerPage();
        ImGui::End();
    } else if (page_ == 4) {
        beginPage("##accountspage");
        drawAccountsPage();
        ImGui::End();
    } else {
        if (!narrow()) projectsPinned_ = projectsOverlay_ = false;
        projectsRect_[2] = projectsRect_[0] - 1;  // aucune zone de dépôt tant que Projets n'est pas dessiné
        if (showWorkspace_ && !projectsCollapsed()) drawWorkspacePanel();
        if (showInspector_) drawInspector();
        drawConversationArea();
        if (showUsage_) drawUsagePanel();
        if (showConfig_) drawConfigWindow();
        if (showLog_) drawLogWindow();
        if (projectsOverlay_ && projectsCollapsed()) drawProjectsOverlay();
    }
    ImGui::PopStyleVar();  // fondu de page
    if (!step) {
        if (showGuide_) drawGuideWindow();
        drawWelcomeModal();
        drawGuideReminder();
        drawTour();
        drawRequestDrawer();
    }
    if (showShortcuts_) drawShortcutsWindow();
    if (showAbout_) drawAboutWindow();
    drawNewProjectPopup();
    drawTransferWindow();
    drawResumeWindow();
    drawLoginWindow();
    drawApiLimitWindow();
    drawQuitDialog();
    drawRestartDialog();
    drawAgentStopDialog();
    drawDesignerExchange();
    drawArtifactGallery();
    drawArtifactViewer();
    drawReviewWindow();
    drawSchedule();
    drawRewindDialog();
    drawPalette();
    if (ui::selTakeCopied()) toast("Sélection copiée.");
    if (!ui::tickDictation(now_)) toast("La dictée du système n'a pas pu s'ouvrir : cliquez d'abord dans un champ de saisie.", true);
    if (!step) drawCliUpdateCard();

    // Notifications éphémères en haut à droite : en bas, elles couvriraient la saisie et son bouton d'envoi.
    // Le tableau de bord les place lui-même, dans une bande au-dessus de son champ (FeedPage.cpp).
    while (!toasts_.empty() && toasts_.front().until < now_) toasts_.pop_front();
    // Mode simplifié : affichée seulement une fois sa place réservée par l'écran.
    if (!toasts_.empty() && !(step && step_.toastH <= 0) && !(!step && page_ == 1)) {
        const ImGuiViewport* vp = ImGui::GetMainViewport();
        // Glisse depuis la droite à l'arrivée du plus récent
        float slide = settings_.animations ? 1.0f - ui::anim::easeOutCubic((float)((now_ - toasts_.back().start) / 0.3)) : 0.0f;
        if (slide > 0) ui::anim::markBusy();
        if (step) {  // mode simplifié : la dernière seule, en bas, dans la bande réservée au-dessus du pied
            while (toasts_.size() > 1) toasts_.pop_front();
            ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x * 0.5f, step_.footerTop + step_.toastH - 4),
                                    ImGuiCond_Always, ImVec2(0.5f, 1));
            ImGui::SetNextWindowSize(ImVec2(step_.width, step_.toastH - 8));
        } else {
            ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x - 16 + slide * 60, vp->WorkPos.y + 16 + ImGui::GetFrameHeight() * 2),
                                    ImGuiCond_Always, ImVec2(1, 0));
        }
        ImGui::SetNextWindowBgAlpha(0.95f);
        if (step) ImGui::PushFont(fontUi, app::step::textSize(fontUi, 24.0f));
        ImGui::Begin("##toasts", nullptr,
                     ImGuiWindowFlags_NoDecoration | (step ? 0 : ImGuiWindowFlags_AlwaysAutoResize) | ImGuiWindowFlags_NoSavedSettings |
                         ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoDocking);
        for (auto& t : toasts_) drawToastText(t, step ? 0.0f : ImGui::GetFontSize() * 28, !step);
        if (ImGui::IsWindowHovered() && ImGui::IsMouseClicked(0)) toasts_.clear();
        ImGui::End();
        if (step) ImGui::PopFont();
    }

    // Titre de la fenêtre
    static std::string lastTitle;
    std::string title = "ClaudeDesk";
    if (page_ == 1) title = "Tableau de bord — ClaudeDesk";
    else if (page_ == 2) title = "Orchestrateur — ClaudeDesk";
    else if (page_ == 3) title = "Designer — ClaudeDesk";
    else if (page_ == 4) title = "Comptes d'IA — ClaudeDesk";
    else if (auto* oc = active()) title = oc->session->title + " — ClaudeDesk";
    if (!optTitle_.empty()) title = "[" + optTitle_ + "] " + title;
    if (title != lastTitle) {
        SDL_SetWindowTitle(window_, title.c_str());
        lastTitle = title;
    }

    ImGui::Render();
    const ImVec4& bg = ImGui::GetStyle().Colors[ImGuiCol_WindowBg];
    SDL_SetRenderScale(renderer_, ImGui::GetIO().DisplayFramebufferScale.x, ImGui::GetIO().DisplayFramebufferScale.y);
    SDL_SetRenderDrawColorFloat(renderer_, bg.x, bg.y, bg.z, 1.0f);
    SDL_RenderClear(renderer_);
    ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(), renderer_);
    // Capture automatique (tests) : la fenêtre seule, jamais l'écran entier.
    if (!optScreenshot_.empty()) {
        bool waiting = false;
        for (auto& oc : open_)
            if ((oc->session->state == claude::SessionState::Busy || oc->session->state == claude::SessionState::Starting) &&
                oc->session->permissions.empty())
                waiting = true;
        for (claude::OrchRun* run : orchRuns_.all())
            if (run->engine.running() && run->engine.state != claude::OrchState::UsagePause) waiting = true;
        if (!syntheses_.empty() || ((optPanel_ == "synthesis" || optPanel_ == "usage:mesure") && !jobs_.empty())) waiting = true;
        if (designerBusy() || resumeBusy()) waiting = true;
        // Une seconde après la fin du travail : les cartes à hauteur automatique ont pris leur taille.
        static double lastWaiting = 0;
        if (waiting) lastWaiting = now_;
        if (now_ > optAfter_ && (optNoWait_ || (!waiting && now_ > lastWaiting + 1.0) || now_ > optAfter_ + optMaxWait_)) {
            if (SDL_Surface* surf = SDL_RenderReadPixels(renderer_, nullptr)) {
                SDL_SaveBMP(surf, optScreenshot_.c_str());
                SDL_DestroySurface(surf);
            }
            if (!optOverflow_.empty()) ui::overflow::write(optOverflow_);
            running_ = false;
        }
    }
    if (const std::string shot = probe::takeCapture(); !shot.empty())  // --scenario : la fenêtre seule
        if (SDL_Surface* surf = SDL_RenderReadPixels(renderer_, nullptr)) {
            SDL_SaveBMP(surf, shot.c_str());
            SDL_DestroySurface(surf);
        }
    SDL_RenderPresent(renderer_);
    dashboardFrame();
}

// ---------------------------------------------------------------------------
// Tableau de bord dans une deuxième fenêtre système (son propre contexte ImGui)
// ---------------------------------------------------------------------------

void App::openDashboardWindow() {
    if (dash_) {
        SDL_RaiseWindow(dash_->window);
        return;
    }
    auto d = std::make_unique<SecondaryWindow>();
    d->window = SDL_CreateWindow("Tableau de bord — ClaudeDesk", (int)(1120 * dpiScale_), (int)(780 * dpiScale_),
                                 SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
    if (!d->window) {
        toast(std::string("Impossible d'ouvrir la fenêtre : ") + SDL_GetError(), true);
        return;
    }
    if (!settings_.renderDriver.empty()) d->renderer = SDL_CreateRenderer(d->window, settings_.renderDriver.c_str());
    if (!d->renderer) d->renderer = SDL_CreateRenderer(d->window, nullptr);
    if (!d->renderer) {
        SDL_DestroyWindow(d->window);
        toast(std::string("Impossible d'ouvrir la fenêtre : ") + SDL_GetError(), true);
        return;
    }
    SDL_SetRenderVSync(d->renderer, 0);  // la fenêtre principale cadence déjà la boucle
    d->ctx = ImGui::CreateContext();
    ImGui::SetCurrentContext(d->ctx);
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io.ConfigInputTextCursorBlink = true;
    ImGui_ImplSDL3_InitForSDLRenderer(d->window, d->renderer);
    ImGui_ImplSDLRenderer3_Init(d->renderer);
    d->fonts = loadFonts();
    d->fontRendererApplied = settings_.fontRenderer;
    applyTheme();
    d->themeApplied = settings_.theme;
    ImGui::SetCurrentContext(mainCtx_);
    useFonts(mainFonts_);
    dash_ = std::move(d);
    settings_.dashDetached = true;
    if (page_ == 1) page_ = 0;
}

void App::closeDashboardWindow() {
    if (!dash_) return;
    ImGui::SetCurrentContext(dash_->ctx);
    ImGui_ImplSDLRenderer3_Shutdown();
    ImGui_ImplSDL3_Shutdown();
    ImGui::DestroyContext(dash_->ctx);
    ImGui::SetCurrentContext(mainCtx_);
    useFonts(mainFonts_);
    SDL_DestroyRenderer(dash_->renderer);
    SDL_DestroyWindow(dash_->window);
    dash_.reset();
    settings_.dashDetached = false;
}

void App::dashboardFrame() {
    if (!dash_ || (SDL_GetWindowFlags(dash_->window) & SDL_WINDOW_MINIMIZED)) return;
    ImGui::SetCurrentContext(dash_->ctx);
    useFonts(dash_->fonts);
    if (dash_->themeApplied != settings_.theme) {
        applyTheme();
        dash_->themeApplied = settings_.theme;
    }
    ImGui::GetStyle().FontSizeBase = settings_.fontSize;
    ImGui_ImplSDLRenderer3_NewFrame();
    ImGui_ImplSDL3_NewFrame();
    ImGui::NewFrame();
    ui::anim::newFrame(settings_.animations, settings_.animSpeed, false);
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(vp->WorkSize);
    ImGui::Begin("##dashroot", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoBringToFrontOnFocus);
    drawDashboard(true);
    ImGui::End();
    // Depuis la fenêtre détachée, la palette s'ouvre dans la fenêtre principale, ramenée devant.
    if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_K) && !palette_.open) {
        palette_.request = true;
        palette_.query.clear();
        SDL_RaiseWindow(window_);
    }
    ImGui::Render();
    const ImVec4& bg = ImGui::GetStyle().Colors[ImGuiCol_WindowBg];
    SDL_SetRenderScale(dash_->renderer, ImGui::GetIO().DisplayFramebufferScale.x, ImGui::GetIO().DisplayFramebufferScale.y);
    SDL_SetRenderDrawColorFloat(dash_->renderer, bg.x, bg.y, bg.z, 1.0f);
    SDL_RenderClear(dash_->renderer);
    ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(), dash_->renderer);
    if (!optScreenshot_.empty() && !running_) {  // capture de test : aussi la fenêtre détachée
        if (SDL_Surface* surf = SDL_RenderReadPixels(dash_->renderer, nullptr)) {
            std::string p = optScreenshot_;
            p.insert(p.size() > 4 ? p.size() - 4 : p.size(), "_dash");
            SDL_SaveBMP(surf, p.c_str());
            SDL_DestroySurface(surf);
        }
    }
    SDL_RenderPresent(dash_->renderer);
    ImGui::SetCurrentContext(mainCtx_);
    useFonts(mainFonts_);
}

void App::focusConversation(int index) {
    if (index < 0 || index >= (int)open_.size()) return;
    if (isOrchBrain(open_[index]->session->localId)) {
        openOrchestratorPage(true);
        return;
    }
    page_ = 0;
    open_[index]->hiddenTab = false;
    selectTab_ = index;
    active_ = index;
    open_[index]->focusEditor = true;
    // La fenêtre « Conversations » peut être un onglet caché derrière une autre (ex. Orchestrateur ancré
    // au même endroit) : on la ramène au premier plan, sinon l'onglet sélectionné reste invisible.
    if (ImGui::GetCurrentContext()) ImGui::SetWindowFocus("Conversations");
    SDL_RaiseWindow(window_);
}

void App::pushActivity(const OpenConversation& oc, ActivityKind kind, const std::string& text) {
    activity_.push_front({util::nowUnix(), oc.session->localId, oc.session->title, text, kind});
    ++activitySeq_;
    while (activity_.size() > 400) activity_.pop_back();
}

void App::buildDefaultLayout(unsigned int dock) {
    ImGui::DockBuilderRemoveNode(dock);
    ImGui::DockBuilderAddNode(dock, ImGuiDockNodeFlags_DockSpace);
    ImGui::DockBuilderSetNodeSize(dock, ImGui::GetMainViewport()->WorkSize);
    ImGuiID left, rest, right, center, leftTop, leftBottom, rightTop, rightBottom;
    ImGui::DockBuilderSplitNode(dock, ImGuiDir_Left, 0.21f, &left, &rest);
    ImGui::DockBuilderSplitNode(rest, ImGuiDir_Right, 0.30f, &right, &center);
    ImGui::DockBuilderSplitNode(left, ImGuiDir_Down, 0.40f, &leftBottom, &leftTop);
    ImGui::DockBuilderSplitNode(right, ImGuiDir_Down, 0.58f, &rightBottom, &rightTop);
    ImGui::DockBuilderDockWindow("Projets", leftTop);
    ImGui::DockBuilderDockWindow("Inspecteur", leftBottom);
    ImGui::DockBuilderDockWindow("Conversations", center);
    ImGui::DockBuilderDockWindow("Usage", rightTop);
    ImGui::DockBuilderDockWindow("Configuration", rightBottom);
    ImGui::DockBuilderDockWindow("Journal", rightBottom);
    ImGui::DockBuilderFinish(dock);
}

// ---------------------------------------------------------------------------
// Tâches de fond : sessions, récaps, boîtes de dialogue, sauvegarde auto
// ---------------------------------------------------------------------------

// Énergie : en mode automatique, le préréglage suit la source d'alimentation (vérifiée toutes les 5 s). Si
// l'utilisateur modifie un réglage de détail, on passe en « Personnalisé » au lieu d'écraser son choix.
void App::tickEnergy(bool force) {
    if (!force && now_ - energyChecked_ < 5.0) return;
    energyChecked_ = now_;
    int secs = -1, pct = -1;
    SDL_PowerState ps = SDL_GetPowerInfo(&secs, &pct);
    hasBattery_ = ps == SDL_POWERSTATE_ON_BATTERY || ps == SDL_POWERSTATE_CHARGING || ps == SDL_POWERSTATE_CHARGED;
    bool battery = ps == SDL_POWERSTATE_ON_BATTERY;
    batteryPct_ = pct;
    batterySecs_ = secs;
    // Réglages modifiés à la main depuis le dernier préréglage appliqué
    if (!force && energyApplied_ > 0 && settings_.energyMode != EnergyCustom && !energyPresetMatches(settings_, energyApplied_)) {
        settings_.energyMode = EnergyCustom;
        energyApplied_ = -1;
        settings_.save(settingsPath_);
        toast("Mode d'énergie : « Personnalisé » (vous avez modifié un réglage). Choisissez un préréglage pour y revenir.");
        return;
    }
    int want = settings_.energyMode == EnergyAuto ? (battery ? settings_.energyOnBattery : settings_.energyOnAc)
               : settings_.energyMode == EnergyCustom ? -1
                                                       : settings_.energyMode;
    bool sourceChanged = battery != onBattery_;
    onBattery_ = battery;
    if (want < 0) {
        energyApplied_ = -1;
        return;
    }
    if (want == energyApplied_ && energyPresetMatches(settings_, want)) return;
    bool hq = settings_.highQuality;
    applyEnergyPreset(settings_, want);
    if (hq != settings_.highQuality) applyTheme();
    bool announce = energyApplied_ >= 0 && settings_.energyMode == EnergyAuto && sourceChanged;
    energyApplied_ = want;
    settings_.save(settingsPath_);
    if (announce)
        toast(std::string(battery ? "Sur batterie" : "Sur secteur") + " : mode « " + energyModeLabel(want) + " » activé.");
}

void App::setEnergyMode(int mode) {
    settings_.energyMode = mode;
    energyApplied_ = -1;
    if (mode == EnergyCustom) {
        settings_.save(settingsPath_);
        return;
    }
    tickEnergy(true);
}

void App::processAsyncResults() {
    tickAuth();
    tickCliUpdate();
    tickEnergy();
    {
        std::vector<std::function<void()>> pending;
        {
            std::lock_guard lock(dialogMutex_);
            pending.swap(dialogResults_);
        }
        for (auto& f : pending) f();
    }
    for (auto& oc : open_) {
        auto& s = *oc->session;
        size_t perms = s.permissions.size();
        s.update(now_);
        // Demande réglée d'office : avant la notification et le journal, qui ne signalent que ce qui attend.
        if (s.permissions.size() > perms) autoApproveAgents(oc.get());
        const claude::OrchRun* quietRun = orchRunOf(s.localId);  // « ne pas déranger » : rien ne clignote
        if (s.permissions.size() > perms && !windowFocused_ && settings_.notifyOnFinish &&
            !(quietRun && quietRun->engine.quiet(util::nowUnix())))
            SDL_FlashWindow(window_, SDL_FLASH_UNTIL_FOCUSED);
        // Journal d'activité : nouvelles entrées et nouvelles demandes
        if (oc->seenEntries == (size_t)-1 || oc->seenEntries > s.entries.size()) oc->seenEntries = s.entries.size();
        for (size_t k = oc->seenEntries; k < s.entries.size(); ++k) {
            const claude::Entry& e = s.entries[k];
            if (!e.parentToolUseId.empty()) continue;
            if (e.kind == claude::EntryKind::ToolUse) pushActivity(*oc, ActivityKind::Tool, e.text);
            else if (e.kind == claude::EntryKind::Error) pushActivity(*oc, ActivityKind::Error, util::firstLine(e.text, 120));
            else if (e.kind == claude::EntryKind::User) pushActivity(*oc, ActivityKind::Info, "Vous : " + util::firstLine(e.text, 100));
        }
        oc->seenEntries = s.entries.size();
        if (s.permissions.size() > oc->seenPermissions) {
            const auto& p = s.permissions.back();
            pushActivity(*oc, ActivityKind::Attention,
                         p.isQuestion ? "pose une question" : "attend votre autorisation : " + p.toolName);
        }
        oc->seenPermissions = s.permissions.size();
        bool busy = s.state == claude::SessionState::Busy;
        if (busy && !oc->wasBusy) oc->scrollToBottom = true;
        oc->wasBusy = busy;
        if (s.dirty && !s.entries.empty() && now_ - oc->lastSave > std::max(1, settings_.autosaveSeconds)) saveConversation(*oc);
    }
    applyPendingFallbacks();  // avant l'orchestrateur : l'agent renvoyé sur Claude est de nouveau « au travail »
    tickOrchestrator();
    tickReview();
    tickSchedule();
    tickLaunchResume();
    tickAttention();
    autosaveSettings();
    // Conversations sans onglet devenues inutiles (vérifié toutes les 2 s)
    if (now_ - lastHiddenCheck_ > 2.0) {
        lastHiddenCheck_ = now_;
        releaseHiddenTabs();
    }
    tickOneShotFallbacks();
    for (auto& j : jobs_) j->update();
    tickAccounts();
    pumpFolderSyntheses();
    tickResume();
    pumpRestarts();
    jobs_.erase(std::remove_if(jobs_.begin(), jobs_.end(),
                               [this](auto& j) {
                                   if (!j->finished()) return false;
                                   // récaps, synthèses, Designer… (sauf servis par un autre compte : coût fictif)
                                   if (oneShotFinished(*j)) recordApiSpend(j->costUsd());
                                   return true;
                               }),
                jobs_.end());

    static double lastUsageCheck = 0;
    if (now_ - lastUsageCheck > 30) {
        lastUsageCheck = now_;
        autoRefreshUsage(false);
    }
    static double lastUsageSave = 0;
    if (usage_.dirty && now_ - lastUsageSave > 10) {
        usage_.save(usagePath_);
        usage_.dirty = false;
        lastUsageSave = now_;
    }
}

void App::drawToastText(const Toast& t, float wrap, bool fade) {
    const float a = fade && settings_.animations ? std::clamp((float)((t.until - now_) / 0.35), 0.0f, 1.0f) *
                                                       std::clamp((float)((now_ - t.start) / 0.2), 0.0f, 1.0f)
                                                 : 1.0f;
    ImVec4 c = t.error ? ui::palette().err : ImGui::GetStyleColorVec4(ImGuiCol_Text);
    c.w *= a;
    ImGui::PushTextWrapPos(wrap);
    ImGui::TextColored(c, "%s", t.text.c_str());
    ImGui::PopTextWrapPos();
}

void App::toast(const std::string& text, bool error) {
    toasts_.push_back({text, now_ + (error ? 8.0 : 4.0), error, now_});
    if (toasts_.size() > 5) toasts_.pop_front();
}

// ---------------------------------------------------------------------------
// Conversations
// ---------------------------------------------------------------------------

OpenConversation* App::active() {
    if (active_ >= 0 && active_ < (int)open_.size()) return open_[active_].get();
    return nullptr;
}

void App::wireSession(claude::ClaudeSession& s) {
    s.claudeExe = claudeExe_;
    s.promptDir = util::pathToUtf8(util::pathFromUtf8(settingsPath_).parent_path() / "prompts");
    s.mediaDir = util::pathToUtf8(util::pathFromUtf8(settingsPath_).parent_path() / "images" / s.localId);
    // Usage du compte qui sert la conversation (compte Claude par défaut, ou autre abonnement Claude).
    s.onRateLimit = [this, sp = &s](const json& info) {
        auto it = sessionRoutes_.find(sp->localId);
        std::string acc = it != sessionRoutes_.end() ? it->second.account : sp->config.account;
        claude::UsageTracker* u = hub_.claudeUsage(acc);
        (u ? u : &usage_)->onRateLimitEvent(info);
        if (u && u != &usage_) u->dirty = true;
    };
    s.envProvider = [this](claude::ClaudeSession& sess) { return sessionEnvironment(sess); };
    s.onRewound = [this](claude::ClaudeSession& sess, const std::string& text, const std::string& error) {
        conversationRewound(sess.localId, text, error);
    };
    s.onProviderUnavailable = [this](claude::ClaudeSession& sess) { onProviderUnavailable(sess); };
    s.onAuthError = [this](claude::ClaudeSession& sess) { onAuthError(sess); };
    s.onModelRefused = [this](claude::ClaudeSession& sess) { onModelRefused(sess); };
    s.onUsageLimit = [this](claude::ClaudeSession& sess) { onUsageLimit(sess); };
    s.onModelAnswered = [this](claude::ClaudeSession&, const std::string& model) {
        std::string plan = accountPlan();
        if (plan.empty()) return;
        auto before = settings_.modelAccess.toJson();
        settings_.modelAccess.recordSuccess(model, plan, util::nowUnix());
        if (settings_.modelAccess.toJson() != before) settings_.save(settingsPath_);
    };
    s.onTurnFinished = [this](claude::ClaudeSession& sess) {
        if (!sess.accountPlan.empty()) usage_.subscription = sess.accountPlan;
        if (accountTurnFinished(sess)) recordApiSpend(sess.lastTurnCostUsd);
        sess.lastTurnCostUsd = 0;
        const std::vector<claude::ToolRefusal> refusals = sess.takeRefusals();
        if (claude::OrchRun* run = orchRunOf(sess.localId))
            run->engine.noteRefusals(sess.localId, refusals, util::nowUnix());
        for (auto& oc : open_)
            if (oc->session.get() == &sess) {
                claude::freezeTurnArtifacts(sess.entries, artifactContext(*oc));  // résultats du tour, avant d'enregistrer
                saveConversation(*oc);
                std::string txt = "a terminé";
                if (!sess.stats.turnHistory.empty()) {
                    const auto& t = sess.stats.turnHistory.back();
                    txt += " (" + util::humanDuration((int64_t)t.durationS) + ", " + util::formatUsd(t.costUsd) + ")";
                }
                pushActivity(*oc, ActivityKind::Done, txt);
            }
        const claude::OrchRun* quietRun = orchRunOf(sess.localId);
        if (!windowFocused_ && settings_.notifyOnFinish && !(quietRun && quietRun->engine.quiet(util::nowUnix())))
            SDL_FlashWindow(window_, SDL_FLASH_UNTIL_FOCUSED);
    };
}

std::string App::accountPlan() const {
    if (apiBilling()) return claude::kApiKeyPlan;  // clé API : les droits de l'abonnement ne comptent plus
    if (auth_.known && !auth_.plan.empty()) return util::toLower(auth_.plan);
    std::string s = util::toLower(usage_.subscription);  // « Claude Pro » (réponse de la CLI)
    if (util::startsWith(s, "claude ")) s = s.substr(7);
    return s;
}

// Modèle refusé (Fable hors abonnement Pro, modèle inexistant) : on retient l'information pour ne plus le proposer ;
// une tâche de l'orchestrateur repart aussitôt avec le meilleur modèle utilisable, une conversation affiche une carte
// « changer de modèle » (drawModelRefusedCard).
void App::onModelRefused(claude::ClaudeSession& s) {
    std::string plan = accountPlan();
    if (const claude::ModelFamily* f = claude::findModelFamily(s.modelRefusedName)) {
        settings_.modelAccess.record(f->alias, plan.empty() ? "?" : plan, s.modelRefused, util::nowUnix());
        settings_.save(settingsPath_);
        for (claude::OrchRun* run : orchRuns_.all()) run->engine.blockedModels = settings_.modelAccess.blocked(plan);
    }
    std::string name = claude::modelDisplayName(s.modelRefusedName);
    for (auto& oc : open_)
        if (oc->session.get() == &s) pushActivity(*oc, ActivityKind::Error, "modèle " + name + " refusé");
    if (claude::OrchRun* run = orchRunOf(s.localId); run && orchManages(s.localId)) {
        claude::Orchestrator& o = run->engine;
        std::string next = o.effectiveModel(s.modelRefusedName);
        if (o.settings.excellence() && next.empty()) {  // jamais de repli sur un modèle inférieur
            o.pause("qualité Excellence : modèle " + name + " refusé et aucun modèle Opus ou Fable utilisable. Repassez "
                         "en « Équilibré » ou changez d'abonnement, puis reprenez");
            saveOrchestrator(*run);
            toast(name + " est refusé : l'orchestrateur est en pause.", true);
            return;
        }
        if (claude::modelTier(next) == claude::modelTier(s.modelRefusedName) || next.empty()) next = "opus";
        // Jamais de renvoi avec le modèle qui vient d'être refusé (sinon boucle de refus à la chaîne) :
        // l'orchestrateur s'arrête et l'humain choisit.
        if (claude::findModelFamily(next) == claude::findModelFamily(s.modelRefusedName)) {
            o.pause("modèle " + name + " refusé et aucun autre modèle autorisé : changez les modèles permis, puis reprenez");
            saveOrchestrator(*run);
            toast(name + " est refusé : l'orchestrateur est en pause.", true);
            return;
        }
        s.setModel(next);
        s.resendLast("Message renvoyé avec " + claude::modelDisplayName(next) + ".");
        toast(name + " n'est pas utilisable avec votre abonnement : la tâche repart avec " + claude::modelDisplayName(next) + ".");
        return;
    }
    toast(name + " n'est pas utilisable avec votre abonnement : choisissez un autre modèle.", true);
}

// Limite d'usage du compte atteinte (5 h ou semaine) : tous les modèles sont refusés jusqu'à la réinitialisation.
// L'orchestrateur se met en pause jusque-là (ses tours refusés ne comptent pas : ils repartiront à la reprise) ;
// une conversation affiche la note, à renvoyer plus tard.
void App::onUsageLimit(claude::ClaudeSession& s) {
    const bool week = s.usageLimited == "seven_day";
    for (auto& oc : open_)
        if (oc->session.get() == &s) pushActivity(*oc, ActivityKind::Error, week ? "limite hebdomadaire atteinte" : "limite de 5 h atteinte");
    // Compte Claude par défaut : la limite vaut pour toutes les orchestrations sous abonnement. Autre compte : pour la
    // seule propriétaire de la conversation refusée.
    claude::OrchRun* owner = orchManages(s.localId) ? orchRunOf(s.localId) : nullptr;
    bool paused = false;
    for (claude::OrchRun* run : orchRuns_.limitTargets(owner, s.accountLabel.empty() && !apiBilling())) {
        bool wasPaused = run->engine.state == claude::OrchState::UsagePause;
        orchestratorLimitReached(*run, s.usageLimited);
        paused = paused || (!wasPaused && run->engine.state == claude::OrchState::UsagePause);
    }
    if (paused) toast("Limite d'usage atteinte : l'orchestrateur reprendra seul à la réinitialisation.", true);
    if (owner) return;
    toast(week ? "Limite hebdomadaire atteinte : message non traité." : "Limite de 5 h atteinte : message non traité.", true);
}

ws::Folder* App::folderOf(const OpenConversation& oc) {
    if (oc.folderPath.empty()) return nullptr;
    return workspace_.findFolderByPath(util::pathFromUtf8(oc.folderPath));
}

ws::Folder* App::defaultFolder() {
    for (auto& p : workspace_.projects())
        if (p->name == "Divers") return p.get();
    std::string cwd = settings_.defaultCwd.empty() ? util::pathToUtf8(util::homeDir()) : settings_.defaultCwd;
    ws::Folder* f = workspace_.createProject("Divers", cwd);
    if (f) {
        f->notes = "Conversations rapides, hors projet.";
        workspace_.saveFolderMeta(f);
    }
    return f;
}

std::string App::contextFor(OpenConversation& oc) {
    std::string ctx;
    if (oc.injectContext)
        if (ws::Folder* f = folderOf(oc)) {
            ctx = workspace_.buildContext(f, oc.session->localId);
            // Conseils de méthode propres au type de projet (données, rapport, concept…)
            if (const ws::Folder* p = f->project()) {
                std::string hint = claude::conversationKindHint(claude::projectKindFromId(p->projectKind));
                if (!hint.empty()) ctx += "\n" + hint + "\n";
            }
        }
    // Conversation sans session Claude Code (exemple, session perdue…) : Claude reçoit son propre fil.
    auto& s = *oc.session;
    bool hasHistory = false;
    for (auto& e : s.entries)
        if (e.kind == claude::EntryKind::User || e.kind == claude::EntryKind::Assistant) hasHistory = true;
    if (s.claudeSessionId.empty() && hasHistory) {
        ctx += "\n\n# Cette conversation jusqu'ici\n"
               "L'utilisateur poursuit une conversation commencée auparavant (sans session Claude Code active). "
               "Reprends-la naturellement.\n";
        if (!util::trim(oc.meta.recap).empty()) ctx += "\n## Récapitulatif\n" + oc.meta.recap + "\n";
        std::string md = claude::transcriptToMarkdown(s.entries, 400);
        const size_t maxTail = 24000;
        if (md.size() > maxTail) {
            size_t cut = md.size() - maxTail;
            while (cut < md.size() && ((unsigned char)md[cut] & 0xC0) == 0x80) ++cut;
            md = "(…)\n" + md.substr(cut);
        }
        ctx += "\n## Échanges\n" + md;
    }
    return ctx;
}

OpenConversation* App::newConversation(ws::Folder* folder, const std::string& cwdOverride, bool focus) {
    if (!folder) folder = workspace_.findFolderByPath(util::pathFromUtf8(selectedFolder_));
    if (!folder) folder = defaultFolder();
    auto oc = std::make_unique<OpenConversation>();
    oc->session = std::make_unique<claude::ClaudeSession>();
    auto& s = *oc->session;
    s.config = settings_.defaultConfig;
    s.cwd = cwdOverride;
    if (s.cwd.empty() && folder) s.cwd = folder->effectiveCwd();
    if (s.cwd.empty()) s.cwd = settings_.defaultCwd.empty() ? util::pathToUtf8(util::homeDir()) : settings_.defaultCwd;
    wireSession(s);
    oc->folderPath = folder ? util::pathToUtf8(folder->path) : "";
    oc->injectContext = settings_.injectContext;
    oc->meta.id = s.localId;
    open_.push_back(std::move(oc));
    if (focus || active_ < 0) {
        selectTab_ = (int)open_.size() - 1;
        active_ = selectTab_;
    }
    settings_.pushRecentCwd(open_.back()->session->cwd);
    return open_.back().get();
}

OpenConversation* App::openConversation(const std::string& id, bool focus) {
    // La discussion de l'orchestrateur ne s'ouvre pas dans un onglet : elle a sa page.
    if (focus && isOrchBrain(id)) {
        focus = false;
        page_ = 2;
        orchShowDiscussion_ = true;
    }
    for (size_t i = 0; i < open_.size(); ++i)
        if (open_[i]->session->localId == id) {
            if (focus) {
                selectTab_ = (int)i;
                open_[i]->hiddenTab = false;  // onglet fermé pendant qu'un agent travaillait : il revient
            }
            return open_[i].get();
        }
    auto [folder, meta] = workspace_.findConversation(id);
    if (!meta) return nullptr;
    json j;
    if (!workspace_.loadConversation(*meta, j)) {
        toast("Lecture impossible : " + util::pathToUtf8(meta->file), true);
        return nullptr;
    }
    auto oc = std::make_unique<OpenConversation>();
    oc->session = std::make_unique<claude::ClaudeSession>();
    auto& s = *oc->session;
    s.fromJson(j);
    if (s.cwd.empty()) s.cwd = folder->effectiveCwd();
    wireSession(s);
    oc->folderPath = util::pathToUtf8(folder->path);
    oc->meta = *meta;
    oc->injectContext = j.value("injectContext", settings_.injectContext);
    oc->lastSave = now_;
    open_.push_back(std::move(oc));
    if (focus || active_ < 0) selectTab_ = (int)open_.size() - 1;
    return open_.back().get();
}

void App::closeConversation(int index) {
    if (index < 0 || index >= (int)open_.size()) return;
    auto& oc = *open_[index];
    if (oc.session->dirty) saveConversation(oc);
    // Agent de l'orchestrateur : fermer l'onglet ne doit pas couper sa tâche. La conversation reste ouverte sans
    // onglet ; releaseHiddenTabs la libère quand l'orchestrateur n'en a plus besoin.
    if (orchKeepsAlive(oc)) {
        oc.hiddenTab = true;
        if (active_ == index) active_ = firstVisibleTab();
        return;
    }
    if (settings_.autoRecap && oc.meta.messages >= 2 && oc.meta.recapTime < oc.meta.updated - 60)
        requestRecap(oc.session->localId);
    oc.session->stop(false);  // l'arrêt du processus se fait en arrière-plan : l'onglet disparaît aussitôt
    open_.erase(open_.begin() + index);
    if (active_ >= (int)open_.size()) active_ = (int)open_.size() - 1;
    if (active_ >= 0 && open_[active_]->hiddenTab) active_ = firstVisibleTab();
}

void App::closeConversationLater(const std::string& id) {
    if (std::find(closeLater_.begin(), closeLater_.end(), id) == closeLater_.end()) closeLater_.push_back(id);
}

void App::closeDeferredConversations() {
    if (closeLater_.empty()) return;
    std::vector<std::string> ids = std::move(closeLater_);
    closeLater_.clear();
    auto idAt = [&](int i) { return i >= 0 && i < (int)open_.size() ? open_[i]->session->localId : std::string(); };
    std::string activeId = idAt(active_), selectId = idAt(selectTab_);
    for (auto& id : ids)
        if (int idx = indexOfConversation(id); idx >= 0) closeConversation(idx);
    // Les index ont bougé : mêmes conversations affichées.
    if (int i = indexOfConversation(activeId); i >= 0) active_ = i;
    if (selectTab_ >= 0) selectTab_ = indexOfConversation(selectId);
}

bool App::orchKeepsAlive(const OpenConversation& oc) const {
    const std::string& id = oc.session->localId;
    const claude::OrchRun* run = orchRunOf(id);
    if (!run || isOrchBrain(id)) return false;
    const claude::Orchestrator& o = run->engine;
    if (!(o.running() || o.state == claude::OrchState::Paused)) return false;
    for (auto& t : o.tasks)
        if (t.convId == id) return true;  // tâche en cours, ou agent qui recevra la suivante
    return false;
}

int App::firstVisibleTab() const {
    for (int i = 0; i < (int)open_.size(); ++i)
        if (!open_[i]->hiddenTab && !isOrchBrain(open_[i]->session->localId)) return i;
    return open_.empty() ? -1 : 0;
}

// Conversations sans onglet que plus personne n'utilise (orchestration finie, tâche abandonnée) : on les libère.
void App::releaseHiddenTabs() {
    for (int i = (int)open_.size() - 1; i >= 0; --i) {
        auto& oc = *open_[i];
        if (!oc.hiddenTab || oc.session->state == claude::SessionState::Busy ||
            oc.session->state == claude::SessionState::Starting || !oc.session->permissions.empty() || orchKeepsAlive(oc))
            continue;
        if (oc.session->dirty) saveConversation(oc);
        oc.session->stop(false);
        open_.erase(open_.begin() + i);
        if (active_ >= (int)open_.size()) active_ = (int)open_.size() - 1;
    }
}

void App::saveConversation(OpenConversation& oc, bool evenEmpty) {
    auto& s = *oc.session;
    if (s.entries.empty() && !evenEmpty) return;
    ws::Folder* f = folderOf(oc);
    if (!f) {
        f = defaultFolder();
        if (!f) return;
        oc.folderPath = util::pathToUtf8(f->path);
    }
    json j = s.toJson();
    j["injectContext"] = oc.injectContext;
    if (ws::ConversationMeta* m = workspace_.saveConversation(f, j, &oc.meta)) oc.meta = *m;
    s.dirty = false;
    oc.lastSave = now_;
}

void App::saveAll() {
    for (auto& oc : open_)
        if (oc->session->dirty) saveConversation(*oc);
}

bool App::sendText(OpenConversation& oc, const std::string& text, const std::vector<claude::ImageAttachment>& images,
                   bool remember) {
    if (util::trim(text).empty() && images.empty()) return false;
    auto& s = *oc.session;
    if (claudeExe_.empty()) {
        toast("Claude Code introuvable : configurez son chemin (Configuration › Application).", true);
        return false;
    }
    if (s.rewind().working()) {
        toast("Retour en arrière en cours : renvoyez dans un instant.", true);
        return false;
    }
    // Excellence : un message écrit à la main à l'équipe ne part pas non plus sur un modèle inférieur.
    if (claudeOnlySession(s.localId)) {
        std::string model = orchRunOf(s.localId)->engine.effectiveModel(s.config.model);  // claudeOnly : propriétaire connue
        if (model.empty()) {
            toast("Qualité Excellence : Opus n'est pas utilisable avec votre abonnement. Message non envoyé.", true);
            return false;
        }
        if (model != s.config.model) s.setModel(model);
        orchPrepareAccount(oc, "claude", isOrchBrain(s.localId), model, {}, true);
    }
    // Clé API : plafond de dépenses atteint → le message attend votre choix (fenêtre « Limite de dépenses API »).
    if (!apiSendAllowed(oc, text, images, remember)) return false;
    s.claudeExe = claudeExe_;
    // Vous écrivez à l'orchestrateur : son prompt doit être à jour (règles de la discussion directe).
    // S'il est froid (cache expiré) ou trop chargé, le message attend d'abord son récap (rotation de contexte).
    if (claude::OrchRun* run = remember ? orchRunOf(s.localId) : nullptr; run && s.localId == run->engine.brainConvId) {
        if (orchestratorHoldChat(*run, oc, text, images)) {
            settings_.pushPromptHistory(text);
            return true;
        }
        if (s.state != claude::SessionState::Busy) orchestratorRefreshBrain(*run);
    }
    if (!s.processRunning()) s.extraContext = contextFor(oc);
    if (remember) settings_.pushPromptHistory(text);
    s.send(text, images);
    oc.scrollToBottom = true;
    saveConversation(oc);
    return true;
}

void App::sendDraft(OpenConversation& oc) {
    std::string text = oc.draft;
    if (util::trim(text).empty() && oc.attachments.empty()) return;
    if (claudeExe_.empty()) {
        toast("Claude Code introuvable : configurez son chemin (Configuration › Application).", true);
        return;
    }
    if (!sendText(oc, text, oc.attachments)) return;  // refusé (plafond API…) : le brouillon reste
    oc.draft.clear();
    oc.replaceDraft.clear();
    oc.hasReplace = true;
    oc.attachments.clear();
    oc.focusEditor = true;
    oc.scrollToBottom = true;
    oc.historyIndex = -1;
    saveConversation(oc);
}

void App::attachFile(OpenConversation& oc, const std::string& path) {
    std::string ext = util::toLower(util::pathToUtf8(util::pathFromUtf8(path).extension()));
    std::string mime = ext == ".png" ? "image/png" : (ext == ".jpg" || ext == ".jpeg") ? "image/jpeg"
                       : ext == ".gif" ? "image/gif" : ext == ".webp" ? "image/webp" : "";
    if (!mime.empty()) {
        std::vector<unsigned char> data;
        if (!util::readBinary(util::pathFromUtf8(path), data)) {
            toast("Lecture impossible : " + path, true);
            return;
        }
        if (data.size() > 5 * 1024 * 1024) {
            toast("Image trop lourde (5 Mo max).", true);
            return;
        }
        oc.attachments.push_back({mime, util::base64Encode(data), util::pathToUtf8(util::pathFromUtf8(path).filename())});
        toast("Image jointe : " + oc.attachments.back().name);
    } else {
        // Fichier texte / dossier : on insère sa référence pour que Claude le lise.
        std::string ref = "@\"" + path + "\" ";
        oc.draft += (oc.draft.empty() || oc.draft.back() == ' ' || oc.draft.back() == '\n' ? "" : " ") + ref;
        oc.replaceDraft = oc.draft;
        oc.hasReplace = true;
        oc.cursorToEnd = true;
    }
    oc.focusEditor = true;
}

void App::exportMarkdown(OpenConversation& oc) {
    std::string md = "# " + oc.session->title + "\n\n";
    if (!oc.meta.recap.empty()) md += "## Résumé\n\n" + oc.meta.recap + "\n\n---\n\n";
    md += claude::transcriptToMarkdown(oc.session->entries, 2000);
    fs::path out = oc.meta.file.empty() ? util::documentsDir() / (util::sanitizeFileName(oc.session->title) + ".md")
                                        : fs::path(oc.meta.file).replace_extension("").replace_extension(".md");
    if (util::writeFileAtomic(out, md)) {
        toast("Exporté : " + util::pathToUtf8(out));
        util::openInShell(util::pathToUtf8(out));
    } else {
        toast("Export impossible.", true);
    }
}

// ---------------------------------------------------------------------------
// Récaps (cowork)
// ---------------------------------------------------------------------------

// Récap ou synthèse servi par un compte gratuit : délai avant de le refaire sur Claude. Une réponse normale y prend
// moins d'une minute ; NVIDIA NIM est déjà resté muet 5 min (19/12 : orchestration d'AIDGE bloquée sur son récap).
static constexpr int kOtherAccountRecapSec = 90;

void App::requestRecap(const std::string& convId, bool onClaude) {
    if (claudeExe_.empty()) return;
    // Le cerveau d'une orchestration attend son récap pour repartir : jamais sur un compte gratuit, qui peut traîner.
    onClaude = onClaude || isOrchBrain(convId);
    for (auto& j : jobs_)
        if (j->target == convId) {  // déjà en cours (récaps de fin de phase…) : sur Claude s'il est attendu
            if (onClaude) moveOneShotToClaude(*j, "résumé attendu par l'orchestrateur");
            return;
        }
    std::vector<claude::Entry> entries;
    std::string title, folderPath, cwd;
    bool confidential = false;
    OpenConversation* openOc = nullptr;
    for (auto& oc : open_)
        if (oc->session->localId == convId) openOc = oc.get();
    if (openOc) {
        saveConversation(*openOc);
        entries = openOc->session->entries;
        title = openOc->session->title;
        cwd = openOc->session->cwd;
        if (auto* f = folderOf(*openOc)) {
            folderPath = f->displayPath();
            confidential = folderConfidential(f);
        }
    } else {
        auto [folder, meta] = workspace_.findConversation(convId);
        if (!meta) return;
        json j;
        if (!workspace_.loadConversation(*meta, j)) return;
        claude::ClaudeSession tmp;
        tmp.fromJson(j);
        entries = std::move(tmp.entries);
        title = meta->title;
        cwd = tmp.cwd;
        folderPath = folder->displayPath();
        confidential = folderConfidential(folder);
    }
    if (entries.size() < 2) {
        toast("Conversation trop courte pour un résumé.");
        return;
    }
    std::error_code ec;
    if (cwd.empty() || !fs::is_directory(util::pathFromUtf8(cwd), ec)) cwd = util::pathToUtf8(util::homeDir());
    auto job = std::make_unique<claude::OneShot>();
    job->label = "Résumé : " + util::truncateUtf8(title, 40);
    job->target = convId;
    job->onDone = [this, convId](claude::OneShot& j) {
        if (!j.ok()) {
            toast("Échec du résumé : " + util::truncateUtf8(j.error(), 300), true);
            return;
        }
        auto [folder, meta] = workspace_.findConversation(convId);
        if (!meta) return;
        ws::ConversationMeta m = *meta;
        m.recap = util::trim(j.result());
        m.recapTime = util::nowUnix();
        for (auto& oc : open_)
            if (oc->session->localId == convId) {
                oc->meta.recap = m.recap;
                oc->meta.recapTime = m.recapTime;
                m.title = oc->session->title;
            }
        workspace_.updateConversationMeta(m);
        toast("Résumé prêt : " + util::truncateUtf8(m.title, 50));
    };
    std::string prompt = claude::conversationRecapPrompt(title, folderPath, claude::transcriptToMarkdown(entries, 300));
    if (!onClaude) {
        routeOneShot(*job, prov::Role::Recap, settings_.recapModel, confidential);  // récaps : comptes gratuits selon la politique
        job->fallbackAfterSec = kOtherAccountRecapSec;
    }
    if (job->start(claudeExe_, settings_.recapModel, prompt, cwd)) jobs_.push_back(std::move(job));
}

void App::requestRecaps(const std::vector<std::string>& convIds) {
    if (claudeExe_.empty()) return;
    FolderSynthesis s;
    s.synthesize = false;
    for (const std::string& id : convIds) {
        const ws::ConversationMeta* meta = nullptr;
        for (auto& oc : open_)
            if (oc->session->localId == id) {
                // Seulement si elle a changé : chaque sauvegarde repousse sa date de mise à jour (le récap paraîtrait périmé).
                if (oc->session->dirty) saveConversation(*oc);
                meta = &oc->meta;
            }
        if (!meta) meta = workspace_.findConversation(id).second;
        if (meta && needsRecap(*meta)) s.toStart.push_back(id);
    }
    if (s.toStart.empty()) return;
    s.total = (int)s.toStart.size();
    syntheses_.push_back(std::move(s));
}

// ---------------------------------------------------------------------------
// « Repartir du récap » : conversation neuve, contexte = récap de l'ancienne (+ mémoire cowork du dossier)
// ---------------------------------------------------------------------------

OpenConversation* App::replaceConversation(const std::string& convId, ws::Folder* folder, const std::string& title) {
    if (!folder) return nullptr;
    OpenConversation* old = nullptr;
    for (auto& oc : open_)
        if (oc->session->localId == convId) old = oc.get();
    bool brain = isOrchBrain(convId);
    const claude::OrchRun* owner = orchRunOf(convId);  // avant la bascule des identifiants
    std::string activeId = active_ >= 0 && active_ < (int)open_.size() ? open_[active_]->session->localId : std::string();
    OpenConversation* oc = newConversation(folder, old ? old->session->cwd : std::string(), false);
    if (!oc) return nullptr;
    auto& s = *oc->session;
    if (old) {
        s.config = old->session->config;  // modèle, effort, mode, prompt système
        oc->meta.pinned = old->meta.pinned;
        oc->draft = old->draft;
    }
    s.title = title;
    if (brain) {
        oc->meta.pinned = true;
        s.config.systemPromptMode = claude::SystemPromptMode::Append;
        s.config.systemPrompt = owner ? owner->engine.brainPrompt(orchProjectDir(*owner)) : claude::Orchestrator::systemPrompt(true);
        s.config.enabledTools = owner ? owner->engine.brainTools() : std::vector<std::string>{"Read", "Glob", "Grep"};
    }
    oc->meta.status = "active";
    oc->meta.continues = convId;  // panneau Projets : la nouvelle session est la suite de l'ancienne
    oc->injectContext = true;  // notes, synthèses et récaps du dossier — dont celui de l'ancienne conversation
    std::string nid = s.localId;
    // Écrite tout de suite, même sans message : l'orchestrateur la référence (brainConvId, agentConv) dès maintenant,
    // et un arrêt avant son premier message la rendrait introuvable au prochain lancement.
    saveConversation(*oc, true);
    if (old) {
        old->meta.status = "done";
        old->meta.pinned = false;
        saveConversation(*old);
        old->hiddenTab = true;
        // Libère son processus (elle reste dans l'espace de travail) — à la frame suivante : l'appelant peut encore
        // la tenir (message retenu pour le récap de l'orchestrateur, envoyé depuis son éditeur).
        closeConversationLater(convId);
    }
    // Les index ont bougé : la conversation affichée reste la même (ou devient la nouvelle si c'était l'ancienne).
    int keep = indexOfConversation(activeId == convId ? nid : activeId);
    if (keep >= 0) active_ = selectTab_ = keep;
    orchRuns_.conversationReplaced(convId, nid);
    return indexOfConversation(nid) >= 0 ? open_[indexOfConversation(nid)].get() : nullptr;
}

void App::restartFromRecap(const std::string& convId) {
    if (restarting_.count(convId)) return;
    OpenConversation* oc = nullptr;
    for (auto& o : open_)
        if (o->session->localId == convId) oc = o.get();
    if (!oc) return;
    auto& s = *oc->session;
    if (s.state == claude::SessionState::Busy || s.state == claude::SessionState::Starting || s.queuedMessages > 0) {
        toast("Claude travaille encore dans cette conversation : attendez la fin du tour pour repartir du résumé.", true);
        return;
    }
    if (!folderOf(*oc)) {
        toast("Conversation non classée : rangez-la dans un dossier pour repartir de son résumé.", true);
        return;
    }
    saveConversation(*oc);
    if (needsRecap(oc->meta)) {
        restarting_[convId] = oc->meta.recapTime;
        requestRecap(convId);
        toast("Résumé en cours… la conversation repartira à neuf dès qu'il sera prêt.");
    } else {
        restarting_[convId] = -1;  // récap à jour (ou rien à résumer) : départ immédiat
    }
}

void App::pumpRestarts() {
    for (auto it = restarting_.begin(); it != restarting_.end();) {
        const std::string id = it->first;
        bool waiting = false;
        for (auto& j : jobs_)
            if (j->target == id && !j->finished()) waiting = true;
        if (waiting) {
            ++it;
            continue;
        }
        int64_t before = it->second;
        it = restarting_.erase(it);
        OpenConversation* oc = nullptr;
        for (auto& o : open_)
            if (o->session->localId == id) oc = o.get();
        if (!oc) continue;
        if (before >= 0 && oc->meta.recapTime == before) {
            toast("Résumé indisponible : la conversation n'a pas été remise à zéro.", true);
            continue;
        }
        std::string title = oc->session->title;
        ws::Folder* f = folderOf(*oc);
        if (replaceConversation(id, f, title))
            toast("Nouvelle conversation « " + util::truncateUtf8(title, 40) + " » : elle repart du résumé.");
    }
}

const App::FolderSynthesis* App::synthesisFor(const ws::Folder* f) const {
    if (!f) return nullptr;
    std::string p = util::pathToUtf8(f->path);
    for (auto& s : syntheses_)
        if (s.path == p) return &s;
    return nullptr;
}

void App::requestFolderRecap(ws::Folder* f) {
    if (!f || claudeExe_.empty() || synthesisFor(f)) return;
    FolderSynthesis s;
    s.path = util::pathToUtf8(f->path);
    std::function<void(ws::Folder*, int)> collect = [&](ws::Folder* x, int depth) {
        for (auto& c : x->conversations)
            if (needsRecap(c)) s.toStart.push_back(c.id);
        if (depth < 3)
            for (auto& ch : x->children) collect(ch.get(), depth + 1);
    };
    collect(f, 0);
    if (s.toStart.empty()) {
        runFolderSynthesis(f);
        return;
    }
    s.total = (int)s.toStart.size();
    toast("Synthèse de « " + f->name + " » : " + std::to_string(s.total) +
          " résumé(s) de conversation à (re)générer d'abord.");
    syntheses_.push_back(std::move(s));
}

// Lance les récaps en attente (3 à la fois) puis, quand ils sont tous finis, la synthèse.
void App::pumpFolderSyntheses() {
    for (size_t k = 0; k < syntheses_.size();) {
        auto& s = syntheses_[k];
        for (auto it = s.running.begin(); it != s.running.end();) {
            bool alive = false;
            for (auto& j : jobs_)
                if (j->target == *it && !j->finished()) alive = true;
            it = alive ? std::next(it) : s.running.erase(it);
        }
        while (s.running.size() < 3 && !s.toStart.empty()) {
            std::string id = s.toStart.front();
            s.toStart.pop_front();
            requestRecap(id);
            for (auto& j : jobs_)
                if (j->target == id) s.running.insert(id);
        }
        if (s.toStart.empty() && s.running.empty()) {
            std::string path = s.path;
            bool synth = s.synthesize && !path.empty();
            syntheses_.erase(syntheses_.begin() + (long)k);
            if (synth)
                if (ws::Folder* f = workspace_.findFolderByPath(util::pathFromUtf8(path))) runFolderSynthesis(f);
            continue;
        }
        ++k;
    }
}

void App::runFolderSynthesis(ws::Folder* f) {
    if (!f || claudeExe_.empty()) return;
    std::string recaps;
    std::function<void(ws::Folder*, int)> collect = [&](ws::Folder* x, int depth) {
        for (auto& c : x->conversations)
            if (!c.recap.empty()) recaps += "\n## " + x->displayPath() + " — " + c.title + "\n" + c.recap + "\n";
        if (depth < 3)
            for (auto& ch : x->children) collect(ch.get(), depth + 1);
    };
    collect(f, 0);
    if (recaps.empty()) {
        toast("Aucune conversation à synthétiser dans ce dossier.", true);
        return;
    }
    std::string path = util::pathToUtf8(f->path);
    auto job = std::make_unique<claude::OneShot>();
    job->label = "Synthèse : " + f->name;
    job->target = path;
    job->onDone = [this, path](claude::OneShot& j) {
        if (!j.ok()) {
            toast("Échec de la synthèse : " + util::truncateUtf8(j.error(), 300), true);
            return;
        }
        if (ws::Folder* folder = workspace_.findFolderByPath(util::pathFromUtf8(path))) {
            folder->recap = util::trim(j.result());
            folder->recapTime = util::nowUnix();
            workspace_.saveFolderMeta(folder);
            toast("Synthèse prête : " + folder->name);
        }
    };
    std::string cwd = f->effectiveCwd();
    std::error_code ec;
    if (cwd.empty() || !fs::is_directory(util::pathFromUtf8(cwd), ec)) cwd = util::pathToUtf8(util::homeDir());
    routeOneShot(*job, prov::Role::Recap, settings_.recapModel, folderConfidential(f));
    job->fallbackAfterSec = kOtherAccountRecapSec;
    if (job->start(claudeExe_, settings_.recapModel, claude::folderRecapPrompt(f->displayPath(), recaps), cwd))
        jobs_.push_back(std::move(job));
}

void App::refreshUsage(bool silent) {
    if (claudeExe_.empty()) return;
    for (auto& j : jobs_)
        if (j->target == "#usage") return;
    auto job = std::make_unique<claude::OneShot>();
    job->label = "Actualisation de l'usage";
    job->target = "#usage";
    // La commande locale `/usage` du CLI : aucun appel au modèle (coût nul, aucun quota consommé) et elle
    // répond même quand la limite est atteinte — contrairement à l'ancienne requête « ok » à Haiku.
    job->streamJson = true;
    job->slashCommands = true;
    auto got = std::make_shared<bool>(false);
    job->onEvent = [this, got](const json& j) {
        if (j.contains("usage_report") && j["usage_report"].is_object())
            if (usage_.onUsageReport(j["usage_report"].value("rate_limits", json::object()))) *got = true;
        // Vieux CLI sans /usage : le texte part au modèle, la réponse porte quand même un rate_limit_event.
        if (j.value("type", "") == "rate_limit_event") {
            usage_.onRateLimitEvent(j.value("rate_limit_info", json::object()));
            *got = true;
        }
        // Le CLI (vérifié en 2.1.232) n'émet AUCUN événement `usage_report` : `/usage` est bien
        // exécutée localement et sans coût, mais son rapport revient comme un simple texte
        // d'assistant. Sans cette lecture, l'actualisation tournait sans jamais rien mettre à
        // jour — en silence, puisque le chemin automatique passe `silent`. La voie JSON reste
        // essayée d'abord : si une version future la rétablit, elle l'emporte.
        if (!*got) {
            const std::string type = j.value("type", "");
            std::string txt;
            if (type == "assistant" && j.contains("message") && j["message"].is_object()) {
                for (const auto& b : j["message"].value("content", json::array()))
                    if (b.is_object() && b.value("type", "") == "text") txt += b.value("text", "");
            } else if (type == "result" && j.contains("result") && j["result"].is_string()) {
                txt = j.value("result", "");
            }
            if (!txt.empty() && usage_.onUsageText(txt)) *got = true;
        }
    };
    job->onDone = [this, silent, got](claude::OneShot& j) {
        if (*got || silent) return;
        toast("Actualisation impossible : " + util::truncateUtf8(j.ok() ? "pas de mesure dans la réponse de /usage" : j.error(), 200),
              true);
    };
    if (job->start(claudeExe_, "haiku", "/usage", util::pathToUtf8(util::homeDir()))) jobs_.push_back(std::move(job));
}

// Usage tenu à jour sans y penser : au lancement, puis quand la mesure est périmée ou que la session
// de 5 h vient de se réinitialiser. `/usage` étant gratuit, on peut se le permettre souvent.
void App::autoRefreshUsage(bool atLaunch) {
    if (!settings_.autoRefreshUsage || claudeExe_.empty() || !optScreenshot_.empty()) return;
    if (now_ - lastAutoUsage_ < 60) return;  // au plus une fois par minute (même en cas d'échec)
    int64_t t = util::nowUnix();
    int64_t age = usage_.lastUpdate > 0 ? t - usage_.lastUpdate : INT64_MAX;
    bool stale = age > (atLaunch ? 60 : 5 * 60);
    bool resetPassed = false;
    for (const char* name : {"five_hour", "seven_day"})
        if (const claude::RateWindow* w = usage_.find(name); w && w->resetsAt > 0 && t > w->resetsAt + 5 && usage_.lastUpdate < w->resetsAt + 5)
            resetPassed = true;
    if (resetPassed) stale = true;  // une fenêtre s'est réinitialisée depuis la dernière mesure : nouvelle date à lire
    // Pendant qu'une conversation travaille, ses réponses apportent déjà des rate_limit_event. Pas forcément assez
    // souvent sur une longue tâche : avec une orchestration en route, la mesure est aussi relue après 2 minutes.
    const bool orchestrating = orchRuns_.anyRunning();
    if (orchestrating && age > 2 * 60) stale = true;
    if (!resetPassed && !orchestrating)
        for (auto& oc : open_)
            if (oc->session->state == claude::SessionState::Busy || oc->session->state == claude::SessionState::Starting) return;
    if (!stale) return;
    // Personne ne regarde : on attend (sauf réinitialisation, utile à l'orchestrateur en pause sur la limite).
    if (!atLaunch && !resetPassed && !windowFocused_ && !dash_) return;
    lastAutoUsage_ = now_;
    refreshUsage(true);
}

// ---------------------------------------------------------------------------
// Boîtes de dialogue natives (SDL3)
// ---------------------------------------------------------------------------

namespace {
struct DialogCtx {
    App* app;
    std::mutex* mutex;
    std::vector<std::function<void()>>* results;
    std::function<void(const std::vector<std::string>&)> cb;
};
void SDLCALL dialogCallback(void* userdata, const char* const* filelist, int) {
    auto* ctx = static_cast<DialogCtx*>(userdata);
    std::vector<std::string> files;
    if (filelist)
        for (int i = 0; filelist[i]; ++i) files.emplace_back(filelist[i]);
    if (!files.empty()) {
        std::lock_guard lock(*ctx->mutex);
        auto cb = ctx->cb;
        ctx->results->push_back([cb, files] { cb(files); });
    }
    delete ctx;
}
}  // namespace

void App::openFolderDialog(std::function<void(const std::string&)> cb, const std::string& start) {
    auto* ctx = new DialogCtx{this, &dialogMutex_, &dialogResults_,
                              [cb](const std::vector<std::string>& f) { cb(f.front()); }};
    SDL_ShowOpenFolderDialog(dialogCallback, ctx, window_, start.empty() ? nullptr : start.c_str(), false);
}

void App::openFileDialog(std::function<void(const std::vector<std::string>&)> cb) {
    auto* ctx = new DialogCtx{this, &dialogMutex_, &dialogResults_, std::move(cb)};
    static const SDL_DialogFileFilter filters[] = {{"Images", "png;jpg;jpeg;gif;webp"}, {"Tous les fichiers", "*"}};
    SDL_ShowOpenFileDialog(dialogCallback, ctx, window_, filters, 2, nullptr, true);
}

// ---------------------------------------------------------------------------
// Raccourcis globaux
// ---------------------------------------------------------------------------

void App::handleGlobalShortcuts() {
    const ImGuiInputFlags g = ImGuiInputFlags_RouteGlobal;
    OpenConversation* oc = active();
    // Ctrl+K (Cmd+K sous macOS) : la palette, même depuis un champ de saisie. Ouverte, elle a le clavier pour elle.
    if (palette_.open) return;
    if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_K)) {
        openPalette();
        return;
    }
    if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_N, g)) newConversation(nullptr);
    if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_W, g) && oc) closeConversation(active_);
    if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_S, g)) {
        saveAll();
        settings_.save(settingsPath_);
        toast("Enregistré.");
    }
    // Onglet suivant / précédent (en sautant la discussion de l'orchestrateur et les onglets fermés)
    for (int dir : {1, -1}) {
        if (!ImGui::Shortcut(ImGuiMod_Ctrl | (dir > 0 ? ImGuiKey_PageDown : ImGuiKey_PageUp), g) || open_.empty()) continue;
        const int n = (int)open_.size();
        for (int k = 1; k <= n; ++k) {
            int i = ((active_ + dir * k) % n + n) % n;
            if (!open_[i]->hiddenTab && !isOrchBrain(open_[i]->session->localId)) {
                selectTab_ = i;
                break;
            }
        }
    }
    // Échap quitte d'abord le mode « Sélectionner » (géré par drawConversation) ou efface la sélection à la souris ; sinon il interrompt Claude.
    if (ImGui::Shortcut(ImGuiKey_Escape, g) && oc && !oc->hasTextSelection() && !ui::selHandlesEscape() &&
        oc->session->state == claude::SessionState::Busy)
        oc->session->interrupt();
    if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_F, g) && oc) oc->focusSearch = oc->showSearch = !oc->showSearch;
    if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_L, g) && oc) oc->focusEditor = true;
    // Dicter dans le champ actif, quel qu'il soit (fenêtres modales comprises) ; sinon dans l'éditeur de la conversation.
    if (ui::dictationAvailable() && ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_M)) {
        if (!ImGui::GetIO().WantTextInput && oc) oc->focusEditor = true;
        ui::requestDictation();
    }
    if (ImGui::Shortcut(ImGuiKey_F1, g)) showShortcuts_ = !showShortcuts_;
    if (ImGui::Shortcut(ImGuiMod_Shift | ImGuiKey_F1, g)) showGuide_ = !showGuide_;
    if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_1, g)) page_ = 0;
    if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_2, g)) {
        if (dash_) SDL_RaiseWindow(dash_->window);
        else page_ = 1;
    }
    if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_3, g)) {
        page_ = page_ == 2 ? 0 : 2;
    }
    if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_4, g)) page_ = page_ == 3 ? 0 : 3;
    if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_5, g)) page_ = page_ == 4 ? 0 : 4;
    if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_D, g)) {
        if (dash_) closeDashboardWindow();
        else openDashboardWindow();
    }
    if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_Comma, g)) showConfig_ = true, configTab_ = 0, page_ = 0;
    if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_R, g) && oc) requestRecap(oc->session->localId);
    if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_C, g) && oc) {
        for (auto it = oc->session->entries.rbegin(); it != oc->session->entries.rend(); ++it)
            if (it->kind == claude::EntryKind::Assistant && it->parentToolUseId.empty()) {
                ImGui::SetClipboardText(it->text.c_str());
                toast("Dernière réponse copiée.");
                break;
            }
    }
    auto setFont = [&](float size) {
        settings_.fontSize = std::clamp(size, 11.0f, 32.0f);
        ImGui::GetStyle().FontSizeBase = settings_.fontSize;
        for (auto& o : open_) o->cache.clear();
    };
    if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_Equal, g) || ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_KeypadAdd, g))
        setFont(settings_.fontSize + 1);
    if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_Minus, g) || ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_KeypadSubtract, g))
        setFont(settings_.fontSize - 1);
    if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_0, g) || ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_Keypad0, g)) setFont(17);
    // Ctrl + molette : taille du texte
    ImGuiIO& io = ImGui::GetIO();
    if (io.KeyCtrl && io.MouseWheel != 0 && !io.WantTextInput) setFont(settings_.fontSize + (io.MouseWheel > 0 ? 1 : -1));
}

}  // namespace app
