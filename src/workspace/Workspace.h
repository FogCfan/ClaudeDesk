#pragma once
// Espace de travail « cowork » : une arborescence de vrais dossiers sur le disque.
//
//   <racine>/
//     <Projet>/                 _dossier.json (kind=project, cwd, notes, récap)
//       <Thème>/                _dossier.json (kind=folder, notes, récap)
//         <Sous-thème>/ …
//         Titre [ab12cd34].conv.json   une conversation (transcript + récap + stats)
//       Titre [..].conv.json    conversations sur le projet en général
//     .corbeille/               éléments supprimés (récupérables à la main)
//
// Chaque niveau peut contenir des conversations : l'échange sur un sujet précis
// vit dans son thème, l'échange sur le projet entier à la racine du projet.
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace ws {

namespace fs = std::filesystem;

struct ConversationMeta {
    std::string id;
    std::string title;
    fs::path file;
    std::string claudeSessionId;
    std::string recap;
    int64_t recapTime = 0;
    int64_t created = 0, updated = 0;
    int messages = 0;
    double costUsd = 0;
    std::string model;
    bool pinned = false;
    std::string status;  // "", "en cours", "terminé", "bloqué"
    // Conversation dont celle-ci est la suite (id) : quand le contexte devient trop long, la conversation est résumée
    // et poursuivie dans une conversation neuve (rotation de l'orchestrateur, « Repartir du récap »). Vide sinon.
    std::string continues;
};

// Une discussion = une suite de sessions (conversations reliées par `continues`), de la plus ancienne à la plus
// récente. Une conversation isolée forme une suite d'une seule session.
struct ConversationChain {
    std::vector<ConversationMeta*> sessions;
    ConversationMeta* latest() const { return sessions.back(); }
    int size() const { return (int)sessions.size(); }
    int indexOf(const std::string& id) const;  // rang (0 = la plus ancienne), -1 si absente
};

struct Folder {
    std::string name;
    fs::path path;
    bool isProject = false;
    std::string cwd;     // dossier de travail de Claude (projets ; hérité par les sous-dossiers)
    std::string notes;   // notes libres, injectées dans le contexte
    std::string recap;   // synthèse générée des conversations du dossier
    int64_t recapTime = 0;
    std::string icon;    // petite étiquette affichée (« code », « infra »…), optionnel
    // Projets : type de projet (claude/ProjectKind : software, concept, data, document, hybrid ; vide = non précisé,
    // traité comme un logiciel pour les projets d'avant les types).
    std::string projectKind;
    // Projet confidentiel : ses conversations ne partent jamais vers un compte d'IA qui peut se servir des données
    // (offres gratuites qui entraînent leurs modèles) ni vers un compte non approuvé — seulement Claude, les comptes
    // locaux et ceux marqués « de confiance » (src/providers/Router).
    bool confidential = false;
    // Archive (discussions reprises de l'application Claude) : jamais traitée comme un agent par l'orchestrateur.
    bool archive = false;
    Folder* parent = nullptr;
    std::vector<std::unique_ptr<Folder>> children;
    std::vector<ConversationMeta> conversations;
    // Autres fichiers déposés dans le dossier (documents de référence : cahier des charges, schémas, images…).
    // Leur chemin est donné à Claude dans le contexte des conversations du dossier. Les fichiers internes
    // (« _dossier.json », « .… ») n'y figurent pas.
    std::vector<fs::path> files;

    std::string displayPath() const;  // « Projet › Code › Rendu »
    std::vector<Folder*> agents() const;  // projet : ses thèmes confiés à des agents (sous-dossiers, sauf archives)
    const Folder* project() const;
    Folder* project();
    std::string effectiveCwd() const;
    int totalConversations() const;
    int64_t lastActivity() const;
};

class Workspace {
public:
    bool open(const fs::path& root);  // crée la racine si besoin puis scanne
    void rescan();
    const fs::path& root() const { return root_; }
    std::vector<std::unique_ptr<Folder>>& projects() { return projects_; }

    Folder* createProject(const std::string& name, const std::string& cwd, std::string* error = nullptr);
    Folder* createFolder(Folder* parent, const std::string& name, std::string* error = nullptr);
    bool renameFolder(Folder* f, const std::string& newName, std::string* error = nullptr);
    bool removeFolder(Folder* f);  // déplacé dans .corbeille
    bool saveFolderMeta(Folder* f);
    // Copie des fichiers dans le dossier (documents de référence) ; renvoie le nombre copié. Un fichier du même nom
    // n'est pas écrasé : la copie reçoit un suffixe « (2) ».
    int addFiles(Folder* f, const std::vector<fs::path>& sources, std::string* error = nullptr);
    bool removeFile(Folder* f, const fs::path& file);  // déplacé dans .corbeille
    static bool isInternalFile(const fs::path& p);    // _dossier.json, conversations, fichiers cachés…

    // Conversations
    // Écrit la conversation (JSON complet produit par ClaudeSession::toJson, enrichi ici).
    ConversationMeta* saveConversation(Folder* folder, const nlohmann::json& sessionJson, const ConversationMeta* metaIn);
    bool loadConversation(const ConversationMeta& meta, nlohmann::json& out) const;
    bool moveConversation(const std::string& id, Folder* dest);
    bool removeConversation(const std::string& id);
    bool updateConversationMeta(const ConversationMeta& meta);  // titre, récap, statut, épingle

    // Recherche
    Folder* findFolderByPath(const fs::path& p);
    std::pair<Folder*, ConversationMeta*> findConversation(const std::string& id);

    // Contexte injecté dans le prompt système d'une nouvelle session du dossier.
    std::string buildContext(const Folder* folder, const std::string& excludeConversationId = {},
                             size_t maxChars = 40000) const;

private:
    std::unique_ptr<Folder> scanFolder(const fs::path& dir, Folder* parent, bool isProject);
    static void loadFolderMeta(Folder& f);
    static bool readConversationMeta(const fs::path& file, ConversationMeta& m);
    Folder* findFolderRec(Folder* f, const fs::path& p);

    fs::path root_;
    std::vector<std::unique_ptr<Folder>> projects_;
};

std::string conversationFileName(const std::string& title, const std::string& id);
// Discussions d'un dossier (les conversations regroupées en suites de sessions), la plus récente en premier
// (épinglées d'abord). Liens `continues`, ou, pour les conversations d'avant ce lien, déduits : une conversation
// « terminée » suivie, à quelques minutes de sa dernière mise à jour ou de son récap, d'une conversation du même
// titre (ou d'une conversation de l'orchestrateur). Les pointeurs restent valides tant que le dossier ne change pas.
std::vector<ConversationChain> conversationChains(Folder& f);

// Résumé d'un ancien récap pour la mémoire injectée : la section « Décisions » seule (sinon le début), tronquée.
std::string recapDigest(const std::string& recap, size_t maxChars);
// Nombre de discussions du dossier et de ses sous-dossiers (une suite de sessions compte pour une).
int countDiscussions(Folder& f);
const char* statusLabel(const std::string& status);

}  // namespace ws
