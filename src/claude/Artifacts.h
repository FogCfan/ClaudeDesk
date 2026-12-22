#pragma once
// Résultats (« artefacts ») produits dans une conversation : images, animations, pages, documents, tableaux…
// Sans interface : reconnaît les fichiers utiles dans les appels d'outils et les réponses, pour que l'application en
// montre l'aperçu dans le fil (src/ui/ArtifactsView.cpp).
//
// Un fichier est retenu s'il a été écrit par Write/Edit, ou s'il est cité (commande, sortie, réponse) ET modifié
// pendant le tour : un fichier seulement lu ou mentionné n'est pas un résultat. À la fin d'un tour suivi en direct, la
// liste est figée dans Entry::artifacts : elle ne dépend plus des dates des fichiers.
#include <cstdint>
#include <string>
#include <vector>

#include "claude/Transcript.h"

namespace claude {

enum class ArtifactKind {
    Image,      // PNG, JPEG, BMP, WebP…
    Animation,  // GIF
    Vector,     // SVG
    Html,
    Pdf,
    Video,
    Audio,
    Markdown,
    Text,
    Table,      // CSV, TSV
    Sheet,      // Excel
    Document,   // Word
    Slides,     // PowerPoint
    Notebook,   // Jupyter
    Other,      // pas un résultat à montrer (code source, configuration…)
};

ArtifactKind artifactKind(const std::string& fileName);
const char* artifactKindLabel(ArtifactKind k);  // « Image », « Page web »…
// L'aperçu de ce type est une image (faux : texte ou tableau).
bool artifactHasPicture(ArtifactKind k);

struct Artifact {
    std::string path;  // absolu, UTF-8
    ArtifactKind kind = ArtifactKind::Other;
    int64_t mtime = 0;
    uint64_t size = 0;
    bool capture = false;  // image rendue par un outil (capture d'écran, MCP…), pas un fichier du projet
};

struct ArtifactContext {
    std::string cwd;                      // dossier de travail : base des chemins relatifs
    std::vector<std::string> extraDirs;   // autres bases (worktrees des agents)
    // Discussion de l'orchestrateur : les messages reçus sont les comptes rendus des agents, leurs fichiers comptent.
    bool reports = false;
};

// Chemins plausibles vers des résultats cités dans un texte (non vérifiés, dans l'ordre, sans doublon).
std::vector<std::string> extractArtifactPaths(const std::string& text);

// Résultats du tour [first, last] (indices inclus, `first` = message de l'utilisateur ou début de la conversation).
std::vector<Artifact> collectArtifacts(const std::vector<Entry>& entries, int first, int last, const ArtifactContext& ctx);
// Résultats de toute la conversation, les plus récents d'abord, sans doublon.
std::vector<Artifact> collectAllArtifacts(const std::vector<Entry>& entries, const ArtifactContext& ctx);
// Même chose à partir d'un fichier « *.conv.json » (conversation fermée).
std::vector<Artifact> artifactsOfFile(const std::string& convFile, bool reports);
// Fin de tour en direct : fige la liste du dernier tour sur sa dernière entrée. Vrai si quelque chose a été noté.
bool freezeTurnArtifacts(std::vector<Entry>& entries, const ArtifactContext& ctx);

// Enregistre une image (base64) sous <dir>/<empreinte>.<ext> et rend son chemin ; "" si type inconnu ou échec.
std::string saveMediaImage(const std::string& dir, const std::string& mediaType, const std::string& base64);

// Date de modification (secondes Unix) et taille ; faux si ce n'est pas un fichier.
bool fileStamp(const std::string& path, int64_t& mtime, uint64_t& size);

}  // namespace claude
