#pragma once
// Dépenses faites avec une clé API : crédit disponible, plafonds (jour, mois) et alertes.
//
// Une clé API ordinaire ne donne accès à aucun solde (seule l'Admin API, avec une clé « sk-ant-admin… », expose les
// coûts) : ClaudeDesk compte donc lui-même, tour par tour, le coût que le CLI renvoie (`total_cost_usd`,
// `model_usage_since_last_result`), uniquement quand la facturation en service est la clé API. Le crédit est le solde
// saisi par l'utilisateur (ex. 50 $) ; la part utilisée = dépenses depuis cette saisie.
#include <cstdint>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace claude {

// Plafonds choisis par l'utilisateur (settings.json). 0 = aucun.
struct ApiLimits {
    double daily = 0;     // $ par jour (heure locale)
    double monthly = 0;   // $ par mois civil
    int alertPct = 80;    // avertissement à ce pourcentage d'un plafond ou du crédit
    bool block = true;    // plafond atteint : les nouveaux messages demandent confirmation
    nlohmann::json toJson() const;
    void fromJson(const nlohmann::json& j);
    bool operator==(const ApiLimits&) const = default;
};

struct ApiSpend {
    int64_t time = 0;
    double usd = 0;
};

// Journal des dépenses (usage.json).
class ApiLedger {
public:
    std::vector<ApiSpend> entries;  // détail, gardé 400 jours
    double total = 0;               // depuis le début, jamais élagué
    double creditAmount = 0;        // solde saisi (0 = inconnu)
    double creditBaseline = 0;      // `total` au moment de la saisie
    int64_t creditSetAt = 0;

    void add(int64_t t, double usd);
    // Nouveau solde (ex. après une recharge sur la console) : la part utilisée repart de 0.
    void setCredit(double amount, int64_t now);
    double creditUsed() const;
    double creditLeft() const;                 // creditAmount − creditUsed (≥ 0) ; 0 si pas de crédit
    double creditFraction() const;             // 0..1+ ; 0 si pas de crédit
    double spentSince(int64_t t) const;
    double spentToday(int64_t now) const;
    double spentThisMonth(int64_t now) const;

    nlohmann::json toJson() const;
    void fromJson(const nlohmann::json& j);
};

int64_t startOfLocalDay(int64_t t);
int64_t startOfLocalMonth(int64_t t);

enum class ApiLimitLevel { Ok, Warning, Reached };

struct ApiLimitState {
    ApiLimitLevel level = ApiLimitLevel::Ok;
    std::string reason;    // « Crédit épuisé (50,00 $) », « Plafond du jour atteint : 5,12 $ / 5,00 $ »…
    double worst = 0;      // la plus forte des parts (crédit, jour, mois), 0..1+
};

// État par rapport au crédit et aux plafonds. Le crédit compte comme un plafond.
ApiLimitState evaluateApiLimits(const ApiLedger& ledger, const ApiLimits& limits, int64_t now);

}  // namespace claude
