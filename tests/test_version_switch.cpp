#include <doctest/doctest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <map>
#include <thread>

#include "app/Settings.h"
#include "app/VersionSwitch.h"

using namespace app::version;
namespace fs = std::filesystem;

namespace {
std::string fichier(const std::string& etat, const std::string& commit = "abc") {
    return "etat=" + etat + "\ncommit=" + commit + "\nmessage=Phrase = lisible\ndate=2026-12-23T14:05:00+0100\n";
}

struct Temp {
    fs::path dir = fs::temp_directory_path() / ("cd-version-" + std::to_string(pidCourant()));
    Temp() {
        fs::remove_all(dir);
        fs::create_directories(dir);
    }
    ~Temp() {
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
    void write(const fs::path& p, const std::string& s) {
        fs::create_directories((dir / p).parent_path());
        std::ofstream(dir / p, std::ios::binary) << s;
    }
};

// Faux git : références, liens de parenté « ancêtre>descendant » et dates des commits.
Git faux(std::map<std::string, std::string> refs, std::vector<std::string> liens, long long date = 0) {
    return [=](const std::vector<std::string>& a) -> SortieGit {
        if (a[0] == "rev-parse") {
            const std::string ref = a.back().substr(0, a.back().find('^'));
            const auto it = refs.find(ref);
            return it == refs.end() ? SortieGit{1, ""} : SortieGit{0, it->second + "\n"};
        }
        if (a[0] == "merge-base") {
            for (auto& l : liens)
                if (l == a[2] + ">" + a[3]) return {0, ""};
            return {a[2] == a[3] ? 0 : 1, ""};
        }
        return {0, std::to_string(date) + "\n"};
    };
}
}  // namespace

TEST_CASE("bascule.txt : chaque état est lu") {
    const std::pair<const char*, Etat> cas[] = {
        {"rien", Etat::Rien}, {"preparation", Etat::Preparation}, {"prete", Etat::Prete}, {"echec", Etat::Echec}};
    for (auto& [nom, etat] : cas) {
        const auto b = lireBascule(fichier(nom));
        REQUIRE(b);
        CHECK(b->etat == etat);
        CHECK(b->commit == "abc");
        CHECK(b->message == "Phrase = lisible");
    }
    CHECK(lireBascule(fichier("rien", ""))->commit.empty());
}

TEST_CASE("bascule.txt : absent, incomplet ou inconnu = rien") {
    CHECK_FALSE(lireBascule(""));
    CHECK_FALSE(lireBascule("etat=prete\ncommit=abc\n"));
    CHECK_FALSE(lireBascule(fichier("autre")));
    CHECK_FALSE(lireBascule("\x01\x02 pas un fichier d'état"));
}

TEST_CASE("Nouvelle version : ce que la barre montre") {
    auto b = [](const char* etat, const char* commit) { return lireBascule(fichier(etat, commit)); };
    CHECK(decider(std::nullopt, "moi", "", false, false) == Affichage::Rien);
    CHECK(decider(std::nullopt, "moi", "neuf", false, false) == Affichage::Disponible);
    CHECK(decider(std::nullopt, "moi", "moi", false, false) == Affichage::Rien);
    CHECK(decider(std::nullopt, "moi", "neuf", false, true) == Affichage::Preparation);
    CHECK(decider(b("prete", "neuf"), "moi", "", false, false) == Affichage::Prete);
    CHECK(decider(b("prete", "moi"), "moi", "", false, false) == Affichage::Rien);
    CHECK(decider(b("preparation", "neuf"), "moi", "neuf", false, false) == Affichage::Preparation);
    CHECK(decider(b("preparation", "neuf"), "moi", "neuf", true, false) == Affichage::Disponible);
    CHECK(decider(b("echec", "neuf"), "moi", "neuf", false, false) == Affichage::Echec);
    CHECK(decider(b("echec", ""), "moi", "", false, false) == Affichage::Echec);
    CHECK(decider(b("rien", "neuf"), "moi", "neuf", false, false) == Affichage::Rien);
    CHECK(decider(b("rien", "vieux"), "moi", "neuf", false, false) == Affichage::Disponible);
}

TEST_CASE("Version plus récente : même choix que le lanceur, sans réseau") {
    const std::map<std::string, std::string> deux{{"refs/heads/main", "L"}, {"refs/remotes/origin/main", "D"}};
    CHECK(versionPlusRecente(faux(deux, {"D>L"}), "moi", 0) == "L");
    CHECK(versionPlusRecente(faux(deux, {"L>D"}), "moi", 0) == "D");
    CHECK(versionPlusRecente(faux(deux, {}), "moi", 0).empty());  // divergence
    const std::map<std::string, std::string> seul{{"refs/heads/main", "L"}};
    CHECK(versionPlusRecente(faux(seul, {}), "L", 0).empty());
    CHECK(versionPlusRecente(faux(seul, {"L>moi"}), "moi", 0).empty());  // plus ancienne que la mienne
    CHECK(versionPlusRecente(faux({}, {}), "moi", 0).empty());
    // Commit inconnu : la date du commit contre celle de l'exécutable.
    CHECK(versionPlusRecente(faux(seul, {}, 2000), "", 1000) == "L");
    CHECK(versionPlusRecente(faux(seul, {}, 500), "", 1000).empty());
    CHECK(versionPlusRecente(faux(seul, {}, 2000), "", 0).empty());
}

TEST_CASE("« Quand ils auront fini » attend un calme durable, une seule fois") {
    Attente a;
    CHECK_FALSE(a.suivre(0, false, true));  // pas demandé
    a.demarrer();
    CHECK_FALSE(a.suivre(0, true, true));
    CHECK_FALSE(a.suivre(100, false, true));
    CHECK_FALSE(a.suivre(105, true, true));  // un agent repart : le compte recommence
    CHECK_FALSE(a.suivre(106, false, true));
    CHECK_FALSE(a.suivre(115, false, true));
    CHECK_FALSE(a.suivre(116, false, false));  // plus rien de prêt
    CHECK_FALSE(a.suivre(120, false, true));
    CHECK(a.suivre(120 + Attente::kDelai, false, true));
    CHECK_FALSE(a.suivre(200, false, true));
    a.demarrer();
    a.annuler();
    CHECK_FALSE(a.suivre(300, false, true));
    CHECK_FALSE(a.suivre(400, false, true));
}

TEST_CASE("Commandes du lanceur et recherche du dépôt") {
    const Commande p = commandePreparer("depot"), b = commandeBasculer("depot", 4321);
    CHECK(p.args == std::vector<std::string>{"outils/lanceur.sh", "--preparer"});
    CHECK(b.args == std::vector<std::string>{"outils/lanceur.sh", "--basculer", "4321"});
    CHECK(p.cwd == "depot");
    CHECK(p.exe.find("bash") != std::string::npos);

    Temp t;
    const fs::path appli = t.dir / "build" / "lanceur" / "application";
    fs::create_directories(appli);
    CHECK(trouverDepot(appli).empty());
    t.write("outils/lanceur.sh", "");
    CHECK(trouverDepot(appli).empty());  // sans .git
    t.write(".git", "gitdir: ailleurs");
    CHECK(trouverDepot(appli) == t.dir);
    CHECK(commitDeLExecutable(appli).empty());
    t.write("build/lanceur/application/commit", "inconnu\n");
    CHECK(commitDeLExecutable(appli).empty());
    const std::string sha(40, 'a');
    t.write("build/lanceur/application/commit", sha + "\n");
    CHECK(commitDeLExecutable(appli) == sha);
}

TEST_CASE("Lanceur introuvable ou programme absent : le lancement le dit") {
    Temp t;
    std::string erreur;
    CHECK_FALSE(lancer(commandePreparer(t.dir), &erreur));
    CHECK(erreur.find("introuvable") != std::string::npos);
    t.write("outils/lanceur.sh", "");
    Commande c = commandePreparer(t.dir);
    c.exe = (t.dir / "pas-de-programme").string();
    erreur.clear();
    CHECK_FALSE(lancer(c, &erreur));
    CHECK_FALSE(erreur.empty());
}

TEST_CASE("Suivi : relit bascule.txt au plus toutes les 2 s") {
    Temp t;
    Suivi s(t.dir, t.dir / "ClaudeDesk", false);
    s.suivre(0, false);
    CHECK(s.affichage() == Affichage::Rien);
    t.write("build/lanceur/bascule.txt", fichier("prete"));
    t.write("build/lanceur/nouveautes.txt", "- une nouveauté\n");
    s.suivre(1, false);
    CHECK(s.affichage() == Affichage::Rien);  // pas encore relu
    s.suivre(2.5, false);
    CHECK(s.affichage() == Affichage::Prete);
    CHECK(s.nouveautes() == "- une nouveauté");
    t.write("build/lanceur/bascule.txt", "etat=pr");
    s.suivre(5, false);
    CHECK(s.affichage() == Affichage::Rien);
}

TEST_CASE("Réglage : préparation en arrière-plan désactivée par défaut, puis retenue") {
    Temp t;
    app::Settings a;
    CHECK_FALSE(a.prepareUpdates);
    a.prepareUpdates = true;
    a.save((t.dir / "settings.json").string());
    app::Settings b;
    b.load((t.dir / "settings.json").string());
    CHECK(b.prepareUpdates);
}
