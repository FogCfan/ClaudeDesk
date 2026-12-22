#pragma once
// Orchestrations chargées : une par projet. Sans interface : l'application garde un pointeur non propriétaire vers
// celle qu'elle affiche.
#include <memory>
#include <string>
#include <vector>

#include "claude/Orchestrator.h"

namespace claude {

struct OrchRun {
    std::string project;  // chemin UTF-8 : identité de l'orchestration
    Orchestrator engine;
    bool pausedForAuth = false, pausedForApi = false;  // encore portés par App : une seule orchestration
    bool engaged = false;  // lancée, reprise ou restaurée dans cette session : reste chargée (pas encore renseigné)
    double lastSave = 0;
    int seenQuestion = -1, prevState = -1;  // dernière question signalée ; prevState pas encore renseigné
    bool removing = false;                  // retrait demandé : ignorée des recherches, détruite par sweep()
};

class OrchRuns {
public:
    OrchRun* find(const std::string& project);
    // Orchestration à qui appartient une conversation (cerveau, agent ou tâche) ; nullptr si aucune.
    OrchRun* ownerOf(const std::string& convId);
    OrchRun& add(const std::string& project);  // celle du projet si elle est déjà chargée
    // Retrait différé, appliqué par sweep() : jamais de destruction pendant un parcours.
    void requestRemove(const std::string& project);
    void sweep();
    bool anyRunning() const;

private:
    std::vector<std::unique_ptr<OrchRun>> runs_;  // adresses stables
};

}  // namespace claude
