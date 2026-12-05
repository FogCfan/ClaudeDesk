#include "claude/ApiBudget.h"

#include <algorithm>
#include <cstdio>
#include <ctime>

namespace claude {

namespace {
constexpr int64_t kKeepSeconds = 400LL * 86400;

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

std::string money(double usd) {
    char buf[32];
    std::snprintf(buf, sizeof buf, "%.2f $", usd);
    std::string s = buf;
    std::replace(s.begin(), s.end(), '.', ',');
    return s;
}
}  // namespace

nlohmann::json ApiLimits::toJson() const {
    return {{"daily", daily}, {"monthly", monthly}, {"alertPct", alertPct}, {"block", block}};
}

void ApiLimits::fromJson(const nlohmann::json& j) {
    if (!j.is_object()) return;
    daily = std::max(0.0, j.value("daily", daily));
    monthly = std::max(0.0, j.value("monthly", monthly));
    alertPct = std::clamp(j.value("alertPct", alertPct), 10, 100);
    block = j.value("block", block);
}

void ApiLedger::add(int64_t t, double usd) {
    if (!(usd > 0)) return;
    total += usd;
    entries.push_back({t, usd});
    while (!entries.empty() && entries.front().time < t - kKeepSeconds) entries.erase(entries.begin());
}

void ApiLedger::setCredit(double amount, int64_t now) {
    creditAmount = std::max(0.0, amount);
    creditBaseline = total;
    creditSetAt = now;
}

double ApiLedger::creditUsed() const { return std::max(0.0, total - creditBaseline); }

double ApiLedger::creditLeft() const { return creditAmount > 0 ? std::max(0.0, creditAmount - creditUsed()) : 0.0; }

double ApiLedger::creditFraction() const { return creditAmount > 0 ? creditUsed() / creditAmount : 0.0; }

double ApiLedger::spentSince(int64_t t) const {
    double s = 0;
    for (auto& e : entries)
        if (e.time >= t) s += e.usd;
    return s;
}

double ApiLedger::spentToday(int64_t now) const { return spentSince(startOfLocalDay(now)); }

double ApiLedger::spentThisMonth(int64_t now) const { return spentSince(startOfLocalMonth(now)); }

nlohmann::json ApiLedger::toJson() const {
    nlohmann::json e = nlohmann::json::array();
    for (auto& x : entries) e.push_back({x.time, x.usd});
    return {{"entries", e},
            {"total", total},
            {"creditAmount", creditAmount},
            {"creditBaseline", creditBaseline},
            {"creditSetAt", creditSetAt}};
}

void ApiLedger::fromJson(const nlohmann::json& j) {
    if (!j.is_object()) return;
    entries.clear();
    for (auto& x : j.value("entries", nlohmann::json::array()))
        if (x.is_array() && x.size() == 2 && x[0].is_number() && x[1].is_number())
            entries.push_back({x[0].get<int64_t>(), x[1].get<double>()});
    total = j.value("total", 0.0);
    creditAmount = j.value("creditAmount", 0.0);
    creditBaseline = j.value("creditBaseline", 0.0);
    creditSetAt = j.value("creditSetAt", (int64_t)0);
}

int64_t startOfLocalDay(int64_t t) {
    std::tm tm = localTm(t);
    tm.tm_hour = tm.tm_min = tm.tm_sec = 0;
    tm.tm_isdst = -1;
    return (int64_t)std::mktime(&tm);
}

int64_t startOfLocalMonth(int64_t t) {
    std::tm tm = localTm(t);
    tm.tm_mday = 1;
    tm.tm_hour = tm.tm_min = tm.tm_sec = 0;
    tm.tm_isdst = -1;
    return (int64_t)std::mktime(&tm);
}

ApiLimitState evaluateApiLimits(const ApiLedger& ledger, const ApiLimits& limits, int64_t now) {
    ApiLimitState st;
    const double alert = std::clamp(limits.alertPct, 10, 100) / 100.0;
    auto consider = [&](double spent, double cap, const char* reachedLabel, const char* nearLabel) {
        if (cap <= 0) return;
        double f = spent / cap;
        st.worst = std::max(st.worst, f);
        ApiLimitLevel lvl = f >= 1.0 ? ApiLimitLevel::Reached : f >= alert ? ApiLimitLevel::Warning : ApiLimitLevel::Ok;
        if (lvl > st.level) {
            st.level = lvl;
            st.reason = std::string(lvl == ApiLimitLevel::Reached ? reachedLabel : nearLabel) + " : " + money(spent) +
                        " / " + money(cap);
        }
    };
    consider(ledger.creditUsed(), ledger.creditAmount, "Crédit API épuisé", "Crédit API bientôt épuisé");
    consider(ledger.spentToday(now), limits.daily, "Plafond du jour atteint", "Plafond du jour bientôt atteint");
    consider(ledger.spentThisMonth(now), limits.monthly, "Plafond du mois atteint", "Plafond du mois bientôt atteint");
    return st;
}

}  // namespace claude
