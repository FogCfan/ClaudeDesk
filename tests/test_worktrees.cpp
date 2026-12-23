// Isolation des agents (claude/Worktrees) : vrais dépôts git temporaires, vrais processus.
#include <doctest/doctest.h>

#include <chrono>
#include <filesystem>
#include <thread>

#include "claude/Worktrees.h"
#include "util/Paths.h"
#include "util/Strings.h"

using namespace claude;
namespace fs = std::filesystem;

namespace {

CommandResult runSync(ProcessRunner& r, const std::vector<std::string>& args, const std::string& cwd) {
    int id = r.start("git", args, cwd, 60);
    CommandResult out;
    while (!r.poll(id, out)) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    return out;
}

struct Repo {
    ProcessRunner runner;
    fs::path base, dir;
    Repo() {
        base = fs::temp_directory_path() / ("cd_wt_" + util::newUuid().substr(0, 8));
        dir = base / "depot";
        fs::create_directories(dir);
        git({"init", "-q", "-b", "main"});
        git({"config", "user.name", "Test"});
        git({"config", "user.email", "test@example.invalid"});
        git({"config", "core.autocrlf", "false"});
        write("a.txt", "ligne 1\nligne 2\nligne 3\n");
        git({"add", "-A"});
        git({"commit", "-q", "-m", "départ"});
    }
    ~Repo() {
        std::error_code ec;
        // Les worktrees sont à côté du dépôt (<base>/depot.agents) : tout est sous `base`.
        for (auto& e : fs::recursive_directory_iterator(base, ec)) fs::permissions(e.path(), fs::perms::owner_all, ec);
        fs::remove_all(base, ec);
    }
    std::string path() const { return util::pathToUtf8(dir); }
    CommandResult git(const std::vector<std::string>& args, const std::string& cwd = {}) {
        return runSync(runner, args, cwd.empty() ? path() : cwd);
    }
    void write(const std::string& rel, const std::string& text, const std::string& root = {}) {
        fs::path p = (root.empty() ? dir : util::pathFromUtf8(root)) / util::pathFromUtf8(rel);
        fs::create_directories(p.parent_path());
        util::writeFileAtomic(p, text);
    }
    std::string read(const std::string& rel, const std::string& root = {}) {
        std::string s;
        util::readFile((root.empty() ? dir : util::pathFromUtf8(root)) / util::pathFromUtf8(rel), s);
        return s;
    }
};

// Fait tourner l'intégrateur jusqu'à ce que `cond` soit vraie (ou 30 s).
template <class F>
bool until(Integrator& in, ProcessRunner& r, F cond) {
    auto t0 = std::chrono::steady_clock::now();
    int64_t now = 1000;
    while (std::chrono::steady_clock::now() - t0 < std::chrono::seconds(30)) {
        in.tick(r, now += 20);
        if (cond()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return false;
}

bool ready(Integrator& in, ProcessRunner& r, const std::string& agent) {
    return until(in, r, [&] { return in.prepare(agent); });
}

}  // namespace

TEST_CASE("worktrees : nom de dossier et de branche d'un agent") {
    CHECK(agentSlug("02 Mine d'or") == "02-mine-d-or");
    CHECK(agentSlug("01 Modèle") == "01-modele");
    CHECK(agentSlug("  Zones / Niveaux  ") == "zones-niveaux");
    CHECK(agentSlug("***") == "agent");
}

TEST_CASE("worktrees : tâche intégrée, vérifiée, puis main avancée (arbre propre)") {
    Repo repo;
    Integrator in;
    in.settings.enabled = true;
    in.settings.verifyCommand = "exit 0";
    in.begin(repo.path());
    REQUIRE(until(in, repo.runner, [&] { return in.repo != Integrator::Repo::Checking; }));
    REQUIRE_MESSAGE(in.ready(), in.repoError);
    CHECK(in.target == "main");
    CHECK(fs::exists(util::pathFromUtf8(in.integDir()) / "a.txt"));

    REQUIRE(ready(in, repo.runner, "01 Zones"));
    std::string wd = in.agentWorkDir("01 Zones");
    CHECK(fs::exists(util::pathFromUtf8(wd) / "a.txt"));
    // L'agent travaille dans son worktree : rien n'apparaît dans le dépôt de l'humain.
    repo.write("zones.txt", "zones\n", wd);
    CHECK_FALSE(fs::exists(repo.dir / "zones.txt"));

    in.submit("01 Zones", "Noyau des zones", "");
    REQUIRE(until(in, repo.runner, [&] { return in.lane("01 Zones").stage == AgentStage::Integrated; }));
    CHECK(in.lane("01 Zones").commit.size() == 8);
    CHECK(in.lane("01 Zones").verifyNote.find("commande du projet") != std::string::npos);
    // main avance seule (arbre propre)
    // Attendre le titre, pas le fichier : pendant l'avance rapide, git écrit les fichiers avant de déplacer la branche.
    REQUIRE(until(in, repo.runner, [&] {
        return repo.git({"log", "-1", "--format=%s"}).output.find("01 Zones : Noyau des zones") != std::string::npos;
    }));
    CHECK(fs::exists(repo.dir / "zones.txt"));
    CHECK(repo.git({"log", "-1", "--format=%b"}).output.find("Co-Authored") == std::string::npos);

    // Tâche suivante : le worktree est recalé sur l'intégration ; aucune modification → rien à fusionner.
    in.finish("01 Zones");
    REQUIRE(ready(in, repo.runner, "01 Zones"));
    in.submit("01 Zones", "Relire", "");
    REQUIRE(until(in, repo.runner, [&] { return in.lane("01 Zones").stage == AgentStage::NoChange; }));
}

TEST_CASE("worktrees : titre de commit trop long, coupé entre deux mots et entier dans le corps") {
    Repo repo;
    Integrator in;
    in.settings.enabled = true;
    in.settings.neutralCommits = true;
    in.settings.verifyCommand = "exit 0";

    // 72 octets ne sont pas 72 caractères : un titre accentué qui tient ne change pas et n'a pas de corps.
    std::string accented = "fix(été): ";
    while (accented.size() < 90) accented += "é";
    CHECK(in.commitMessage("01 A", accented) == accented);
    CHECK(in.commitMessage("01 A", "") == "chore: intégration");
    // Un mot démesuré : coupé entre deux caractères, 72 au plus.
    std::string word;
    for (int i = 0; i < 80; ++i) word += "é";
    CHECK(in.commitMessage("01 A", word) == word.substr(0, 142) + "…\n\n" + word);

    in.begin(repo.path());
    REQUIRE(until(in, repo.runner, [&] { return in.repo != Integrator::Repo::Checking; }));
    REQUIRE(ready(in, repo.runner, "01 Zones"));
    repo.write("zones.txt", "zones\n", in.agentWorkDir("01 Zones"));
    const std::string title = "docs(refonte): mise à jour des essais, du vocabulaire et du banc au 2026-12-23";
    in.submit("01 Zones", title, "");
    REQUIRE(until(in, repo.runner, [&] {
        return repo.git({"log", "-1", "--format=%s"}).output.find("docs(refonte)") != std::string::npos;
    }));
    CHECK(util::trim(repo.git({"log", "-1", "--format=%s"}).output) ==
          "docs(refonte): mise à jour des essais, du vocabulaire et du banc au…");
    CHECK(util::trim(repo.git({"log", "-1", "--format=%b"}).output) == title);
}

TEST_CASE("worktrees : conflit entre deux agents, la fusion est annulée") {
    Repo repo;
    Integrator in;
    in.settings.verifyCommand = "exit 0";
    in.begin(repo.path());
    REQUIRE(until(in, repo.runner, [&] { return in.ready(); }));
    REQUIRE(ready(in, repo.runner, "01 A"));
    REQUIRE(ready(in, repo.runner, "02 B"));
    repo.write("a.txt", "ligne 1\nversion A\nligne 3\n", in.agentWorkDir("01 A"));
    repo.write("a.txt", "ligne 1\nversion B\nligne 3\n", in.agentWorkDir("02 B"));
    in.submit("01 A", "A", "");
    in.submit("02 B", "B", "");
    REQUIRE(until(in, repo.runner, [&] {
        return in.lane("01 A").stage == AgentStage::Integrated && in.lane("02 B").stage == AgentStage::Conflict;
    }));
    CHECK(in.lane("02 B").detail.find("a.txt") != std::string::npos);
    // L'intégration ne contient que A, et son worktree est propre.
    CHECK(repo.read("a.txt", in.integDir()).find("version A") != std::string::npos);
    CHECK(util::trim(repo.git({"status", "--porcelain"}, in.integDir()).output).empty());

    // L'agent B résout dans son worktree (merge de l'intégration), puis repasse par la file.
    in.reopen("02 B");
    std::string wb = in.agentWorkDir("02 B");
    repo.git({"merge", "-q", "orch/integration"}, wb);  // conflit
    repo.write("a.txt", "ligne 1\nversion A et B\nligne 3\n", wb);
    in.submit("02 B", "B corrigé", "");
    REQUIRE(until(in, repo.runner, [&] { return in.lane("02 B").stage == AgentStage::Integrated; }));
    CHECK(repo.read("a.txt", in.integDir()).find("version A et B") != std::string::npos);
}

TEST_CASE("worktrees : vérification en échec, la fusion est retirée ; arbre de l'humain modifié, main attend") {
    Repo repo;
    Integrator in;
    in.settings.verifyCommand = "exit 1";
    in.begin(repo.path());
    REQUIRE(until(in, repo.runner, [&] { return in.ready(); }));
    std::string head0 = in.verifiedHead;
    REQUIRE(ready(in, repo.runner, "01 A"));
    repo.write("b.txt", "b\n", in.agentWorkDir("01 A"));
    in.submit("01 A", "A", "");
    REQUIRE(until(in, repo.runner, [&] { return in.lane("01 A").stage == AgentStage::TestsFailed; }));
    CHECK(in.verifiedHead == head0);
    CHECK_FALSE(fs::exists(util::pathFromUtf8(in.integDir()) / "b.txt"));
    CHECK(in.lane("01 A").verifyNote == "commande de vérification en échec");

    // Échec définitif : la branche de l'agent est sauvegardée au recalage suivant.
    in.finish("01 A");
    REQUIRE(ready(in, repo.runner, "01 A"));
    CHECK(repo.git({"rev-parse", "--verify", "--quiet", "refs/heads/orch/rejet/01-a-1"}).ok());
    CHECK_FALSE(fs::exists(util::pathFromUtf8(in.agentWorkDir("01 A")) / "b.txt"));

    // Arbre de l'humain modifié : l'intégration attend, puis main avance une fois l'arbre propre.
    in.settings.verifyCommand = "exit 0";
    repo.write("a.txt", "modif locale de l'humain\n");
    repo.write("c.txt", "c\n", in.agentWorkDir("01 A"));
    in.submit("01 A", "C", "");
    REQUIRE(until(in, repo.runner, [&] { return in.lane("01 A").stage == AgentStage::Integrated; }));
    REQUIRE(until(in, repo.runner, [&] { return !in.targetNote.empty(); }));
    CHECK(in.targetNote.find("modifications") != std::string::npos);
    CHECK(in.pendingForTarget == 1);
    CHECK_FALSE(fs::exists(repo.dir / "c.txt"));
    repo.git({"checkout", "--", "a.txt"});
    REQUIRE(until(in, repo.runner, [&] { return fs::exists(repo.dir / "c.txt") && in.pendingForTarget == 0; }));
    CHECK(in.targetNote.empty());

    // L'humain committe sur main : l'intégration est rebasée dessus, revérifiée, puis main avance.
    repo.write("h.txt", "h\n");
    repo.git({"add", "-A"});
    repo.git({"commit", "-q", "-m", "commit de l'humain"});
    in.finish("01 A");
    REQUIRE(ready(in, repo.runner, "01 A"));
    repo.write("d.txt", "d\n", in.agentWorkDir("01 A"));
    in.submit("01 A", "D", "");
    REQUIRE(until(in, repo.runner, [&] { return fs::exists(repo.dir / "d.txt"); }));
    CHECK(fs::exists(repo.dir / "h.txt"));
}

TEST_CASE("worktrees : sauvegarde et reprise") {
    Integrator in;
    in.target = "main";
    in.verifiedHead = "abc";
    AgentLane& l = in.lane("02 B");
    l.stage = AgentStage::Verifying;
    l.title = "B";
    l.prepared = true;
    in.queue.push_back("03 C");
    in.lane("03 C").stage = AgentStage::Queued;
    Integrator back;
    back.fromJson(in.toJson());
    CHECK(back.target == "main");
    CHECK(back.verifiedHead == "abc");
    CHECK(back.lane("02 B").stage == AgentStage::Queued);  // vérification interrompue : repart de la file
    CHECK(back.lane("02 B").prepared);
    CHECK(back.queue.size() == 1);
    CHECK(back.repo == Integrator::Repo::Unknown);
}

TEST_CASE("worktrees : dossiers de build repérés parmi les fichiers ajoutés") {
    auto d = buildDirsIn({"src/a.cpp", "build-dates/CMakeCache.txt", "build-dates/CMakeFiles/x.obj",
                          "sous/build-x/CMakeFiles/4.3/a.exe", "out/.ninja_log", "README.md"});
    REQUIRE(d.size() == 3);
    CHECK(d[0] == "build-dates/");
    CHECK(d[1] == "sous/build-x/");
    CHECK(d[2] == "out/");
    CHECK(buildDirsIn({"src/a.cpp", "CMakeLists.txt"}).empty());
}

TEST_CASE("worktrees : un dossier de build créé par l'agent n'est jamais committé") {
    Repo repo;
    Integrator in;
    in.settings.verifyCommand = "exit 0";
    in.begin(repo.path());
    REQUIRE(until(in, repo.runner, [&] { return in.ready(); }));
    REQUIRE(ready(in, repo.runner, "03 Dates"));
    std::string wd = in.agentWorkDir("03 Dates");
    repo.write("dates.txt", "dates\n", wd);
    repo.write("mon-build/CMakeCache.txt", "cache\n", wd);
    repo.write("mon-build/CMakeFiles/a.obj", "obj\n", wd);
    in.submit("03 Dates", "Dates", "");
    REQUIRE(until(in, repo.runner, [&] { return in.lane("03 Dates").stage == AgentStage::Integrated; }));
    CHECK(fs::exists(util::pathFromUtf8(in.integDir()) / "dates.txt"));
    CHECK_FALSE(fs::exists(util::pathFromUtf8(in.integDir()) / "mon-build"));
    CHECK(util::trim(repo.git({"status", "--porcelain"}, wd).output).empty());  // désormais ignoré
}

TEST_CASE("worktrees : conflit d'ajouts au même endroit résolu par fusion union, si la vérification passe") {
    for (bool verifyOk : {true, false}) {
        CAPTURE(verifyOk);
        Repo repo;
        Integrator in;
        in.settings.verifyCommand = "exit 0";
        in.begin(repo.path());
        REQUIRE(until(in, repo.runner, [&] { return in.ready(); }));
        REQUIRE(ready(in, repo.runner, "01 A"));
        REQUIRE(ready(in, repo.runner, "02 B"));
        repo.write("a.txt", "ligne 1\nligne 2\nligne 3\n- commande A\n", in.agentWorkDir("01 A"));
        repo.write("a.txt", "ligne 1\nligne 2\nligne 3\n- commande B\n", in.agentWorkDir("02 B"));
        in.submit("01 A", "A", "");
        REQUIRE(until(in, repo.runner, [&] { return in.lane("01 A").stage == AgentStage::Integrated; }));
        in.settings.verifyCommand = verifyOk ? "exit 0" : "exit 1";
        in.submit("02 B", "B", "b");  // filtre ignoré après une fusion union
        if (verifyOk) {
            REQUIRE(until(in, repo.runner, [&] { return in.lane("02 B").stage == AgentStage::Integrated; }));
            std::string a = repo.read("a.txt", in.integDir());
            CHECK(a.find("commande A") != std::string::npos);
            CHECK(a.find("commande B") != std::string::npos);
            CHECK(in.lane("02 B").verifyNote.find("fusion union (a.txt)") != std::string::npos);
            CHECK(in.lane("02 B").verifyNote.find("filtre") == std::string::npos);  // suite complète après union
        } else {
            REQUIRE(until(in, repo.runner, [&] { return in.lane("02 B").stage == AgentStage::Conflict; }));
            CHECK(in.lane("02 B").detail == "a.txt");
            CHECK(repo.read("a.txt", in.integDir()).find("commande B") == std::string::npos);
        }
    }
}

TEST_CASE("worktrees : conflit d'ajouts purs ou de modifications") {
    CHECK(conflictsArePureInsertions("a\n<<<<<<< ours\nx\n||||||| base\n=======\ny\n>>>>>>> theirs\nb\n"));
    CHECK_FALSE(conflictsArePureInsertions("<<<<<<< ours\nx\n||||||| base\nancienne\n=======\ny\n>>>>>>> theirs\n"));
    CHECK_FALSE(conflictsArePureInsertions("<<<<<<< ours\nx\n=======\ny\n>>>>>>> theirs\n"));  // pas diff3
    CHECK_FALSE(conflictsArePureInsertions("pas de conflit\n"));
}

TEST_CASE("worktrees : commande de préparation lancée une fois par worktree neuf") {
    Repo repo;
    Integrator in;
    in.settings.enabled = true;
    in.settings.verifyCommand = "exit 0";
#ifdef _WIN32
    in.settings.setupCommand = "echo prepare>>prepare.log";
#else
    in.settings.setupCommand = "echo prepare >> prepare.log";
#endif
    repo.write(".gitignore", "prepare.log\n");
    repo.git({"add", "-A"});
    repo.git({"commit", "-q", "-m", "ignore"});
    in.begin(repo.path());
    REQUIRE(until(in, repo.runner, [&] { return in.repo != Integrator::Repo::Checking; }));
    REQUIRE(in.ready());
    CHECK(util::trim(repo.read("prepare.log", in.integDir())) == "prepare");  // intégration préparée aussi
    REQUIRE(ready(in, repo.runner, "01 Zones"));
    std::string wd = in.agentWorkDir("01 Zones");
    CHECK(in.lane("01 Zones").setupDone);
    CHECK(util::trim(repo.read("prepare.log", wd)) == "prepare");  // une seule ligne
    // Tâche suivante : recalage, sans relancer la préparation.
    in.submit("01 Zones", "Rien", "");
    REQUIRE(until(in, repo.runner, [&] { return in.lane("01 Zones").stage == AgentStage::NoChange; }));
    in.finish("01 Zones");
    REQUIRE(ready(in, repo.runner, "01 Zones"));
    CHECK(util::trim(repo.read("prepare.log", wd)) == "prepare");  // une seule ligne

    // Préparation en échec : le worktree passe en erreur, avec le code.
    in.settings.setupCommand = "exit 3";
    in.lane("02 Mine");
    until(in, repo.runner, [&] { return in.prepare("02 Mine") || in.lane("02 Mine").stage == AgentStage::Error; });
    CHECK(in.lane("02 Mine").stage == AgentStage::Error);
    CHECK(in.lane("02 Mine").detail.find("code 3") != std::string::npos);
}

TEST_CASE("worktrees : branche d'expérience committée sans fusion, reprise, puis retour sur orch/<agent>") {
    Repo repo;
    Integrator in;
    in.settings.enabled = true;
    in.settings.verifyCommand = "exit 0";
    in.begin(repo.path());
    REQUIRE(until(in, repo.runner, [&] { return in.repo != Integrator::Repo::Checking; }));
    const std::string a = "03 Resolution";

    // Tâche 1 sur exp/tuiles : branche créée depuis l'intégration, travail committé, pas fusionné.
    REQUIRE(until(in, repo.runner, [&] { return in.prepare(a, "exp/tuiles"); }));
    std::string wd = in.agentWorkDir(a);
    CHECK(util::trim(repo.git({"branch", "--show-current"}, wd).output) == "exp/tuiles");
    repo.write("tuiles.txt", "v1\n", wd);
    in.submit(a, "Tuiles v1", "");
    REQUIRE(until(in, repo.runner, [&] { return in.lane(a).stage == AgentStage::Branched; }));
    CHECK(in.lane(a).commit.size() == 8);
    CHECK(repo.git({"log", "-1", "--format=%s", "exp/tuiles"}).output.find("Tuiles v1") != std::string::npos);
    CHECK_FALSE(fs::exists(util::pathFromUtf8(in.integDir()) / "tuiles.txt"));
    CHECK_FALSE(fs::exists(repo.dir / "tuiles.txt"));

    // Tâche 2 sur la même branche : reprise telle quelle (pas de recalage ni de branche de sauvegarde).
    in.finish(a);
    REQUIRE(until(in, repo.runner, [&] { return in.prepare(a, "exp/tuiles"); }));
    CHECK(repo.read("tuiles.txt", wd) == "v1\n");
    repo.write("tuiles.txt", "v2\n", wd);
    in.submit(a, "Tuiles v2", "");
    REQUIRE(until(in, repo.runner, [&] { return in.lane(a).stage == AgentStage::Branched; }));
    CHECK(repo.git({"show", "exp/tuiles:tuiles.txt"}).output == "v2\n");
    CHECK(repo.git({"branch", "--list", "orch/rejet/*"}).output.empty());

    // Tâche normale : retour sur orch/<agent>, recalé sur l'intégration (sans le travail de l'expérience).
    in.finish(a);
    REQUIRE(ready(in, repo.runner, a));
    CHECK(util::trim(repo.git({"branch", "--show-current"}, wd).output) == in.lane(a).branch);
    CHECK_FALSE(fs::exists(util::pathFromUtf8(wd) / "tuiles.txt"));
    // Adoption : l'agent fusionne l'expérience dans son worktree, circuit normal.
    CHECK(repo.git({"merge", "--squash", "exp/tuiles"}, wd).ok());
    in.submit(a, "Adopter exp/tuiles", "");
    REQUIRE(until(in, repo.runner, [&] { return in.lane(a).stage == AgentStage::Integrated; }));
    CHECK(fs::exists(util::pathFromUtf8(in.integDir()) / "tuiles.txt"));

    // Sauvegarde : la branche de travail survit à un redémarrage.
    Integrator back;
    back.fromJson(in.toJson());
    CHECK(back.lane(a).onBranch.empty());
    CHECK(back.lane(a).setupDone == in.lane(a).setupDone);
}
