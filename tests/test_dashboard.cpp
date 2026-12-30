#include <doctest/doctest.h>

#include <filesystem>
#include <fstream>
#include <iterator>

#include "ui/SliderText.h"
#include "app/DashModel.h"

using app::DashQueue;
using V = std::vector<std::string>;

TEST_CASE("tableau de bord : ordre d'arrivée et sélection stable") {
    DashQueue q;
    CHECK_FALSE(q.sync({"a", "b"}, 0, 100));
    CHECK(q.selected() == "a");
    // Une nouvelle demande, même lue en premier, s'ajoute en bas et ne déplace pas la sélection.
    CHECK_FALSE(q.sync({"c", "a", "b"}, 1, 200));
    CHECK(q.keys() == V{"a", "b", "c"});
    CHECK(q.selected() == "a");
    CHECK(q.since("a") == 100);
    CHECK(q.since("c") == 200);
    // Un travail choisi à la main le reste, même si des demandes attendent.
    q.select("travail");
    CHECK_FALSE(q.sync({"a", "b", "c"}, 2, 300));
    CHECK(q.selected() == "travail");
}

TEST_CASE("tableau de bord : répondre passe à la suivante, boutons inertes 0,4 s") {
    DashQueue q;
    q.sync({"a", "b", "c"}, 0, 0);
    q.select("b");
    q.answered("b", 10);
    CHECK(q.selected() == "c");
    CHECK(q.inert(10.3));
    CHECK_FALSE(q.inert(10.5));
    q.answered("c", 20);  // dernière de la file : retour à la première
    CHECK(q.selected() == "a");
    q.answered("a", 30);
    CHECK(q.selected().empty());
    CHECK_FALSE(q.sync({}, 31, 0));
}

TEST_CASE("tableau de bord : identifiant périmé") {
    DashQueue q;
    q.sync({"a", "b", "c"}, 0, 0);
    q.select("b");
    CHECK(q.sync({"a", "c"}, 5, 0));  // « b » réglée ailleurs : signalée, rien envoyé
    CHECK(q.selected() == "c");
    CHECK(q.inert(5.1));
    q.answered("b", 6);  // réponse tardive sur un identifiant disparu : sans effet
    CHECK(q.selected() == "c");
    CHECK(q.keys() == V{"a", "c"});
}

TEST_CASE("tableau de bord : passer") {
    DashQueue q;
    q.sync({"a"}, 0, 0);
    CHECK(q.next("a").empty());
    q.sync({"a", "b"}, 1, 0);
    q.skip(2);
    CHECK(q.selected() == "b");
    q.skip(3);
    CHECK(q.selected() == "a");
}

TEST_CASE("tableau de bord : depuis le dernier passage") {
    using app::LogOutcome;
    CHECK(app::logOutcome("✓ Tests a terminé.") == LogOutcome::Done);
    CHECK(app::logOutcome("Tests : processus arrêté.") == LogOutcome::Failed);
    CHECK(app::logOutcome("✗ Tests : intégration abandonnée après 2 essais") == LogOutcome::Failed);
    CHECK(app::logOutcome("Cycle 2 lancé") == LogOutcome::None);
    CHECK(app::newsText("Boutique", 4, 1, false) == "Boutique : 4 tâches finies, 1 échec");
    CHECK(app::newsText("Atlas", 0, 0, true) == "Atlas : attend une réponse");
    CHECK(app::newsText("Vide", 0, 0, false).empty());
    CHECK(app::sinceLabel(1000000, 1000000).rfind("Depuis ", 0) == 0);
    CHECK(app::sinceLabel(1000000, 1000000 + 30 * 86400).rfind("Depuis le ", 0) == 0);
}

TEST_CASE("tableau de bord : page d'ouverture") {
    CHECK_FALSE(app::opensOnDashboard(0, 0, 0));
    CHECK(app::opensOnDashboard(1, 0, 0));
    CHECK(app::opensOnDashboard(0, 1, 0));
    CHECK(app::opensOnDashboard(0, 0, 1));
}

TEST_CASE("demandes en attente : une seule liste, une ligne par demande et la question du chef") {
    // Deux demandes dans une même conversation comptent deux ; la question du chef de projet compte aussi.
    const std::vector<app::PendingSource> convs = {
        {"c1", "Boutique › Code", {{"r1", "exécuter une commande"}, {"r2", "", true}}},
        {"c2", "Boutique › Tests", {}},
    };
    const auto list = app::listRequests(convs, {{"/boutique", "Boutique › Orchestrateur", 4}});
    REQUIRE(list.size() == 3);
    CHECK(list[0].key == "c1\nr1");
    CHECK(list[0].what == "autorisation : exécuter une commande");
    CHECK(list[1].question);
    CHECK(list[2].convId.empty());
    CHECK(list[2].key == "question:/boutique\n4");
    CHECK(app::listRequests(convs, {}).size() == 2);
}

TEST_CASE("demandes en attente : suppression et envoi en ligne repérés") {
    CHECK(app::commandRisk("rm -rf build") != nullptr);
    CHECK(app::commandRisk("git push origin main") != nullptr);
    CHECK(app::commandRisk("cmake --build --preset debug") == nullptr);
}

TEST_CASE("déléguer : chaque raison de blocage") {
    const app::LaunchCheck ok{.agents = 2, .objective = "Une page de paiement"};
    CHECK(app::launchBlock(ok).empty());
    auto why = [&](auto change) {
        app::LaunchCheck c = ok;
        change(c);
        return app::launchBlock(c);
    };
    CHECK(why([](auto& c) { c.claudeFound = false; }) == "Claude Code est introuvable sur cet ordinateur.");
    CHECK(why([](auto& c) { c.hasProject = false; }) == "Choisissez un projet.");
    CHECK(why([](auto& c) { c.unreadable = true; }) ==
          "L'orchestration enregistrée est illisible : voyez « Tous les réglages ».");
    CHECK(why([](auto& c) { c.ownActive = true; }) == "Ce projet a déjà une orchestration en cours ou en pause.");
    CHECK(why([](auto& c) { c.folderOk = false; }) == "Le dossier de travail du projet est introuvable.");
    CHECK(why([](auto& c) { c.agents = 0; }) == "Ce projet n'a pas encore d'équipe : ajoutez-lui un thème.");
    CHECK(why([](auto& c) { c.objective = "  \n"; }) == "Écrivez ce qu'il faut obtenir.");
}

TEST_CASE("déléguer : projet proposé") {
    app::DelegateDraft d;
    CHECK(app::delegateDefault({"", "b"}, {"a", "b"}) == "b");
    CHECK(app::delegateDefault({"inconnu"}, {"a", "b"}) == "a");
    CHECK(app::delegateDefault({"a"}, {}).empty());
}

TEST_CASE("déléguer : lire un projet n'écrit rien avant « Démarrer »") {
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "desk_test_deleguer";
    fs::remove_all(dir);
    fs::create_directories(dir);
    auto files = [&] { return std::distance(fs::directory_iterator(dir), fs::directory_iterator()); };
    auto read = [](const fs::path& p) {
        std::ifstream in(p, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), {});
    };
    // Projet neuf : budget moyen, pas d'objectif, aucun fichier créé.
    const auto fresh = app::delegatePreview(dir);
    CHECK(claude::budgetPresetMatches(fresh.settings, claude::BudgetPreset::Medium));
    CHECK(fresh.settings.objective.empty());
    CHECK(fresh.settings.autoLead);
    CHECK(files() == 0);
    // Objectif enregistré prérempli, consignes préparées prises en compte mais laissées en place.
    claude::Orchestrator o;
    o.settings.objective = "Objectif enregistré";
    const std::string saved = o.toJson().dump(1);
    std::ofstream(dir / "_orchestrateur.json", std::ios::binary) << saved;
    CHECK(app::delegatePreview(dir).settings.objective == "Objectif enregistré");
    CHECK_FALSE(app::delegatePreview(dir).settings.autoLead);  // « Équipe complète », choisie : gardée
    const std::string prepared = R"({"settings":{"objective":"Objectif préparé"}})";
    std::ofstream(dir / "_orchestrateur.suite.json", std::ios::binary) << prepared;
    CHECK(app::delegatePreview(dir).settings.objective == "Objectif préparé");
    CHECK(read(dir / "_orchestrateur.json") == saved);
    CHECK(read(dir / "_orchestrateur.suite.json") == prepared);
    CHECK(files() == 2);
    std::ofstream(dir / "_orchestrateur.json", std::ios::binary) << "{ illisible";
    CHECK(app::delegatePreview(dir).unreadable);
    fs::remove_all(dir);
}

TEST_CASE("budget personnalisé : un repère posé à la main ne correspond plus à aucun niveau") {
    claude::OrchestratorSettings s;
    for (auto p : claude::kBudgetPresets) {
        claude::applyBudgetPreset(s, p);
        claude::applyBudgetMarkers(s, {0.6, -1, -1}, 0.3, 0.3, 0.3, 0.15);
        for (auto other : claude::kBudgetPresets) CHECK_FALSE(claude::budgetPresetMatches(s, other));
        CHECK(claude::isCustomBudget(s, {}));
        claude::applyBudgetPreset(s, p);  // un niveau efface les repères
        CHECK(s.budgetEnd < 0);
        CHECK(s.toleranceEnd < 0);
        CHECK(claude::budgetPresetMatches(s, p));
    }
    // Depuis « sans limite », poser une fin de budget laisse la tolérance en part du budget.
    claude::applyBudgetPreset(s, claude::BudgetPreset::Max);
    claude::applyBudgetMarkers(s, {0.6, -1, -1}, 0.3, 0.3, 0.0, 0.15);
    CHECK(s.budgetEnd == doctest::Approx(0.6));
    CHECK(s.toleranceEnd < 0);
    CHECK(s.sessionShare > 0);
}

TEST_CASE("budget personnalisé : aller-retour avec un niveau") {
    claude::OrchestratorSettings s;
    claude::BudgetChoice c;
    claude::applyBudgetPreset(s, claude::BudgetPreset::Medium);
    claude::chooseCustomBudget(s, c);
    CHECK(claude::budgetPresetMatches(s, claude::BudgetPreset::Medium));  // rien ne saute
    CHECK(claude::isCustomBudget(s, c));                                  // et le choix reste
    claude::applyBudgetMarkers(s, {0.55, 0.62, 0.8}, 0.3, 0.3, 0.3, 0.15);
    const claude::OrchestratorSettings mine = s;
    claude::chooseBudgetPreset(s, c, claude::BudgetPreset::Low);
    CHECK_FALSE(claude::isCustomBudget(s, c));
    CHECK(s.budgetEnd < 0);
    claude::chooseCustomBudget(s, c);
    CHECK(claude::sameBudget(s, mine));
}

TEST_CASE("budget personnalisé : la tolérance est poussée et le plafond borne les repères") {
    auto m = claude::moveBudgetMarker(claude::BudgetMarker::Budget, 0.99, 0.3, 0.3, 0.5, 0.55, 0.9, true);
    CHECK(m.budgetEnd == doctest::Approx(0.88));
    CHECK(m.tolEnd == doctest::Approx(0.89));
    m = claude::moveBudgetMarker(claude::BudgetMarker::Budget, 0.0, 0.3, 0.3, 0.5, 0.55, 0.9, true);
    CHECK(m.budgetEnd == doctest::Approx(0.31));
}

TEST_CASE("budget personnalisé : un brouillon n'est appliqué qu'au lancement") {
    claude::OrchestratorSettings saved;
    claude::applyBudgetPreset(saved, claude::BudgetPreset::Medium);
    const claude::OrchestratorSettings before = saved;
    app::DelegateDraft d;
    d.custom = true;
    d.budget = saved;
    d.budget->usagePause = 0.7;
    const auto shown = app::draftSettings(saved, d);
    CHECK(shown.usagePause == doctest::Approx(0.7));
    CHECK(claude::sameBudget(saved, before));
    claude::BudgetChoice c;
    app::applyDraftBudget(saved, c, d);
    CHECK(saved.usagePause == doctest::Approx(0.7));
    CHECK(c.custom);
}

namespace {

// Deux projets : le second chargé pose une question, le premier travaille.
void twoRuns(claude::OrchRuns& runs) {
    claude::OrchRun& a = runs.add("/boutique");
    a.engine.state = claude::OrchState::Working;
    a.engine.questionSeq = 2;
    claude::OrchRun& b = runs.add("/meteo");
    b.engine.state = claude::OrchState::WaitingHuman;
    b.engine.questionSeq = 2;
    claude::HumanQuestion q;
    q.title = "Quelle unité ?";
    b.engine.questions = {q};
}

std::vector<claude::OrchSummary> summaries(const claude::OrchRuns& runs) {
    return runs.summarize("/boutique", 1000, 0, [](const claude::OrchRun& r) {
        claude::OrchFacts f;
        f.name = r.project == "/meteo" ? "Météo" : "Boutique";
        return f;
    });
}

}  // namespace

TEST_CASE("plusieurs orchestrations : la question en tête, nommée par son projet") {
    claude::OrchRuns runs;
    twoRuns(runs);
    const auto list = summaries(runs);
    REQUIRE(list.size() == 2);
    CHECK(list[0].id == "/meteo");
    CHECK(app::activeOrchestrations(list) == 2);
    const auto chefs = app::pendingChefs(list);
    REQUIRE(chefs.size() == 1);
    CHECK(chefs[0].who == "Météo › Orchestrateur");
    CHECK(chefs[0].questionSeq == 2);
}

TEST_CASE("plusieurs orchestrations : un seul compteur sur deux projets") {
    claude::OrchRuns runs;
    twoRuns(runs);
    runs.find("/boutique")->engine.state = claude::OrchState::WaitingHuman;  // même numéro de question des deux côtés
    const std::vector<app::PendingSource> convs = {{"c1", "Boutique › Code", {{"r1", "exécuter une commande"}}}};
    const auto list = app::listRequests(convs, app::pendingChefs(summaries(runs)));
    REQUIRE(list.size() == 3);
    CHECK(list[1].key != list[2].key);
    CHECK(list[1].orch != list[2].orch);
}

TEST_CASE("plusieurs orchestrations : réponse périmée refusée, l'autre projet intact") {
    claude::OrchRuns runs;
    twoRuns(runs);
    const auto stale = runs.answerVerdict("/meteo", 1, "Degrés");
    CHECK_FALSE(stale.ok);
    CHECK_FALSE(stale.reason.empty());
    CHECK_FALSE(runs.answerVerdict("/boutique", 2, "Degrés").ok);  // elle n'attend rien
    CHECK(runs.answerVerdict("/meteo", 2, "Degrés").ok);
    CHECK(runs.find("/meteo")->engine.state == claude::OrchState::WaitingHuman);
    CHECK(runs.find("/boutique")->engine.state == claude::OrchState::Working);
}

TEST_CASE("Déléguer : le refus des orchestrations passe avant les vérifications du projet") {
    app::LaunchCheck c;
    c.agents = 1;
    c.objective = "Faire la page";
    CHECK(app::delegateBlock(c, {}).empty());
    CHECK(app::delegateBlock(c, {false, "« Météo » travaille déjà.", "/meteo"}) == "« Météo » travaille déjà.");
    c.ownActive = true;
    CHECK_FALSE(app::delegateBlock(c, {}).empty());
    c.hasProject = false;
    CHECK(app::delegateBlock(c, {false, "Ce projet n'existe plus.", ""}) == "Choisissez un projet.");
}

namespace {

claude::PublishRequest pending(const std::string& sha, int commits = 3) {
    claude::PublishRequest p;
    p.state = claude::PublishState::Pending;
    p.sha = sha;
    p.branch = p.remoteBranch = "main";
    p.remote = "origin";
    p.remoteUrl = "https://github.com/exemple/boutique.git";
    p.commitCount = commits;
    return p;
}

using Choices = std::vector<app::PublishChoice>;
using C = app::PublishChoice;

}  // namespace

TEST_CASE("publication : deux projets, chacun sa demande comptée et nommée") {
    const auto list = app::listRequests(
        {}, {}, {{"/boutique", "Boutique", app::publishListText(pending("a", 1))},
                 {"/meteo", "Météo", app::publishListText(pending("b", 4))}});
    REQUIRE(list.size() == 2);
    CHECK(list[0].publish);
    CHECK(list[0].who == "Boutique");
    CHECK(list[0].what == "publication à valider : 1 modification");
    CHECK(list[1].who == "Météo");
    CHECK(list[1].what == "publication à valider : 4 modifications");
    CHECK(list[0].key != list[1].key);
    CHECK(list[0].orch == "/boutique");
    CHECK(list[0].convId.empty());
}

TEST_CASE("publication : une version qui change avant le clic annule l'accord") {
    claude::PublishRequest p = pending("aaaa");
    const std::string shown = app::publishStamp(p);
    CHECK(app::publishAllowed(p, C::Publish, shown));
    p.sha = "bbbb";
    CHECK_FALSE(app::publishAllowed(p, C::Publish, shown));
    CHECK(app::publishAllowed(p, C::Publish, app::publishStamp(p)));

    app::PublishGate gate;
    gate.see(shown, 10);
    CHECK_FALSE(gate.changed);
    CHECK_FALSE(gate.inert(10));
    gate.askConfirm(10);
    gate.see(app::publishStamp(p), 20);  // la carte redemande, boutons inertes un instant
    CHECK(gate.changed);
    CHECK_FALSE(gate.confirm);
    CHECK(gate.inert(20.1));
    CHECK_FALSE(gate.inert(21));

    // Une alerte apparue depuis : l'accord simple ne vaut plus.
    const std::string before = app::publishStamp(p);
    p.warnings = {{".env", "1234abcd", "fichier .env"}};
    CHECK_FALSE(app::publishAllowed(p, C::Publish, before));
    CHECK_FALSE(app::publishAllowed(p, C::PublishAnyway, before));
    CHECK(app::publishAllowed(p, C::PublishAnyway, app::publishStamp(p)));
    p.state = claude::PublishState::Sending;  // second clic
    CHECK_FALSE(app::publishAllowed(p, C::PublishAnyway, app::publishStamp(p)));
}

TEST_CASE("publication : les boutons suivent l'état et l'échec") {
    using F = claude::PublishFailure;
    using S = claude::PublishState;
    claude::PublishRequest p = pending("a");
    CHECK(app::publishChoices(p, true) == Choices{C::Publish, C::Later});
    p.warnings = {{"cle.pem", "1", "fichier de clé"}};
    CHECK(app::publishChoices(p, true) == Choices{C::PublishAnyway, C::Later});
    p.blocked = "Votre branche attend.";
    CHECK(app::publishChoices(p, true) == Choices{C::Retry, C::Later});
    p.state = S::Failed;
    for (F f : {F::NoRemote, F::RemoteAhead, F::Network, F::Other}) {
        p.failure = f;
        CHECK(app::publishChoices(p, true) == Choices{C::Retry, C::Later});
    }
    p.failure = F::Auth;
    CHECK(app::publishChoices(p, true) == Choices{C::CopyLogin, C::Retry, C::Later});
    CHECK(app::publishChoices(p, false) == Choices{C::CopyInstall, C::Retry, C::Later});
    p.state = S::Published;
    CHECK(app::publishChoices(p, true) == Choices{C::Close});
    for (S s : {S::None, S::Checking, S::Sending, S::Refused}) {
        p.state = s;
        CHECK(app::publishChoices(p, true).empty());
    }
}

TEST_CASE("publication : ce qui compte dans « À vous »") {
    using S = claude::PublishState;
    claude::PublishRequest p = pending("a");
    CHECK(app::publishListed(p, true, false));
    CHECK_FALSE(app::publishListed(p, false, false));  // réglage « jamais »
    for (S s : {S::Checking, S::Sending, S::Published}) {
        p.state = s;
        CHECK_FALSE(app::publishListed(p, true, false));
        CHECK(app::publishListed(p, true, true));  // demandé ici : suivi jusqu'à « Fermer »
    }
    for (S s : {S::None, S::Refused}) {
        p.state = s;
        CHECK_FALSE(app::publishListed(p, true, true));
    }
}

TEST_CASE("publication : accords et adresse du dépôt") {
    CHECK(app::publishCountText(0) == "aucune nouvelle modification");
    CHECK(app::publishCountText(1) == "1 modification");
    CHECK(app::publishCountText(2) == "2 modifications");
    CHECK(app::publishPendingText(0).empty());
    CHECK(app::publishPendingText(1) == "1 fichier non enregistré ne part pas.");
    CHECK(app::publishPendingText(3) == "3 fichiers non enregistrés ne partent pas.");
    const std::string web = "https://github.com/exemple/boutique";
    CHECK(app::repoWebUrl("https://github.com/exemple/boutique.git") == web);
    CHECK(app::repoWebUrl("git@github.com:exemple/boutique.git") == web);
    CHECK(app::repoWebUrl("ssh://git@github.com/exemple/boutique/") == web);
    CHECK(app::repoWebUrl("/tmp/distant.git").empty());
    CHECK(app::repoWebUrl("https://github.com.exemple.net/a/b").empty());
    CHECK(app::repoLabel(pending("a")) == "exemple/boutique");
}

TEST_CASE("champ d'objectif : jamais lancé, arrêté, terminé") {
    using app::LastRun;
    claude::OrchestratorSettings s;
    app::DelegateDraft d;
    CHECK(app::lastRun(s, claude::OrchState::Idle, 0, false) == LastRun::None);
    CHECK(app::lastRun(s, claude::OrchState::Idle, 2, true) == LastRun::Stopped);
    CHECK(app::lastRun(s, claude::OrchState::Paused, 2, true) == LastRun::Running);
    CHECK(app::lastRun(s, claude::OrchState::Finished, 2, true) == LastRun::Finished);

    // Jamais lancé : le texte type enregistré d'office est effacé, un objectif écrit reste affiché.
    s.objective = app::exampleObjective(claude::ProjectKind::Document);
    app::dropExampleObjective(s, LastRun::None);
    CHECK(s.objective.empty());
    s.objective = "Écrit par le Designer";
    app::dropExampleObjective(s, LastRun::None);
    CHECK(app::objectiveView(s, d, LastRun::None).text == "Écrit par le Designer");

    // Arrêté : le texte reste, avec la mention ; effacé, il se reprend.
    auto v = app::objectiveView(s, d, LastRun::Stopped);
    CHECK(v.text == "Écrit par le Designer");
    CHECK(v.fromLast);
    CHECK(v.previous.empty());
    s.nextObjective = "";
    v = app::objectiveView(s, d, LastRun::Stopped);
    CHECK(v.text.empty());
    CHECK(v.previous == "Écrit par le Designer");
    s.nextObjective.reset();

    // Terminé : champ vide, l'ancien texte proposé, jamais perdu par une saisie.
    v = app::objectiveView(s, d, LastRun::Finished);
    CHECK(v.text.empty());
    CHECK(v.previous == "Écrit par le Designer");
    s.nextObjective = "La suite";
    CHECK(app::objectiveView(s, d, LastRun::Finished).text == "La suite");
    CHECK(s.objective == "Écrit par le Designer");
    d.objective = "Tapé dans Déléguer";
    d.typed = true;
    CHECK(app::objectiveView(s, d, LastRun::Finished).text == "Tapé dans Déléguer");
    s.setRunObjective(false, "Tapé dans Déléguer");
    CHECK_FALSE(s.nextObjective);
}

TEST_CASE("objectif composé : propositions d'améliorations") {
    const std::string m = claude::suggestionObjective(claude::ProjectKind::Software, "  l'accueil ");
    for (const char* part : {"lecture seule", "3 à 6", "@@HUMAIN", "Faire", "Plus tard", "Non", "le code",
                             "Sur quoi, selon l'humain : l'accueil\n", "avant la réponse"})
        CHECK(m.find(part) != std::string::npos);
    const std::string doc = claude::suggestionObjective(claude::ProjectKind::Document, "");
    CHECK(doc.find("Sur quoi") == std::string::npos);
    CHECK(doc.find("les documents, leur plan") != std::string::npos);

    claude::OrchestratorSettings s;
    s.objective = "Ancien objectif";
    s.setRunObjective(true, "l'accueil");
    CHECK(s.objective == "Ancien objectif");
    CHECK(s.hasRunObjective());
    CHECK(s.runObjective() == claude::suggestionObjective(claude::ProjectKind::Software, "l'accueil"));
    // Après des propositions, l'objectif écrit reste à part ; la précision n'est jamais le texte composé.
    auto v = app::objectiveView(s, {}, app::LastRun::Stopped);
    CHECK(v.suggest);
    CHECK(v.text == "l'accueil");
    s.nextSuggest = false;
    v = app::objectiveView(s, {}, app::LastRun::Stopped);
    CHECK(v.text.empty());
    CHECK(v.previous == "Ancien objectif");

    app::LaunchCheck c{.agents = 1, .suggest = true};
    CHECK(app::launchBlock(c).empty());

    // Le premier message et le rappel portent le même texte composé.
    claude::Orchestrator o;
    o.settings = s;
    CHECK(o.firstMessage({}, "").find(s.runObjective()) != std::string::npos);
}

TEST_CASE("objectif : relecture des réglages, anciens fichiers compris") {
    claude::Orchestrator old;
    old.fromJson(nlohmann::json::parse(R"({"settings":{"objective":"Ancien"}})"));
    CHECK_FALSE(old.settings.suggest);
    CHECK_FALSE(old.settings.nextSuggest);
    CHECK(old.settings.runObjective() == "Ancien");
    CHECK_FALSE(old.toJson()["settings"].contains("suggest"));

    claude::Orchestrator o;
    o.settings.objective = "Ancien";
    o.settings.setRunObjective(true, "l'accueil");
    o.settings.nextObjective = "La suite";
    claude::Orchestrator back;
    back.fromJson(o.toJson());
    CHECK(back.settings.suggest);
    CHECK(back.settings.suggestFocus == "l'accueil");
    CHECK(back.settings.objective == "Ancien");
    CHECK(back.settings.nextObjective == std::optional<std::string>("La suite"));

    // Un objectif préparé pour la session remplace la demande de propositions.
    back.applyPrepared(nlohmann::json::parse(R"({"settings":{"objective":"Préparé"}})"));
    CHECK_FALSE(back.settings.suggest);
    CHECK_FALSE(back.settings.nextObjective);
    CHECK(back.settings.runObjective() == "Préparé");
}

TEST_CASE("curseurs : la place de la valeur ne dépend pas des chiffres, la largeur demandée couvre barre et valeur") {
    CHECK(ui::sliderMeasureText("11 % du restant") == ui::sliderMeasureText("50 % du restant"));
    CHECK(ui::sliderMeasureText("sans limite") == "sans limite");
    CHECK(ui::sliderBarWidth(200.0f, 40.0f, 6.0f, 30.0f) == 154.0f);
    CHECK(ui::sliderBarWidth(60.0f, 80.0f, 6.0f, 30.0f) == 30.0f);  // place manquante : barre minimale
    CHECK(ui::sliderValueFits(200.0f, 40.0f, 6.0f, 30.0f));
    CHECK_FALSE(ui::sliderValueFits(60.0f, 80.0f, 6.0f, 30.0f));  // la valeur passe alors sous la barre
}

TEST_CASE("tableau de bord : le titre d'une publication suit son état") {
    using S = claude::PublishState;
    app::DashRequest r;
    r.publish = true;
    CHECK(app::requestTitle(r) == "Publication à valider");
    r.publishState = S::Failed;
    CHECK(app::requestTitle(r) == "Publication échouée");
    r.publishState = S::Published;
    CHECK(app::requestTitle(r) == "Publication faite");
    r.publishState = S::Published;
    r.publishUnconfirmed = true;
    CHECK(app::requestTitle(r) == "Publication non confirmée");
    const auto sent = app::listRequests({}, {}, {{"/b", "Boutique", "publié", S::Published, true}});
    CHECK(app::requestTitle(sent.at(0)) == "Publication non confirmée");
    claude::PublishRequest p;
    p.state = S::Published;
    p.unconfirmed = true;
    CHECK(app::publishListText(p) == "envoyée, non confirmée");
    r.publishUnconfirmed = false;
    r.publishState = S::Sending;
    CHECK(app::requestTitle(r) == "Publication en cours");
    const auto list = app::listRequests({}, {}, {{"/b", "Boutique", "publication en échec", S::Failed}});
    REQUIRE(list.size() == 1);
    CHECK(app::requestTitle(list[0]) == "Publication échouée");
}

TEST_CASE("notification : reconnaît la demande déjà affichée dans la page") {
    using app::DashRequest;
    DashRequest agent;  // autorisation d'un agent du projet
    agent.convId = "c1";
    agent.requestId = "r1";
    agent.who = "Boutique › Code";
    DashRequest brain;  // autorisation de l'orchestrateur (sa conversation)
    brain.convId = "b1";
    brain.requestId = "r2";
    brain.who = std::string("Boutique › ") + app::kBrainLabel;
    DashRequest question;  // question d'une orchestration
    question.question = true;
    question.orch = "/boutique";
    question.who = std::string("Boutique › ") + app::kBrainLabel;
    DashRequest publish;  // publication à valider
    publish.publish = true;
    publish.orch = "/boutique";
    publish.who = "Boutique";

    // Reconnues : phrases réelles du journal, précédées du nom du projet ou de « Orchestrateur ».
    CHECK(app::announces("Boutique : Code attend votre autorisation : Bash.", agent));
    CHECK(app::announces("Boutique : L'orchestrateur attend votre autorisation (voir sa conversation).", brain));
    CHECK(app::announces("Orchestrateur : L'orchestrateur attend votre autorisation (voir sa conversation).", brain));
    CHECK(app::announces("Boutique : Question pour vous : Quel port ?", question));
    CHECK(app::announces("Boutique : Publication prête (3 fichiers) : elle attend votre accord.", publish));
    CHECK(app::announces("Boutique : Publication en attente : dépôt inconnu.", publish));
    CHECK(app::announces("Boutique : Publication retenue : contenu sensible possible, à vous de décider.", publish));

    // Non reconnues.
    CHECK_FALSE(app::announces("Météo : Code attend votre autorisation : Bash.", agent));       // autre projet
    CHECK_FALSE(app::announces("Boutique : Tests attend votre autorisation : Bash.", agent));   // autre agent
    CHECK_FALSE(app::announces("Météo : L'orchestrateur attend votre autorisation.", brain));   // autre projet
    CHECK_FALSE(app::announces("Boutique : Beta : processus arrêté.", agent));                  // processus arrêté
    CHECK_FALSE(app::announces("Boutique : Beta : processus arrêté.", brain));
    CHECK_FALSE(app::announces("Boutique : Question pour vous : Quel port ?", publish));
}

namespace {
claude::BackgroundJob backgroundJob(int id, const std::string& agent, int64_t started) {
    claude::BackgroundJob j;
    j.id = id;
    j.agent = agent;
    j.command = "sh mesures.sh";
    j.startedAt = started;
    return j;
}
}  // namespace

TEST_CASE("tâches de fond : rattachement à un agent et texte d'état") {
    std::vector<claude::BackgroundJob> jobs = {backgroundJob(1, "Mesures", 1000)};
    // Agent inactif avec tâche de fond : l'état nomme la tâche, l'agent et la durée.
    REQUIRE(app::runningJob(jobs, "Mesures"));
    CHECK(app::runningJob(jobs, "Mesures")->id == 1);
    CHECK(app::backgroundStatus(jobs, 1000 + 12 * 60) == "Tâche de fond en cours · Mesures · 12 min");
    CHECK_FALSE(app::runningJob(jobs, "Code"));
    // Agent actif avec tâche de fond : la tâche lui reste rattachée, la plus ancienne d'abord.
    jobs.push_back(backgroundJob(2, "Mesures", 1600));
    CHECK(app::runningJob(jobs, "Mesures")->id == 1);
    CHECK(app::backgroundStatus(jobs, 1000 + 12 * 60) == "2 tâches de fond en cours · 12 min");
    // Tâche sans agent : « racine du projet », rattachée à personne.
    jobs = {backgroundJob(3, "", 1000)};
    CHECK(app::jobOwner(jobs[0]) == "racine du projet");
    CHECK_FALSE(app::runningJob(jobs, ""));
    CHECK(app::backgroundStatus(jobs, 1045) == "Tâche de fond en cours · racine du projet · 45 s");
    // Tâche finie en échec : plus « en cours », son résultat dit pourquoi.
    jobs[0].endedAt = 1100;
    jobs[0].exitCode = 2;
    CHECK(app::backgroundStatus(jobs, 1200).empty());
    CHECK(app::jobResult(jobs[0]) == "échec (code 2)");
    jobs[0].error = "délai dépassé";
    CHECK(app::jobResult(jobs[0]) == "échec : délai dépassé");
    jobs[0].error.clear();
    jobs[0].exitCode = 0;
    CHECK(app::jobResult(jobs[0]) == "réussie");
}

TEST_CASE("tâches de fond : dernière ligne de la sortie") {
    CHECK(app::lastOutputLine("") == "");
    CHECK(app::lastOutputLine("\n  \r\n") == "");
    CHECK(app::lastOutputLine("1/60\n2/60\n\n") == "2/60");
    CHECK(app::lastOutputLine("10 %\r20 %\r") == "20 %");
    // Caractère UTF-8 coupé à la fin de la dernière ligne, ou au début de la fin de fichier lue.
    CHECK(app::lastOutputLine("ok\nmesur\xc3\xa9 \xe2\x82") == "mesur\xc3\xa9");
    CHECK(app::lastOutputLine("\xa9 reste") == "reste");
    CHECK(app::lastOutputLine("avant\n\xc3") == "avant");

    const auto file = std::filesystem::temp_directory_path() / "desk_tests_sortie.log";
    std::filesystem::remove(file);
    app::OutputTail tail;
    CHECK(tail.line(file, 0.0) == "");  // fichier absent
    { std::ofstream(file, std::ios::binary) << std::string(10000, 'x') << "\nfin 3/60\n"; }
    CHECK(tail.line(file, 1.0) == "");  // pas de relecture avant 2 s
    CHECK(tail.line(file, 2.5) == "fin 3/60");
    std::filesystem::remove(file);
}

TEST_CASE("actions montrées sur une ligne selon son état") {
    using app::RowAction;
    using claude::OrchState;
    const std::vector<RowAction> none, open{RowAction::Open}, stop{RowAction::Open, RowAction::Interrupt},
        pause{RowAction::Open, RowAction::Pause}, resume{RowAction::Open, RowAction::Resume};

    CHECK(app::talkActions(false, false, false) == none);  // terminée ou ancienne
    CHECK(app::talkActions(true, true, false) == stop);
    CHECK(app::talkActions(true, true, true) == open);  // dépliée : la conversation a son « Interrompre »
    CHECK(app::talkActions(true, false, false) == open);  // en attente

    CHECK(app::workActions(false, true, false, OrchState::Finished) == none);
    CHECK(app::workActions(true, true, true, OrchState::Idle) == pause);
    CHECK(app::workActions(true, true, false, OrchState::Paused) == resume);
    CHECK(app::workActions(true, true, false, OrchState::UsagePause) == resume);
    CHECK(app::workActions(true, true, true, OrchState::WaitingHuman) == open);
    CHECK(app::workActions(true, false, false, OrchState::Idle) == open);  // pas en mémoire
}

TEST_CASE("tableau de bord : puce modèle, réflexion, mode") {
    claude::SessionConfig c;
    CHECK(app::settingsChipLabel(c) == "Modèle par défaut");
    c.permissionMode = "default";
    CHECK(app::settingsChipLabel(c) == "Modèle par défaut");
    c.effort = "high";
    c.permissionMode = "bypassPermissions";
    const std::string label = app::settingsChipLabel(c);
    CHECK(label.find(" · réflexion ") != std::string::npos);
    CHECK(label.find(" · ⚠ ") != std::string::npos);
}

TEST_CASE("tableau de bord : choix appliqués à une nouvelle discussion") {
    claude::SessionConfig defaults;
    defaults.model = "sonnet";
    defaults.effort = "low";
    app::NextChoices next;
    CHECK_FALSE(next.any());
    claude::SessionConfig c = defaults;
    next.applyTo(c);
    CHECK(c.model == "sonnet");
    CHECK(c.effort == "low");
    next.model = "";  // « Par défaut » choisi exprès
    next.mode = "plan";
    CHECK(next.any());
    next.applyTo(c);
    CHECK(c.model.empty());
    CHECK(c.effort == "low");
    CHECK(c.permissionMode == "plan");
    CHECK(defaults.model == "sonnet");
}

TEST_CASE("déléguer : la saisie passe du champ au formulaire et revient") {
    app::DelegateDraft d;
    app::handToForm(d, "Trier les photos");
    CHECK(app::takeFromForm(d) == "Trier les photos");
    d.objective = "Trier les photos par date";  // retouchée dans le formulaire
    CHECK(app::takeFromForm(d) == "Trier les photos par date");
    app::handToForm(d, "");  // champ vidé entre-temps
    CHECK(app::takeFromForm(d).empty());
    app::DelegateDraft last;
    last.objective = "objectif du dernier lancement";
    app::handToForm(last, "");
    CHECK(app::takeFromForm(last).empty());  // jamais tapé : ne va pas dans le champ
}
