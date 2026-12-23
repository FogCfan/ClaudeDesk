#include <doctest/doctest.h>

#include <filesystem>

#include "claude/ClaudeSession.h"
#include "claude/Friction.h"
#include "util/Paths.h"
#include "util/Strings.h"

using namespace claude;

namespace {
struct TmpDir {
    std::filesystem::path dir =
        std::filesystem::temp_directory_path() / ("cd_friction_" + util::newUuid().substr(0, 8));
    TmpDir() { std::filesystem::create_directories(dir); }
    ~TmpDir() {
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }
};
}  // namespace

TEST_CASE("frictions : une ligne par événement, raison et extrait sur une ligne bornée") {
    TmpDir t;
    const auto file = t.dir / kFrictionFile;
    std::string longText = "première\nseconde\t";
    for (int i = 0; i < 300; ++i) longText += "é";
    REQUIRE(appendFriction(file, {10, "directive", "cerveau", "@@CERVEAU", "modèle fixé", longText}));
    REQUIRE(appendFriction(file, {20, "conflit", "02 Build", "", "conflit de fusion", "a.txt \xff"}));
    const auto list = readFrictions(file);
    REQUIRE(list.size() == 2);
    CHECK(list[0].time == 10);
    CHECK(list[0].actor == "cerveau");
    CHECK(list[0].target == "@@CERVEAU");
    CHECK(list[0].excerpt.rfind("première seconde é", 0) == 0);
    size_t chars = 0;
    for (unsigned char c : list[0].excerpt)
        if ((c & 0xC0) != 0x80) ++chars;
    CHECK(chars == kFrictionTextChars);
    CHECK(list[1].actor == "02 Build");
}

TEST_CASE("frictions : taille bornée, les plus anciennes partent") {
    TmpDir t;
    const auto file = t.dir / kFrictionFile;
    for (int i = 1; i <= 100; ++i) REQUIRE(appendFriction(file, {i, "directive", "cerveau", "", "r", "x"}, 1000));
    CHECK(std::filesystem::file_size(file) <= 1000);
    const auto list = readFrictions(file);
    REQUIRE(list.size() > 1);
    CHECK(list.back().time == 100);
    CHECK(list.front().time > 1);
    for (size_t i = 1; i < list.size(); ++i) CHECK(list[i].time == list[i - 1].time + 1);
}

TEST_CASE("frictions : lignes abîmées ignorées, ligne interrompue non recollée") {
    TmpDir t;
    const auto file = t.dir / kFrictionFile;
    REQUIRE(util::writeFileAtomic(file, "pas du json\n[1]\n{\"type\":\"x\"}\n{\"date\":\"hier\",\"type\":\"x\"}\n"
                                        "{\"date\":5,\"type\":\"contexte\",\"acteur\":3}\n{\"date\":6,\"ty"));
    REQUIRE(appendFriction(file, {7, "worktree", "01", "", "r", ""}));
    const auto list = readFrictions(file);
    REQUIRE(list.size() == 2);
    CHECK(list[0].time == 5);
    CHECK(list[0].actor.empty());
    CHECK(list[1].time == 7);
}

TEST_CASE("frictions : écriture impossible sans conséquence, aucun dossier créé") {
    TmpDir t;
    const auto missing = t.dir / "absent" / kFrictionFile;
    CHECK_FALSE(appendFriction(missing, {1, "directive", "cerveau", "", "r", ""}));
    CHECK_FALSE(std::filesystem::exists(t.dir / "absent"));
    CHECK_FALSE(appendFriction({}, {1, "directive", "cerveau", "", "r", ""}));
    CHECK_FALSE(appendFriction("relatif.jsonl", {1, "directive", "cerveau", "", "r", ""}));
    std::filesystem::create_directory(t.dir / kFrictionFile);  // un dossier à la place du fichier
    CHECK_FALSE(appendFriction(t.dir / kFrictionFile, {1, "directive", "cerveau", "", "r", ""}));
    CHECK(readFrictions(missing).empty());
}

TEST_CASE("frictions : résumé par type et par acteur sur une période") {
    const std::vector<Friction> list = {{10, "directive", "cerveau", "", "", ""},
                                        {20, "directive", "cerveau", "", "", ""},
                                        {30, "conflit", "02", "", "", ""}};
    const auto all = summarizeFrictions(list);
    CHECK(all.total == 3);
    CHECK(all.byType.at("directive") == 2);
    CHECK(all.byActor.at("02") == 1);
    const auto part = summarizeFrictions(list, 15, 25);
    CHECK(part.total == 1);
    CHECK(part.byType.count("conflit") == 0);
    CHECK(summarizeFrictions(list, 20).total == 2);
}

TEST_CASE("frictions : un refus se reconnaît à la formule du CLI, pas à une erreur ordinaire") {
    CHECK(refusalReason("Permission for this action was denied by the Claude Code auto mode classifier. Reason: x",
                        "auto") == "mode automatique");
    CHECK(refusalReason("Permission to use Bash with command git push origin main has been denied.", "default") ==
          "règle du projet");
    CHECK(refusalReason("Permission to use Glob has been denied because Claude Code is running in don't ask mode.",
                        "dontAsk") == "lecture seule");
    CHECK(refusalReason("<tool_use_error>File is in a directory that is denied by your permission settings.",
                        "default") == "règle du projet");
    CHECK(refusalReason("Claude requested permissions to write to a.txt, but you haven't granted it yet.",
                        "default") == "autorisation non accordée");
    CHECK(refusalReason("Exit code 128\ngit@github.com: Permission denied (publickey).", "default").empty());
    CHECK(refusalReason("File does not exist.", "default").empty());
    CHECK(refusalReason("Exit code 1\nPermission to use Bash has been denied", "default").empty());
}

TEST_CASE("frictions : l'extrait d'une commande est court et sans secret") {
    CHECK(commandExcerpt("git push origin main") == "git push origin main");
    CHECK(commandExcerpt("un deux trois quatre cinq six sept huit neuf") == "un deux trois quatre cinq six sept huit …");
    const std::string ghp = "ghp_" + std::string(36, 'a');
    for (const std::string& cmd : {
             "echo " + ghp,
             std::string("API_KEY=Zz9secretvalue ./run"),
             std::string("tool --password Zz9secretvalue"),
             std::string("tool --token=Zz9secretvalue"),
             std::string("curl -H \"Authorization: Bearer Zz9secretvalue\" https://x.test"),
             std::string("curl -u bob:Zz9secretvalue https://x.test"),
             std::string("git clone https://bob:Zz9secretvalue@x.test/a.git"),
             std::string("curl https://x.test/a?user=1&access_token=Zz9secretvalue"),
             std::string("sshpass -p Zz9secretvalue ssh hote"),
             std::string("mysql -pZz9secretvalue base"),
             std::string("export PGPASSWORD='Zz9 secretvalue' && psql"),
             std::string("envoyer Zz9secretvalueQ8rT2uV5wX7yB4nM6"),
         }) {
        const std::string out = commandExcerpt(cmd);
        CAPTURE(cmd);
        CAPTURE(out);
        CHECK(out.find("secretvalue") == std::string::npos);
        CHECK(out.find(ghp) == std::string::npos);
        CHECK(out.find("***") != std::string::npos);
    }
    CHECK(commandExcerpt("mkdir -p build/mac-debug") == "mkdir -p build/mac-debug");
}

TEST_CASE("frictions : la session relève chaque refus une seule fois") {
    ClaudeSession s;
    auto call = [&](const char* id, const char* tool, const std::string& input) {
        s.handleLine(R"({"type":"assistant","message":{"role":"assistant","content":[{"type":"tool_use","id":")" +
                     std::string(id) + R"(","name":")" + tool + R"(","input":)" + input + "}]}}");
    };
    auto result = [&](const char* id, const char* text) {
        s.handleLine(R"({"type":"user","message":{"role":"user","content":[{"type":"tool_result","tool_use_id":")" +
                     std::string(id) + R"(","is_error":true,"content":")" + text + R"("}]}})");
    };
    call("t1", "Bash", R"({"command":"git push origin main"})");
    result("t1", "Permission to use Bash with command git push origin main has been denied.");
    call("t2", "Bash", R"({"command":"cat absent"})");
    result("t2", "Exit code 1\\ncat: absent: No such file or directory");
    // Demande refusée par l'application : le message rendu à l'outil est libre.
    s.handleLine(R"({"type":"control_request","request_id":"r1","request":{"subtype":"can_use_tool",)"
                 R"("tool_name":"Write","tool_use_id":"t3","input":{"file_path":"/tmp/a.txt"}}})");
    s.respondPermission("r1", false, "pas ce fichier");
    call("t3", "Write", R"({"file_path":"/tmp/a.txt"})");
    result("t3", "pas ce fichier");
    // Message final : reprend t1 et t3, ajoute t4 (jamais vu dans le flux).
    s.handleLine(R"({"type":"result","subtype":"success","permission_denials":[)"
                 R"({"tool_name":"Bash","tool_use_id":"t1","tool_input":{"command":"git push origin main"}},)"
                 R"({"tool_name":"Write","tool_use_id":"t3","tool_input":{"file_path":"/tmp/a.txt"}},)"
                 R"({"tool_name":"WebFetch","tool_use_id":"t4","tool_input":{"url":"https://x.test"}}]})");

    const auto list = s.takeRefusals();
    REQUIRE(list.size() == 3);
    CHECK(list[0].tool == "Bash");
    CHECK(list[0].reason == "règle du projet");
    CHECK(list[0].excerpt == "git push origin main");
    CHECK(list[1].tool == "Write");
    CHECK(list[1].reason == "refus de l'utilisateur");
    CHECK(list[1].excerpt == "/tmp/a.txt");
    CHECK(list[2].tool == "WebFetch");
    CHECK(list[2].reason == "autorisation non accordée");
    CHECK(s.takeRefusals().empty());
}
