#pragma once
// Orchestrations chargées : une par projet. Sans interface : l'application garde un pointeur non propriétaire vers
// celle qu'elle affiche.
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "claude/OrchArbiter.h"
#include "claude/Orchestrator.h"

namespace claude {

// Saisie de la réponse à une question en attente. Les numéros de question (questionSeq) repartent de zéro dans chaque
// projet : le formulaire appartient à son orchestration.
struct OrchForm {
    int seq = -1;                    // question à laquelle correspond la saisie (-1 : aucune)
    std::vector<int> sel;            // option choisie par question (-1 aucune, -2 « Autre »)
    std::vector<std::string> other;  // réponse libre par question
    std::string extra;               // précisions
    // Nouvelle question : saisie remise à zéro, option marquée « (recommandé) » présélectionnée.
    void sync(int questionSeq, const std::vector<HumanQuestion>& questions);
};

struct OrchRun {
    std::string project;  // chemin UTF-8 : identité de l'orchestration
    Orchestrator engine;
    OrchForm form;
    bool pausedForAuth = false;  // mise en pause par une connexion expirée : reprend après la reconnexion
    bool pausedForApi = false;   // mise en pause au plafond de dépenses API
    bool resumeWanted = false;   // reprise automatique due : attend que plus aucune autre ne travaille
    std::string autoReason;      // motif posé par la pause automatique : un autre motif = décision de l'humain
    std::string resumeNote;      // à annoncer quand la reprise a lieu
    bool engaged = false;        // lancée, reprise ou restaurée dans cette session : reste chargée
    std::shared_ptr<QuickAnswer> quick;  // question posée hors conversation (choix de la conduite)
    double lastSave = 0;
    int seenQuestion = -1, prevState = -1;  // dernière question signalée ; dernier état vu (signaux)
    bool removing = false;                  // retrait demandé : ignorée des recherches, détruite par sweep()

    bool active() const;    // travaille, finit ses tâches, intègre ou a une tâche de fond
    bool busy() const;      // idem, sauf arrêtée : ce qui reste d'un arrêt n'avance plus et ne retient rien
    bool autoPaused() const { return pausedForAuth || pausedForApi || resumeWanted; }
    bool retained() const { return engaged || active() || autoPaused(); }  // reste chargée quand on affiche une autre
    void cancelAuto() { pausedForAuth = pausedForApi = resumeWanted = false; }
};

// Pause décidée par un événement du compte, à lever par le même événement.
enum class AutoPause { Auth, Api };

// Travail en cours d'une orchestration (fenêtre de fermeture, menus).
struct RunWork {
    std::string project;
    int tasks = 0;  // tâches d'agents en cours ou en intégration
    bool running = false, draining = false;
};

// Ce qui est rechargé au lancement : la plus récente puis la liste enregistrée ; les disparus sont à signaler.
struct RestorePlan {
    std::vector<std::string> load, missing;
};
RestorePlan planRestore(const std::string& latest, const std::vector<std::string>& listed,
                        const std::function<bool(const std::string&)>& exists);

// --- Interface des pages : valeurs copiées, `id` = chemin du projet ----------------------------------------
struct OrchSummary {
    std::string id, name;  // projet : toujours fourni, à afficher avec toute question
    OrchState state = OrchState::Idle;
    bool shown = false, active = false, draining = false, brainBusy = false;
    int cycle = 0, maxCycles = 0;                // maxCycles 0 : sans limite
    int working = 0, queued = 0, agents = 0;     // tâches en cours, en file ; équipe
    int questions = 0, questionSeq = 0, approvals = 0;  // approvals : autorisations attendues
    std::string questionTitle;
    double budget = -1;  // part consommée, -1 : illimité ou jamais lancée
    std::string budgetLabel;
    std::string pauseReason, waitReason;  // waitReason : place, quota, vérification d'un autre projet
    int64_t startedAt = 0, lastEventAt = 0;
    std::string lastEvent;
};
struct OrchPool {
    int maxAgents = 0;  // plafond d'agents en vigueur (0 : rien d'actif et rien de réglé)
    int working = 0, waiting = 0;
    bool automatic = true;
    double usage = -1, ceiling = 0, reserved = 0;  // fenêtre de 5 h (0..1) ; -1 : inconnue ; 0 : aucun plafond
};
struct OrchVerdict {
    bool ok = true;
    std::string reason, conflictId;  // reason : phrase prête à afficher
};
// Ce que seule l'application sait d'une orchestration chargée.
struct OrchFacts {
    std::string name;
    int agents = 0, approvals = 0;
    bool brainBusy = false;
};
// Ce que l'application vérifie avant un lancement ou une reprise.
struct LaunchFacts {
    std::string name;
    bool exists = true, cliFound = true;
    int agents = 1;
    bool objectiveMissing = false;
    std::string refusal, conflictId;  // dossier ou voie locale pris (OrchArbiter::launchRefusal)
};

// État d'une orchestration en un mot (sélecteur de projet). `savedStateWord` : d'après l'enregistrement d'un projet
// non chargé, sans le relire comme un moteur ; "" s'il n'y en a pas.
const char* stateWord(const OrchSummary& s);
const char* savedStateWord(const std::string& fileText);

class OrchRuns {
public:
    // Questions et autorisations d'abord, puis les actives, puis les autres ; l'ordre de chargement départage.
    std::vector<OrchSummary> summarize(const std::string& shown, int64_t now, int64_t windowResetsAt,
                                       const std::function<OrchFacts(const OrchRun&)>& facts) const;
    OrchPool pool(int maxAgents, double usage, double ceiling) const;
    OrchVerdict launchVerdict(const std::string& id, const LaunchFacts& f) const;
    OrchVerdict resumeVerdict(const std::string& id, const LaunchFacts& f) const;
    OrchVerdict answerVerdict(const std::string& id, int questionSeq, const std::string& answer) const;
    // Gardes de la conception et du transfert, affichée ou non : "" si le projet est libre.
    OrchVerdict designVerdict(const std::string& id, const std::string& name) const;
    OrchVerdict replaceVerdict(const std::string& id, const std::string& name) const;
    // Orchestrations qu'une limite d'usage du compte met en pause. `accountWide` : compte Claude par défaut, sous
    // abonnement ; sinon la seule propriétaire de la conversation refusée.
    std::vector<OrchRun*> limitTargets(const OrchRun* owner, bool accountWide) const;

    OrchRun* find(const std::string& project) const;
    // Orchestration à qui appartient une conversation (cerveau, agent ou tâche) ; nullptr si aucune.
    OrchRun* ownerOf(const std::string& convId) const;
    OrchRun& add(const std::string& project);  // celle du projet si elle est déjà chargée
    // Retrait différé, appliqué par sweep() : jamais de destruction pendant un parcours.
    void requestRemove(const std::string& project);
    void sweep();
    std::vector<OrchRun*> all() const;  // sans celles en cours de retrait
    OrchArbiter arbiter;                // partage des places, des dossiers et des ressources uniques
    bool anyRunning() const;

    // Événements du compte : toutes les orchestrations qui travaillent se mettent en pause.
    int pauseAll(AutoPause cause, const std::string& reason);
    // L'événement est levé : celles qu'il a mises en pause, et elles seules, sont à reprendre.
    void release(AutoPause cause, const std::string& note);
    // Au lancement : celles enregistrées pour repartir (resumeOnLaunch).
    void queueLaunchResumes(const std::string& note);
    // Prochaine à reprendre (`preferred` d'abord) parmi celles que l'arbitre laisse passer ; les autres attendent, et
    // leur motif dit pourquoi. nullptr si aucune ne peut repartir.
    OrchRun* nextResume(const std::string& preferred);
    // Reprise d'office après une pause d'usage, refusée par l'arbitre (dépôt ou modèle local pris entre-temps) :
    // retentée dès que la place se libère. `before` : état avant le tour de boucle.
    void retryRefused(OrchRun& run, OrchState before, const std::string& note);

    std::vector<std::string> openList() const;  // à enregistrer : engagées et non arrêtées
    std::vector<RunWork> work() const;
    // Celles que vise « interrompre », « laisser finir » ou « sauvegarder » : une seule chargée, elle ; à plusieurs, les
    // actives et celles qu'un événement a mises en pause (une pause voulue par l'humain ne bouge pas).
    std::vector<OrchRun*> stopTargets() const;

    int size() const;  // orchestrations chargées
    // Conversation remplacée (« Repartir du récap ») : seule l'orchestration à qui elle appartient est prévenue.
    void conversationReplaced(const std::string& oldId, const std::string& newId);

private:
    std::vector<std::unique_ptr<OrchRun>> runs_;  // adresses stables
};

}  // namespace claude
