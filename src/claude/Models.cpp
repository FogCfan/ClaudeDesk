#include "claude/Models.h"

#include <algorithm>
#include <cstdlib>
#include <mutex>

#include "util/Strings.h"

namespace claude {

using json = nlohmann::json;

const std::vector<ModelFamily>& modelFamilies() {
    static const std::vector<ModelFamily> v = {
        {"haiku", "Haiku", "5.5", "claude-haiku-5-5", "Rapide et économe",
         "questions simples, résumés, tri, petites corrections", 1, 1, ""},
        {"sonnet", "Sonnet", "5.6", "claude-sonnet-5-6", "L'équilibre au quotidien",
         "la plupart des tâches : rédaction, analyse, code courant", 2, 2, "2.1.354"},
        {"opus", "Opus", "5.6", "claude-opus-5-6", "Le plus capable de l'abonnement",
         "travail complexe : architecture, raisonnement long, gros documents", 3, 3, "2.1.354"},
        {"fable", "Fable", "5.2", "claude-fable-5-2", "Pour les défis les plus durs",
         "problèmes très difficiles et tâches très longues", 4, 4, ""},
    };
    return v;
}

const ModelFamily* findModelFamily(const std::string& model) {
    std::string m = util::toLower(model);
    if (m.empty() || m == "default") return nullptr;
    for (auto& f : modelFamilies())
        if (m.find(f.alias) != std::string::npos) return &f;
    return nullptr;
}

int compareVersions(const std::string& a, const std::string& b) {
    auto pa = util::split(a, '.'), pb = util::split(b, '.');
    for (size_t i = 0; i < std::max(pa.size(), pb.size()); ++i) {
        long x = i < pa.size() ? std::strtol(pa[i].c_str(), nullptr, 10) : 0;
        long y = i < pb.size() ? std::strtol(pb[i].c_str(), nullptr, 10) : 0;
        if (x != y) return x < y ? -1 : 1;
    }
    return 0;
}

std::string versionFromModelId(const std::string& id) {
    const ModelFamily* f = findModelFamily(id);
    if (!f) return {};
    const std::string prefix = std::string("claude-") + f->alias + "-";
    std::string m = util::toLower(id);
    if (!util::startsWith(m, prefix)) return {};
    std::string out;
    bool dated = false;
    for (auto& part : util::split(m.substr(prefix.size()), '-')) {
        if (part.empty() || part.find_first_not_of("0123456789") != std::string::npos) return {};
        if (dated) return {};  // rien n'est attendu après la date
        if (part.size() == 8 && !out.empty()) dated = true;
        else if (part.size() <= 2) out += (out.empty() ? "" : ".") + part;
        else return {};
    }
    return out;
}

namespace {
std::mutex gCatalogMutex;
CliCatalog gCatalog;

const CliModel* catalogEntry(const CliCatalog& c, const std::string& value) {
    for (auto& m : c.models)
        if (m.value == value) return &m;
    return nullptr;
}

// La CLI connue est trop ancienne pour la dernière version de cette famille, et rien n'impose l'ancienne.
bool newerThanCli(const ModelFamily& f, const CliCatalog& c) {
    if (c.version.empty() || !*f.since || compareVersions(c.version, f.since) >= 0) return false;
    if (std::find(c.pinned.begin(), c.pinned.end(), f.alias) != c.pinned.end()) return false;
    const CliModel* m = catalogEntry(c, f.alias);
    if (!m) return false;
    std::string v = versionFromModelId(m->resolved);
    return !v.empty() && compareVersions(v, f.version) < 0;
}

// Version donnée par l'alias dans la CLI installée ; "" si inconnue.
std::string cliFamilyVersion(const ModelFamily& f, const CliCatalog& c) {
    const CliModel* m = catalogEntry(c, f.alias);
    return m ? versionFromModelId(m->resolved) : std::string();
}
}  // namespace

std::vector<CliModel> parseCliModels(const json& resp) {
    std::vector<CliModel> v;
    if (!resp.is_object() || !resp.contains("models") || !resp["models"].is_array()) return v;
    auto str = [](const json& m, const char* k) {
        return m.contains(k) && m[k].is_string() ? m[k].get<std::string>() : std::string();
    };
    for (auto& m : resp["models"]) {
        if (!m.is_object()) continue;
        CliModel c{str(m, "value"), str(m, "resolvedModel"), str(m, "displayName")};
        if (!c.value.empty()) v.push_back(std::move(c));
    }
    return v;
}

json CliCatalog::toJson() const {
    json list = json::array();
    for (auto& m : models) list.push_back({{"value", m.value}, {"resolved", m.resolved}, {"name", m.name}});
    return {{"version", version}, {"models", list}, {"pinned", pinned}};
}

void CliCatalog::fromJson(const json& j) {
    *this = {};
    if (!j.is_object()) return;
    version = j.value("version", "");
    pinned = j.value("pinned", pinned);
    for (auto& m : j.value("models", json::array()))
        if (m.is_object()) models.push_back({m.value("value", ""), m.value("resolved", ""), m.value("name", "")});
}

void setCliCatalog(CliCatalog c) {
    std::lock_guard lock(gCatalogMutex);
    gCatalog = std::move(c);
}

CliCatalog cliCatalog() {
    std::lock_guard lock(gCatalogMutex);
    return gCatalog;
}

std::string familyVersion(const ModelFamily& f) {
    std::lock_guard lock(gCatalogMutex);
    if (newerThanCli(f, gCatalog)) return f.version;
    std::string v = cliFamilyVersion(f, gCatalog);
    return v.empty() ? std::string(f.version) : v;
}

std::string familyFullId(const ModelFamily& f) {
    std::lock_guard lock(gCatalogMutex);
    if (newerThanCli(f, gCatalog) || cliFamilyVersion(f, gCatalog).empty()) return f.fullId;
    return catalogEntry(gCatalog, f.alias)->resolved;
}

std::string familyLabel(const ModelFamily& f) { return std::string(f.name) + " " + familyVersion(f); }

std::string cliModelArg(const std::string& model) {
    std::lock_guard lock(gCatalogMutex);
    for (auto& f : modelFamilies())
        if (model == f.alias) return newerThanCli(f, gCatalog) ? std::string(f.fullId) : model;
    return model;
}

std::vector<std::pair<std::string, std::string>> pinnedModelChoices() {
    std::vector<std::pair<std::string, std::string>> v;
    auto add = [&](const std::string& id, const std::string& name) {
        for (auto& e : v)
            if (e.first == id) return;
        v.push_back({id, name});
    };
    for (auto it = modelFamilies().rbegin(); it != modelFamilies().rend(); ++it)
        add(it->fullId, std::string(it->name) + " " + it->version);
    for (auto& m : cliCatalog().models) {
        const std::string& id = m.resolved.empty() ? m.value : m.resolved;
        // « default » et les alias : seul l'identifiant réel compte ici.
        if (versionFromModelId(id).empty()) {
            if (m.value != "default" && !m.resolved.empty() && m.value == m.resolved) add(id, m.name.empty() ? id : m.name);
            continue;
        }
        add(id, modelDisplayName(id));
    }
    return v;
}

const char* modelAccessLabel(ModelAccess a) {
    switch (a) {
        case ModelAccess::Included: return "Inclus dans l'abonnement";
        case ModelAccess::NeedsCredits: return "Crédits d'usage requis";
        case ModelAccess::Unavailable: return "Indisponible pour ce compte";
        case ModelAccess::Unknown: break;
    }
    return "Accès non vérifié";
}

ModelAccess expectedModelAccess(const std::string& familyAlias, const std::string& plan) {
    std::string p = util::toLower(plan);
    bool fable = familyAlias == "fable";
    if (p.find("pro") != std::string::npos)  // « pro », « Claude Pro » (vérifié le 22/11/2026)
        return fable ? ModelAccess::NeedsCredits : ModelAccess::Included;
    if (p.find("max") != std::string::npos || p.find("team") != std::string::npos ||
        p.find("enterprise") != std::string::npos)
        return fable ? ModelAccess::Unknown : ModelAccess::Included;
    return ModelAccess::Unknown;
}

bool isUsageLimitText(const std::string& text) {
    std::string t = util::toLower(text);
    // « You've hit your 5-hour limit · resets 8:30am (Europe/Paris) · out of usage credits » (vérifié le 25/11/2026)
    return t.find("hit your") != std::string::npos || t.find("usage limit") != std::string::npos ||
           t.find("limit reached") != std::string::npos || t.find("limit · resets") != std::string::npos;
}

std::string usageLimitWindow(const std::string& text) {
    std::string t = util::toLower(text);
    return t.find("week") != std::string::npos ? "seven_day" : "five_hour";
}

ModelAccess modelAccessFromError(const std::string& error, const std::string& text) {
    std::string t = util::toLower(text);
    // La limite de la session (5 h, semaine) dit aussi « out of usage credits » : ce n'est pas le modèle qui est refusé.
    if (isUsageLimitText(text)) return ModelAccess::Unknown;
    if (error == "model_not_found" || t.find("issue with the selected model") != std::string::npos)
        return ModelAccess::Unavailable;
    if (t.find("out of usage credits") != std::string::npos || t.find("usage credits") != std::string::npos)
        return ModelAccess::NeedsCredits;
    return ModelAccess::Unknown;
}

std::string modelDisplayName(const std::string& model) {
    if (model.empty() || model == "default") return "Par défaut";
    const ModelFamily* f = findModelFamily(model);
    if (!f) return model;
    if (util::toLower(model) == f->alias) return familyLabel(*f);
    std::string v = versionFromModelId(model);
    return v.empty() ? model : std::string(f->name) + " " + v;  // forme inconnue : l'identifiant parle de lui-même
}

std::string modelRefusalText(const std::string& model, ModelAccess a) {
    std::string name = modelDisplayName(model);
    if (a == ModelAccess::NeedsCredits)
        return "« " + name + " » n'est pas inclus dans votre abonnement : ce modèle consomme des crédits d'usage achetés "
               "à part (claude.ai › Réglages › Usage). Choisissez un autre modèle (Opus, Sonnet ou Haiku), puis renvoyez "
               "votre message.";
    return "Le modèle « " + name + " » n'existe pas ou n'est pas accessible avec ce compte. Choisissez un autre modèle, "
           "puis renvoyez votre message.";
}

bool isModelRefusalText(const std::string& text) {
    return text.find("n'est pas inclus dans votre abonnement : ce modèle consomme des crédits") != std::string::npos ||
           text.find("n'existe pas ou n'est pas accessible avec ce compte") != std::string::npos;
}

ModelAccess ModelAccessBook::access(const std::string& familyAlias, const std::string& plan) const {
    auto it = seen.find(familyAlias);
    if (it != seen.end() && it->second.access != ModelAccess::Unknown && util::toLower(it->second.plan) == util::toLower(plan))
        return it->second.access;
    return expectedModelAccess(familyAlias, plan);
}

bool ModelAccessBook::observed(const std::string& familyAlias, const std::string& plan) const {
    auto it = seen.find(familyAlias);
    return it != seen.end() && it->second.access != ModelAccess::Unknown &&
           util::toLower(it->second.plan) == util::toLower(plan);
}

bool ModelAccessBook::usable(const std::string& model, const std::string& plan) const {
    const ModelFamily* f = findModelFamily(model);
    if (!f) return true;
    ModelAccess a = access(f->alias, plan);
    return a == ModelAccess::Included || a == ModelAccess::Unknown;
}

void ModelAccessBook::record(const std::string& familyAlias, const std::string& plan, ModelAccess a, int64_t now) {
    if (familyAlias.empty() || a == ModelAccess::Unknown) return;
    // Un modèle inclus dans l'abonnement ne « demande » pas de crédits : c'est la limite d'usage qui parle.
    if (a == ModelAccess::NeedsCredits && expectedModelAccess(familyAlias, plan) == ModelAccess::Included) return;
    seen[familyAlias] = {a, plan, now};
}

void ModelAccessBook::recordSuccess(const std::string& model, const std::string& plan, int64_t now) {
    const ModelFamily* f = findModelFamily(model);
    if (!f) return;
    // Hors abonnement mais des crédits ont été achetés : ça répond, et ça reste payant. On garde l'information.
    if (access(f->alias, plan) == ModelAccess::NeedsCredits) return;
    if (!observed(f->alias, plan) || seen[f->alias].access == ModelAccess::Unavailable)
        record(f->alias, plan, ModelAccess::Included, now);
}

std::vector<std::string> ModelAccessBook::blocked(const std::string& plan) const {
    std::vector<std::string> v;
    for (auto& f : modelFamilies())
        if (!usable(f.alias, plan)) v.push_back(f.alias);
    return v;
}

json ModelAccessBook::toJson() const {
    json j = json::object();
    for (auto& [k, v] : seen) j[k] = {{"access", (int)v.access}, {"plan", v.plan}, {"when", v.when}};
    return j;
}

void ModelAccessBook::fromJson(const json& j) {
    seen.clear();
    if (!j.is_object()) return;
    for (auto& [k, v] : j.items()) {
        if (!v.is_object()) continue;
        int a = v.value("access", 0);
        if (a < 0 || a > 3) continue;
        ModelAccessInfo info{(ModelAccess)a, v.value("plan", ""), v.value("when", (int64_t)0)};
        // Observation erronée des versions précédentes : la limite de 5 h (« … out of usage credits ») était prise
        // pour un refus du modèle, et bloquait Opus/Sonnet/Haiku pourtant inclus dans l'abonnement.
        if (info.access == ModelAccess::NeedsCredits && expectedModelAccess(k, info.plan) == ModelAccess::Included) continue;
        seen[k] = info;
    }
}

}  // namespace claude
