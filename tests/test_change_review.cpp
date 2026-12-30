// Relecture des modifications : différences lues, remarques, commit et envoi dans de vrais dépôts temporaires.
#include <doctest/doctest.h>

#include <chrono>
#include <filesystem>
#include <thread>

#include "claude/ChangeReview.h"
#include "util/Paths.h"
#include "util/Strings.h"

using namespace claude;
using namespace claude::review;
namespace fs = std::filesystem;

namespace {
Entry edit(const char* tool, const nlohmann::json& in, bool error = false) {
    Entry e;
    e.kind = EntryKind::ToolUse;
    e.toolName = tool;
    e.toolInput = in.dump();
    e.toolError = error;
    return e;
}
const File* named(const std::vector<File>& v, const std::string& path) {
    for (auto& f : v)
        if (f.path == path) return &f;
    return nullptr;
}

struct TempRepo {
    fs::path base = fs::temp_directory_path() / ("cd_relecture_" + util::newUuid().substr(0, 8));
    std::string dir = util::pathToUtf8(base / "travail"), remote = util::pathToUtf8(base / "distant.git");
    ProcessRunner runner;
    TempRepo() {
        fs::create_directories(base / "travail");
        git({"init", "-q", "-b", "main"});
        git({"config", "user.name", "Test"});
        git({"config", "user.email", "test@example.invalid"});
        git({"config", "commit.gpgsign", "false"});
    }
    ~TempRepo() {
        std::error_code ec;
        fs::remove_all(base, ec);
    }
    CommandResult git(std::vector<std::string> args, std::string where = {}) {
        CommandResult r;
        const int id = runner.start("git", args, where.empty() ? dir : where, 60);
        while (!runner.poll(id, r)) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        return r;
    }
    void write(const std::string& path, const std::string& text) {
        const fs::path p = util::pathFromUtf8(dir) / util::pathFromUtf8(path);
        fs::create_directories(p.parent_path());
        util::writeFileAtomic(p, text);
    }
    Loader load(std::vector<std::string> touched = {}) {
        Loader l;
        l.start(dir, std::move(touched));
        while (!l.tick(runner)) std::this_thread::sleep_for(std::chrono::milliseconds(2));
        return l;
    }
    Sender send(const Repo& repo, const SendRequest& q) {
        Sender s;
        s.start(repo, q);
        while (!s.tick(runner)) std::this_thread::sleep_for(std::chrono::milliseconds(2));
        return s;
    }
};
}  // namespace

TEST_CASE("relecture : lecture d'un diff") {
    const auto v = parseDiff(
        "warning: LF will be replaced\n"
        "diff --git a/src/a b.cpp b/src/a b.cpp\nindex 1..2 100644\n--- a/src/a b.cpp\t\n+++ b/src/a b.cpp\t\n"
        "@@ -3,3 +3,4 @@ int main()\n un\n--- deux\nwarning: au milieu\n+++ trois\n+quatre\n cinq\n\\ No newline at end of file\n"
        "diff --git a/vieux.txt b/neuf.txt\nsimilarity index 100%\nrename from vieux.txt\nrename to neuf.txt\n"
        "diff --git a/img.png b/img.png\nnew file mode 100644\nBinary files /dev/null and b/img.png differ\n"
        "diff --git a/vide b/vide\ndeleted file mode 100644\nindex e69..000\n");
    REQUIRE(v.size() == 4);
    CHECK(v[0].path == "src/a b.cpp");
    CHECK(v[0].added == 2);
    CHECK(v[0].removed == 1);
    REQUIRE(v[0].lines.size() == 6);
    CHECK(v[0].lines[0].kind == '@');
    CHECK(v[0].lines[2].text == "-- deux");  // pas un en-tête
    CHECK(v[0].lines[2].oldNo == 4);
    CHECK(v[0].lines[3].text == "++ trois");
    CHECK(v[0].lines[5].newNo == 6);
    CHECK(v[1].state == FileState::Renamed);
    CHECK(v[1].oldPath == "vieux.txt");
    CHECK(v[1].path == "neuf.txt");
    CHECK((v[2].binary && v[2].state == FileState::Added));
    CHECK((v[3].path == "vide" && v[3].state == FileState::Deleted));
}

TEST_CASE("relecture : fichiers touchés par la conversation") {
    const std::vector<Entry> e = {
        edit("Edit", {{"file_path", "src/a.cpp"}, {"old_string", "x"}, {"new_string", "y\nz"}}),
        edit("Write", {{"file_path", "/w/b.txt"}, {"content", "un\ndeux\n"}}),
        edit("Edit", {{"file_path", "raté.txt"}, {"old_string", "x"}, {"new_string", "y"}}, true),
        edit("Read", {{"file_path", "lu.txt"}}),
        edit("MultiEdit", {{"file_path", "/w/src/../src/a.cpp"}, {"edits", {{{"old_string", "q"}, {"new_string", ""}}}}}),
    };
    CHECK(touchedPaths(e, "/w") == std::vector<std::string>{"/w/src/a.cpp", "/w/b.txt"});
    const auto f = filesFromEntries(e, "/w");
    REQUIRE(f.size() == 2);
    CHECK(f[0].path == "src/a.cpp");
    CHECK((f[0].added == 2 && f[0].removed == 2));
    CHECK((f[1].added == 2 && f[1].touched));
}

TEST_CASE("relecture : message à Claude, secrets, nom de branche") {
    const std::string m = reviewMessage({{"a.cpp", 12, false, "  int `x`;", "Renomme.\nPartout."}, {"b.cpp", 3, true, "", "Pourquoi ?"}}, "Merci");
    CHECK(m.find("`a.cpp:12` — `int 'x';`\n  Renomme.\n  Partout.") != std::string::npos);
    CHECK(m.find("`b.cpp:3` (ligne retirée)") != std::string::npos);
    CHECK(m.find("Merci") != std::string::npos);
    CHECK(reviewMessage({}, "Seul") == "Seul\n");

    File env = addedFile(".env", "A=1\n"), key = addedFile("src/k.ts", "ok\nconst k = 'ghp_" + std::string(36, 'a') + "';\n");
    File gone = env;
    gone.state = FileState::Deleted;
    const auto w = secretWarnings({env, key, gone, addedFile("src/ok.ts", "rien\n")});
    REQUIRE(w.size() == 2);
    CHECK(w[1].find("src/k.ts:2") == 0);
    CHECK(w[1].find("ghp_") == std::string::npos);  // jamais la valeur

    CHECK(branchName("Corriger l'écran d'accueil !") == "corriger-l-ecran-d-accueil");
    CHECK(branchName("???") == "modifications");
}

TEST_CASE("relecture : état d'un dépôt, commit choisi et envoi") {
    TempRepo t;
    Loader first = t.load();
    CHECK((first.repo.git && !first.repo.hasCommit && first.repo.branch == "main"));
    t.write("a.txt", "un\ndeux\n");
    t.write("vieux.txt", "contenu assez long pour être reconnu\nligne\nligne 2\n");
    t.write("[id].txt", "x\n");
    REQUIRE(t.git({"add", "-A"}).ok());
    REQUIRE(t.git({"commit", "-qm", "départ"}).ok());

    t.write("a.txt", "un\nDEUX\n");
    t.write("été neuf.txt", "bonjour\n");
    t.write("[id].txt", "y\n");
    t.write("autre.txt", "préparé par l'utilisateur\n");
    REQUIRE(t.git({"mv", "vieux.txt", "neuf.txt"}).ok());
    REQUIRE(t.git({"add", "autre.txt"}).ok());
    Loader l = t.load({t.dir + "/a.txt", t.dir + "/été neuf.txt"});
    CHECK(l.error.empty());
    REQUIRE(l.files.size() == 5);
    REQUIRE(named(l.files, "a.txt"));
    CHECK((named(l.files, "a.txt")->touched && named(l.files, "a.txt")->added == 1));
    REQUIRE(named(l.files, "été neuf.txt"));
    CHECK((named(l.files, "été neuf.txt")->touched && named(l.files, "été neuf.txt")->state == FileState::Added));
    REQUIRE(named(l.files, "neuf.txt"));
    CHECK(named(l.files, "neuf.txt")->oldPath == "vieux.txt");
    CHECK_FALSE(named(l.files, "autre.txt")->touched);
    CHECK(l.repo.remote.empty());

    // Commit de quatre fichiers sur une nouvelle branche ; « autre.txt », préparé à part, n'est pas emporté.
    SendRequest q;
    q.paths = {"a.txt", "été neuf.txt", "[id].txt", "neuf.txt", "vieux.txt"};
    q.message = "Message « accentué »\n\nDétail";
    q.newBranch = "essai";
    Sender s = t.send(l.repo, q);
    CHECK_MESSAGE(s.error.empty(), s.error << " " << s.detail);
    CHECK((s.committed && !s.pushed));
    CHECK(util::trim(t.git({"log", "-1", "--format=%s"}).output) == "Message « accentué »");
    CHECK(util::trim(t.git({"status", "--porcelain"}).output) == "A  autre.txt");

    // Envoi vers un dépôt distant local, puis refus quand il a avancé : jamais forcé.
    REQUIRE(t.git({"init", "-q", "--bare", t.remote}).ok());
    REQUIRE(t.git({"remote", "add", "origin", t.remote}).ok());
    l = t.load();
    CHECK((l.repo.remote == "origin" && l.repo.branch == "essai" && l.repo.unsent == 2));
    SendRequest push;
    push.push = true;
    s = t.send(l.repo, push);
    CHECK_MESSAGE((s.error.empty() && s.pushed), s.error << " " << s.detail);
    CHECK(t.load().repo.unsent == 0);
    const std::string sent = util::trim(t.git({"rev-parse", "HEAD"}).output);
    REQUIRE(t.git({"commit", "-q", "--amend", "-m", "réécrit"}).ok());
    s = t.send(t.load().repo, push);
    CHECK_FALSE(s.pushed);
    CHECK_FALSE(s.error.empty());
    CHECK(util::trim(t.git({"rev-parse", "essai"}, t.remote).output) == sent);
}

TEST_CASE("relecture : dossier sans git, commit refusé") {
    const fs::path dir = fs::temp_directory_path() / ("cd_relecture_sans_" + util::newUuid().substr(0, 8));
    fs::create_directories(dir);
    ProcessRunner runner;
    Loader l;
    l.start(util::pathToUtf8(dir), {});
    while (!l.tick(runner)) std::this_thread::sleep_for(std::chrono::milliseconds(2));
    CHECK_FALSE(l.repo.git);
    CHECK(l.files.empty());
    fs::remove_all(dir);

    TempRepo t;
    t.write("a.txt", "un\n");
    SendRequest q;
    q.paths = {"absent.txt"};
    q.message = "x";
    q.push = true;
    Sender s = t.send(t.load().repo, q);
    CHECK_FALSE(s.committed);
    CHECK_FALSE(s.pushed);  // arrêt à la première erreur
    CHECK_FALSE(s.error.empty());
}
