#pragma once
// Mise à jour de Claude Code : version installée, dernière version publiée, commande adaptée à l'installation, et
// lecture des modèles que la CLI installée connaît. Spec : docs/etudes-features/mise-a-jour-claude-code.md.
//
// Vérifié (22/12/2026, CLI 2.1.351) : sur une installation WinGet, `claude update` n'installe rien, il affiche seulement
// la commande `winget upgrade` ; et WinGet publie les versions en retard (2.1.351 quand 2.1.354 est sortie).
#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "claude/Models.h"
#include "claude/Process.h"

namespace claude {

enum class CliInstall { Native, Npm, Winget, Homebrew };
// D'après le chemin de l'exécutable (liens symboliques à résoudre avant : cf. CliUpdater).
CliInstall detectCliInstall(const std::string& exePath);
const char* cliInstallName(CliInstall k);

struct CliCommand {
    std::string exe;
    std::vector<std::string> args;
    std::string display;  // à recopier dans un terminal
};
CliCommand cliUpdateCommand(CliInstall k, const std::string& exePath);

// Premier numéro « 2.1.354 » d'un texte ; "" si absent.
std::string findVersion(const std::string& text);
// Version proposée par `winget show`, quelle que soit la langue : première ligne « <libellé> : 2.1.351 ».
std::string parseWingetVersion(const std::string& output);
// Dernière ligne parlante de la sortie d'une commande (barres de progression ignorées).
std::string lastMeaningfulLine(const std::string& output);

// Réglages de Claude Code qui concernent les mises à jour (environnement et ~/.claude/settings.json).
struct CliUpdateRules {
    std::string channel = "latest";  // autoUpdatesChannel : « latest » ou « stable »
    bool noAuto = false;             // DISABLE_AUTOUPDATER : jamais sans demande
    bool noUpdates = false;          // DISABLE_UPDATES : jamais du tout
    std::vector<std::string> pinnedFamilies;  // cf. CliCatalog::pinned
};
CliUpdateRules parseCliUpdateRules(const std::string& settingsJson);  // + variables d'environnement
CliUpdateRules readCliUpdateRules();

struct CliVersions {
    std::string installed;
    std::string latest;   // dernière version publiée par Anthropic ; "" = pas (encore) lue
    std::string offered;  // version que l'installateur de cette machine peut fournir
    bool updateAvailable() const;  // installable maintenant
    bool waiting() const;          // publiée, mais pas encore proposée par l'installateur (WinGet)
};

// Moteur sans interface : une opération à la fois, suivie par update() depuis le thread UI.
class CliUpdater {
public:
    enum class Step { Idle, Checking, Updating };
    enum class Event { None, Checked, Updated, UpdateFailed };

    ~CliUpdater();

    // Lit la version installée et ses modèles ; `online` : cherche aussi la dernière version publiée.
    bool check(const std::string& exe, bool online);
    bool install(const std::string& exe);  // lance la commande de mise à jour, puis relit la version
    Event update();
    // Fermeture de ClaudeDesk : une installation en cours continue seule (l'arrêter pourrait laisser Claude Code cassé).
    void detach();

    Step step() const { return step_; }
    const CliVersions& versions() const { return versions_; }
    const std::string& previous() const { return previous_; }  // version d'avant la mise à jour
    const std::string& error() const { return error_; }
    CliInstall installKind() const { return kind_; }
    const CliUpdateRules& rules() const { return rules_; }
    CliCommand command() const { return cliUpdateCommand(kind_, exe_); }
    bool catalogChanged = false;  // le catalogue des modèles vient d'être relu (à enregistrer)

    CliVersions& testVersions() { return versions_; }  // captures de test (--panel maj:…)
    void testError(std::string e) { error_ = std::move(e); }

private:
    struct Task {  // une commande et sa sortie
        std::unique_ptr<Process> process;
        std::string out;
        std::chrono::steady_clock::time_point started;
        bool active() const { return process != nullptr; }
        bool start(const std::string& exe, const std::vector<std::string>& args);
        bool poll(int timeoutSec);  // true une fois finie
    };
    struct Fetch {
        std::mutex m;
        bool done = false;
        std::string version;
        std::atomic<bool> cancel{false};
    };
    void begin(const std::string& exe);
    void startProbe();
    void finishProbe();

    Step step_ = Step::Idle;
    std::string exe_, error_, previous_;
    CliInstall kind_ = CliInstall::Native;
    CliUpdateRules rules_;
    CliVersions versions_;
    Task version_, winget_, probe_, install_;
    std::shared_ptr<Fetch> fetch_;
    bool afterInstall_ = false;
};

}  // namespace claude
