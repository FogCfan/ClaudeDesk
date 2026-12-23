#include "providers/Hub.h"

#include <thread>

#include "claude/ChildEnv.h"
#include "util/Paths.h"
#include "util/Strings.h"

namespace prov {

Hub::Hub() : gateway_(std::make_unique<Gateway>(ledger_)), shared_(std::make_shared<Shared>()) {}

Hub::~Hub() { shutdown(); }

std::string Hub::keyPath(const std::string& accountId) const {
    return util::pathToUtf8(util::pathFromUtf8(dataDir_) / "accounts" / (util::sanitizeFileName(accountId) + ".key"));
}

void Hub::init(const std::string& dataDir, claude::UsageTracker* defaultUsage) {
    dataDir_ = dataDir;
    defaultUsage_ = defaultUsage;
    bookPath_ = util::pathToUtf8(util::pathFromUtf8(dataDir) / "accounts.json");
    ledgerPath_ = util::pathToUtf8(util::pathFromUtf8(dataDir) / "accounts-usage.json");
    book_.load(bookPath_);
    ledger_.load(ledgerPath_);
    keys_.clear();
    for (const Account& a : book_.accounts) {
        std::string k = claude::loadApiKey(keyPath(a.id));
        if (!k.empty()) keys_[a.id] = k;
        if (a.isClaude()) {
            claude::UsageTracker& u = claudeUsage_[a.id];
            u.load(util::pathToUtf8(util::pathFromUtf8(dataDir) / "accounts" / (util::sanitizeFileName(a.id) + ".usage.json")));
        }
    }
    gateway_->setReserve(book_.policy.reserve);
    syncGateway();
    // La passerelle démarre dès qu'un compte en a besoin (sinon : rien n'écoute).
    if (book_.anyGatewayAccount()) ensureGateway(nullptr);
}

void Hub::shutdown() {
    if (!dataDir_.empty()) saveNow();
    if (gateway_) gateway_->stop();
}

void Hub::saveNow() {
    if (dataDir_.empty()) return;
    if (bookDirty_) {
        book_.save(bookPath_);
        bookDirty_ = false;
    }
    if (ledger_.dirty()) ledger_.save(ledgerPath_, util::nowUnix());
    for (auto& [id, u] : claudeUsage_)
        if (u.dirty) {
            u.save(util::pathToUtf8(util::pathFromUtf8(dataDir_) / "accounts" / (util::sanitizeFileName(id) + ".usage.json")));
            u.dirty = false;
        }
}

void Hub::changed() {
    bookDirty_ = true;
    gateway_->setReserve(book_.policy.reserve);
    syncGateway();
    if (book_.anyGatewayAccount()) ensureGateway(nullptr);
}

void Hub::syncGateway() { gateway_->setAccounts(book_.accounts, keys_); }

bool Hub::ensureGateway(std::string* error) {
    if (gateway_->running()) return true;
    std::string err;
    if (gateway_->start(book_.gatewayPort, &err)) return true;
    if (book_.gatewayPort > 0 && gateway_->start(0, &err)) return true;  // port imposé occupé : un port libre
    if (error) *error = "passerelle locale impossible à démarrer : " + err;
    return false;
}

void Hub::tick(int64_t now) {
    for (GatewayEvent& e : gateway_->drainEvents()) {
        events_.push_front(std::move(e));
        if (events_.size() > 400) events_.pop_back();
    }
    bool usageDirty = false;
    for (auto& [id, u] : claudeUsage_) usageDirty |= u.dirty;
    if ((bookDirty_ || ledger_.dirty() || usageDirty) && now - lastSave_ >= 5) {
        saveNow();
        lastSave_ = now;
    }
}

// --- Clés ---------------------------------------------------------------------------------------------------------

bool Hub::setKey(const std::string& accountId, const std::string& key, std::string* error) {
    std::string k = util::trim(key);
    if (!claude::saveApiKey(keyPath(accountId), k, error)) return false;
    if (k.empty()) keys_.erase(accountId);
    else keys_[accountId] = k;
    ledger_.clearCooldown(accountId);  // nouvelle clé : on retente aussitôt
    syncGateway();
    return true;
}

std::string Hub::key(const std::string& accountId) const {
    auto it = keys_.find(accountId);
    return it == keys_.end() ? std::string() : it->second;
}

bool Hub::hasKey(const std::string& accountId) const { return keys_.count(accountId) > 0; }

std::string Hub::maskedKey(const std::string& accountId) const {
    auto it = keys_.find(accountId);
    return it == keys_.end() ? std::string() : claude::maskApiKey(it->second);
}

std::string Hub::unusableReason(const Account& a) const {
    if (!a.enabled) return "désactivé";
    const ProviderDef* d = a.def();
    if (!d) return "fournisseur inconnu";
    if (d->custom && a.effectiveBaseUrl().empty()) return "adresse du service à renseigner";
    if (a.isClaude()) {
        // Un second abonnement Claude passe par un jeton « claude setup-token » ; sans jeton, il ferait doublon avec
        // la connexion du CLI.
        if (!hasKey(a.id)) return a.provider == "claude_sub" ? "code de connexion (claude setup-token) à renseigner" : "clé à renseigner";
        return {};
    }
    if (d->needsKey && !hasKey(a.id)) return "clé à renseigner";
    if (a.effectiveModels().empty()) return "modèles à choisir";
    return {};
}

bool Hub::usable(const Account& a) const { return unusableReason(a).empty(); }

// --- Routage ------------------------------------------------------------------------------------------------------

std::vector<ClaudeAccountState> Hub::claudeStates(int64_t now) const {
    std::vector<ClaudeAccountState> out;
    auto fill = [&](const std::string& id, const claude::UsageTracker* u, bool subscription, bool usable) {
        ClaudeAccountState s;
        s.id = id;
        s.subscription = subscription;
        s.usable = usable;
        if (u) {
            if (const claude::RateWindow* w = u->find("five_hour")) s.fiveHour = w->current(now);
            if (const claude::RateWindow* w = u->find("seven_day")) s.week = w->current(now);
        }
        out.push_back(s);
    };
    // Le compte par défaut : abonnement si une fenêtre de 5 h a été mesurée (sinon : clé API probable).
    bool defSub = defaultUsage_ && (defaultUsage_->find("five_hour") || !defaultUsage_->subscription.empty());
    fill(kDefaultClaudeAccount, defaultUsage_, defSub || !defaultUsage_, true);
    for (const Account& a : book_.accounts) {
        if (!a.isClaude()) continue;
        auto it = claudeUsage_.find(a.id);
        fill(a.id, it == claudeUsage_.end() ? nullptr : &it->second, a.provider == "claude_sub", usable(a));
    }
    return out;
}

RouteDecision Hub::route(const RouteRequest& req, int64_t now) {
    // Comptes inutilisables (clé manquante…) : invisibles pour le routeur.
    AccountBook view = book_;
    for (Account& a : view.accounts)
        if (!usable(a)) a.enabled = false;
    return router_.decide(req, view, ledger_, claudeStates(now), now);
}

RouteDecision Hub::decisionFor(const std::string& accountId) const {
    RouteDecision d;
    const Account* a = book_.find(accountId);
    if (!a || accountId == kDefaultClaudeAccount) {
        d.account = kDefaultClaudeAccount;
        d.reason = "Claude — choisi";
        return d;
    }
    d.account = a->id;
    d.reason = a->displayName() + " — choisi";
    if (a->usesGateway()) {
        d.viaGateway = true;
        d.chain = {a->id};
    }
    return d;
}

std::string Hub::accountName(const std::string& accountId) const {
    if (accountId.empty() || accountId == kDefaultClaudeAccount) return "Claude";
    const Account* a = book_.find(accountId);
    return a ? a->displayName() : accountId;
}

std::vector<claude::EnvOverride> Hub::environmentFor(const RouteDecision& d, const std::string& routeKey,
                                                     const std::string& label, std::string* error) {
    using claude::EnvOverride;
    if (d.viaGateway && !d.chain.empty()) {
        if (!ensureGateway(error)) return {};
        RouteSpec spec;
        spec.accounts = d.chain;
        spec.tierHint = d.tier;
        spec.label = label;
        std::string id;
        if (auto it = routes_.find(routeKey); it != routes_.end() && gateway_->hasRoute(it->second)) {
            id = it->second;
            gateway_->updateRoute(id, spec);
        } else {
            id = gateway_->addRoute(spec);
            routes_[routeKey] = id;
        }
        return {
            {"ANTHROPIC_BASE_URL", gateway_->routeUrl(id)},
            {"ANTHROPIC_AUTH_TOKEN", gateway_->secret()},
            {"ANTHROPIC_API_KEY", std::nullopt},
            {"CLAUDE_CODE_OAUTH_TOKEN", std::nullopt},
            // Pas de télémétrie ni de vérifications annexes vers Anthropic pour une conversation servie ailleurs.
            {"CLAUDE_CODE_DISABLE_NONESSENTIAL_TRAFFIC", "1"},
        };
    }
    if (d.account.empty() || d.account == kDefaultClaudeAccount) return {};
    const Account* a = book_.find(d.account);
    if (!a || !a->isClaude()) return {};
    std::string k = key(a->id);
    if (k.empty()) {
        if (error) *error = "« " + a->displayName() + " » n'a pas de jeton : le compte Claude par défaut répond.";
        return {};
    }
    if (a->provider == "claude_sub")
        return {{"CLAUDE_CODE_OAUTH_TOKEN", k},
                {"ANTHROPIC_API_KEY", std::nullopt},
                {"ANTHROPIC_AUTH_TOKEN", std::nullopt},
                {"ANTHROPIC_BASE_URL", std::nullopt}};
    return {{"ANTHROPIC_API_KEY", k},
            {"ANTHROPIC_AUTH_TOKEN", std::nullopt},
            {"CLAUDE_CODE_OAUTH_TOKEN", std::nullopt},
            {"ANTHROPIC_BASE_URL", std::nullopt}};
}

void Hub::releaseRoute(const std::string& routeKey) {
    auto it = routes_.find(routeKey);
    if (it == routes_.end()) return;
    gateway_->removeRoute(it->second);
    routes_.erase(it);
}

std::string Hub::servingAccount(const std::string& routeKey) const {
    auto it = routes_.find(routeKey);
    return it == routes_.end() ? std::string() : gateway_->currentAccount(it->second);
}

// --- Comptes Claude -----------------------------------------------------------------------------------------------

claude::UsageTracker* Hub::claudeUsage(const std::string& accountId) {
    if (accountId.empty() || accountId == kDefaultClaudeAccount) return defaultUsage_;
    const Account* a = book_.find(accountId);
    if (!a || !a->isClaude()) return nullptr;
    return &claudeUsage_[accountId];
}

const claude::UsageTracker* Hub::claudeUsage(const std::string& accountId) const {
    if (accountId.empty() || accountId == kDefaultClaudeAccount) return defaultUsage_;
    auto it = claudeUsage_.find(accountId);
    return it == claudeUsage_.end() ? nullptr : &it->second;
}

void Hub::recordClaudeTurn(const std::string& accountId, double costUsd, long long in, long long out, bool apiBilling,
                           int64_t now, const std::string& model) {
    UsageRecord r;
    r.time = now;
    r.inputTokens = in;
    r.outputTokens = out;
    r.equivUsd = costUsd;                 // le CLI calcule le coût au tarif public de Claude
    r.costUsd = apiBilling ? costUsd : 0;  // abonnement : déjà payé
    r.model = model;
    ledger_.record(accountId.empty() ? kDefaultClaudeAccount : accountId, r);
}

// --- Journal ------------------------------------------------------------------------------------------------------

void Hub::logDecision(const std::string& who, const RouteDecision& d, int64_t now) {
    DecisionLog l;
    l.time = now;
    l.who = who;
    l.account = d.account;
    l.text = d.reason;
    l.economized = d.economized;
    decisions_.push_front(std::move(l));
    if (decisions_.size() > 300) decisions_.pop_back();
}

void Hub::logError(const std::string& who, const std::string& text, int64_t now) {
    DecisionLog l;
    l.time = now;
    l.who = who;
    l.text = text;
    l.error = true;
    decisions_.push_front(std::move(l));
    if (decisions_.size() > 300) decisions_.pop_back();
}

// --- Outils -------------------------------------------------------------------------------------------------------

void Hub::startProbe(const std::string& accountId, const std::string& model) {
    const Account* a = book_.find(accountId);
    if (!a) return;
    Account copy = *a;
    std::string k = key(accountId);
    std::string m = !model.empty() ? model : copy.effectiveModels().forTier(TierHaiku);
    auto sh = shared_;
    {
        std::lock_guard lock(sh->mutex);
        ProbeState& p = sh->probes[accountId];
        if (p.running) return;
        p = ProbeState{};
        p.running = true;
        p.at = util::nowUnix();
    }
    std::thread([sh, copy, k, m, accountId] {
        std::string err;
        double secs = 0;
        std::string text = m.empty() ? std::string() : Gateway::probe(copy, k, m, err, secs);
        if (m.empty()) err = "aucun modèle configuré";
        std::lock_guard lock(sh->mutex);
        ProbeState& p = sh->probes[accountId];
        p.running = false;
        p.done = true;
        p.ok = !text.empty();
        p.text = text;
        p.error = err;
        p.seconds = secs;
    }).detach();
}

void Hub::startModelList(const std::string& accountId) {
    const Account* a = book_.find(accountId);
    if (!a) return;
    Account copy = *a;
    std::string k = key(accountId);
    auto sh = shared_;
    {
        std::lock_guard lock(sh->mutex);
        ProbeState& p = sh->models[accountId];
        if (p.running) return;
        p = ProbeState{};
        p.running = true;
        p.at = util::nowUnix();
    }
    std::thread([sh, copy, k, accountId] {
        std::string err;
        std::vector<std::string> models = Gateway::listModels(copy, k, err);
        std::lock_guard lock(sh->mutex);
        ProbeState& p = sh->models[accountId];
        p.running = false;
        p.done = true;
        p.ok = err.empty();
        p.error = err;
        p.models = std::move(models);
    }).detach();
}

ProbeState Hub::probeState(const std::string& accountId) const {
    std::lock_guard lock(shared_->mutex);
    auto it = shared_->probes.find(accountId);
    return it == shared_->probes.end() ? ProbeState{} : it->second;
}

ProbeState Hub::modelListState(const std::string& accountId) const {
    std::lock_guard lock(shared_->mutex);
    auto it = shared_->models.find(accountId);
    return it == shared_->models.end() ? ProbeState{} : it->second;
}

double Hub::savedThisMonth(int64_t now) const {
    std::vector<std::string> claudeIds = {kDefaultClaudeAccount};
    for (const Account& a : book_.accounts)
        if (a.isClaude()) claudeIds.push_back(a.id);
    return ledger_.savedThisMonth(now, claudeIds);
}

double Hub::spentThisMonth(int64_t now) const { return ledger_.spentThisMonth(now); }

}  // namespace prov
