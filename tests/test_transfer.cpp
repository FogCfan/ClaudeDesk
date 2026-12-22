#include <doctest/doctest.h>

#include <chrono>
#include <thread>

#include <nlohmann/json.hpp>

#include "claude/Verifier.h"
#include "claude/History.h"
#include "util/Paths.h"
#include "util/Strings.h"
#include "util/Zip.h"
#include "workspace/ProjectTransfer.h"
#include "workspace/Workspace.h"

using json = nlohmann::json;

namespace {

fs::path tempRoot(const char* tag) {
    return fs::temp_directory_path() / (std::string("claudedesk_") + tag + "_" + util::newUuid().substr(0, 8));
}

void writeText(const fs::path& p, const std::string& s) {
    fs::create_directories(p.parent_path());
    REQUIRE(util::writeFileAtomic(p, s));
}

// Suppression d'un dossier de test, y compris les objets git en lecture seule (Windows).
void removeTree(const fs::path& root) {
    std::error_code ec;
    for (fs::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec))
        fs::permissions(it->path(), fs::perms::owner_all, fs::perm_options::add, ec);
    fs::remove_all(root, ec);
}

std::string readText(const fs::path& p) {
    std::string s;
    util::readFile(p, s);
    return s;
}

json toolEntry(const std::string& tool, const std::string& path) {
    return {{"kind", "tool"},          {"text", ""},
            {"time", 100},             {"toolName", tool},
            {"toolUseId", "t1"},       {"toolInput", json({{"file_path", path}, {"content", "x"}}).dump(2)},
            {"toolResult", "ok"},      {"toolError", false}};
}

}  // namespace

TEST_CASE("zip : aller-retour, compression, CRC et noms dangereux") {
    fs::path root = tempRoot("zip");
    fs::create_directories(root);
    std::string big;
    for (int i = 0; i < 20000; ++i) big += "ligne " + std::to_string(i % 37) + " é\n";
    std::string bin;
    for (int i = 0; i < 70000; ++i) bin += (char)((i * 7919) & 0xff);
    writeText(root / "src" / "gros.txt", big);
    writeText(root / "src" / "image.png", bin);
    writeText(root / "src" / "vide.txt", "");
    {
        util::ZipWriter w;
        REQUIRE(w.open(root / "a.zip"));
        CHECK(w.addFile("dossier/gros.txt", root / "src" / "gros.txt"));
        CHECK(w.addFile("dossier/image.png", root / "src" / "image.png"));
        CHECK(w.addFile("vide.txt", root / "src" / "vide.txt"));
        CHECK(w.addData("accentué/éé.json", "{\"a\":1}"));
        CHECK(w.finish());
        CHECK(fs::file_size(root / "a.zip") < big.size());  // compressé
    }
    util::ZipReader r;
    REQUIRE(r.open(root / "a.zip"));
    CHECK(r.items().size() == 4);
    std::string out;
    REQUIRE(r.find("dossier/gros.txt"));
    CHECK(r.read(*r.find("dossier/gros.txt"), out));
    CHECK(out == big);
    CHECK(r.find("dossier/image.png")->method == 0);  // déjà compressé : stocké
    CHECK(r.extract(*r.find("dossier/image.png"), root / "x" / "i.png"));
    CHECK(readText(root / "x" / "i.png") == bin);
    CHECK(r.read(*r.find("vide.txt"), out));
    CHECK(out.empty());
    CHECK(r.read(*r.find("accentué/éé.json"), out));
    CHECK(out == "{\"a\":1}");

    CHECK(util::safeZipName("a/b.txt"));
    CHECK_FALSE(util::safeZipName("../a"));
    CHECK_FALSE(util::safeZipName("a/../../b"));
    CHECK_FALSE(util::safeZipName("/etc/passwd"));
    CHECK_FALSE(util::safeZipName("C:/Windows/x"));
    CHECK_FALSE(util::safeZipName("a\\b"));

    writeText(root / "pas-un-zip.zip", "bonjour");
    std::string err;
    CHECK_FALSE(r.open(root / "pas-un-zip.zip", &err));
    CHECK(!err.empty());
    fs::remove_all(root);
}

TEST_CASE("transfert : réécriture des chemins") {
    transfer::PathMap m;
    m.add("C:\\Dev\\Harvest", "/Users/m/Dev/Harvest");
    m.add("C:\\Users\\rouet", "/Users/m");
    CHECK(m.map("C:\\Dev\\Harvest") == "/Users/m/Dev/Harvest");
    CHECK(m.map("c:/dev/harvest/src/main.cpp") == "/Users/m/Dev/Harvest/src/main.cpp");
    CHECK(m.map("C:\\Dev\\Harvest.agents\\02-ui\\a.txt") == "/Users/m/Dev/Harvest.agents/02-ui/a.txt");
    CHECK(m.map("C:\\Dev\\Harvesting") == "C:\\Dev\\Harvesting");  // préfixe partiel : intact
    CHECK(m.map("C:\\Dev\\Harvest.bak") == "C:\\Dev\\Harvest.bak");
    CHECK(m.map("C:\\Users\\rouet\\Documents\\x.md") == "/Users/m/Documents/x.md");
    CHECK(m.map("src/relatif.cpp") == "src/relatif.cpp");
    CHECK(m.map("Harvest") == "Harvest");

    transfer::PathMap w;
    w.add("/Users/m/Dev/X", "D:\\Travail\\X");
    CHECK(w.map("/Users/m/Dev/X/a/b.txt") == "D:\\Travail\\X\\a\\b.txt");

    json j = {{"cwd", "C:\\Dev\\Harvest"},
              {"id", "abc"},
              {"note", "Le dossier C:\\Dev\\Harvest contient…"},
              {"entries", json::array({{{"text", "C:\\Dev\\Harvest\\a"}, {"artifacts", {"C:\\Dev\\Harvest\\g.png", "D:\\x.png"}}}})},
              {"liste", json::array({"C:/Dev/Harvest/b", "abc"})}};
    std::vector<std::pair<std::string, std::string>> ids = {{"abc", "xyz"}};
    transfer::remapJson(j, m, &ids);
    CHECK(j["cwd"] == "/Users/m/Dev/Harvest");
    CHECK(j["id"] == "xyz");
    CHECK(j["note"] == "Le dossier C:\\Dev\\Harvest contient…");             // texte libre : intact
    CHECK(j["entries"][0]["text"] == "C:\\Dev\\Harvest\\a");                  // transcript : intact
    CHECK(j["entries"][0]["artifacts"] == json::array({"/Users/m/Dev/Harvest/g.png", "D:\\x.png"}));  // sauf les aperçus
    CHECK(j["liste"][0] == "/Users/m/Dev/Harvest/b");
    CHECK(j["liste"][1] == "xyz");

    std::string jsonl = "{\"type\":\"user\",\"cwd\":\"C:\\\\Dev\\\\Harvest\",\"x\":1}\n"
                        "{\"type\":\"assistant\",\"message\":\"C:\\\\Dev\\\\Harvest\"}\n"
                        "{\"cwd\":\"C:\\\\Dev\\\\Harvest.agents\\\\01\"}\n";
    std::string out = transfer::remapSessionCwd(jsonl, m);
    CHECK(out == "{\"type\":\"user\",\"cwd\":\"/Users/m/Dev/Harvest\",\"x\":1}\n"
                 "{\"type\":\"assistant\",\"message\":\"C:\\\\Dev\\\\Harvest\"}\n"
                 "{\"cwd\":\"/Users/m/Dev/Harvest.agents/01\"}\n");
}

TEST_CASE("transfert : export puis import sur une autre « machine »") {
    const fs::path root = tempRoot("transfert");
    // --- Machine A -------------------------------------------------------------------------------------------------
    const fs::path wsA = root / "A" / "Projets", cwdA = root / "A" / "Dev" / "Jeu", claudeA = root / "A" / "claude";
    const std::string cwdAs = util::pathToUtf8(cwdA);
    const fs::path proj = wsA / "Jeu";
    writeText(proj / "_dossier.json", json({{"kind", "project"}, {"cwd", cwdAs}, {"notes", "Mon jeu"}}).dump(2));
    writeText(proj / "Cahier.md", "# Cahier des charges");
    const std::string convId = "11111111-2222-3333-4444-555555555555";
    json conv = {{"id", convId},
                 {"title", "Moteur"},
                 {"cwd", cwdAs},
                 {"claudeSessionId", "sess-1"},
                 {"entries", json::array({toolEntry("Write", cwdAs + "/src/moteur.cpp"),
                                          toolEntry("Edit", cwdAs + ".agents/02-ui/ui.cpp"),
                                          toolEntry("Write", "relatif.txt"),
                                          toolEntry("Write", util::pathToUtf8(root / "ailleurs.txt")),
                                          toolEntry("Write", cwdAs + "/supprime.txt")})}};
    writeText(proj / "Code" / ws::conversationFileName("Moteur", convId), conv.dump(1));
    writeText(proj / "_orchestrateur.json", json({{"state", "working"}, {"resumeOnLaunch", true},
                                                  {"isolation", {{"dir", cwdAs + ".agents"}}}}).dump(1));
    writeText(cwdA / "src" / "moteur.cpp", "int main() {}");
    writeText(cwdA / "relatif.txt", "rel");
    writeText(cwdA / "non-touche.txt", "pas modifié par un agent");
    writeText(cwdA / "build" / "objet.o", "binaire");
    writeText(cwdA / ".claudedesk" / "comptes-rendus" / "1.md", "compte rendu");
    writeText(fs::path(cwdAs + ".agents") / "02-ui" / "ui.cpp", "// ui");
    writeText(root / "ailleurs.txt", "hors du dossier");
    const std::string encA = claude::encodeProjectDir(cwdAs);
    writeText(claudeA / encA / "sess-1.jsonl", "{\"type\":\"user\",\"cwd\":" + json(cwdAs).dump() + "}\n");
    writeText(claudeA / encA / "sess-1" / "subagents" / "s.jsonl", "{\"cwd\":" + json(cwdAs).dump() + "}\n");
    writeText(claudeA / encA / "memory" / "MEMORY.md", "- souvenir");

    transfer::ExportOptions eo;
    eo.claudeProjectsDir = claudeA;
    transfer::ExportPlan plan = transfer::planExport(proj, cwdAs, eo, nullptr);
    REQUIRE(plan.error.empty());
    CHECK(plan.conversations == 1);
    CHECK(plan.projectCount == 4);
    CHECK(plan.workCount == 3);  // moteur.cpp, relatif.txt, le compte rendu
    CHECK(plan.agentCount == 1);
    CHECK(plan.claudeCount == 3);
    CHECK(plan.sessionsFound == 1);
    CHECK(plan.outside.size() == 1);
    CHECK(plan.missing.size() == 1);
    const fs::path zip = root / "Jeu.claudedesk.zip";
    std::string err;
    REQUIRE_MESSAGE(transfer::writeExport(plan, eo, zip, nullptr, nullptr, &err), err);

    transfer::Manifest m;
    REQUIRE(transfer::readManifest(zip, m, &err));
    CHECK(m.project == "Jeu");
    CHECK(m.sourceCwd == cwdAs);
    CHECK(m.workFiles == 3);
    CHECK(m.hasClaude);
    CHECK_FALSE(m.hasBundle);

    // Tout le dossier : les fichiers non touchés aussi, sans les produits de compilation
    transfer::ExportOptions all = eo;
    all.work = transfer::WorkFiles::All;
    transfer::ExportPlan planAll = transfer::planExport(proj, cwdAs, all, nullptr);
    bool hasUntouched = false, hasBuild = false;
    for (auto& f : planAll.files) {
        hasUntouched |= f.name == "travail/non-touche.txt";
        hasBuild |= util::startsWith(f.name, "travail/build/");
    }
    CHECK(hasUntouched);
    CHECK_FALSE(hasBuild);

    // --- Machine B -------------------------------------------------------------------------------------------------
    const fs::path wsB = root / "B" / "Projets", cwdB = root / "B" / "Code" / "Jeu", claudeB = root / "B" / "claude";
    const std::string cwdBs = util::pathToUtf8(cwdB);
    transfer::ImportOptions io;
    io.cwd = cwdBs;
    io.claudeProjectsDir = claudeB;
    io.backupDir = wsB / ".corbeille" / "import";
    transfer::ImportResult r;
    REQUIRE_MESSAGE(transfer::importProject(zip, wsB / ".import", wsB / "Jeu", io, nullptr, nullptr, r, &err), err);
    fs::rename(wsB / ".import", wsB / "Jeu");
    CHECK(r.conversations == 1);
    CHECK(r.created == 3 + 1 + 3);
    CHECK_FALSE(r.idsRenewed);
    CHECK(readText(cwdB / "src" / "moteur.cpp") == "int main() {}");
    CHECK(readText(cwdB / ".claudedesk" / "comptes-rendus" / "1.md") == "compte rendu");
    CHECK_FALSE(fs::exists(cwdB / "non-touche.txt"));
    // Pas de worktree d'agent sur B : fichiers rangés à part
    CHECK(readText(cwdB / ".claudedesk" / "import-agents" / "02-ui" / "ui.cpp") == "// ui");
    // Le projet se rouvre dans « Projets », chemins réécrits
    ws::Workspace w;
    REQUIRE(w.open(wsB));
    REQUIRE(w.projects().size() == 1);
    CHECK(w.projects()[0]->cwd == cwdBs);
    auto [folder, meta] = w.findConversation(convId);
    REQUIRE(meta);
    json loaded;
    REQUIRE(w.loadConversation(*meta, loaded));
    CHECK(loaded["cwd"] == cwdBs);
    CHECK(loaded["entries"].size() == 5);
    json orch = json::parse(readText(wsB / "Jeu" / "_orchestrateur.json"));
    CHECK(orch["state"] == "paused");
    CHECK(orch["resumeState"] == "working");
    CHECK(orch["resumeOnLaunch"] == false);
    CHECK(orch["isolation"]["dir"] == cwdBs + ".agents");
    // Sessions Claude Code sous le dossier encodé de B, cwd réécrit
    const std::string encB = claude::encodeProjectDir(cwdBs);
    CHECK(json::parse(readText(claudeB / encB / "sess-1.jsonl"))["cwd"] == cwdBs);
    CHECK(fs::exists(claudeB / encB / "sess-1" / "subagents" / "s.jsonl"));
    CHECK(readText(claudeB / encB / "memory" / "MEMORY.md") == "- souvenir");
    CHECK(r.sessions == 1);

    // --- Retour sur B après modification : rien d'écrasé sans sauvegarde -----------------------------------------
    writeText(cwdB / "src" / "moteur.cpp", "// changé sur B");
    writeText(claudeB / encB / "sess-1.jsonl",
              readText(claudeB / encB / "sess-1.jsonl") + "{\"type\":\"user\",\"suite\":1}\n");  // session poursuivie
    transfer::ImportOptions io2 = io;
    io2.newIds = false;
    io2.existingIds = {convId};  // le projet existe déjà : copie avec de nouveaux identifiants
    io2.backupDir = wsB / ".corbeille" / "import2";
    transfer::ImportResult r2;
    REQUIRE_MESSAGE(transfer::importProject(zip, wsB / ".import2", wsB / "Jeu (2)", io2, nullptr, nullptr, r2, &err), err);
    CHECK(r2.idsRenewed);
    CHECK(r2.replaced == 1);
    CHECK(r2.kept == 1);  // la session de B, plus complète, est gardée
    CHECK(readText(cwdB / "src" / "moteur.cpp") == "int main() {}");
    CHECK(readText(io2.backupDir / "travail" / "src" / "moteur.cpp") == "// changé sur B");
    CHECK_FALSE(fs::exists(wsB / ".import2" / "Code" / ws::conversationFileName("Moteur", convId)));
    int convs = 0;
    for (auto& e : fs::directory_iterator(wsB / ".import2" / "Code")) {
        json c = json::parse(readText(e.path()));
        CHECK(c["id"] != convId);
        CHECK(c["claudeSessionId"] == "sess-1");
        ++convs;
    }
    CHECK(convs == 1);

    // Une archive qui n'est pas un export ClaudeDesk est refusée
    {
        util::ZipWriter zw;
        REQUIRE(zw.open(root / "autre.zip"));
        zw.addData("a.txt", "a");
        zw.finish();
    }
    CHECK_FALSE(transfer::readManifest(root / "autre.zip", m, &err));
    fs::remove_all(root);
}

TEST_CASE("transfert : dossier de travail proposé") {
    transfer::Manifest m;
    m.project = "Jeu";
    m.sourceCwd = "Z:\\N'existe\\Pas\\Jeu";
    CHECK(transfer::suggestCwd(m, fs::path("docs")) == util::pathToUtf8(fs::path("docs") / "Projets" / "Jeu"));
    const fs::path here = fs::temp_directory_path() / "Jeu-ici";
    m.sourceCwd = util::pathToUtf8(here);
    CHECK(transfer::suggestCwd(m, fs::path("docs")) == util::pathToUtf8(fs::path(here).make_preferred()));
    m.sourceCwd.clear();
    CHECK(transfer::suggestCwd(m, fs::path("docs")).empty());
}

TEST_CASE("transfert : dépôt git (changements non commités, bundle, clone)") {
    claude::ProcessRunner git;
    auto run = [&](const fs::path& dir, std::vector<std::string> args) {
        int id = git.start("git", args, util::pathToUtf8(dir), 60);
        claude::CommandResult r;
        while (!git.poll(id, r)) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        return r;
    };
    const fs::path root = tempRoot("transfert_git");
    fs::create_directories(root);
    if (!run(root, {"--version"}).ok()) {
        removeTree(root);
        MESSAGE("git absent : test ignoré");
        return;
    }
    const fs::path cwdA = root / "A" / "depot", proj = root / "A" / "ws" / "Depot";
    const std::string cwdAs = util::pathToUtf8(cwdA);
    writeText(cwdA / "suivi.txt", "v1");
    writeText(cwdA / ".gitignore", "build/\n");
    REQUIRE(run(cwdA, {"init", "-q", "-b", "main"}).ok());
    run(cwdA, {"-c", "user.name=t", "-c", "user.email=t@t", "add", "."});
    REQUIRE(run(cwdA, {"-c", "user.name=t", "-c", "user.email=t@t", "commit", "-q", "-m", "init"}).ok());
    REQUIRE(run(cwdA, {"branch", "orch/integration"}).ok());
    writeText(cwdA / "cree par une commande.txt", "nouveau");  // non suivi : vu par git status seulement
    writeText(cwdA / "build" / "x.o", "ignoré");
    writeText(proj / "_dossier.json", json({{"kind", "project"}, {"cwd", cwdAs}}).dump());

    transfer::ExportOptions eo;
    eo.claudeProjectsDir = root / "claude";
    eo.gitBundle = true;
    transfer::ExportPlan plan = transfer::planExport(proj, cwdAs, eo, &git);
    REQUIRE(plan.gitRepo);
    bool untracked = false, ignored = false;
    for (auto& f : plan.files) {
        untracked |= f.name == "travail/cree par une commande.txt";
        ignored |= util::startsWith(f.name, "travail/build/");
    }
    CHECK(untracked);
    CHECK_FALSE(ignored);
    CHECK(plan.branch == "main");
    std::string err;
    const fs::path zip = root / "depot.zip";
    REQUIRE_MESSAGE(transfer::writeExport(plan, eo, zip, &git, nullptr, &err), err);
    transfer::Manifest m;
    REQUIRE(transfer::readManifest(zip, m, &err));
    CHECK(m.hasBundle);

    // Machine B : dossier de travail absent → clone, toutes les branches, puis les fichiers non commités
    const fs::path cwdB = root / "B" / "depot";
    transfer::ImportOptions io;
    io.cwd = util::pathToUtf8(cwdB);
    io.claudeProjectsDir = root / "claudeB";
    io.backupDir = root / "B" / "ws" / ".corbeille" / "import";
    transfer::ImportResult r;
    REQUIRE_MESSAGE(transfer::importProject(zip, root / "B" / "ws" / ".import", root / "B" / "ws" / "Depot", io, &git,
                                            nullptr, r, &err),
                    err);
    CHECK(r.cloned);
    CHECK(readText(cwdB / "suivi.txt") == "v1");
    CHECK(readText(cwdB / "cree par une commande.txt") == "nouveau");
    CHECK(run(cwdB, {"rev-parse", "--verify", "orch/integration"}).ok());
    CHECK_FALSE(run(cwdB, {"remote", "get-url", "origin"}).ok());  // pas de distant à l'origine : le bundle n'en devient pas un

    // Réimport dans le dépôt existant : branches sous import/…, rien d'écrasé côté git
    transfer::ImportOptions io2 = io;
    io2.backupDir = root / "B" / "ws" / ".corbeille" / "import2";
    transfer::ImportResult r2;
    REQUIRE_MESSAGE(transfer::importProject(zip, root / "B" / "ws" / ".import2", root / "B" / "ws" / "Depot (2)", io2, &git,
                                            nullptr, r2, &err),
                    err);
    CHECK_FALSE(r2.cloned);
    CHECK(run(cwdB, {"rev-parse", "--verify", "refs/remotes/import/main"}).ok());
    removeTree(root);
}

TEST_CASE("transfert : gros fichiers par git (dépôt créé, Git LFS, branche à part)") {
    claude::ProcessRunner git;
    auto run = [&](const fs::path& dir, std::vector<std::string> args) {
        int id = git.start("git", args, util::pathToUtf8(dir), 120);
        claude::CommandResult r;
        while (!git.poll(id, r)) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        return r;
    };
    const fs::path root = tempRoot("transfert_lfs");
    fs::create_directories(root);
    if (!run(root, {"--version"}).ok() || !run(root, {"lfs", "version"}).ok()) {
        removeTree(root);
        MESSAGE("git ou Git LFS absent : test ignoré");
        return;
    }
    const fs::path bare = root / "distant.git";
    REQUIRE(run(root, {"init", "-q", "--bare", util::pathToUtf8(bare)}).ok());
    const fs::path cwdA = root / "A" / "donnees", proj = root / "A" / "ws" / "Donnees";
    const std::string cwdAs = util::pathToUtf8(cwdA);
    std::string gros;
    for (int i = 0; i < 5000; ++i) gros += (char)((i * 131 + 7) & 0xff);
    writeText(cwdA / "data" / "gros modele.bin", gros);
    writeText(cwdA / "petit.txt", "petit");
    writeText(proj / "_dossier.json", json({{"kind", "project"}, {"cwd", cwdAs}}).dump());

    transfer::ExportOptions eo;
    eo.work = transfer::WorkFiles::All;
    eo.claudeProjectsDir = root / "claude";
    eo.largeThreshold = 1000;
    transfer::ExportPlan plan = transfer::planExport(proj, cwdAs, eo, &git);
    REQUIRE(plan.large.size() == 1);
    CHECK(plan.large[0].name == "travail/data/gros modele.bin");
    CHECK(plan.workCount == 1);
    CHECK(plan.tools.checked);
    CHECK(plan.tools.lfs);
    CHECK_FALSE(plan.gitRepo);

    // Sans l'envoi par git : le gros fichier est signalé dans le manifeste, pas dans l'archive
    std::string err;
    REQUIRE_MESSAGE(transfer::writeExport(plan, eo, root / "sans.zip", &git, nullptr, &err), err);
    CHECK_FALSE(fs::exists(cwdA / ".git"));

    eo.largeViaGit = true;
    eo.remote = transfer::LargeRemote::Url;
    eo.remoteUrl = util::pathToUtf8(bare);
    const fs::path zip = root / "donnees.zip";
    REQUIRE_MESSAGE(transfer::writeExport(plan, eo, zip, &git, nullptr, &err), err);
    CHECK(fs::exists(cwdA / ".git"));                                                  // dépôt créé
    CHECK(run(cwdA, {"diff", "--cached", "--name-only"}).output.empty());               // index intact
    CHECK_FALSE(run(cwdA, {"rev-parse", "--verify", "--quiet", "refs/heads/main"}).ok());  // aucun commit sur main
    CHECK(run(bare, {"rev-parse", "--verify", "refs/heads/claudedesk/transfert"}).ok());
    {  // copie locale des objets LFS libérée après l'envoi
        int lfsObjects = 0;
        std::error_code ec;
        for (fs::recursive_directory_iterator it(cwdA / ".git" / "lfs" / "objects", ec), end; !ec && it != end; it.increment(ec))
            lfsObjects += it->is_regular_file() ? 1 : 0;
        CHECK(lfsObjects == 0);
    }
    // Le distant contient un pointeur LFS, pas le fichier
    auto blob = run(bare, {"show", "claudedesk/transfert:data/gros modele.bin"});
    CHECK(util::startsWith(blob.output, "version https://git-lfs"));
    transfer::Manifest m;
    REQUIRE(transfer::readManifest(zip, m, &err));
    CHECK(m.largeCount == 1);
    CHECK(m.largeBranch == "claudedesk/transfert");
    CHECK_FALSE(m.largeCommit.empty());
    {
        util::ZipReader z;
        REQUIRE(z.open(zip));
        CHECK_FALSE(z.find("travail/data/gros modele.bin"));
        CHECK(z.find("travail/petit.txt"));
    }

    // Machine B : le gros fichier revient depuis git
    const fs::path cwdB = root / "B" / "donnees";
    transfer::ImportOptions io;
    io.cwd = util::pathToUtf8(cwdB);
    io.claudeProjectsDir = root / "claudeB";
    io.backupDir = root / "B" / "ws" / ".corbeille" / "import";
    transfer::ImportResult r;
    REQUIRE_MESSAGE(transfer::importProject(zip, root / "B" / "ws" / ".import", root / "B" / "ws" / "Donnees", io, &git,
                                            nullptr, r, &err),
                    err);
    CHECK(r.largeFiles == 1);
    CHECK(readText(cwdB / "data" / "gros modele.bin") == gros);
    CHECK(readText(cwdB / "petit.txt") == "petit");
    CHECK_FALSE(fs::exists(io.backupDir / "_git-transfert"));  // clone temporaire supprimé

    // Second envoi : la branche avance (pas de push forcé)
    REQUIRE_MESSAGE(transfer::writeExport(plan, eo, root / "donnees2.zip", &git, nullptr, &err), err);
    CHECK(util::trim(run(bare, {"rev-list", "--count", "claudedesk/transfert"}).output) == "2");

    // Archive trop lourde : les plus gros fichiers de travail passent par git
    transfer::ExportOptions cap;
    cap.work = transfer::WorkFiles::All;
    cap.claudeProjectsDir = root / "claude";
    cap.archiveLimit = 1000;
    transfer::ExportPlan capped = transfer::planExport(proj, cwdAs, cap, nullptr);
    REQUIRE(capped.large.size() == 1);
    CHECK(capped.totalBytes() <= 1000);
    removeTree(root);
}
