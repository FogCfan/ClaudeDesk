#include "providers/Ledger.h"

#include <algorithm>

#include "claude/ApiBudget.h"  // startOfLocalDay, startOfLocalMonth
#include "util/Paths.h"
#include "util/Strings.h"

using nlohmann::json;

namespace prov {

void DayTotals::add(const UsageRecord& r) {
    ++requests;
    if (!r.ok) ++errors;
    inputTokens += r.inputTokens;
    outputTokens += r.outputTokens;
    costUsd += r.costUsd;
    equivUsd += r.equivUsd;
}

void Ledger::prune(Book& b, int64_t now) {
    int64_t keepFrom = now - 2 * 86400;
    b.recent.erase(std::remove_if(b.recent.begin(), b.recent.end(), [&](const UsageRecord& r) { return r.time < keepFrom; }),
                   b.recent.end());
    int64_t dayFrom = now - 400LL * 86400;
    for (auto it = b.byDay.begin(); it != b.byDay.end();) {
        if (it->first < dayFrom) it = b.byDay.erase(it);
        else ++it;
    }
}

void Ledger::record(const std::string& account, const UsageRecord& r) {
    std::lock_guard lock(mutex_);
    Book& b = books_[account];
    b.recent.push_back(r);
    int64_t d = claude::startOfLocalDay(r.time);
    DayTotals& t = b.byDay[d];
    t.day = d;
    t.add(r);
    b.all.add(r);
    if (r.ok) {
        b.health.consecutiveErrors = 0;
        b.health.lastOkAt = r.time;
    } else {
        ++b.health.consecutiveErrors;
    }
    if (!r.model.empty()) b.health.lastModel = r.model;
    prune(b, r.time);
    dirty_ = true;
}

void Ledger::addEquivalent(const std::string& account, int64_t time, double usd) {
    if (usd <= 0) return;
    std::lock_guard lock(mutex_);
    Book& b = books_[account];
    int64_t d = claude::startOfLocalDay(time);
    DayTotals& t = b.byDay[d];
    t.day = d;
    t.equivUsd += usd;
    b.all.equivUsd += usd;
    dirty_ = true;
}

void Ledger::setCooldown(const std::string& account, int64_t until, const std::string& why, int64_t now, bool rateLimit) {
    std::lock_guard lock(mutex_);
    Health& h = books_[account].health;
    if (until >= h.cooldownUntil) h.rateLimited = rateLimit;
    h.cooldownUntil = std::max(h.cooldownUntil, until);
    h.lastError = why;
    h.lastErrorAt = now;
    dirty_ = true;
}

void Ledger::clearCooldown(const std::string& account) {
    std::lock_guard lock(mutex_);
    auto it = books_.find(account);
    if (it == books_.end()) return;
    it->second.health.cooldownUntil = 0;
    it->second.health.consecutiveErrors = 0;
    dirty_ = true;
}

void Ledger::noteError(const std::string& account, const std::string& why, int64_t now) {
    std::lock_guard lock(mutex_);
    Health& h = books_[account].health;
    h.lastError = why;
    h.lastErrorAt = now;
    dirty_ = true;
}

bool Ledger::acquire(const std::string& account, int max) {
    std::lock_guard lock(mutex_);
    Health& h = books_[account].health;
    if (max > 0 && h.inFlight >= max) return false;
    ++h.inFlight;
    return true;
}

void Ledger::release(const std::string& account) {
    std::lock_guard lock(mutex_);
    Health& h = books_[account].health;
    if (h.inFlight > 0) --h.inFlight;
}

Availability Ledger::check(const Account& a, int64_t now, double reserve, long long estTokens) const {
    Availability av;
    Limits lim = a.effectiveLimits();
    std::lock_guard lock(mutex_);
    auto it = books_.find(a.id);
    static const Book empty;
    const Book& b = it == books_.end() ? empty : it->second;

    if (b.health.cooldownUntil > now) {
        av.ok = false;
        av.reason = "en pause après un refus (" + util::truncateUtf8(b.health.lastError, 60) + ")";
        if (b.health.rateLimited) av.retryAt = b.health.cooldownUntil;  // une panne ne s'attend pas
    }
    if (lim.maxContext > 0 && estTokens > lim.maxContext) {
        av.ok = false;
        av.reason = "contexte trop grand (" + util::humanTokens(estTokens) + " > " + util::humanTokens(lim.maxContext) + ")";
    }
    if (lim.concurrent > 0 && b.health.inFlight >= lim.concurrent && av.ok) {
        av.ok = false;
        av.reason = "occupé (" + std::to_string(b.health.inFlight) + " requête(s) en cours)";
        av.retryAt = now + 2;
    }
    // Débit par minute : la plus ancienne requête de la dernière minute libère une place à t + 60.
    if (lim.rpm > 0 || lim.tpm > 0) {
        int n = 0;
        long long tok = 0;
        int64_t oldest = now;
        for (const UsageRecord& r : b.recent)
            if (r.time > now - 60) {
                ++n;
                tok += r.inputTokens + r.outputTokens;
                oldest = std::min(oldest, r.time);
            }
        if ((lim.rpm > 0 && n >= lim.rpm) || (lim.tpm > 0 && tok + estTokens > lim.tpm)) {
            if (av.ok) {
                av.ok = false;
                av.reason = lim.rpm > 0 && n >= lim.rpm ? std::to_string(lim.rpm) + " req/min atteint"
                                                        : "débit de jetons par minute atteint";
                av.retryAt = oldest + 61;
            }
        }
    }
    // Quotas du jour (avec la réserve) et budget du mois.
    int64_t d0 = claude::startOfLocalDay(now);
    auto day = b.byDay.find(d0);
    int reqToday = day == b.byDay.end() ? 0 : day->second.requests;
    long long tokToday = day == b.byDay.end() ? 0 : day->second.inputTokens + day->second.outputTokens;
    double frac = 0;
    if (lim.rpd > 0) frac = std::max(frac, (double)reqToday / lim.rpd);
    if (lim.tpd > 0) frac = std::max(frac, (double)(tokToday + estTokens) / (double)lim.tpd);
    av.dayFraction = frac;
    if ((lim.rpd > 0 || lim.tpd > 0) && frac >= 1.0 - reserve && av.ok) {
        av.ok = false;
        av.reason = "limite du jour à " + std::to_string((int)(frac * 100 + 0.5)) + " %";
        av.retryAt = d0 + 86400 + 60;
    }
    if (a.monthlyBudget > 0) {
        int64_t m0 = claude::startOfLocalMonth(now);
        double spent = 0;
        for (auto& [d, t] : b.byDay)
            if (d >= m0) spent += t.costUsd;
        av.monthFraction = spent / a.monthlyBudget;
        if (spent >= a.monthlyBudget && av.ok) {
            av.ok = false;
            av.reason = "budget du mois atteint (" + util::formatUsd(spent) + ")";
        }
    }
    return av;
}

Health Ledger::health(const std::string& account) const {
    std::lock_guard lock(mutex_);
    auto it = books_.find(account);
    return it == books_.end() ? Health{} : it->second.health;
}

int Ledger::requestsSince(const std::string& account, int64_t t) const {
    std::lock_guard lock(mutex_);
    auto it = books_.find(account);
    if (it == books_.end()) return 0;
    int n = 0;
    for (const UsageRecord& r : it->second.recent)
        if (r.time >= t) ++n;
    return n;
}

long long Ledger::tokensSince(const std::string& account, int64_t t) const {
    std::lock_guard lock(mutex_);
    auto it = books_.find(account);
    if (it == books_.end()) return 0;
    long long n = 0;
    for (const UsageRecord& r : it->second.recent)
        if (r.time >= t) n += r.inputTokens + r.outputTokens;
    return n;
}

DayTotals Ledger::day(const std::string& account, int64_t now) const {
    std::lock_guard lock(mutex_);
    auto it = books_.find(account);
    int64_t d0 = claude::startOfLocalDay(now);
    if (it == books_.end()) return DayTotals{d0};
    auto d = it->second.byDay.find(d0);
    return d == it->second.byDay.end() ? DayTotals{d0} : d->second;
}

DayTotals Ledger::month(const std::string& account, int64_t now) const {
    std::lock_guard lock(mutex_);
    DayTotals m;
    m.day = claude::startOfLocalMonth(now);
    auto it = books_.find(account);
    if (it == books_.end()) return m;
    for (auto& [d, t] : it->second.byDay)
        if (d >= m.day) {
            m.requests += t.requests;
            m.errors += t.errors;
            m.inputTokens += t.inputTokens;
            m.outputTokens += t.outputTokens;
            m.costUsd += t.costUsd;
            m.equivUsd += t.equivUsd;
        }
    return m;
}

DayTotals Ledger::total(const std::string& account) const {
    std::lock_guard lock(mutex_);
    auto it = books_.find(account);
    return it == books_.end() ? DayTotals{} : it->second.all;
}

std::vector<DayTotals> Ledger::days(const std::string& account, int count, int64_t now) const {
    std::vector<DayTotals> out;
    std::lock_guard lock(mutex_);
    auto it = books_.find(account);
    int64_t d = claude::startOfLocalDay(now);
    std::vector<int64_t> starts;
    for (int k = 0; k < count; ++k) {
        starts.push_back(d);
        d = claude::startOfLocalDay(d - 3600);  // jour précédent (changements d'heure compris)
    }
    std::reverse(starts.begin(), starts.end());
    for (int64_t s : starts) {
        DayTotals t{s};
        if (it != books_.end())
            if (auto f = it->second.byDay.find(s); f != it->second.byDay.end()) t = f->second;
        out.push_back(t);
    }
    return out;
}

double Ledger::savedThisMonth(int64_t now, const std::vector<std::string>& claudeAccounts) const {
    std::lock_guard lock(mutex_);
    int64_t m0 = claude::startOfLocalMonth(now);
    double saved = 0;
    for (auto& [id, b] : books_) {
        if (std::find(claudeAccounts.begin(), claudeAccounts.end(), id) != claudeAccounts.end()) continue;
        for (auto& [d, t] : b.byDay)
            if (d >= m0) saved += std::max(0.0, t.equivUsd - t.costUsd);
    }
    return saved;
}

double Ledger::spentThisMonth(int64_t now) const {
    std::lock_guard lock(mutex_);
    int64_t m0 = claude::startOfLocalMonth(now);
    double s = 0;
    for (auto& [id, b] : books_)
        for (auto& [d, t] : b.byDay)
            if (d >= m0) s += t.costUsd;
    return s;
}

std::vector<std::string> Ledger::accountsWithData() const {
    std::lock_guard lock(mutex_);
    std::vector<std::string> ids;
    for (auto& [id, b] : books_) ids.push_back(id);
    return ids;
}

bool Ledger::dirty() const {
    std::lock_guard lock(mutex_);
    return dirty_;
}

void Ledger::clearDirty() {
    std::lock_guard lock(mutex_);
    dirty_ = false;
}

namespace {
json totalsJson(const DayTotals& t) {
    return json{{"day", t.day},         {"req", t.requests},  {"err", t.errors}, {"in", t.inputTokens},
                {"out", t.outputTokens}, {"cost", t.costUsd}, {"equiv", t.equivUsd}};
}
DayTotals totalsFrom(const json& j) {
    DayTotals t;
    t.day = j.value("day", (int64_t)0);
    t.requests = j.value("req", 0);
    t.errors = j.value("err", 0);
    t.inputTokens = j.value("in", 0LL);
    t.outputTokens = j.value("out", 0LL);
    t.costUsd = j.value("cost", 0.0);
    t.equivUsd = j.value("equiv", 0.0);
    return t;
}
}  // namespace

json Ledger::toJson(int64_t now) const {
    std::lock_guard lock(mutex_);
    json j;
    j["version"] = 1;
    json acc = json::object();
    for (auto& [id, b] : books_) {
        json a;
        json rec = json::array();
        for (const UsageRecord& r : b.recent) {
            if (r.time < now - 2 * 86400) continue;
            rec.push_back({r.time, r.inputTokens, r.outputTokens, r.ok ? 1 : 0, r.status});
        }
        a["recent"] = rec;
        json days = json::array();
        for (auto& [d, t] : b.byDay) days.push_back(totalsJson(t));
        a["days"] = days;
        a["all"] = totalsJson(b.all);
        a["health"] = {{"cooldownUntil", b.health.cooldownUntil},
                       {"lastError", b.health.lastError},
                       {"lastErrorAt", b.health.lastErrorAt},
                       {"consecutiveErrors", b.health.consecutiveErrors},
                       {"lastOkAt", b.health.lastOkAt},
                       {"lastModel", b.health.lastModel}};
        acc[id] = a;
    }
    j["accounts"] = acc;
    return j;
}

void Ledger::fromJson(const json& j) {
    std::lock_guard lock(mutex_);
    books_.clear();
    if (!j.contains("accounts") || !j["accounts"].is_object()) return;
    for (auto& [id, a] : j["accounts"].items()) {
        Book b;
        if (a.contains("recent") && a["recent"].is_array())
            for (const json& r : a["recent"]) {
                if (!r.is_array() || r.size() < 5) continue;
                UsageRecord u;
                u.time = r[0].get<int64_t>();
                u.inputTokens = r[1].get<long long>();
                u.outputTokens = r[2].get<long long>();
                u.ok = r[3].get<int>() != 0;
                u.status = r[4].get<int>();
                b.recent.push_back(u);
            }
        if (a.contains("days") && a["days"].is_array())
            for (const json& d : a["days"]) {
                DayTotals t = totalsFrom(d);
                b.byDay[t.day] = t;
            }
        if (a.contains("all")) b.all = totalsFrom(a["all"]);
        if (a.contains("health") && a["health"].is_object()) {
            const json& h = a["health"];
            b.health.cooldownUntil = h.value("cooldownUntil", (int64_t)0);
            b.health.lastError = h.value("lastError", "");
            b.health.lastErrorAt = h.value("lastErrorAt", (int64_t)0);
            b.health.consecutiveErrors = h.value("consecutiveErrors", 0);
            b.health.lastOkAt = h.value("lastOkAt", (int64_t)0);
            b.health.lastModel = h.value("lastModel", "");
        }
        books_[id] = std::move(b);
    }
    dirty_ = false;
}

bool Ledger::load(const std::string& path) {
    std::string text;
    if (!util::readFile(util::pathFromUtf8(path), text)) return false;
    try {
        fromJson(json::parse(text));
        return true;
    } catch (...) {
        return false;
    }
}

bool Ledger::save(const std::string& path, int64_t now) {
    json j = toJson(now);
    bool ok = util::writeFileAtomic(util::pathFromUtf8(path), j.dump());
    if (ok) clearDirty();
    return ok;
}

}  // namespace prov
