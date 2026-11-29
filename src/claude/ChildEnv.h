#pragma once
// Environnement des processus `claude` lancés par ClaudeDesk, et choix de la facturation : abonnement Claude
// (connexion claude.ai) ou clé API (console.anthropic.com).
//
// En mode non interactif (`claude -p`), Claude Code utilise TOUJOURS la variable ANTHROPIC_API_KEY quand elle est
// présente, avant la connexion à l'abonnement (vérifié avec `claude auth status --json`). Basculer = retirer ou
// imposer cette variable dans l'environnement des processus enfants, sans toucher à celui de l'utilisateur.
#include <optional>
#include <string>
#include <vector>

namespace claude {

struct EnvOverride {
    std::string name;
    std::optional<std::string> value;  // nullopt = variable retirée
    bool operator==(const EnvOverride&) const = default;
};

// Modifications appliquées à l'environnement de TOUS les processus lancés ensuite (Process, TerminalProcess).
// Appelé depuis le thread UI ; lu au lancement de chaque processus (protégé par un verrou).
void setChildEnvironment(std::vector<EnvOverride> overrides);
std::vector<EnvOverride> childEnvironment();

// Applique `overrides` à une liste « NOM=valeur ». Les noms sont comparés sans la casse si `caseInsensitive`
// (Windows). Les variables ajoutées vont à la fin, dans l'ordre des modifications.
std::vector<std::string> applyEnvOverrides(const std::vector<std::string>& env, const std::vector<EnvOverride>& overrides,
                                           bool caseInsensitive);

// --- Facturation --------------------------------------------------------------------------------------------------
enum class AuthMode {
    Auto,          // comme dans un terminal : clé API si ANTHROPIC_API_KEY existe, sinon abonnement
    Subscription,  // abonnement Claude (Pro, Max) : les clés API de l'environnement sont masquées
    ApiKey,        // clé API : celle enregistrée dans ClaudeDesk, sinon celle de l'environnement
};
const char* authModeId(AuthMode m);  // "auto", "subscription", "api_key" (settings.json)
AuthMode authModeFromId(const std::string& id);
const char* authModeLabel(AuthMode m);

// Modifications d'environnement pour ce mode. `storedKey` : clé enregistrée dans ClaudeDesk (vide = aucune).
std::vector<EnvOverride> authEnvironment(AuthMode m, const std::string& storedKey);

// La variable ANTHROPIC_API_KEY de l'environnement de ClaudeDesk (vide si absente).
std::string inheritedApiKey();

// « sk-ant-api03-…AbCd » : début et fin seulement, pour l'affichage.
std::string maskApiKey(const std::string& key);
// Forme plausible d'une clé (non vide, sans espace, préfixe sk-ant- conseillé mais pas exigé).
bool plausibleApiKey(const std::string& key);

// Clé enregistrée dans le dossier de données : chiffrée pour l'utilisateur Windows (DPAPI) ; ailleurs, fichier lisible
// par son seul propriétaire (0600). Chaîne vide = supprimer.
bool saveApiKey(const std::string& path, const std::string& key, std::string* error = nullptr);
std::string loadApiKey(const std::string& path);

}  // namespace claude
