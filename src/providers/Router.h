#pragma once
// Routage : à quel compte confier une conversation ou une tâche, selon la politique (économie), le niveau de Claude
// demandé, la confidentialité du projet et la disponibilité réelle de chaque compte (quotas, budgets, pauses).
//
// Principe : les forfaits PAYANTS (Claude en tête) sont réservés à ce qui en a besoin ; tout ce qu'un compte gratuit
// sait faire y part tant qu'il a de la marge, avec des secours dans l'ordre (gratuits, locaux, puis payants à budget).
#include <cstdint>
#include <string>
#include <vector>

#include "providers/Accounts.h"
#include "providers/Ledger.h"

namespace prov {

enum class Role { Chat, Agent, Brain, Recap, Designer };
const char* roleLabel(Role r);

struct RouteRequest {
    Role role = Role::Chat;
    std::string model;     // modèle Claude demandé (alias ou id ; "" = défaut du rôle)
    std::string effort;
    // Choix explicite : "" ou "auto" = la politique décide ; "claude" ; "gratuit" (comptes gratuits et locaux) ;
    // "local" ; sinon l'id ou le libellé d'un compte.
    std::string lane;
    bool sensitive = false;      // projet confidentiel : jamais vers un compte qui peut entraîner ses modèles
    long long contextTokens = 0; // taille actuelle de la conversation (comptes à petit contexte écartés)
};

struct ClaudeAccountState {
    std::string id;           // kDefaultClaudeAccount ou id d'un compte Claude
    double fiveHour = -1;     // part de la fenêtre de 5 h (0..1, -1 = inconnue)
    double week = -1;
    bool subscription = true; // abonnement (sinon clé API, payée au jeton)
    bool usable = true;       // connecté / clé présente
};

struct RouteDecision {
    std::string account = kDefaultClaudeAccount;  // compte principal
    std::vector<std::string> chain;  // passerelle : comptes dans l'ordre d'essai (le principal en tête)
    bool viaGateway = false;
    int tier = TierSonnet;
    bool economized = false;  // parti ailleurs que sur Claude grâce à la politique
    std::string reason;       // en clair, pour le journal et les infobulles
};

class Router {
public:
    RouteDecision decide(const RouteRequest& req, const AccountBook& book, const Ledger& ledger,
                         const std::vector<ClaudeAccountState>& claude, int64_t now) const;

    // Comptes hors Claude utilisables pour ce niveau, triés (gratuits d'abord, puis locaux, abonnements, payants
    // à budget ; priorité ; marge). `onlyAvailable` : seulement ceux qui peuvent répondre maintenant.
    std::vector<std::string> gatewayCandidates(const RouteRequest& req, int tier, const AccountBook& book,
                                               const Ledger& ledger, int64_t now, bool onlyAvailable,
                                               std::vector<std::string>* skipped = nullptr) const;
    std::string pickClaude(const AccountBook& book, const std::vector<ClaudeAccountState>& claude, double ceiling,
                           bool balance, std::string* why = nullptr) const;
    static int defaultTier(Role r);
    // Le rôle et le niveau peuvent-ils partir hors de Claude selon la politique ?
    static bool eligible(const RouteRequest& req, int tier, const RoutingPolicy& p, std::string* why = nullptr);
};

}  // namespace prov
