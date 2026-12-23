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
    double lastSave = 0;
    int seenQuestion = -1, prevState = -1;  // dernière question signalée ; dernier état vu (signaux)
    bool removing = false;                  // retrait demandé : ignorée des recherches, détruite par sweep()

    bool active() const;    // travaille, finit ses tâches, intègre ou a une tâche de fond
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

class OrchRuns {
public:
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
    // Première qui travaille, hors `project` (verrou « une seule à la fois ») ; nullptr si aucune.
    OrchRun* otherRunning(const std::string& project) const;

    // Événements du compte : toutes les orchestrations qui travaillent se mettent en pause.
    int pauseAll(AutoPause cause, const std::string& reason);
    // L'événement est levé : celles qu'il a mises en pause, et elles seules, sont à reprendre.
    void release(AutoPause cause, const std::string& note);
    // Au lancement : celles enregistrées pour repartir (resumeOnLaunch).
    void queueLaunchResumes(const std::string& note);
    // Prochaine à reprendre (`preferred` d'abord), une seule à la fois ; nullptr tant qu'une autre travaille, et le
    // motif de celles qui attendent le dit. `name` : nom à montrer d'un projet.
    OrchRun* nextResume(const std::string& preferred, const std::function<std::string(const std::string&)>& name);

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
