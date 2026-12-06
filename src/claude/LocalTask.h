#pragma once
// Tâches typées des modes d'économie (docs/local-modes/01-plan.md, lot B4).
//
// En mode slow / ultra low, le cerveau découpe le travail en tâches petites, typées et vérifiables, émises par la
// directive :
//   @@TACHE_LOCALE
//   {"id": "parse_header", "type": "impl_function", "agent": "02 Parser", "goal": "…", "interface": "…",
//    "write": ["src/parser.cpp"], "read": ["src/parser.hpp"], "frozen": ["tests/"],
//    "criterion": "tests/test_parser.cpp et tests d'acceptation verts", "depends_on": ["tests_parser"]}
//   @@FIN
// Une tâche `write_tests` est toujours confiée à un agent Claude (jamais au modèle local) : elle écrit l'interface,
// les tests figés et les tests cachés. Les tâches d'implémentation n'existent qu'une fois leurs tests écrits.
#include <map>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "claude/LocalModes.h"

namespace claude {

struct LocalTask {
    std::string id;
    std::string type;                   // localTaskTypes()
    std::string agent;                  // agent Claude de l'équipe : escalades (et write_tests)
    std::string goal;
    std::string interfaceText;
    std::vector<std::string> write;     // fichiers à écrire
    std::vector<std::string> read;      // contexte
    std::vector<std::string> frozen;    // tests figés (défaut : verification.frozenPaths)
    std::string criterion;              // critère de fin objectif
    std::string tests;                  // regex des noms ctest (visibles et cachés) de la tâche ; vide = tous
    std::vector<std::string> dependsOn;
    std::string raw;                    // bloc tel qu'émis (journal, erreurs)

    nlohmann::json toJson() const;
    static LocalTask fromJson(const nlohmann::json& j);
    bool isTestWriting() const { return type == "write_tests"; }
};

// Analyse le corps JSON d'un bloc @@TACHE_LOCALE (tolère un bloc ```json et du texte autour). `error` si illisible.
bool parseLocalTask(const std::string& body, LocalTask& out, std::string& error);

// Ce que le validateur sait de l'orchestration en cours.
struct LocalTaskContext {
    std::map<std::string, std::string> taskTypes;  // tâches déjà émises : id → type
    std::map<std::string, bool> taskDone;          // id → réussie
    bool frozenTestsExist = false;                 // des tests figés existent déjà dans le dépôt
    std::vector<std::string> agents;               // équipe (noms des thèmes)
};

// Erreurs bloquantes (vide = tâche acceptée). Complète les champs par défaut (chemins figés).
std::vector<std::string> validateLocalTask(LocalTask& t, const LocalModesSettings& modes, const LocalTaskContext& ctx);

// Des fichiers existent-ils sous ces chemins figés du projet ?
bool frozenTestsExist(const std::string& projectDir, const std::vector<std::string>& frozenPaths);
// Message d'une tâche typée pour un agent Claude (write_tests, ou tâche routée vers Claude).
std::string localTaskAgentMessage(const LocalTask& t, const LocalModesSettings& modes);

// Règles ajoutées au prompt du cerveau quand un mode d'économie est actif (vide en mode standard).
std::string localModesBrainRules(const LocalModesSettings& modes);

}  // namespace claude
