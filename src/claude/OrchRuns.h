#pragma once
// Orchestrations chargées : une par projet. Sans interface : l'application garde un pointeur non propriétaire vers
// celle qu'elle affiche.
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
    bool pausedForApi = false;   // encore porté par App
    bool engaged = false;  // lancée, reprise ou restaurée dans cette session : reste chargée (pas encore renseigné)
    double lastSave = 0;
    int seenQuestion = -1, prevState = -1;  // dernière question signalée ; prevState pas encore renseigné
    bool removing = false;                  // retrait demandé : ignorée des recherches, détruite par sweep()
};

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
    int size() const;  // orchestrations chargées
    // Conversation remplacée (« Repartir du récap ») : seule l'orchestration à qui elle appartient est prévenue.
    void conversationReplaced(const std::string& oldId, const std::string& newId);

private:
    std::vector<std::unique_ptr<OrchRun>> runs_;  // adresses stables
};

}  // namespace claude
