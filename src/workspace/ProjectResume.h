#pragma once
// Reprise d'un projet mené dans l'application Claude : toutes ses discussions (onglet Code : ~/.claude/projects ;
// onglet Chat : archive de l'export officiel), sa mémoire, un historique rédigé par Claude, un export lisible et la
// demande faite au Designer pour l'équipe qui continue. Aucune interface ici (voir ui/ResumePanel.cpp).
// Rien n'est modifié ni supprimé à la source. Spec : docs/etudes-features/reprise-projet-claude.md.
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "claude/Transcript.h"

namespace resume {

namespace fs = std::filesystem;

inline constexpr const char* kArchiveFolder = "Historique";      // thème qui reçoit les discussions importées
inline constexpr const char* kHistoryFile = "HISTORIQUE.md";     // à la racine du projet ClaudeDesk

struct Progress {
    std::atomic<int> done{0}, total{0};
    std::atomic<bool> cancel{false};
};

// Une discussion trouvée. Onglet Code : relue dans `file` à l'import ; onglet Chat : déjà lue (`entries`).
struct Source {
    enum class Kind { Code, Chat } kind = Kind::Code;
    std::string id;       // identifiant de session, ou de conversation claude.ai (sert aussi d'identifiant à l'import)
    std::string title, firstPrompt, cwd, file;
    std::string project;  // Chat : projet claude.ai, si l'export le dit
    int64_t start = 0, end = 0;
    int messages = 0;     // écrits par l'utilisateur
    bool selected = true;
    std::vector<claude::Entry> entries;
};

// Titres donnés par l'application Claude (sessions de l'onglet Code) : identifiant de session → titre.
fs::path claudeAppDir();
std::map<std::string, std::string> appTitles(const fs::path& appDir);

// Discussions d'un ou plusieurs dossiers de ~/.claude/projects, de la plus ancienne à la plus récente.
// `skipped` : sessions sans aucun message de l'utilisateur.
std::vector<Source> scanSessions(const std::vector<std::string>& projectDirs, const std::map<std::string, std::string>& titles,
                                 Progress* progress = nullptr, int* skipped = nullptr);

// Export officiel de claude.ai (.zip, ou conversations.json seul).
struct ChatProject {
    std::string name, instructions;
    std::vector<std::pair<std::string, std::string>> docs;  // nom, contenu
};
struct ChatExport {
    std::vector<Source> conversations;  // non sélectionnées : l'export ne dit pas toujours leur projet
    std::vector<ChatProject> projects;
    int unreadable = 0;
};
// Archive .zip qui contient un conversations.json (lecture de la table seulement : assez rapide pour un dépôt de fichier).
bool isChatExport(const fs::path& zip);
bool readChatExport(const fs::path& file, ChatExport& out, std::string* error = nullptr);
void parseChatConversations(const nlohmann::json& j, ChatExport& out);
void parseChatProjects(const nlohmann::json& j, ChatExport& out);

// --- Import ------------------------------------------------------------------------------------------------------
struct Existing {  // discussion déjà présente dans le projet visé
    std::string file;  // UTF-8
    int64_t updated = 0;
};
struct ImportPlan {
    std::string archiveDir;                    // dossier « Historique » (UTF-8)
    std::vector<Source> sources;
    std::vector<ChatProject> knowledge;        // instructions et documents de projets claude.ai
    std::vector<std::string> memoryDirs;       // dossiers « memory » à copier (UTF-8)
    std::map<std::string, Existing> existing;  // identifiant → discussion
    nlohmann::json config;                     // réglages des conversations créées
    bool fullOutputs = false;                  // garder les sorties d'outils entières (quelques discussions, pas une archive)
};
struct ImportResult {
    int added = 0, updated = 0, unchanged = 0, documents = 0;
    std::vector<std::string> problems;         // une ligne par discussion illisible
};
ImportResult importAll(ImportPlan plan, Progress* progress = nullptr);

// --- Texte ---------------------------------------------------------------------------------------------------------
// Masque clés d'API, jetons, mots de passe (« mot de passe : … ») et clés privées.
std::string redactSecrets(const std::string& text);
// Échange lisible : messages des deux côtés, sans sorties d'outils, avec la liste des fichiers modifiés.
// Au-delà de `maxChars` (0 = tout), le milieu est retiré. Secrets masqués.
std::string readableTranscript(const std::vector<claude::Entry>& entries, size_t maxChars);
std::vector<claude::Entry> entriesOf(const nlohmann::json& conversation);

// --- Historique ----------------------------------------------------------------------------------------------------
inline constexpr size_t kTranscriptChars = 120000;  // par discussion
inline constexpr size_t kRecapChunkChars = 120000;  // récaps par appel ; au-delà : synthèses par période d'abord
struct Discussion {  // de la plus ancienne à la plus récente : la n° i est citée [D<i+1>]
    std::string title, recap, file;
    int64_t start = 0, end = 0;
};
std::string recapPrompt(const std::string& title, int64_t start, const std::string& transcript);
std::vector<std::string> recapChunks(const std::vector<Discussion>& ds, size_t maxChars = kRecapChunkChars);
std::string periodPrompt(const std::string& project, const std::string& chunk);
std::string historyPrompt(const std::string& project, const std::string& material, const std::string& memory);
// Document final : texte de Claude (secrets masqués) + index des discussions citées.
std::string historyDocument(const std::string& project, const std::string& body, const std::vector<Discussion>& ds);
// Section « ## <title> » d'un document (sans son titre) ; vide si absente.
std::string section(const std::string& markdown, const std::string& title);
// Extrait injecté dans toutes les conversations du projet : état actuel, reste à faire, façon de travailler.
std::string projectDigest(const std::string& history, const std::string& historyPath);
// Fichiers .md d'un dossier mis bout à bout (mémoire, agents existants), chacun coupé à `perFile`.
std::string joinMarkdown(const fs::path& dir, size_t perFile, size_t maxChars);
// Demande faite au Designer : l'équipe qui continue le projet.
std::string designerRequest(const std::string& project, const std::string& history, const std::string& existingAgents);

// --- Export lisible --------------------------------------------------------------------------------------------------
struct ExportItem {
    std::string file, title;
    int64_t start = 0;
};
// Crée « <parent>/<projet> - discussions » (suffixe si le nom est pris) : l'historique et un fichier par discussion.
bool exportReadable(const fs::path& parent, const std::string& project, const std::string& historyFile,
                    const std::vector<ExportItem>& items, fs::path& outDir, Progress* progress = nullptr,
                    std::string* error = nullptr);

}  // namespace resume
