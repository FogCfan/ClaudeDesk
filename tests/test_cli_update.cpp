#include <doctest/doctest.h>

#include <algorithm>

#include "claude/CliUpdate.h"
#include "claude/SessionConfig.h"

using namespace claude;

namespace {
struct CatalogReset {  // le catalogue est global : le remettre à vide après chaque test
    ~CatalogReset() { setCliCatalog({}); }
};
CliCatalog catalog(const std::string& version, const std::string& opus, const std::string& sonnet) {
    CliCatalog c;
    c.version = version;
    c.models = {{"default", opus, "Default (recommended)"}, {"opus", opus, ""}, {"sonnet", sonnet, ""},
                {"haiku", "claude-haiku-5-5", "Haiku 5.5"}, {"claude-opus-4-8", "claude-opus-4-8", "Opus 4.8"}};
    return c;
}
bool has(const std::vector<std::string>& v, const std::string& x) { return std::find(v.begin(), v.end(), x) != v.end(); }
const ModelFamily& family(const char* a) { return *findModelFamily(a); }
}  // namespace

TEST_CASE("versions : comparaison et extraction") {
    CHECK(compareVersions("2.1.351", "2.1.354") < 0);
    CHECK(compareVersions("2.1.99", "2.1.100") < 0);
    CHECK(compareVersions("2.2", "2.1.354") > 0);
    CHECK(compareVersions("5.6", "5.6.0") == 0);
    CHECK(findVersion("2.1.351 (Claude Code)") == "2.1.351");
    CHECK(findVersion("aucune 1.2 version") == "");
    CHECK(versionFromModelId("claude-opus-5-6") == "5.6");
    CHECK(versionFromModelId("claude-haiku-4-5-20251001") == "4.5");
    CHECK(versionFromModelId("claude-sonnet-5") == "5");
    CHECK(versionFromModelId("eu.anthropic.claude-opus-5-5") == "");
}

TEST_CASE("CLI trop ancienne : Opus et Sonnet 5.6 demandés par leur identifiant complet") {
    CatalogReset reset;
    CHECK(cliModelArg("opus") == "opus");  // CLI jamais interrogée : l'alias
    setCliCatalog(catalog("2.1.351", "claude-opus-5-5", "claude-sonnet-5-5"));
    CHECK(cliModelArg("opus") == "claude-opus-5-6");
    CHECK(cliModelArg("sonnet") == "claude-sonnet-5-6");
    CHECK(cliModelArg("haiku") == "haiku");
    CHECK(cliModelArg("claude-opus-5-5") == "claude-opus-5-5");  // version figée : respectée
    CHECK(cliModelArg("") == "");
    CHECK(familyLabel(family("opus")) == "Opus 5.6");
    SessionConfig c;
    c.model = "opus";
    c.fallbackModel = "sonnet";
    auto a = c.toArgs("", "", false);
    CHECK(has(a, "claude-opus-5-6"));
    CHECK(has(a, "claude-sonnet-5-6"));
    // Les deux générations restent choisissables
    std::vector<std::string> ids;
    for (auto& [id, name] : pinnedModelChoices()) ids.push_back(id);
    for (const char* id : {"claude-opus-5-6", "claude-sonnet-5-6", "claude-opus-5-5", "claude-sonnet-5-5", "claude-opus-4-8"})
        CHECK(std::count(ids.begin(), ids.end(), std::string(id)) == 1);
}

TEST_CASE("CLI à jour ou plus récente que ClaudeDesk : l'alias, et les versions qu'elle annonce") {
    CatalogReset reset;
    setCliCatalog(catalog("2.1.354", "claude-opus-5-6", "claude-sonnet-5-6"));
    CHECK(cliModelArg("opus") == "opus");
    CHECK(familyLabel(family("opus")) == "Opus 5.6");
    // Un futur modèle apparaît sans recompiler ClaudeDesk
    setCliCatalog(catalog("2.2.10", "claude-opus-6", "claude-sonnet-5-6"));
    CHECK(familyLabel(family("opus")) == "Opus 6");
    CHECK(familyFullId(family("opus")) == "claude-opus-6");
    CHECK(modelDisplayName("opus") == "Opus 6");
}

TEST_CASE("version de modèle imposée par l'utilisateur ou l'organisation : pas remplacée") {
    CatalogReset reset;
    CliCatalog c = catalog("2.1.351", "claude-opus-5-5", "claude-sonnet-5-5");
    c.pinned = {"opus"};
    CliCatalog copy;
    copy.fromJson(c.toJson());
    setCliCatalog(copy);
    CHECK(cliModelArg("opus") == "opus");
    CHECK(familyLabel(family("opus")) == "Opus 5.5");
    CHECK(cliModelArg("sonnet") == "claude-sonnet-5-6");

    CliUpdateRules r = parseCliUpdateRules(
        R"({"autoUpdatesChannel":"stable","env":{"DISABLE_AUTOUPDATER":"0","DISABLE_UPDATES":"1","ANTHROPIC_DEFAULT_OPUS_MODEL":"claude-opus-5-5"}})");
    CHECK(r.channel == "stable");
    CHECK_FALSE(r.noAuto);
    CHECK(r.noUpdates);
    CHECK(has(r.pinnedFamilies, "opus"));
    CHECK(parseCliUpdateRules("pas du json").channel == "latest");
}

TEST_CASE("commande de mise à jour selon l'installation") {
    const std::string winget = "C:\\Users\\x\\AppData\\Local\\Microsoft\\WinGet\\Packages\\Anthropic.ClaudeCode_y\\claude.exe";
    CHECK(detectCliInstall(winget) == CliInstall::Winget);
    CHECK(detectCliInstall("C:\\Users\\x\\.local\\bin\\claude.exe") == CliInstall::Native);
    CHECK(detectCliInstall("C:\\npm\\node_modules\\@anthropic-ai\\claude-code\\bin\\claude.exe") == CliInstall::Npm);
    CHECK(detectCliInstall("/opt/homebrew/Caskroom/claude-code@latest/2.1.354/claude") == CliInstall::Homebrew);
    CHECK(cliUpdateCommand(CliInstall::Winget, winget).display == "winget upgrade Anthropic.ClaudeCode");
    CHECK(has(cliUpdateCommand(CliInstall::Winget, winget).args, "Anthropic.ClaudeCode"));
    CHECK(cliUpdateCommand(CliInstall::Native, "claude.exe").args == std::vector<std::string>{"update"});
    CHECK(has(cliUpdateCommand(CliInstall::Homebrew, "/opt/homebrew/Caskroom/claude-code@latest/1/claude").args,
              "claude-code@latest"));

    // Extrait réel de `winget show` (français) : la description et les liens contiennent aussi des « : »
    CHECK(parseWingetVersion("Trouvé Claude Code [Anthropic.ClaudeCode]\r\nVersion : 2.1.351\r\nPublisher : Anthropic PBC\r\n"
                             "Licence : Proprietary\r\n") == "2.1.351");
    CHECK(parseWingetVersion("Versión: 2.1.354\n") == "2.1.354");
    CHECK(parseWingetVersion("Aucun package trouvé.\n") == "");
    CHECK(lastMeaningfulLine("  -\r  \\\r  ██████ 12 MB\r\nLe fichier est utilisé.\r\n\r\n") == "Le fichier est utilisé.");
}

TEST_CASE("mise à jour disponible, ou publiée mais pas encore proposée") {
    CHECK(CliVersions{"2.1.351", "2.1.354", "2.1.354"}.updateAvailable());
    CliVersions late{"2.1.351", "2.1.354", "2.1.351"};  // WinGet en retard (vu le 22/12/2026)
    CHECK_FALSE(late.updateAvailable());
    CHECK(late.waiting());
    CliVersions ok{"2.1.354", "2.1.354", "2.1.354"};
    CHECK_FALSE(ok.updateAvailable());
    CHECK_FALSE(ok.waiting());
    CHECK_FALSE(CliVersions{"2.1.351", "", ""}.waiting());
}
