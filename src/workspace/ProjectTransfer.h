#pragma once
// Transfert d'un projet ClaudeDesk d'une machine à l'autre (Fichier › Exporter / Importer un projet).
//
// L'export produit une archive .zip ordinaire :
//   claudedesk-projet.json     manifeste : format, chemins d'origine, options, compteurs, liste des oubliés
//   projet/…                   le dossier du projet dans « Projets » (thèmes, conversations, _orchestrateur.json…)
//   travail/…                  fichiers du dossier de travail (chemins relatifs à ce dossier) : ceux que les agents
//                              ont modifiés (outils Edit/Write des conversations) + les changements non commités du
//                              dépôt + .claudedesk/ ; ou tout le dossier ; ou rien
//   agents/<agent>/…           fichiers modifiés dans les worktrees des agents (<dossier>.agents/<agent>)
//   claude/<dossier encodé>/…  sessions Claude Code (<id>.jsonl) et mémoire du dossier : sans elles, les
//                              conversations ne pourraient pas être reprises (--resume) sur l'autre machine
//   git/depot.bundle           historique git complet (option)
//
// Fichiers trop gros pour l'archive (au-delà du seuil, ou les plus gros quand l'archive dépasserait ~3,5 Gio) : ils
// peuvent partir par git. ClaudeDesk crée le dépôt s'il n'existe pas (git init) et, sans distant, un dépôt GitHub
// privé (gh) ou une adresse donnée ; les fichiers sont commités par Git LFS sur une branche à part
// (claudedesk/transfert) avec un index TEMPORAIRE — ni les branches de l'utilisateur, ni son index, ni son dossier ne
// changent — puis poussés. Le manifeste note l'adresse, la branche et le commit ; l'import clone cette branche dans un
// dossier temporaire et place les fichiers (mêmes règles : identique ignoré, différent mis à la corbeille d'abord).
//
// L'import réécrit les chemins (dossier de travail, dossier du projet, dossier personnel) dans les JSON du projet et
// les sessions Claude Code, range les sessions sous le dossier encodé du NOUVEAU dossier de travail, met une
// orchestration en cours en pause, et ne détruit rien : tout fichier remplacé part dans .corbeille de « Projets ».
// Moteur sans interface (testé dans tests/test_transfer.cpp) ; fenêtre : src/ui/TransferPanel.cpp.
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

namespace claude {
class CommandRunner;
}

namespace transfer {

namespace fs = std::filesystem;

inline constexpr const char* kManifestName = "claudedesk-projet.json";
inline constexpr const char* kFormat = "claudedesk-projet";
inline constexpr int kFormatVersion = 1;
inline constexpr const char* kTransferBranch = "claudedesk/transfert";
inline constexpr uint64_t kDefaultLargeThreshold = 512ull * 1024 * 1024;
inline constexpr uint64_t kArchiveLimit = 3584ull * 1024 * 1024;  // marge sous les 4 Gio d'un .zip sans ZIP64

// Avancement partagé entre le thread de travail et l'interface.
struct Progress {
    std::atomic<uint64_t> done{0}, total{0};
    std::atomic<bool> cancel{false};
    void setStep(const std::string& s) {
        std::lock_guard lock(m_);
        step_ = s;
    }
    std::string step() const {
        std::lock_guard lock(m_);
        return step_;
    }

private:
    mutable std::mutex m_;
    std::string step_;
};

// Réécriture de préfixes de chemins (séparateurs « / » et « \ » confondus, casse ignorée). Un préfixe ne s'applique
// qu'à un chemin entier : « C:/Dev/X » couvre « C:/Dev/X/a » et « C:/Dev/X.agents/b », pas « C:/Dev/Xylo ».
// Le reste du chemin prend le séparateur de la destination.
class PathMap {
public:
    void add(const std::string& from, const std::string& to);
    bool apply(const std::string& in, std::string& out) const;
    std::string map(const std::string& in) const;
    bool empty() const { return rules_.empty(); }

private:
    std::vector<std::pair<std::string, std::string>> rules_;  // (source normalisée « / », destination), plus long d'abord
};

// Remplace, dans un JSON, les chaînes qui sont des chemins couverts par `paths` et celles qui sont exactement un
// identifiant de `ids`. Les transcripts (clé "entries") ne sont pas touchés — c'est de
// l'historique — sauf les listes "artifacts" et "media", dont les aperçus ont besoin.
void remapJson(nlohmann::json& j, const PathMap& paths, const std::vector<std::pair<std::string, std::string>>* ids);
// Réécrit les champs "cwd" d'une session Claude Code (.jsonl) ; le reste est laissé tel quel.
std::string remapSessionCwd(const std::string& jsonl, const PathMap& paths);

// --- Export -------------------------------------------------------------------------------------------------------

enum class WorkFiles { None, Modified, All };
const char* workFilesId(WorkFiles w);
WorkFiles workFilesFromId(const std::string& id);

// Où envoyer les gros fichiers quand le dépôt n'a pas encore de distant « origin ».
enum class LargeRemote { GitHub, Url };

struct ExportOptions {
    WorkFiles work = WorkFiles::Modified;
    bool claudeHistory = true;  // sessions Claude Code + mémoire du dossier
    bool gitBundle = false;     // historique git complet (git bundle --all)
    fs::path claudeProjectsDir; // vide = ~/.claude/projects (les tests en donnent un autre)
    // Gros fichiers de travail : au-delà de `largeThreshold`, ou les plus gros tant que l'archive dépasse
    // `archiveLimit`. `largeViaGit` : envoyés par git (sinon laissés de côté et signalés).
    uint64_t largeThreshold = kDefaultLargeThreshold;
    uint64_t archiveLimit = kArchiveLimit;
    bool largeViaGit = false;
    LargeRemote remote = LargeRemote::GitHub;
    std::string githubName;  // dépôt GitHub privé à créer (vide = nom du projet)
    std::string remoteUrl;   // LargeRemote::Url
};

// Outils présents sur la machine (relevés par planExport quand il y a de gros fichiers).
struct GitTools {
    bool checked = false, git = false, lfs = false, gh = false;
    std::string ghAccount;  // compte GitHub connecté (vide : gh absent ou non connecté)
};
std::string githubRepoName(const std::string& projectName);  // « Mon jeu (v2) » → « Mon-jeu-v2 »

struct PlannedFile {
    std::string name;  // chemin dans l'archive (« / »)
    fs::path source;
    uint64_t size = 0;
};

struct ExportPlan {
    std::string projectName;
    fs::path projectDir;
    std::string cwd;  // dossier de travail (UTF-8), vide si aucun
    bool cwdExists = false, gitRepo = false;
    int conversations = 0, sessionsFound = 0, sessionsMissing = 0;
    std::vector<PlannedFile> files;
    int projectCount = 0, workCount = 0, agentCount = 0, claudeCount = 0;
    uint64_t projectBytes = 0, workBytes = 0, agentBytes = 0, claudeBytes = 0;
    std::vector<std::string> outside;  // modifiés par les agents hors du dossier de travail : non exportés
    std::vector<std::string> missing;  // modifiés puis supprimés ou déplacés
    std::vector<std::string> skipped;  // trop gros et hors du dossier de travail : ni archive, ni git
    std::vector<PlannedFile> large;    // fichiers de travail trop gros pour l'archive (« travail/… ») : par git
    uint64_t largeBytes = 0;
    GitTools tools;
    nlohmann::json claudeDirs = nlohmann::json::array();  // [{dir, cwd}] : dossier encodé → dossier de travail
    std::string originUrl, branch;                         // dépôt git du dossier de travail
    std::string error;
    uint64_t totalBytes() const { return projectBytes + workBytes + agentBytes + claudeBytes; }
};

// Inventaire (lent : lit toutes les conversations ; à lancer hors du thread de l'interface). `git` peut être nul
// (pas de dépôt consulté).
ExportPlan planExport(const fs::path& projectDir, const std::string& cwd, const ExportOptions& opt,
                      claude::CommandRunner* git, Progress* progress = nullptr);
// Écrit l'archive (d'abord « <zip>.part », renommé à la fin).
bool writeExport(const ExportPlan& plan, const ExportOptions& opt, const fs::path& zip, claude::CommandRunner* git,
                 Progress* progress, std::string* error);

// --- Import -------------------------------------------------------------------------------------------------------

struct Manifest {
    nlohmann::json raw;
    std::string project, created, sourceOs, sourceCwd, sourceProjectDir, sourceHome, work, originUrl, branch;
    bool hasBundle = false, hasClaude = false;
    // Gros fichiers envoyés par git (vide : aucun)
    std::string largeRemote, largeBranch, largeCommit;
    int largeCount = 0;
    uint64_t largeBytes = 0;
    int conversations = 0, projectFiles = 0, workFiles = 0, agentFiles = 0, claudeFiles = 0;
    uint64_t bytes = 0;
};
bool readManifest(const fs::path& zip, Manifest& m, std::string* error);

struct ImportOptions {
    std::string cwd;            // dossier de travail sur cette machine (vide : les fichiers de travail sont ignorés)
    bool claudeHistory = true;
    bool gitBundle = true;      // dossier absent ou vide : clone ; dépôt existant : branches sous import/…
    bool newIds = false;        // nouveaux identifiants de conversations (copie à côté de l'original)
    bool largeFromGit = true;   // récupérer les gros fichiers depuis le dépôt git noté dans le manifeste
    std::set<std::string> existingIds;  // identifiants déjà présents dans « Projets » : collision → newIds
    fs::path claudeProjectsDir; // vide = ~/.claude/projects
    fs::path backupDir;         // où ranger les fichiers remplacés (vide = pas de sauvegarde possible → erreur)
};

struct ImportResult {
    int conversations = 0, projectFiles = 0;
    int created = 0, replaced = 0, identical = 0, kept = 0;  // fichiers de travail, d'agents et de Claude Code
    int sessions = 0;
    int largeFiles = 0;         // gros fichiers récupérés depuis git
    bool cloned = false, idsRenewed = false;
    std::vector<std::string> notes;
};

// Extrait le projet dans `stagingDir` (qui ne doit pas exister) en réécrivant les chemins comme s'il était déjà à
// `finalProjectDir` : l'appelant le renomme ensuite (et met l'ancien projet à la corbeille s'il le remplace).
bool importProject(const fs::path& zip, const fs::path& stagingDir, const fs::path& finalProjectDir,
                   const ImportOptions& opt, claude::CommandRunner* git, Progress* progress, ImportResult& result,
                   std::string* error);

// Dossier de travail proposé à l'import : le même chemin si son dossier parent existe ici, sinon
// <Documents>/Projets/<nom du dossier d'origine>.
std::string suggestCwd(const Manifest& m, const fs::path& documentsDir);

}  // namespace transfer
