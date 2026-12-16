#pragma once
// Usage de chaque compte : requêtes, jetons, dépenses, équivalent Claude (économie réalisée), santé (refus, attente).
//
// Alimenté par la passerelle (threads de connexion) et par l'application (tours des comptes Claude) : toutes les
// méthodes sont protégées par un verrou. Enregistré dans <données>/accounts-usage.json : le détail des requêtes est
// gardé 2 jours (débit par minute, quotas du jour), les totaux par jour 400 jours.
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "providers/Accounts.h"

namespace prov {

struct UsageRecord {
    int64_t time = 0;
    long long inputTokens = 0, outputTokens = 0, cacheReadTokens = 0;
    double costUsd = 0;    // dépense réelle (compte à l'usage) ; 0 pour un compte gratuit, local ou un abonnement
    double equivUsd = 0;   // ce que la même requête aurait coûté sur Claude (prix public du niveau demandé)
    bool ok = true;
    int status = 0;        // code HTTP de l'amont (0 = inconnu)
    std::string model;     // modèle réellement utilisé
};

struct DayTotals {
    int64_t day = 0;  // début du jour (heure locale)
    int requests = 0, errors = 0;
    long long inputTokens = 0, outputTokens = 0;
    double costUsd = 0, equivUsd = 0;
    void add(const UsageRecord& r);
};

struct Health {
    int64_t cooldownUntil = 0;  // refus de l'amont (429…) : ne plus choisir ce compte avant cette date
    bool rateLimited = false;   // la pause vient d'un refus de débit (429) : elle vaut la peine d'être attendue
    std::string lastError;
    int64_t lastErrorAt = 0;
    int consecutiveErrors = 0;
    int64_t lastOkAt = 0;
    int inFlight = 0;           // requêtes en cours (non enregistré)
    std::string lastModel;
};

// Disponibilité d'un compte pour une nouvelle requête.
struct Availability {
    bool ok = true;
    std::string reason;     // « 40 req/min atteint », « quota du jour à 92 % », « en attente après refus (429) »…
    int64_t retryAt = 0;    // quand réessayer (0 = inconnu / pas avant demain)
    double dayFraction = 0; // part du quota journalier consommée (requêtes ou jetons, la plus forte), 0 si sans quota
    double monthFraction = 0;  // part du budget mensuel ($) consommée, 0 si sans budget
};

class Ledger {
public:
    void record(const std::string& account, const UsageRecord& r);
    // Refus de l'amont : pause du compte jusqu'à `until`.
    // `rateLimit` : refus de débit (429) — une requête peut attendre la fin de cette pause (Availability::retryAt) ;
    // sinon (panne, clé refusée…) le compte est simplement écarté jusqu'à la fin de la pause.
    void setCooldown(const std::string& account, int64_t until, const std::string& why, int64_t now, bool rateLimit = false);
    void clearCooldown(const std::string& account);
    // Équivalent Claude d'un tour servi par ce compte : le coût que la CLI calcule elle-même au tarif public du modèle
    // Claude demandé (`total_cost_usd`). Ajouté au jour, sans compter de requête.
    void addEquivalent(const std::string& account, int64_t time, double usd);
    void noteError(const std::string& account, const std::string& why, int64_t now);

    // Requêtes en cours (plafond de simultanéité) ; acquire renvoie false si `max` est atteint (max ≤ 0 = sans plafond).
    bool acquire(const std::string& account, int max);
    void release(const std::string& account);

    Availability check(const Account& a, int64_t now, double reserve, long long estTokens = 0) const;

    // Lectures (copie, sous verrou).
    Health health(const std::string& account) const;
    int requestsSince(const std::string& account, int64_t t) const;
    long long tokensSince(const std::string& account, int64_t t) const;
    DayTotals day(const std::string& account, int64_t now) const;        // aujourd'hui
    DayTotals month(const std::string& account, int64_t now) const;      // mois civil en cours (cumul)
    DayTotals total(const std::string& account) const;                   // depuis le début
    std::vector<DayTotals> days(const std::string& account, int count, int64_t now) const;  // du plus ancien au plus récent
    // Tous comptes hors `exclude` (le compte Claude par défaut, en général) : économie réalisée ce mois.
    double savedThisMonth(int64_t now, const std::vector<std::string>& claudeAccounts) const;
    double spentThisMonth(int64_t now) const;
    std::vector<std::string> accountsWithData() const;

    bool dirty() const;
    void clearDirty();
    nlohmann::json toJson(int64_t now) const;
    void fromJson(const nlohmann::json& j);
    bool load(const std::string& path);
    bool save(const std::string& path, int64_t now);

private:
    struct Book {
        std::vector<UsageRecord> recent;  // 2 jours
        std::map<int64_t, DayTotals> byDay;
        DayTotals all;
        Health health;
    };
    mutable std::mutex mutex_;
    std::map<std::string, Book> books_;
    bool dirty_ = false;
    void prune(Book& b, int64_t now);
};

}  // namespace prov
