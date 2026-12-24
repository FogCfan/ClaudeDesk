#pragma once
// Trace des tâches terminées : une ligne JSON par tâche dans « <projet>/_taches.jsonl », pour ranger les résultats par
// tâche (artifactHistory) une fois que l'orchestration ne les garde plus. Ni consigne ni compte rendu complets.
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "claude/Artifacts.h"

namespace claude {

inline constexpr const char* kTaskHistoryFile = "_taches.jsonl";
inline constexpr int kTaskHistoryVersion = 1;
inline constexpr size_t kTaskHistoryMax = 1000;  // lignes gardées

struct TaskRecord {
    int id = 0;
    std::string title, agent;
    int64_t sentAt = 0, doneAt = 0;
    int cycle = 0;
    std::string state;  // « réussie », « échec », « interrompue »
    std::vector<std::string> files;
    std::string reportFile, commit;
};

// Titre court : première ligne utile de la consigne, sans marques Markdown.
std::string taskHistoryTitle(const std::string& task);

// Ajoute la tâche, ou remplace sa ligne (même id, agent et date d'envoi). Ne lève jamais ; faux si rien n'a pu être
// écrit. Fichier temporaire puis renommage : l'ancien contenu reste en cas d'échec.
bool recordTask(const std::filesystem::path& file, const TaskRecord& record);

// Les plus récentes d'abord ; lignes abîmées ou d'une version inconnue ignorées.
std::vector<ArtifactTask> readTaskHistory(const std::filesystem::path& file);

// Augmente à chaque écriture réussie (tous projets) : relire le fichier seulement quand il a changé.
uint64_t taskHistoryRevision();

}  // namespace claude
