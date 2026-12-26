#include <doctest/doctest.h>

#include <filesystem>
#include <fstream>
#include <set>
#include <string>

#include "app/OrchSettingsModel.h"

namespace page = app::orchpage;

TEST_CASE("réglages : recherche sans accents ni majuscules, libellé et infobulle") {
    CHECK(page::fold("Équipe ÇÀ l’Œuvre") == "equipe ca l'oeuvre");
    CHECK(page::search("DEPASSEMENT tolere").count("tolerance"));
    CHECK(page::search("Modèles autorisés").count("allowedModels"));
    // Mot présent dans la seule infobulle.
    CHECK(page::search("jonction").count("shared"));
    // Le réglage dont il dépend vient avec lui.
    CHECK(page::search("jonction").count("worktree"));
    CHECK(page::search("zzz introuvable").empty());
    // Les mots remplacés dans les textes trouvent toujours leur réglage.
    for (const auto& [mot, id] : {std::pair{"cerveau", "reserve"}, {"worktree", "setup"}, {"quota", "budgetMode"},
                                  {"effort", "maxEffort"}, {"super agent", "superAgents"}, {"cycle", "maxCycles"},
                                  {"récap", "rotateCold"}, {"plafond", "usagePause"}, {"tolérance", "tolerance"}}) {
        CAPTURE(mot);
        CHECK(page::search(mot).count(id));
    }
    CHECK(page::search("  ").empty());
}

TEST_CASE("réglages : identifiants uniques et dépendances connues") {
    std::set<std::string> ids;
    for (auto& e : page::entries()) CHECK(ids.insert(e.id).second);
    for (auto& e : page::entries())
        if (*e.parent) CHECK(ids.count(e.parent));
}

TEST_CASE("réglages : tout est au défaut") {
    const claude::OrchestratorSettings s;
    const claude::LocalLlmSettings llm;
    for (auto g : {page::Group::Goal, page::Group::Models, page::Group::Exec, page::Group::Economy})
        CHECK(page::summary(s, llm, g) == "tout est au défaut");
    CHECK(page::summary(s, llm, page::Sub::Git) == "tout est au défaut");
    // « Autorisations » montre toujours son état.
    CHECK(page::summary(s, llm, page::Sub::Approvals).find("orchestrateur") != std::string::npos);
}

TEST_CASE("réglages : le résumé ne dit que les écarts") {
    claude::OrchestratorSettings s;
    const claude::LocalLlmSettings llm;
    s.maxParallel = 5;
    s.maxCycles = 0;
    CHECK(page::summary(s, llm, page::Sub::Team) == "5 en parallèle");
    CHECK(page::summary(s, llm, page::Group::Exec) == "5 en parallèle, étapes illimitées");
    CHECK(page::summary(s, llm, page::Group::Models) == "tout est au défaut");
    s.sessionShare = 0.25;
    CHECK(page::summary(s, llm, page::Group::Goal) == "part 25 %");
    s.allowedModels = {"sonnet", "haiku"};
    CHECK(page::summary(s, llm, page::Group::Models) == "Sonnet, Haiku");
    s.allowedModels = {"haiku", "sonnet", "opus"};
    s.maxEffort = "high";
    s.defaultWorkerModel = "sonnet";
    s.defaultWorkerEffort = "medium";
    const std::string line = page::summary(s, llm, page::Group::Models);
    CHECK(line.find("réflexion élevée au plus") != std::string::npos);
    CHECK(line.find("réflexion moyenne") != std::string::npos);
    CHECK(line.find("Élevé") == std::string::npos);
}

TEST_CASE("dépôt : indications et propositions du « Dossier du dépôt »") {
    namespace fs = std::filesystem;
    using app::orchpage::repoAdvice;
    const fs::path root = fs::temp_directory_path() / "desk_repo_advice";
    fs::remove_all(root);
    const auto dir = [&](const char* rel) {
        const fs::path p = root / rel;
        fs::create_directories(p);
        return p.generic_string();
    };
    const std::string plain = dir("plain");
    dir("plain/site/.git");
    dir("plain/notes");
    const std::string parent = dir("parent");
    dir("parent/.git");
    dir("parent/application/.git");
    dir("parent/module");
    std::ofstream(root / "parent/module/.git") << "gitdir: ../.git/modules/module";

    SUBCASE("projet sans dépôt : le sous-dossier est proposé") {
        const auto a = repoAdvice(plain, "");
        CHECK(a.warning);
        CHECK(a.choices == std::vector<std::string>{"site"});
    }
    SUBCASE("dépôt parent pris à la place du sous-dossier : indication, réglage inchangé") {
        const auto a = repoAdvice(parent, "");
        CHECK_FALSE(a.warning);
        CHECK_FALSE(a.message.empty());
        CHECK(a.choices == std::vector<std::string>{"application"});  // pas le sous-module
    }
    SUBCASE("réglage absent ou hors dépôt : propositions") {
        for (const char* wrong : {"absent", "notes"}) {
            const auto a = repoAdvice(plain, wrong);
            CHECK(a.warning);
            CHECK(a.choices == std::vector<std::string>{"site"});
        }
        CHECK(repoAdvice(parent, "absent").choices == std::vector<std::string>{"", "application"});
    }
    SUBCASE("la proposition écrit le réglage, puis plus rien à signaler") {
        claude::OrchestratorSettings s;
        CHECK(app::orchpage::setRepoDir(s, repoAdvice(plain, "").choices[0]));
        CHECK(s.repoDir == "site");
        CHECK(repoAdvice(plain, s.repoDir).message.empty());
        CHECK_FALSE(app::orchpage::setRepoDir(s, "site/"));
        CHECK(app::orchpage::setRepoDir(s, ""));
        CHECK(s.repoDir.empty());
    }
    fs::remove_all(root);
}
