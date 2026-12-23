#include "providers/Router.h"

#include <algorithm>

#include "util/Strings.h"

namespace prov {

const char* roleLabel(Role r) {
    switch (r) {
        case Role::Agent: return "agent";
        case Role::Brain: return "orchestrateur";
        case Role::Recap: return "résumé";
        case Role::Designer: return "Designer";
        default: return "conversation";
    }
}

int Router::defaultTier(Role r) {
    switch (r) {
        case Role::Brain:
        case Role::Designer: return TierOpus;
        case Role::Recap: return TierHaiku;
        default: return TierSonnet;
    }
}

bool Router::eligible(const RouteRequest& req, int tier, const RoutingPolicy& p, std::string* why) {
    auto no = [&](const char* w) {
        if (why) *why = w;
        return false;
    };
    if (p.mode == RoutingMode::Off) return no("politique « Claude seulement »");
    switch (req.role) {
        case Role::Brain:
            if (p.brainOnClaude) return no("le cerveau de l'orchestrateur reste sur Claude");
            break;
        case Role::Designer: return no("le Designer reste sur Claude");
        case Role::Recap:
            if (!p.recapsOnFree) return no("résumés sur Claude (réglage)");
            return true;
        case Role::Chat:
            if (!p.chatOnFree) return no("conversations manuelles sur Claude (réglage)");
            break;
        default: break;
    }
    const std::string e = util::toLower(req.effort);
    const bool heavyEffort = e == "high" || e == "xhigh" || e == "max";
    int maxTier = p.mode == RoutingMode::Max ? TierSonnet : TierHaiku;
    if (tier > maxTier)
        return no(p.mode == RoutingMode::Max ? "niveau Opus demandé : réservé à Claude"
                                             : "niveau Sonnet ou plus : Claude (passer en « Économie max » pour l'ouvrir)");
    if (heavyEffort && p.mode != RoutingMode::Max) return no("réflexion élevée : raisonnement confié à Claude");
    return true;
}

namespace {
int planRank(PlanKind k) {
    switch (k) {
        case PlanKind::Free: return 0;
        case PlanKind::Local: return 1;
        case PlanKind::Subscription: return 2;
        default: return 3;
    }
}
}  // namespace

std::vector<std::string> Router::gatewayCandidates(const RouteRequest& req, int tier, const AccountBook& book,
                                                   const Ledger& ledger, int64_t now, bool onlyAvailable,
                                                   std::vector<std::string>* skipped) const {
    struct Cand {
        const Account* a;
        bool available;
        double load;
    };
    std::vector<Cand> c;
    const std::string lane = util::toLower(util::trim(req.lane));
    for (const Account& a : book.accounts) {
        if (!a.enabled || !a.usesGateway()) continue;
        auto skip = [&](const std::string& why) {
            if (skipped) skipped->push_back(a.displayName() + " : " + why);
        };
        if (lane == "local" && !a.isLocal()) continue;
        if (a.effectiveMaxTier() < tier) {
            skip(std::string("niveau ") + tierLabel(a.effectiveMaxTier()) + " max");
            continue;
        }
        if (req.sensitive && !a.isLocal() && (!a.trusted || a.mayTrainOnData())) {
            skip("projet confidentiel");
            continue;
        }
        if (req.role == Role::Chat && !a.allowChat) continue;
        // Un compte payant à l'usage ne part en automatique qu'avec un budget mensuel fixé par l'utilisateur.
        if (a.plan == PlanKind::PayAsYouGo && a.monthlyBudget <= 0 && lane != "gratuit") {
            skip("payant sans budget mensuel");
            continue;
        }
        if (lane == "gratuit" && a.plan != PlanKind::Free && a.plan != PlanKind::Local) continue;
        if (a.effectiveModels().forTier(tier).empty()) {
            skip("aucun modèle configuré");
            continue;
        }
        Availability av = ledger.check(a, now, book.policy.reserve, req.contextTokens);
        if (!av.ok) skip(av.reason);
        if (onlyAvailable && !av.ok) continue;
        c.push_back({&a, av.ok, std::max(av.dayFraction, av.monthFraction)});
    }
    std::stable_sort(c.begin(), c.end(), [](const Cand& x, const Cand& y) {
        if (x.available != y.available) return x.available;
        int rx = planRank(x.a->plan), ry = planRank(y.a->plan);
        if (rx != ry) return rx < ry;
        if (x.a->priority != y.a->priority) return x.a->priority < y.a->priority;
        return x.load < y.load;  // le moins entamé d'abord : répartit la charge entre comptes équivalents
    });
    std::vector<std::string> ids;
    for (const Cand& x : c) ids.push_back(x.a->id);
    return ids;
}

std::string Router::pickClaude(const AccountBook& book, const std::vector<ClaudeAccountState>& claude, double ceiling,
                               bool balance, std::string* why) const {
    // Abonnements d'abord (déjà payés), sous le plafond, le moins entamé ; puis clés API ; sinon le compte par défaut.
    const ClaudeAccountState* best = nullptr;
    auto enabled = [&](const ClaudeAccountState& s) {
        if (s.id == kDefaultClaudeAccount) return true;
        const Account* a = book.find(s.id);
        return a && a->enabled && a->isClaude();
    };
    for (const ClaudeAccountState& s : claude) {
        if (!s.usable || !s.subscription || !enabled(s)) continue;
        if (s.fiveHour >= ceiling || s.week >= 0.98) continue;
        if (!best) {
            best = &s;
            if (!balance) break;
            continue;
        }
        if (balance && s.fiveHour >= 0 && (best->fiveHour < 0 || s.fiveHour < best->fiveHour)) best = &s;
    }
    if (best) {
        if (why && best->fiveHour >= 0)
            *why = "session de 5 h à " + std::to_string((int)(best->fiveHour * 100 + 0.5)) + " %";
        return best->id;
    }
    bool cappedSub = false;  // un abonnement existe mais il est au plafond
    for (const ClaudeAccountState& s : claude)
        if (s.usable && s.subscription && enabled(s)) cappedSub = true;
    for (const ClaudeAccountState& s : claude)
        if (s.usable && !s.subscription && enabled(s)) {
            if (why) *why = cappedSub ? "abonnements à la limite : clé API"
                            : s.id == kDefaultClaudeAccount ? "compte Claude par défaut"
                                                            : "clé API";
            return s.id;
        }
    if (why) *why = "compte Claude par défaut";
    return kDefaultClaudeAccount;
}

RouteDecision Router::decide(const RouteRequest& req, const AccountBook& book, const Ledger& ledger,
                             const std::vector<ClaudeAccountState>& claude, int64_t now) const {
    RouteDecision d;
    int tier = tierOfModel(req.model);
    if (tier == TierNone) tier = defaultTier(req.role);
    d.tier = tier;
    const RoutingPolicy& p = book.policy;
    const std::string lane = util::trim(req.lane);
    const std::string laneLow = util::toLower(lane);

    auto toClaude = [&](const std::string& why) {
        std::string w;
        d.account = pickClaude(book, claude, p.claudeCeiling, p.balanceClaude, &w);
        d.viaGateway = false;
        d.chain.clear();
        std::string name = d.account == kDefaultClaudeAccount ? "Claude"
                           : book.find(d.account)                ? book.find(d.account)->displayName()
                                                                 : d.account;
        d.reason = name + " — " + why + (w.empty() ? "" : " (" + w + ")");
        return d;
    };
    auto toGateway = [&](const std::vector<std::string>& chain, const std::string& why) {
        d.chain = chain;
        d.account = chain.front();
        d.viaGateway = true;
        d.economized = true;
        const Account* a = book.find(d.account);
        d.reason = (a ? a->displayName() : d.account) + " — " + why;
        if (chain.size() > 1) d.reason += " (+" + std::to_string(chain.size() - 1) + " secours)";
        return d;
    };

    // 1. Choix explicite d'un compte.
    if (!lane.empty() && laneLow != "auto" && laneLow != "claude" && laneLow != "gratuit" && laneLow != "free" &&
        laneLow != "local") {
        const Account* a = book.find(lane);
        if (!a)
            for (const Account& x : book.accounts)
                if (util::toLower(x.displayName()) == laneLow || util::toLower(x.provider) == laneLow) {
                    a = &x;
                    break;
                }
        if (lane == kDefaultClaudeAccount) return toClaude("choisi");
        if (a && a->enabled) {
            if (a->isClaude()) {
                d.account = a->id;
                d.reason = a->displayName() + " — choisi";
                return d;
            }
            if (req.sensitive && !a->isLocal() && (!a->trusted || a->mayTrainOnData()))
                return toClaude("« " + a->displayName() + " » refusé : projet confidentiel");
            return toGateway({a->id}, "choisi");
        }
        return toClaude("compte « " + lane + " » introuvable ou désactivé");
    }
    if (laneLow == "claude") return toClaude("demandé");

    // 2. Comptes gratuits demandés, ou politique d'économie.
    bool wantFree = laneLow == "gratuit" || laneLow == "free" || laneLow == "local";
    std::string why;
    if (!wantFree && !eligible(req, tier, p, &why)) return toClaude(why);
    RouteRequest r = req;
    if (laneLow == "free") r.lane = "gratuit";
    std::vector<std::string> skipped;
    std::vector<std::string> chain = gatewayCandidates(r, wantFree ? std::min<int>(tier, TierSonnet) : tier, book, ledger, now,
                                                       false, &skipped);
    std::vector<std::string> available = gatewayCandidates(r, wantFree ? std::min<int>(tier, TierSonnet) : tier, book, ledger,
                                                           now, true);
    if (available.empty()) {
        if (p.fallbackToClaude || chain.empty()) {
            std::string w = chain.empty() ? "aucun compte gratuit adapté" : "comptes gratuits indisponibles";
            if (!skipped.empty()) w += " — " + skipped.front();
            return toClaude(w);
        }
        return toGateway(chain, "en attente d'un compte gratuit (secours Claude désactivé)");
    }
    const Account* first = book.find(available.front());
    std::string label = std::string("niveau ") + tierLabel(tier) + " → " + planKindLabel(first ? first->plan : PlanKind::Free);
    return toGateway(chain, wantFree ? "comptes gratuits demandés" : label);
}

}  // namespace prov
