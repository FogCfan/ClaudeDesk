#pragma once
// Relecture des modifications d'une conversation : fichiers touchés, différences lues par git (ou, hors d'un dépôt,
// reconstituées depuis les outils d'édition), remarques renvoyées à Claude, puis commit, envoi et pull request.
// Sans interface (dessin : ui/ReviewPanel.cpp). Rien n'est lu ni lancé pendant le dessin : `tick` avance d'une commande.
#include <string>
#include <vector>

#include "claude/Transcript.h"
#include "claude/Verifier.h"

namespace claude::review {

struct Line {
    char kind = ' ';           // ' ' inchangée, '+' ajoutée, '-' retirée, '@' début d'un passage
    int oldNo = 0, newNo = 0;  // numéros de ligne (0 : absente de ce côté)
    std::string text;
};

enum class FileState { Modified, Added, Deleted, Renamed };

struct File {
    std::string path;     // relatif à la racine du dépôt, « / »
    std::string oldPath;  // renommé : ancien chemin
    FileState state = FileState::Modified;
    bool binary = false;
    bool truncated = false;  // trop gros : affiché en partie
    bool touched = false;    // modifié par un outil de cette conversation
    int added = 0, removed = 0;
    std::vector<Line> lines;
};

struct Repo {
    bool git = false;
    bool hasCommit = false;
    std::string root;        // absolu, « / »
    std::string branch;      // vide : HEAD détachée
    std::string base;        // branche principale du dépôt distant
    std::string remote, remoteUrl;
    int unsent = 0;          // commits absents du dépôt distant
    bool onBase() const { return !branch.empty() && branch == base; }
};

// Sortie de `git diff`, y compris mêlée d'avertissements.
std::vector<File> parseDiff(const std::string& diff);
// Fichier neuf, non suivi par git.
File addedFile(const std::string& path, const std::string& content);
// Fichiers modifiés par les outils de la conversation (sous-agents compris), absolus, sans doublon.
std::vector<std::string> touchedPaths(const std::vector<Entry>& entries, const std::string& cwd);
// Hors d'un dépôt git : passages modifiés, dans l'ordre, sans numéros de ligne.
std::vector<File> filesFromEntries(const std::vector<Entry>& entries, const std::string& cwd);

struct Comment {
    std::string path;
    int line = 0;          // 0 : numéro inconnu
    bool removed = false;  // porte sur une ligne retirée
    std::string quote, text;
};
std::string reviewMessage(const std::vector<Comment>& comments, const std::string& general);

// Ce qui ne devrait pas partir en ligne : « config.env : fichier de secrets ». Sans jamais montrer la valeur.
std::vector<std::string> secretWarnings(const std::vector<File>& files);
// « Corriger l'écran d'accueil » → « corriger-l-ecran-d-accueil ».
std::string branchName(const std::string& title);

// Lit l'état du dossier, une commande git à la fois.
class Loader {
public:
    void start(const std::string& dir, std::vector<std::string> touched);
    bool tick(CommandRunner& runner);  // vrai une fois, quand `repo` et `files` sont prêts
    bool running() const { return step_ >= 0; }
    void cancel(CommandRunner& runner);

    Repo repo;
    std::vector<File> files;
    std::string error;

private:
    int step_ = -1, op_ = -1;
    std::string dir_;
    std::vector<std::string> touched_;
    Repo next_;
    std::vector<File> found_;
    void finish();
};

struct SendRequest {
    std::vector<std::string> paths;  // relatifs à la racine ; vide : pas de commit, seulement l'envoi
    bool all = false;                // `paths` couvre toutes les modifications du dépôt
    std::string message;
    std::string newBranch;           // vide : la branche actuelle
    bool push = false, pullRequest = false, draft = false;
    std::string title, body;         // pull request
};

// Commit, envoi et pull request, à la suite. Jamais de push forcé ; s'arrête à la première erreur.
class Sender {
public:
    void start(const Repo& repo, const SendRequest& request);
    bool tick(CommandRunner& runner);  // vrai une fois, à la fin
    bool running() const { return running_; }
    std::string what() const;          // « Commit… »

    bool committed = false, pushed = false;
    std::string branch, url, error, detail;  // detail : sortie de la commande en échec, secrets masqués

private:
    struct Step {
        const char* id;
        std::string exe;
        std::vector<std::string> args;
        int timeout;
    };
    std::vector<Step> steps_;
    size_t at_ = 0;
    int op_ = -1;
    bool running_ = false;
    std::string root_;
    void fail(const Step& step, const CommandResult& r);
};

}  // namespace claude::review
