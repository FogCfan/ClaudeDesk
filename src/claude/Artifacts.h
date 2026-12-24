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
    std::string agent;     // qui l'a produit, si l'appelant le sait (historique) ; la détection le laisse vide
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

// --- Tri et historique des résultats --------------------------------------------------------------------------------
// Fonctions sans accès au disque : tout est reçu en paramètre.

// Choix de l'utilisateur : chemins relatifs au projet (« / »), absolus pour un fichier hors du projet.
struct ArtifactChoices {
    std::vector<std::string> kept, hidden;  // « gardé », « masqué »
};
enum class ArtifactChoice { None, Kept, Hidden };
void setArtifactChoice(ArtifactChoices& c, const std::string& key, ArtifactChoice choice);
nlohmann::json artifactChoicesToJson(const ArtifactChoices& c);
ArtifactChoices artifactChoicesFromJson(const nlohmann::json& j);  // contenu inattendu : listes vides

struct ArtifactSortInput {
    std::string project;              // dépôt principal (dossier de travail du projet), absolu
    std::vector<std::string> copies;  // copies de travail hors de « <projet>.agents/<agent> », s'il y en a
    ArtifactChoices choices;
    std::vector<std::string> replies;  // réponses adressées à l'utilisateur : blocs @@HUMAIN et @@TERMINE lus dedans
};

// Chemin relatif au dépôt, le même pour toutes les copies d'un fichier ; inchangé (« / ») hors du projet.
std::string artifactKey(const std::string& path, const std::string& project, const std::vector<std::string>& copies = {});

struct SortedArtifact {
    Artifact file;       // exemplaire gardé : celui du dépôt principal, sinon le plus récent
    std::string key;     // artifactKey : à enregistrer dans les choix
    bool toSee = false;  // « À voir » ; sinon « Fichiers de travail »
    std::string reason;  // raison courte, affichable
    int64_t madeAt = 0;  // date de la plus ancienne copie (une fusion redate le fichier)
};

// Un élément par fichier, les plus récents d'abord.
std::vector<SortedArtifact> sortArtifacts(const std::vector<Artifact>& files, const ArtifactSortInput& in);

// Ce que l'historique sait d'une tâche (voir OrchTask : task, agent, sentAt, doneAt, cycle, files[].path).
struct ArtifactTask {
    std::string title, agent;
    int64_t sentAt = 0, doneAt = 0;  // doneAt = 0 : pas finie
    int cycle = 0;                   // étape
    std::vector<std::string> files;  // fichiers modifiés (relatifs au dépôt ou absolus)
};

struct ArtifactHistoryGroup {
    bool task = false;         // faux : regroupement par jour
    std::string title, agent;  // jour : « 24/12/2026 », sans agent
    int64_t time = 0;          // fin de la tâche ; sinon date du fichier le plus récent
    int cycle = 0;
    std::vector<SortedArtifact> toSee, work;  // fichiers de travail : afficher leur nombre (work.size())
};

// Groupes du plus récent au plus ancien. Un fichier va à la tâche qui l'a modifié, sinon à celle de son agent pendant
// laquelle il a été écrit (la plus récente s'il y en a plusieurs), sinon à son jour.
std::vector<ArtifactHistoryGroup> artifactHistory(const std::vector<SortedArtifact>& files,
                                                  const std::vector<ArtifactTask>& tasks, const ArtifactSortInput& in);

}  // namespace claude
