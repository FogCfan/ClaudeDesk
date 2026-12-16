#pragma once
// Comptes d'IA de l'utilisateur (plusieurs par fournisseur), abonnements, et règles de routage.
// Enregistrés dans <données>/accounts.json ; les clés et jetons, eux, sont chiffrés à part
// (<données>/accounts/<id>.key, DPAPI sous Windows, 0600 ailleurs — comme api_key.bin).
#include <cstdint>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "providers/Catalog.h"

namespace prov {

// Identifiant réservé : la connexion du CLI (abonnement ou clé de l'environnement, selon Settings::authMode). Existe
// toujours, même si accounts.json est vide : c'est le comportement de ClaudeDesk avant les comptes.
inline constexpr const char* kDefaultClaudeAccount = "claude";

struct Account {
    std::string id;           // « nvidia-1 », stable (fichier de clé, journal)
    std::string provider;     // ProviderDef::id
    std::string label;        // « NVIDIA perso »
    bool enabled = true;
    // Surcharges du catalogue (vides / 0 = valeur du catalogue).
    std::string baseUrl;
    std::string format;       // "" = celui du fournisseur ; "openai" / "anthropic" pour un compte personnalisé
    ModelMap models;          // modèles du fournisseur pour chaque niveau de Claude
    int maxTier = 0;          // 0 = celui du fournisseur
    Limits limits;            // 0 = celles du catalogue
    bool limitsCustom = false;  // limites saisies par l'utilisateur (sinon : catalogue)
    PlanKind plan = PlanKind::Free;
    Price price;              // à l'usage : $ / Mtok (0 = catalogue)
    double monthlyBudget = 0; // à l'usage : plafond de dépenses par mois ($, 0 = aucun)
    std::string subscription; // id de l'abonnement qui paie ce compte ("" = aucun)
    int priority = 50;        // départage, 0 = d'abord … 100 = en dernier
    bool trusted = false;     // projets confidentiels acceptés (sinon : seulement si local)
    bool allowChat = true;    // proposé pour les conversations manuelles
    std::string note;
    int64_t createdAt = 0;

    // Valeurs effectives (surcharge, sinon catalogue).
    const ProviderDef* def() const { return findProvider(provider); }
    ApiFormat apiFormat() const;
    std::string effectiveBaseUrl() const;
    ModelMap effectiveModels() const;
    int effectiveMaxTier() const;
    Limits effectiveLimits() const;
    Price effectivePrice() const;
    bool isClaude() const { return apiFormat() == ApiFormat::ClaudeDirect; }
    bool isLocal() const;
    bool mayTrainOnData() const;
    bool usesGateway() const { return !isClaude(); }
    std::string displayName() const;  // label, sinon nom du fournisseur
};

enum class SubStatus { Active, Trial, Paused, Cancelled };
const char* subStatusId(SubStatus s);
SubStatus subStatusFromId(const std::string& id);
const char* subStatusLabel(SubStatus s);

struct Subscription {
    std::string id;
    std::string name;          // « Claude Pro », « GLM Coding Lite »
    std::string provider;      // ProviderDef::id (facultatif)
    double price = 0;          // par période, dans `currency`
    std::string currency = "€";
    int periodMonths = 1;      // 1 mensuel, 12 annuel
    int billingDay = 1;        // jour du mois du renouvellement (1..28)
    int64_t startedAt = 0;     // date de début (secondes Unix)
    int64_t endsAt = 0;        // résiliée / essai : date de fin (0 = sans)
    SubStatus status = SubStatus::Active;
    bool autoRenew = true;
    std::string note;

    double monthlyCost() const;                 // prix ramené au mois (0 si résiliée ou en pause)
    int64_t nextRenewal(int64_t now) const;     // prochaine échéance (0 = aucune)
    bool activeAt(int64_t now) const;
};

// Politique de routage : quelles tâches peuvent partir vers des comptes gratuits / moins chers.
enum class RoutingMode {
    Off,         // tout sur Claude (comportement d'avant les comptes)
    Balanced,    // économie : récaps et tâches simples (niveau Haiku) sur les comptes gratuits, le reste sur Claude
    Max,         // économie maximale : tout ce qu'un compte gratuit sait faire (jusqu'au niveau Sonnet) y part
};
const char* routingModeId(RoutingMode m);
RoutingMode routingModeFromId(const std::string& id);
const char* routingModeLabel(RoutingMode m);
const char* routingModeSummary(RoutingMode m);

struct RoutingPolicy {
    RoutingMode mode = RoutingMode::Off;
    bool recapsOnFree = true;      // récaps, synthèses : comptes gratuits d'abord
    bool chatOnFree = false;       // conversations manuelles « Automatique » : comptes gratuits si possible
    bool brainOnClaude = true;     // le cerveau de l'orchestrateur reste sur Claude (recommandé)
    bool fallbackToClaude = true;  // aucun compte gratuit disponible : la tâche part sur Claude (sinon elle attend)
    bool balanceClaude = true;     // plusieurs comptes Claude : le moins entamé d'abord
    double reserve = 0.10;         // marge gardée sur les quotas journaliers (10 % : on s'arrête à 90 %)
    double claudeCeiling = 0.90;   // un compte Claude au-delà de cette part de sa fenêtre de 5 h n'est plus choisi
    bool operator==(const RoutingPolicy&) const = default;
};

class AccountBook {
public:
    std::vector<Account> accounts;
    std::vector<Subscription> subscriptions;
    RoutingPolicy policy;
    int gatewayPort = 0;           // 0 = port libre choisi au lancement

    Account* find(const std::string& id);
    const Account* find(const std::string& id) const;
    Subscription* findSubscription(const std::string& id);
    const Subscription* findSubscription(const std::string& id) const;
    // Nouveau compte d'après le catalogue (id unique, valeurs du fournisseur) ; ajouté et renvoyé.
    Account& addFromProvider(const std::string& providerId, int64_t now);
    Subscription& addSubscription(const std::string& name, int64_t now);
    bool remove(const std::string& id);
    bool removeSubscription(const std::string& id);
    std::string uniqueId(const std::string& base) const;
    // Comptes « hors Claude » actifs : la passerelle n'a lieu d'être que s'il y en a.
    bool anyGatewayAccount() const;
    // Total mensuel des abonnements actifs, par devise (« 26 € + 20 $ »).
    std::string monthlyTotalText(int64_t now) const;
    double monthlyTotal(const std::string& currency, int64_t now) const;

    nlohmann::json toJson() const;
    void fromJson(const nlohmann::json& j);
    bool load(const std::string& path);
    bool save(const std::string& path) const;
};

void to_json(nlohmann::json& j, const Account& a);
void from_json(const nlohmann::json& j, Account& a);
void to_json(nlohmann::json& j, const Subscription& s);
void from_json(const nlohmann::json& j, Subscription& s);

}  // namespace prov
