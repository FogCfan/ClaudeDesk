#include <doctest/doctest.h>

#include <filesystem>
#include <fstream>
#include <iterator>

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
    const auto list = app::listRequests(convs, {{"/boutique", "Boutique › Chef", 4}});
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
    CHECK(why([](auto& c) { c.runningName = "Boutique"; }) ==
          "Une seule orchestration à la fois : « Boutique » est en cours.");
    CHECK(why([](auto& c) { c.hasProject = false; }) == "Choisissez un projet.");
    CHECK(why([](auto& c) { c.unreadable = true; }) ==
          "L'orchestration enregistrée est illisible : voyez « Tous les réglages ».");
    CHECK(why([](auto& c) { c.ownActive = true; }) == "Ce projet a déjà une orchestration en cours ou en pause.");
    CHECK(why([](auto& c) { c.folderOk = false; }) == "Le dossier de travail du projet est introuvable.");
    CHECK(why([](auto& c) { c.agents = 0; }) == "Ce projet n'a pas encore d'équipe : ajoutez-lui un thème.");
    CHECK(why([](auto& c) { c.objective = "  \n"; }) == "Écrivez ce qu'il faut obtenir.");
}

TEST_CASE("déléguer : préremplissage et projet proposé") {
    app::DelegateDraft d;
    CHECK(app::delegateObjective(d, "enregistré") == "enregistré");
    d.typed = true;
    d.objective = "tapé";
    CHECK(app::delegateObjective(d, "enregistré") == "tapé");
    d.objective.clear();  // effacé à la main : le champ reste vide
    CHECK(app::delegateObjective(d, "enregistré").empty());
    CHECK(app::delegateDefault({"", "b"}, {"a", "b"}) == "b");
    CHECK(app::delegateDefault({"inconnu"}, {"a", "b"}) == "a");
    CHECK(app::delegateDefault({"a"}, {}).empty());
}

TEST_CASE("déléguer : lire un projet n'écrit rien avant « Commencer »") {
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
    CHECK(files() == 0);
    // Objectif enregistré prérempli, consignes préparées prises en compte mais laissées en place.
    claude::Orchestrator o;
    o.settings.objective = "Objectif enregistré";
    const std::string saved = o.toJson().dump(1);
    std::ofstream(dir / "_orchestrateur.json", std::ios::binary) << saved;
    CHECK(app::delegatePreview(dir).settings.objective == "Objectif enregistré");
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
    CHECK(chefs[0].who == "Météo › Chef");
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
