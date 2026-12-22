#pragma once
// Arbitre commun à plusieurs orchestrations : places d'agents, voie locale, vérification après fusion, dossiers de
// travail. Il répond « maintenant » ou « pas encore », et ne change jamais un modèle, un effort ou un réglage.
// Tout est recalculé à partir d'une photo des moteurs à chaque question (aucun compteur à tenir à jour) ; seules
// les demandes de places et l'ordre de service sont gardés, pour l'équité.
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace claude {

class Orchestrator;

// --- Fonctions pures -------------------------------------------------------
struct SlotRun {
    bool active = false;    // peut envoyer, ou a du travail en cours
    int maxParallel = 1;    // plafond propre au projet
    int held = 0;           // places occupées (tâches envoyées non finies, hors missions)
    bool wants = false;     // a une tâche prête
    uint64_t servedAt = 0;  // ordre du dernier service (0 : jamais)
};
// Plafond commun d'agents, 0 = aucune limite commune. `maxAgents` réglé à 0 (automatique) : rien avec une seule
// active (son maxParallel suffit), sinon le plus grand maxParallel des actives, et au moins une place par active.
int slotCeiling(const std::vector<SlotRun>& runs, int maxAgents);
// Une place est-elle libre pour `runs[me]` ? Les places libres vont d'abord à ceux qui en ont le moins, à égalité à
// celui servi il y a le plus longtemps.
bool slotFree(const std::vector<SlotRun>& runs, int maxAgents, size_t me);

// Deux dossiers de travail se gênent-ils : identiques, imbriqués, ou dans le même dépôt git (worktrees compris) ?
// Un dossier vide ou absent ne gêne personne.
bool workspacesConflict(const std::string& dirA, const std::string& dirB);

// --- Arbitre ---------------------------------------------------------------
struct ArbiterMember {
    std::string project;  // identité de l'orchestration
    std::string name;     // nom affiché
    std::string dir;      // dossier de travail
    const Orchestrator* engine = nullptr;
};

class OrchArbiter {
public:
    std::function<std::vector<ArbiterMember>()> members;  // vide : toutes les réponses sont neutres
    int maxAgents = 0;                                     // plafond commun réglé, 0 = automatique

    // Nouvelle image : une demande non renouvelée depuis l'image précédente est oubliée.
    void beginFrame() { ++frame_; }
    // `wanted` : une tâche est prête (la demande est notée ; accordée, elle compte comme un service).
    bool agentSlot(const std::string& project, bool wanted);
    std::string slotReason(const std::string& project) const;    // « attend une place (…) »
    // Une vérification (build, tests) à la fois, tous projets confondus.
    bool verifySlot(const std::string& project) const { return verifyHolder(project).empty(); }
    std::string verifyHolder(const std::string& project) const;  // nom de l'autre projet qui vérifie, "" = libre
    // Raison de refuser un lancement ou une reprise (dossier ou voie locale pris par un autre), "" = permis.
    std::string launchRefusal(const std::string& project) const;

private:
    struct Memo {
        uint64_t wantedFrame = 0;  // 0 : aucune demande
        uint64_t servedAt = 0;
    };
    std::map<std::string, Memo> memo_;
    uint64_t frame_ = 1, served_ = 0;

    std::vector<ArbiterMember> photo() const { return members ? members() : std::vector<ArbiterMember>{}; }
    std::vector<SlotRun> slotRuns(const std::vector<ArbiterMember>& all) const;
};

}  // namespace claude
