#include <doctest/doctest.h>

#include <filesystem>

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
