#pragma once
// Isolation des agents de l'orchestrateur : un worktree git par agent, une branche d'intégration vérifiée, et
// l'avance rapide de la branche de l'humain quand son arbre est propre (docs/worktrees/00-spec.md).
//
//   <parent>/<dépôt>.agents/_integration   branche orch/integration (fusions + vérification, build incrémental)
//   <parent>/<dépôt>.agents/<agent>        branche orch/<agent>, dossier de travail de la conversation de l'agent
//
// Tout passe par un CommandRunner (processus réels dans l'appli, faux ou réels dans les tests) et avance pas à pas
// (tick) : rien ne bloque l'interface. Une seule commande git à la fois (verrous de refs partagés entre worktrees) ;
// la vérification (build + tests), longue, ne bloque pas les autres commandes git.
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "claude/Verifier.h"

namespace claude {

struct IsolationSettings {
    bool enabled = false;
    // Vérification après chaque fusion : commande du projet (shell ; code 0 = réussite). Vide : projet CMake →
    // configure + build + ctest (Verifier) ; sinon fusion acceptée « non vérifiée ».
    std::string verifyCommand;
    bool pushTarget = false;        // `git push` de la branche cible après chaque avance
    int verifyTimeoutSeconds = 900;
    int maxFixRounds = 2;           // renvois à l'agent (conflit, tests rouges) avant l'échec
    // Conflit : nouvel essai en fusion « union » (les lignes des deux côtés sont gardées), accepté seulement si la
    // vérification passe. Banc du 07/12 : 3 conflits sur 3 étaient des ajouts au même endroit d'une liste partagée
    // (table de commandes, CMake des tests, README) — chacun coûtait un tour d'agent.
    bool autoResolve = true;
    // Préparation d'un worktree d'agent neuf (shell, lancée une fois dans son dossier de travail, code 0 attendu) :
    // ce que git ne recrée pas — dépendances, liens vers des données ou des modèles non versionnés, réglages locaux.
    std::string setupCommand;
    int setupTimeoutSeconds = 600;
    // Dossiers non versionnés partagés : dans chaque worktree d'agent, un lien (jonction sous Windows) vers le même
    // dossier du projet principal. Une capture déposée par un agent se lit alors à la racine du dépôt, par le cerveau
    // comme par l'humain. Chemins relatifs au dossier du projet ; exclus de git (info/exclude).
    std::vector<std::string> sharedDirs = {"_captures"};
    // Messages de commit sans nom d'agent ni mention de ClaudeDesk (réglage « produit propre » de l'orchestrateur,
    // recopié à chaque départ ; non enregistré ici).
    bool neutralCommits = false;
};
nlohmann::json isolationToJson(const IsolationSettings& s);
IsolationSettings isolationFromJson(const nlohmann::json& j);

// Étape d'un agent dans le cycle d'intégration (affichée sur sa carte).
enum class AgentStage {
    None,         // rien en cours
    Preparing,    // création ou recalage de son worktree
    Ready,        // worktree prêt : la tâche peut partir (ou l'agent travaille)
    Collecting,   // tâche finie : commit de son travail dans son worktree
    Queued,       // en file de fusion
    Merging,      // fusion squash dans orch/integration
    Verifying,    // build + tests dans _integration
    Integrated,   // fusionné et vérifié
    Branched,     // travail committé sur une branche nommée (`branche=`), sans fusion
    NoChange,     // rien à intégrer
    Conflict,     // conflit de fusion (renvoyé à l'agent)
    TestsFailed,  // vérification en échec après fusion (renvoyé à l'agent)
    Error         // échec technique (git, worktree)
};
const char* agentStageId(AgentStage s);
AgentStage agentStageFromId(const std::string& id);

struct AgentLane {
    std::string agent, slug, branch, dir;
    AgentStage stage = AgentStage::None;
    int64_t since = 0;              // début de l'étape en cours
    std::string title, tests;       // tâche en cours d'intégration, filtre ctest (vide = toute la suite)
    std::string detail;             // conflit : fichiers ; tests : résumé des échecs ; erreur : message
    std::vector<std::string> changed;  // fichiers du commit de l'agent, relevés puis vidés par le moteur (non sauvegardé)
    std::string commit;             // commit d'intégration (court)
    std::string verifyNote;         // « 12/12 tests », « non vérifiée (aucune commande) »
    bool prepared = false;          // le worktree existe
    bool needsReset = true;         // prochaine préparation : recalage sur orch/integration
    int rejects = 0;                // branches sauvegardées (orch/rejet/<agent>-<n>)
    bool backup = false;            // travail non intégré : branche de sauvegarde avant le prochain recalage
    bool setupDone = false;         // commande de préparation passée dans ce worktree
    // Branche nommée (expérience : `@@DELEGUER … | branche=exp/x`) : la tâche y travaille et y est committée, sans
    // fusion dans orch/integration. `workBranch` = branche voulue pour la tâche en cours, `onBranch` = branche
    // extraite dans le worktree (vide = sa branche `orch/<agent>`).
    std::string workBranch, onBranch;
};

// Nom de dossier et de branche dérivé du nom de l'agent : « 02 Mine d'or » → « 02-mine-d-or ».
std::string agentSlug(const std::string& agent);
// Dossiers de build parmi des chemins ajoutés (CMakeCache.txt, CMakeFiles/, .ninja_log…) : « build-dates/ »…
std::vector<std::string> buildDirsIn(const std::vector<std::string>& paths);
// Conflits (marqueurs diff3) faits uniquement d'ajouts des deux côtés : base vide dans chaque bloc.
bool conflictsArePureInsertions(const std::string& fileWithMarkers);

class Integrator {
public:
    IsolationSettings settings;
    std::string projectDir;         // dossier du projet (dans le dépôt)
    std::string repoDir;            // racine du dépôt de l'humain
    std::string target;             // branche de l'humain (détectée au départ)
    std::string integBranch = "orch/integration";
    std::string gitExe = "git";
    // Réglage « Dossier du dépôt » auquel appartient l'état ci-dessous (cible, tête vérifiée, copies) ; "" = le projet.
    std::string repoSetting;
    // Passe à un autre dépôt : l'état courant est mis de côté (retrouvé si on y revient). Rien n'est supprimé sur disque.
    // À n'appeler qu'au repos (aucune opération, file vide).
    void switchRepo(const std::string& setting);
    enum class Repo { Unknown, Checking, Ready, Error };
    Repo repo = Repo::Unknown;
    std::string repoError;
    std::string verifiedHead;       // dernière tête vérifiée de orch/integration (sha complet)
    // Avance de la branche cible
    int pendingForTarget = 0;       // commits de orch/integration absents de la cible
    std::string targetNote;         // pourquoi la cible attend (« votre arbre a des modifications »…)
    bool targetBlocked = false;     // conflit en rebasant sur la cible : intervention humaine
    int64_t lastTargetCheck = 0;
    std::map<std::string, AgentLane> lanes;
    std::deque<std::string> queue;  // agents en file de fusion, dans l'ordre

    // Lance la vérification du dépôt (asynchrone) ; `projectDir` : dossier du projet orchestré.
    void begin(const std::string& projectDir);
    bool ready() const { return repo == Repo::Ready; }
    std::string worktreeRoot() const;
    std::string integDir() const;
    std::string agentDir(const std::string& agent) const;
    // Dossier de travail de la conversation de l'agent : son worktree + le sous-dossier du projet dans le dépôt.
    std::string agentWorkDir(const std::string& agent) const;
    AgentLane& lane(const std::string& agent);
    const AgentLane* findLane(const std::string& agent) const;
    int queuePosition(const std::string& agent) const;  // 1 = prochaine fusion, 0 = pas en file

    // Worktree de l'agent prêt pour une nouvelle tâche ? Lance sa préparation au besoin (vrai = envoyer).
    // `branch` non vide : la tâche travaille sur cette branche (créée depuis orch/integration si elle n'existe pas,
    // reprise telle quelle sinon) et son travail y reste, sans fusion.
    bool prepare(const std::string& agent, const std::string& branch = {});
    // Tâche finie côté agent : commit de son travail, puis file de fusion.
    void submit(const std::string& agent, const std::string& title, const std::string& tests);
    // Renvoyée à l'agent pour correction (conflit, tests) : il retravaille dans son worktree, sans recalage.
    void reopen(const std::string& agent);
    // Résultat relevé par l'orchestrateur : l'agent revient au repos. Un travail non intégré (échec) sera sauvegardé
    // dans une branche orch/rejet/… au prochain recalage.
    void finish(const std::string& agent);
    // Demande une vérification de l'avance de la cible au prochain tick.
    void pokeTarget() { lastTargetCheck = 0; }

    // `verifyHeld` : "" si une vérification peut démarrer, sinon pourquoi elle attend (une à la fois entre projets).
    void tick(CommandRunner& runner, int64_t now, std::function<std::string()> verifyHeld = {});
    bool idle() const { return ops_.empty(); }
    bool verifying() const;  // une vérification (build, tests) est en cours
    std::string verifyWait() const;  // pourquoi une vérification attend son tour, "" = aucune n'attend
    // Événements à journaliser (relevés et vidés par l'orchestrateur) : {texte, important}.
    std::vector<std::pair<std::string, bool>> events;

    nlohmann::json toJson() const;
    void fromJson(const nlohmann::json& j);
    // Message d'un commit de l'intégrateur : « <agent> : <titre> », ou le titre seul (neutralCommits).
    std::string commitMessage(const std::string& agent, const std::string& title) const;

private:
    enum class OpKind { Repo, Prepare, Collect, Merge, Target };
    struct Op {
        OpKind kind;
        std::string agent;
        int step = 0;
        int cmd = 0;                       // commande git en cours (0 = aucune)
        bool verifying = false;
        bool waitingVerify = false;        // vérification retenue par celle d'un autre projet
        std::unique_ptr<Verifier> verifier;
        int verifyCmd = 0;                 // commande de vérification personnalisée
        std::string a, b;                  // valeurs intermédiaires
        std::string files;                 // fichiers en conflit (fusion union tentée)
        bool unionTried = false;
        bool unionSafe = false;            // conflits = ajouts purs des deux côtés (base vide)
        std::vector<std::string> buildDirs;  // dossiers de build repérés dans le commit de l'agent
        bool done = false;
    };
    std::vector<std::unique_ptr<Op>> ops_;
    nlohmann::json parked_ = nlohmann::json::object();  // état des autres dépôts, par réglage
    nlohmann::json stateJson() const;
    void loadState(const nlohmann::json& j);
    bool gitBusy_ = false;
    int64_t now_ = 0;
    CommandRunner* runner_ = nullptr;
    std::function<std::string()> verifyHeld_;  // le temps d'un tick
    std::string verifyWaitNote_;
    // Retenue : l'opération sera relancée au prochain tick.
    bool verifyMustWait(Op& op, std::string& why);

    bool hasOp(OpKind k, const std::string& agent = {}) const;
    void addOp(OpKind k, const std::string& agent);
    void startGit(Op& op, const std::string& cwd, const std::vector<std::string>& args);
    // Commande quelconque, sérialisée avec git (elle peut en lancer) : préparation d'un worktree.
    void startProc(Op& op, const std::string& exe, const std::vector<std::string>& args, const std::string& cwd,
                   int timeoutSeconds);
    void setStage(AgentLane& l, AgentStage s, const std::string& detail = {});
    void event(const std::string& text, bool important = false) { events.push_back({text, important}); }
    // Fait avancer l'opération ; `r` = résultat de la commande qui vient de finir (nullptr : démarrage d'étape).
    void run(Op& op, const CommandResult* r);
    void runRepo(Op& op, const CommandResult* r);
    void runPrepare(Op& op, const CommandResult* r);
    void runCollect(Op& op, const CommandResult* r);
    void runMerge(Op& op, const CommandResult* r);
    void runTarget(Op& op, const CommandResult* r);
    // Vérification dans _integration : lance, puis relève ; vrai quand elle est finie (`ok`, `note`, `summary`).
    void startVerify(Op& op, const std::string& tests);
    void excludeDirs(const std::vector<std::string>& dirs);  // ajoutés à info/exclude (commun aux worktrees)
    void linkSharedDirs(const std::string& agent);  // dossiers partagés (settings.sharedDirs) dans son worktree
    std::string commonDir_;
    bool pollVerify(Op& op, bool& ok, std::string& note, std::string& summary);
};

}  // namespace claude
