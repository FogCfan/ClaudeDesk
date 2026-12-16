#include "providers/Accounts.h"

#include <algorithm>
#include <ctime>
#include <map>

#include "util/Paths.h"
#include "util/Strings.h"

using nlohmann::json;

namespace prov {

// --- Account ------------------------------------------------------------------------------------------------------

ApiFormat Account::apiFormat() const {
    const ProviderDef* d = def();
    if (d && !d->custom) return d->format;
    if (!format.empty()) return apiFormatFromId(format);
    return d ? d->format : ApiFormat::OpenAI;
}

std::string Account::effectiveBaseUrl() const {
    std::string u = util::trim(baseUrl);
    if (u.empty() && def()) u = def()->baseUrl;
    while (!u.empty() && u.back() == '/') u.pop_back();
    return u;
}

ModelMap Account::effectiveModels() const {
    ModelMap m = models;
    if (const ProviderDef* d = def()) {
        if (m.empty()) return d->models;
    }
    return m;
}

int Account::effectiveMaxTier() const {
    if (maxTier > 0) return maxTier;
    return def() ? def()->maxTier : TierHaiku;
}

Limits Account::effectiveLimits() const {
    if (limitsCustom || !def()) return limits;
    return def()->limits;
}

Price Account::effectivePrice() const {
    if (!price.free()) return price;
    if (plan == PlanKind::Free || plan == PlanKind::Local) return {};
    return def() ? def()->price : Price{};
}

bool Account::isLocal() const {
    if (def() && def()->local) return true;
    std::string u = util::toLower(effectiveBaseUrl());
    return util::startsWith(u, "http://127.0.0.1") || util::startsWith(u, "http://localhost");
}

bool Account::mayTrainOnData() const { return def() ? def()->mayTrainOnData : false; }

std::string Account::displayName() const {
    if (!util::trim(label).empty()) return label;
    return def() ? def()->name : provider;
}

void to_json(json& j, const Account& a) {
    j = json{{"id", a.id},
             {"provider", a.provider},
             {"label", a.label},
             {"enabled", a.enabled},
             {"plan", planKindId(a.plan)},
             {"priority", a.priority},
             {"trusted", a.trusted},
             {"allowChat", a.allowChat},
             {"createdAt", a.createdAt}};
    if (!a.baseUrl.empty()) j["baseUrl"] = a.baseUrl;
    if (!a.format.empty()) j["format"] = a.format;
    if (!a.models.empty()) j["models"] = {{"opus", a.models.opus}, {"sonnet", a.models.sonnet}, {"haiku", a.models.haiku}};
    if (a.maxTier > 0) j["maxTier"] = a.maxTier;
    if (a.limitsCustom)
        j["limits"] = {{"rpm", a.limits.rpm},         {"rpd", a.limits.rpd},
                       {"tpd", a.limits.tpd},         {"tpm", a.limits.tpm},
                       {"concurrent", a.limits.concurrent}, {"maxContext", a.limits.maxContext},
                       {"maxOutput", a.limits.maxOutput}};
    if (!a.price.free()) j["price"] = {{"input", a.price.input}, {"output", a.price.output}};
    if (a.monthlyBudget > 0) j["monthlyBudget"] = a.monthlyBudget;
    if (!a.subscription.empty()) j["subscription"] = a.subscription;
    if (!a.note.empty()) j["note"] = a.note;
}

void from_json(const json& j, Account& a) {
    a.id = j.value("id", "");
    a.provider = j.value("provider", "");
    a.label = j.value("label", "");
    a.enabled = j.value("enabled", true);
    a.baseUrl = j.value("baseUrl", "");
    a.format = j.value("format", "");
    if (j.contains("models") && j["models"].is_object()) {
        const json& m = j["models"];
        a.models = {m.value("opus", ""), m.value("sonnet", ""), m.value("haiku", "")};
    }
    a.maxTier = std::clamp(j.value("maxTier", 0), 0, 3);
    if (j.contains("limits") && j["limits"].is_object()) {
        const json& l = j["limits"];
        a.limitsCustom = true;
        a.limits = {l.value("rpm", 0), l.value("rpd", 0), l.value("tpd", 0LL),
                    l.value("tpm", 0LL), l.value("concurrent", 0), l.value("maxContext", 0),
                    l.value("maxOutput", 0)};
    }
    a.plan = planKindFromId(j.value("plan", "free"));
    if (j.contains("price") && j["price"].is_object()) a.price = {j["price"].value("input", 0.0), j["price"].value("output", 0.0)};
    a.monthlyBudget = j.value("monthlyBudget", 0.0);
    a.subscription = j.value("subscription", "");
    a.priority = std::clamp(j.value("priority", 50), 0, 100);
    a.trusted = j.value("trusted", false);
    a.allowChat = j.value("allowChat", true);
    a.note = j.value("note", "");
    a.createdAt = j.value("createdAt", (int64_t)0);
}

// --- Subscription -------------------------------------------------------------------------------------------------

const char* subStatusId(SubStatus s) {
    switch (s) {
        case SubStatus::Trial: return "trial";
        case SubStatus::Paused: return "paused";
        case SubStatus::Cancelled: return "cancelled";
        default: return "active";
    }
}

SubStatus subStatusFromId(const std::string& id) {
    if (id == "trial") return SubStatus::Trial;
    if (id == "paused") return SubStatus::Paused;
    if (id == "cancelled") return SubStatus::Cancelled;
    return SubStatus::Active;
}

const char* subStatusLabel(SubStatus s) {
    switch (s) {
        case SubStatus::Trial: return "Essai";
        case SubStatus::Paused: return "En pause";
        case SubStatus::Cancelled: return "Résilié";
        default: return "Actif";
    }
}

bool Subscription::activeAt(int64_t now) const {
    if (status == SubStatus::Paused) return false;
    if (status == SubStatus::Cancelled || status == SubStatus::Trial) return endsAt <= 0 || now < endsAt;
    return true;
}

double Subscription::monthlyCost() const {
    if (status == SubStatus::Paused || status == SubStatus::Cancelled || status == SubStatus::Trial) return 0;
    return price / std::max(1, periodMonths);
}

namespace {
std::tm localTm(int64_t t) {
    std::time_t tt = (std::time_t)t;
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &tt);
#else
    localtime_r(&tt, &tm);
#endif
    return tm;
}
}  // namespace

int64_t Subscription::nextRenewal(int64_t now) const {
    if (status == SubStatus::Paused) return 0;
    if (!autoRenew || status == SubStatus::Cancelled) return 0;
    std::tm tm = localTm(now);
    int day = std::clamp(billingDay, 1, 28);
    int period = std::max(1, periodMonths);
    // Échéances : à partir du mois de début (s'il est connu), tous les `period` mois, le jour `billingDay`.
    std::tm start = startedAt > 0 ? localTm(startedAt) : tm;
    int startIndex = start.tm_year * 12 + start.tm_mon;
    int idx = tm.tm_year * 12 + tm.tm_mon;
    for (int k = 0; k < 30; ++k) {
        int m = idx + k;
        if ((m - startIndex) % period != 0) continue;
        std::tm c{};
        c.tm_year = m / 12;
        c.tm_mon = m % 12;
        c.tm_mday = day;
        c.tm_hour = 9;
        c.tm_isdst = -1;
        int64_t t = (int64_t)std::mktime(&c);
        if (t > now && (startedAt <= 0 || t > startedAt)) return t;
    }
    return 0;
}

void to_json(json& j, const Subscription& s) {
    j = json{{"id", s.id},          {"name", s.name},       {"provider", s.provider},
             {"price", s.price},    {"currency", s.currency}, {"periodMonths", s.periodMonths},
             {"billingDay", s.billingDay}, {"startedAt", s.startedAt}, {"endsAt", s.endsAt},
             {"status", subStatusId(s.status)}, {"autoRenew", s.autoRenew}};
    if (!s.note.empty()) j["note"] = s.note;
}

void from_json(const json& j, Subscription& s) {
    s.id = j.value("id", "");
    s.name = j.value("name", "");
    s.provider = j.value("provider", "");
    s.price = j.value("price", 0.0);
    s.currency = j.value("currency", "€");
    s.periodMonths = std::max(1, j.value("periodMonths", 1));
    s.billingDay = std::clamp(j.value("billingDay", 1), 1, 28);
    s.startedAt = j.value("startedAt", (int64_t)0);
    s.endsAt = j.value("endsAt", (int64_t)0);
    s.status = subStatusFromId(j.value("status", "active"));
    s.autoRenew = j.value("autoRenew", true);
    s.note = j.value("note", "");
}

// --- Politique ----------------------------------------------------------------------------------------------------

const char* routingModeId(RoutingMode m) {
    switch (m) {
        case RoutingMode::Balanced: return "balanced";
        case RoutingMode::Max: return "max";
        default: return "off";
    }
}

RoutingMode routingModeFromId(const std::string& id) {
    if (id == "balanced") return RoutingMode::Balanced;
    if (id == "max") return RoutingMode::Max;
    return RoutingMode::Off;
}

const char* routingModeLabel(RoutingMode m) {
    switch (m) {
        case RoutingMode::Balanced: return "Économie";
        case RoutingMode::Max: return "Économie max";
        default: return "Claude seulement";
    }
}

const char* routingModeSummary(RoutingMode m) {
    switch (m) {
        case RoutingMode::Balanced:
            return "Récaps et tâches simples (niveau Haiku) sur les comptes gratuits ; le reste sur Claude.";
        case RoutingMode::Max:
            return "Tout ce qu'un compte gratuit sait faire (jusqu'au niveau Sonnet) y part ; Claude pour le reste.";
        default: return "Tout part sur Claude, comme avant. Les autres comptes restent utilisables à la main.";
    }
}

// --- AccountBook --------------------------------------------------------------------------------------------------

Account* AccountBook::find(const std::string& id) {
    for (Account& a : accounts)
        if (a.id == id) return &a;
    return nullptr;
}

const Account* AccountBook::find(const std::string& id) const {
    for (const Account& a : accounts)
        if (a.id == id) return &a;
    return nullptr;
}

Subscription* AccountBook::findSubscription(const std::string& id) {
    for (Subscription& s : subscriptions)
        if (s.id == id) return &s;
    return nullptr;
}

const Subscription* AccountBook::findSubscription(const std::string& id) const {
    for (const Subscription& s : subscriptions)
        if (s.id == id) return &s;
    return nullptr;
}

std::string AccountBook::uniqueId(const std::string& base) const {
    std::string b = util::sanitizeFileName(util::toLower(base));
    for (char& c : b)
        if (c == ' ' || c == '.') c = '-';
    if (b.empty()) b = "compte";
    for (int k = 1; k < 1000; ++k) {
        std::string id = b + "-" + std::to_string(k);
        if (!find(id) && !findSubscription(id) && id != kDefaultClaudeAccount) return id;
    }
    return b + "-" + util::newUuid().substr(0, 8);
}

Account& AccountBook::addFromProvider(const std::string& providerId, int64_t now) {
    Account a;
    a.provider = providerId;
    a.id = uniqueId(providerId);
    a.createdAt = now;
    if (const ProviderDef* d = findProvider(providerId)) {
        a.plan = d->plan;
        a.trusted = d->local;
        if (d->custom) a.format = apiFormatId(d->format);
        // Plusieurs comptes du même fournisseur : on les numérote dans le libellé.
        int same = 0;
        for (const Account& o : accounts)
            if (o.provider == providerId) ++same;
        a.label = same > 0 ? d->name + " " + std::to_string(same + 1) : d->name;
        // Locaux en dernier recours parmi les gratuits (lents), comptes payants après les gratuits.
        a.priority = d->plan == PlanKind::Free ? 30 : d->plan == PlanKind::Local ? 60 : 70;
    }
    accounts.push_back(std::move(a));
    return accounts.back();
}

Subscription& AccountBook::addSubscription(const std::string& name, int64_t now) {
    Subscription s;
    s.id = uniqueId("abo");
    s.name = name;
    s.startedAt = now;
    std::tm tm = localTm(now);
    s.billingDay = std::clamp(tm.tm_mday, 1, 28);
    subscriptions.push_back(std::move(s));
    return subscriptions.back();
}

bool AccountBook::remove(const std::string& id) {
    auto it = std::find_if(accounts.begin(), accounts.end(), [&](const Account& a) { return a.id == id; });
    if (it == accounts.end()) return false;
    accounts.erase(it);
    return true;
}

bool AccountBook::removeSubscription(const std::string& id) {
    auto it = std::find_if(subscriptions.begin(), subscriptions.end(), [&](const Subscription& s) { return s.id == id; });
    if (it == subscriptions.end()) return false;
    for (Account& a : accounts)
        if (a.subscription == id) a.subscription.clear();
    subscriptions.erase(it);
    return true;
}

bool AccountBook::anyGatewayAccount() const {
    for (const Account& a : accounts)
        if (a.enabled && a.usesGateway()) return true;
    return false;
}

double AccountBook::monthlyTotal(const std::string& currency, int64_t now) const {
    double t = 0;
    for (const Subscription& s : subscriptions)
        if (s.currency == currency && s.activeAt(now)) t += s.monthlyCost();
    return t;
}

std::string AccountBook::monthlyTotalText(int64_t now) const {
    std::map<std::string, double> byCur;
    for (const Subscription& s : subscriptions)
        if (s.activeAt(now) && s.monthlyCost() > 0) byCur[s.currency] += s.monthlyCost();
    std::string out;
    for (auto& [cur, v] : byCur) {
        char buf[64];
        std::snprintf(buf, sizeof buf, "%.2f", v);
        std::string n = buf;
        util::replaceAll(n, ".", ",");
        if (util::endsWith(n, ",00")) n.resize(n.size() - 3);
        out += (out.empty() ? "" : " + ") + n + " " + cur;
    }
    return out.empty() ? "0" : out;
}

json AccountBook::toJson() const {
    json j;
    j["version"] = 1;
    j["accounts"] = accounts;
    j["subscriptions"] = subscriptions;
    j["policy"] = {{"mode", routingModeId(policy.mode)},
                   {"recapsOnFree", policy.recapsOnFree},
                   {"chatOnFree", policy.chatOnFree},
                   {"brainOnClaude", policy.brainOnClaude},
                   {"fallbackToClaude", policy.fallbackToClaude},
                   {"balanceClaude", policy.balanceClaude},
                   {"reserve", policy.reserve},
                   {"claudeCeiling", policy.claudeCeiling}};
    if (gatewayPort > 0) j["gatewayPort"] = gatewayPort;
    return j;
}

void AccountBook::fromJson(const json& j) {
    accounts.clear();
    subscriptions.clear();
    if (j.contains("accounts") && j["accounts"].is_array())
        for (const json& a : j["accounts"]) {
            Account acc = a.get<Account>();
            if (!acc.id.empty() && acc.id != kDefaultClaudeAccount && !find(acc.id)) accounts.push_back(std::move(acc));
        }
    if (j.contains("subscriptions") && j["subscriptions"].is_array())
        for (const json& s : j["subscriptions"]) {
            Subscription sub = s.get<Subscription>();
            if (!sub.id.empty()) subscriptions.push_back(std::move(sub));
        }
    if (j.contains("policy") && j["policy"].is_object()) {
        const json& p = j["policy"];
        policy.mode = routingModeFromId(p.value("mode", "off"));
        policy.recapsOnFree = p.value("recapsOnFree", true);
        policy.chatOnFree = p.value("chatOnFree", false);
        policy.brainOnClaude = p.value("brainOnClaude", true);
        policy.fallbackToClaude = p.value("fallbackToClaude", true);
        policy.balanceClaude = p.value("balanceClaude", true);
        policy.reserve = std::clamp(p.value("reserve", 0.10), 0.0, 0.9);
        policy.claudeCeiling = std::clamp(p.value("claudeCeiling", 0.90), 0.1, 1.0);
    }
    gatewayPort = std::clamp(j.value("gatewayPort", 0), 0, 65535);
}

bool AccountBook::load(const std::string& path) {
    std::string text;
    if (!util::readFile(util::pathFromUtf8(path), text)) return false;
    try {
        fromJson(json::parse(text));
        return true;
    } catch (...) {
        return false;
    }
}

bool AccountBook::save(const std::string& path) const {
    return util::writeFileAtomic(util::pathFromUtf8(path), toJson().dump(2));
}

}  // namespace prov
