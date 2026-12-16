#pragma once
// Catalogue des fournisseurs d'IA connus de ClaudeDesk (inspiré de free-claude-code : un proxy local qui fait parler
// Claude Code à d'autres fournisseurs).
//
// Trois façons de faire travailler un compte :
//   - Direct (Claude) : le CLI parle lui-même à Anthropic — abonnement (connexion du CLI ou jeton `claude setup-token`)
//     ou clé API. Aucun intermédiaire.
//   - Anthropic compatible : le fournisseur comprend déjà l'API Messages (DeepSeek, Kimi, GLM, MiniMax…). La passerelle
//     locale de ClaudeDesk relaie les requêtes telles quelles, en comptant l'usage et en basculant sur un autre compte
//     en cas de refus.
//   - OpenAI compatible : la passerelle TRADUIT l'API Messages en Chat Completions (NVIDIA NIM, Groq, Cerebras, Gemini,
//     OpenRouter, serveurs locaux…).
//
// Les limites des offres gratuites changent souvent : celles du catalogue sont INDICATIVES et modifiables compte par
// compte. Les identifiants de modèles aussi : « Découvrir les modèles » interroge le fournisseur (GET /models).
#include <string>
#include <vector>

namespace prov {

enum class ApiFormat {
    ClaudeDirect,  // le CLI parle à Anthropic (pas de passerelle)
    Anthropic,     // /v1/messages relayé tel quel
    OpenAI,        // /chat/completions, traduit par la passerelle
};
const char* apiFormatId(ApiFormat f);  // "claude", "anthropic", "openai"
ApiFormat apiFormatFromId(const std::string& id);
const char* apiFormatLabel(ApiFormat f);

// Formule d'un compte : décide de son coût et de sa place dans le routage.
enum class PlanKind {
    Free,          // offre gratuite (limites de requêtes / jetons)
    Local,         // modèle sur cette machine : gratuit, illimité, mais lent et seul à la fois
    Subscription,  // forfait mensuel (Claude Pro/Max, GLM Coding Plan…) : déjà payé, limites de fenêtre
    PayAsYouGo,    // facturé à l'usage (crédit prépayé, plafond mensuel)
};
const char* planKindId(PlanKind k);  // "free", "local", "subscription", "payg"
PlanKind planKindFromId(const std::string& id);
const char* planKindLabel(PlanKind k);

// Niveau de Claude qu'un modèle peut remplacer (routage) : 1 haiku, 2 sonnet, 3 opus.
enum Tier { TierNone = 0, TierHaiku = 1, TierSonnet = 2, TierOpus = 3 };
const char* tierLabel(int tier);       // « Haiku », « Sonnet », « Opus »
int tierOfModel(const std::string& claudeModel);  // « claude-sonnet-4-5 », « sonnet »… → TierSonnet ; inconnu → 0

struct ModelMap {
    std::string opus, sonnet, haiku;  // identifiants chez le fournisseur ("" = celui du niveau inférieur/supérieur)
    // Modèle à utiliser pour un niveau donné, en se rabattant sur le plus proche défini.
    std::string forTier(int tier) const;
    bool empty() const { return opus.empty() && sonnet.empty() && haiku.empty(); }
    bool operator==(const ModelMap&) const = default;
};

struct Limits {
    int rpm = 0;              // requêtes par minute (0 = sans limite connue)
    int rpd = 0;              // requêtes par jour
    long long tpd = 0;        // jetons (entrée + sortie) par jour
    long long tpm = 0;        // jetons par minute
    int concurrent = 0;       // requêtes simultanées (0 = sans limite ; 1 pour un serveur local)
    int maxContext = 0;       // contexte maximal accepté, en jetons (0 = inconnu)
    int maxOutput = 0;        // plafond de max_tokens envoyé à l'amont (0 = 16 k pour l'API OpenAI, inchangé sinon)
    bool operator==(const Limits&) const = default;
};

struct Price {  // $ par million de jetons
    double input = 0, output = 0;
    bool free() const { return input <= 0 && output <= 0; }
    bool operator==(const Price&) const = default;
};

struct ProviderDef {
    std::string id;         // « nvidia_nim »
    std::string name;       // « NVIDIA NIM »
    ApiFormat format = ApiFormat::OpenAI;
    std::string baseUrl;    // OpenAI : jusqu'à /v1 inclus ; Anthropic : la racine (la passerelle ajoute /v1/messages)
    PlanKind plan = PlanKind::Free;
    bool needsKey = true;
    bool local = false;     // 127.0.0.1 : aucune donnée ne quitte la machine
    // Données : les offres gratuites de plusieurs fournisseurs peuvent servir à entraîner leurs modèles. Un projet
    // « confidentiel » n'est jamais envoyé à un compte marqué ainsi.
    bool mayTrainOnData = false;
    int maxTier = TierSonnet;  // niveau de Claude que ses modèles par défaut peuvent remplacer
    ModelMap models;
    Limits limits;          // limites indicatives de l'offre décrite
    Price price;            // prix indicatif (0 = gratuit)
    double monthlyPrice = 0;  // abonnement : prix mensuel indicatif ($)
    std::string keyHint;    // « nvapi-… »
    std::string keyUrl;     // page où créer une clé
    std::string blurb;      // une phrase : à quoi sert ce compte
    std::string limitsNote; // limites de l'offre, en clair
    bool custom = false;    // entrée « personnalisé » : URL et format à saisir
};

// Catalogue intégré, dans l'ordre d'affichage (Claude d'abord, puis gratuits, locaux, payants, personnalisés).
const std::vector<ProviderDef>& catalog();
const ProviderDef* findProvider(const std::string& id);

// Prix de référence de Claude par niveau ($ / Mtok), pour estimer l'économie réalisée sur un autre compte.
Price claudeReferencePrice(int tier);
double costOf(const Price& p, long long inputTokens, long long outputTokens);

}  // namespace prov
