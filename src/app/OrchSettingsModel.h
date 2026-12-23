// Réglages de la page Orchestrateur, sans ImGui : liste (libellé, aide, groupe), recherche, résumés des groupes repliés.
#pragma once

#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "claude/Orchestrator.h"

namespace app::orchpage {

enum class Group { Goal, Models, Exec, Economy };
enum class Sub { None, Team, Follow, Rights, Isolation, Approvals, Git, Local, Context };

struct Entry {
    const char* id;
    Group group;
    Sub sub;
    const char* label;
    const char* help;    // infobulle « ? » ; la recherche lit aussi ses mots
    const char* parent;  // réglage dont il dépend (trouvé avec lui), sinon ""
};

const std::vector<Entry>& entries();
const Entry& entry(std::string_view id);

// Minuscules sans accents (français), apostrophes typographiques ramenées à « ' ».
std::string fold(std::string_view s);
// Texte lu par les recherches : libellé, aide et anciens mots (« worktree », « quota »…).
std::string searchText(const Entry& e);
// Identifiants des réglages dont ce texte contient chaque mot, et ceux dont ils dépendent. Vide : aucun.
std::set<std::string> search(std::string_view query);

// Résumé d'une ligne : ce qui s'écarte des valeurs par défaut, « tout est au défaut » sinon.
// « Autorisations » (Sub::Approvals) montre toujours son état. `subscription` : le budget compte en part du quota
// (les dollars, sans effet, sont tus) ; sinon en dollars.
std::string summary(const claude::OrchestratorSettings& s, const claude::LocalLlmSettings& llm, Group g,
                    bool subscription = true);
std::string summary(const claude::OrchestratorSettings& s, const claude::LocalLlmSettings& llm, Sub sub);

}  // namespace app::orchpage
