#pragma once
// Données de l'onglet « Résultats » de la page Orchestrateur, sans interface : lecture d'une conversation fermée et
// choix de l'utilisateur. Le tri et l'historique sont dans claude/Artifacts.
#include <filesystem>
#include <string>
#include <vector>

#include "claude/Artifacts.h"

namespace app {

inline constexpr const char* kResultChoicesFile = "_choix-resultats.json";

struct ConversationResults {
    std::vector<claude::Artifact> files;
    std::vector<std::string> replies;  // réponses portant un bloc adressé à l'utilisateur
};

// Ajoute les réponses qui contiennent @@HUMAIN ou @@TERMINE (le tri y lit les fichiers cités).
void addUserReplies(const std::vector<claude::Entry>& entries, std::vector<std::string>& replies);

// Conversation « *.conv.json ». `reports` : discussion d'orchestration (les replies ne sont lues que là).
ConversationResults readConversationResults(const std::string& convFile, bool reports, const std::vector<std::string>& extraDirs);

claude::ArtifactChoices loadResultChoices(const std::filesystem::path& file);  // absent ou abîmé : vide
bool saveResultChoices(const std::filesystem::path& file, const claude::ArtifactChoices& choices);

}  // namespace app
