#pragma once
// Lecture de l'historique de Claude Code (~/.claude/projects/<dossier encodé>/<session>.jsonl)
// pour importer des sessions passées (faites dans le terminal) dans l'espace de travail.
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "claude/Transcript.h"

namespace claude {

struct HistorySession {
    std::string sessionId;
    std::string file;
    std::string title;      // ai-title ou premier message
    std::string firstPrompt;
    std::string cwd;
    int64_t start = 0, end = 0;
    int userMessages = 0;
    int64_t sizeBytes = 0;
};

struct HistoryProject {
    std::string dirName;  // C--Dev-Platformer2D
    std::string cwd;      // C:\Dev\Platformer2D (lu dans les sessions)
    int sessions = 0;
    int64_t lastModified = 0;
};

// Texte écrit par l'utilisateur dans une ligne « user » d'une session ; vide pour les messages automatiques (résultats
// d'outils, notifications, autres sessions, résumé de contexte, commandes). Lit aussi les messages venus d'un projet de
// l'application Claude (« <wake> ») et ceux précédés d'un rappel de l'application.
std::string humanPrompt(const nlohmann::json& line);

// Nom de dossier utilisé par Claude Code pour un chemin (non alphanumérique -> '-').
std::string encodeProjectDir(const std::string& path);

HistorySession scanHistorySession(const std::filesystem::path& file);
std::vector<HistoryProject> listHistoryProjects();
std::vector<HistorySession> listHistorySessions(const std::string& projectDirName);
// Sessions correspondant à un dossier de travail (comparaison insensible à la casse).
std::vector<HistorySession> listHistorySessionsForCwd(const std::string& cwd);

// Copie une session sous un nouvel identifiant (renvoyé), avec l'état gardé des fichiers modifiés : les deux vivent
// ensuite chacune leur vie. Vide si la session est introuvable. `configDir` : ~/.claude par défaut (tests).
std::string duplicateSession(const std::string& id, const std::filesystem::path& configDir = {});

// Convertit une session en transcript ClaudeDesk.
std::vector<Entry> loadHistoryTranscript(const std::string& file);

}  // namespace claude
