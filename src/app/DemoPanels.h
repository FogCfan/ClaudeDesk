#pragma once
// Démonstrations (`--panel`) : écrans remplis de données inventées, où rien ne doit appeler le modèle.
#include <string>

namespace app {

// `realWork` : un travail réel est demandé en même temps (--send, --orchestrate, --design). Les pages seules
// (« orchestrator », « dashboard ») montrent les vraies données : ce ne sont pas des démonstrations.
inline bool isDemoPanel(const std::string& panel, bool realWork) {
    if (realWork) return false;
    for (const char* prefix : {"orchestrator:", "dashboard:", "publier:", "a-vous", "consigne", "autorisation",
                               "acces-discussion", "attention", "relecture", "planifiees", "retour"})
        if (panel.rfind(prefix, 0) == 0) return true;
    return false;
}

}  // namespace app
