#include <doctest/doctest.h>

#include <filesystem>

#include <nlohmann/json.hpp>

#include "app/OrchResults.h"
#include "util/Paths.h"

namespace fs = std::filesystem;

TEST_CASE("résultats : les choix de l'utilisateur sont retrouvés après relecture") {
    const fs::path dir = fs::temp_directory_path() / "desk-choix-resultats";
    fs::remove_all(dir);
    fs::create_directories(dir);
    const fs::path file = dir / app::kResultChoicesFile;
    CHECK(app::loadResultChoices(file).kept.empty());
    claude::ArtifactChoices c;
    claude::setArtifactChoice(c, "docs/note.md", claude::ArtifactChoice::Kept);
    claude::setArtifactChoice(c, "docs/rapport.pdf", claude::ArtifactChoice::Hidden);
    REQUIRE(app::saveResultChoices(file, c));
    const claude::ArtifactChoices back = app::loadResultChoices(file);
    CHECK(back.kept == std::vector<std::string>{"docs/note.md"});
    CHECK(back.hidden == std::vector<std::string>{"docs/rapport.pdf"});
    util::writeFileAtomic(file, "{abîmé");
    CHECK(app::loadResultChoices(file).hidden.empty());
    fs::remove_all(dir);
}

TEST_CASE("résultats : conversation fermée, fichiers et réponses adressées à l'utilisateur") {
    const fs::path dir = fs::temp_directory_path() / "desk-conv-resultats";
    fs::remove_all(dir);
    fs::create_directories(dir);
    util::writeFileAtomic(dir / "note.md", "# Note\n");
    auto entry = [](claude::EntryKind kind, const std::string& text) {
        claude::Entry e;
        e.kind = kind, e.text = text;
        return claude::entryToJson(e);
    };
    const nlohmann::json j = {{"cwd", util::pathToUtf8(dir)},
                              {"entries",
                               {entry(claude::EntryKind::User, "Compte rendu : note.md"), entry(claude::EntryKind::Assistant, "Je lis."),
                                entry(claude::EntryKind::Assistant, "@@TERMINE\nVoir note.md\n@@FIN")}}};
    util::writeFileAtomic(dir / "c.conv.json", j.dump());
    const std::string file = util::pathToUtf8(dir / "c.conv.json");
    const app::ConversationResults brain = app::readConversationResults(file, true, {});
    CHECK(brain.files.size() == 1);
    CHECK(brain.replies.size() == 1);
    CHECK(app::readConversationResults(file, false, {}).replies.empty());
    fs::remove_all(dir);
}
