#pragma once
// Les modèles de Claude, présentés par famille (les alias de Claude Code : haiku, sonnet, opus, fable), et leur
// accès selon l'abonnement. La CLI liste toutes les familles pour tous les comptes, sans dire lesquelles le compte
// peut utiliser : ClaudeDesk combine ce qui est connu (vérifié : avec Pro, Fable demande des crédits d'usage achetés
// à part — « You're out of usage credits ») et ce qu'il observe (refus ou réponses reçues).
#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

namespace claude {

struct ModelFamily {
    const char* alias;    // alias Claude Code
    const char* name;     // « Opus »
    const char* version;  // dernière version connue de ClaudeDesk, « 5.6 » (affichage : familyVersion)
    const char* fullId;   // identifiant figé de cette version
    const char* tagline;  // une ligne : à quoi il sert
    const char* uses;     // exemples d'usages
    int power;            // capacité, 1 à 4
    int cost;             // consommation de quota, 1 à 4
    const char* since;    // première CLI dont l'alias donne cette version ; "" = toutes celles prises en charge
};
const std::vector<ModelFamily>& modelFamilies();  // du plus léger au plus capable
// Famille d'un modèle (alias ou identifiant complet, « claude-opus-5 »…) ; nullptr si inconnu ou vide (défaut).
const ModelFamily* findModelFamily(const std::string& model);

// Compare deux versions « 2.1.354 » nombre par nombre : < 0, 0 ou > 0.
int compareVersions(const std::string& a, const std::string& b);
// « 5.6 » pour « claude-opus-5-6 », « 4.5 » pour « claude-haiku-4-5-20251001 » ; "" si l'identifiant n'a pas cette forme.
std::string versionFromModelId(const std::string& id);

// Ce que la CLI installée sait des modèles (réponse `initialize`, champ « models »), enregistré dans settings.json.
struct CliModel {
    std::string value;     // « opus », « claude-opus-4-8 »…
    std::string resolved;  // identifiant réel derrière l'alias
    std::string name;      // « Opus 5.5 »
};
struct CliCatalog {
    std::string version;            // version de la CLI interrogée ; "" = jamais interrogée
    std::vector<CliModel> models;
    // Alias à laisser tels quels : l'utilisateur ou son organisation choisit déjà la version (ANTHROPIC_DEFAULT_*_MODEL,
    // Bedrock, Vertex…, offre Enterprise où un administrateur doit activer les nouveaux modèles).
    std::vector<std::string> pinned;
    nlohmann::json toJson() const;
    void fromJson(const nlohmann::json& j);
};
// Champ « models » de la réponse `initialize`.
std::vector<CliModel> parseCliModels(const nlohmann::json& initializeResponse);
// Catalogue courant, commun à tout le programme (protégé : lu aussi par des threads de travail).
void setCliCatalog(CliCatalog c);
CliCatalog cliCatalog();

// Version et identifiant que l'alias d'une famille donne vraiment : ceux de la CLI installée, sauf si elle est trop
// ancienne pour connaître la dernière version — cliModelArg la demande alors par son identifiant complet.
std::string familyVersion(const ModelFamily& f);
std::string familyFullId(const ModelFamily& f);
std::string familyLabel(const ModelFamily& f);  // « Opus 5.6 »
// Modèle à passer à la CLI (--model, set_model). Une CLI plus ancienne que le modèle ne le liste pas et son alias donne
// la version d'avant, mais elle accepte l'identifiant complet (vérifié : CLI 2.1.351 et claude-opus-5-6, sortis avec la
// 2.1.354 ; seul un avertissement part sur stderr).
std::string cliModelArg(const std::string& model);
// Versions précises à proposer : les dernières connues, puis celles de la CLI (identifiant, libellé), sans doublon.
std::vector<std::pair<std::string, std::string>> pinnedModelChoices();

enum class ModelAccess {
    Unknown,       // pas d'information pour cet abonnement
    Included,      // inclus dans l'abonnement
    NeedsCredits,  // hors abonnement : consomme des crédits d'usage achetés à part
    Unavailable,   // refusé (« model_not_found » : inexistant ou sans accès)
};
const char* modelAccessLabel(ModelAccess a);
// Accès attendu d'après le type d'abonnement (« pro », « max »… de `claude auth status`).
ModelAccess expectedModelAccess(const std::string& familyAlias, const std::string& plan);
// « Forfait » utilisé pour l'accès aux modèles quand la facturation est une clé API : chaque modèle se paie au jeton,
// aucun n'est « hors abonnement ». Sans cela, les droits de l'abonnement Pro (Fable exclu) s'appliquaient encore sous
// clé API : l'orchestrateur remplaçait Fable par Opus (« modèle non autorisé », vu sur AIDGE le 19/12).
inline constexpr const char* kApiKeyPlan = "api";
// Refus lié au modèle dans une réponse : champ « error » du message synthétique de la CLI + son texte.
// Unknown si l'erreur n'a rien à voir avec le modèle.
ModelAccess modelAccessFromError(const std::string& error, const std::string& text);
// Limite d'usage du compte atteinte (« You've hit your 5-hour limit · resets … · out of usage credits ») : le texte
// parle aussi de crédits, mais aucun modèle n'est en cause — tous sont refusés jusqu'à la réinitialisation.
bool isUsageLimitText(const std::string& text);
std::string usageLimitWindow(const std::string& text);  // "five_hour" ou "seven_day"
// Explication en français d'un refus, pour la conversation.
std::string modelRefusalText(const std::string& model, ModelAccess a);
bool isModelRefusalText(const std::string& text);  // note produite par modelRefusalText
// Nom lisible : « Opus 5.6 » pour « opus » ou « claude-opus-5-6 », « Opus 5.5 » pour « claude-opus-5-5 »,
// « Par défaut » pour "".
std::string modelDisplayName(const std::string& model);

struct ModelAccessInfo {
    ModelAccess access = ModelAccess::Unknown;
    std::string plan;  // abonnement au moment de l'observation
    int64_t when = 0;
};

// Observations par famille, enregistrées dans settings.json. Une observation ne vaut que pour l'abonnement où elle
// a été faite (un passage de Pro à Max la rend caduque).
class ModelAccessBook {
public:
    std::map<std::string, ModelAccessInfo> seen;  // alias de famille → observation

    ModelAccess access(const std::string& familyAlias, const std::string& plan) const;
    bool observed(const std::string& familyAlias, const std::string& plan) const;
    // Le modèle peut-il servir sans frais supplémentaires ni refus ? (vrai si inconnu : on laisse essayer)
    bool usable(const std::string& model, const std::string& plan) const;
    void record(const std::string& familyAlias, const std::string& plan, ModelAccess a, int64_t now);
    // Réponse reçue d'un modèle : « inclus » s'il n'y avait pas mieux à savoir.
    void recordSuccess(const std::string& model, const std::string& plan, int64_t now);
    // Familles à ne pas proposer à l'orchestrateur (alias).
    std::vector<std::string> blocked(const std::string& plan) const;

    nlohmann::json toJson() const;
    void fromJson(const nlohmann::json& j);
};

}  // namespace claude
