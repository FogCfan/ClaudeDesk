#include "claude/AccessRequests.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>

#include "util/Paths.h"
#include "util/Strings.h"

namespace claude {

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace {

std::string lower(std::string s) {
    for (char& c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}

// Chemin réel d'une cible existante ; vide sinon.
std::string realPath(const std::string& p) {
    std::error_code ec;
    const fs::path r = fs::canonical(util::pathFromUtf8(p), ec);
    return ec ? std::string() : util::pathToUtf8(r);
}

bool within(const fs::path& child, const fs::path& root) {
    auto c = child.begin();
    for (auto r = root.begin(); r != root.end(); ++r, ++c) {
        if (r->empty()) continue;  // barre finale
        if (c == child.end() || *c != *r) return false;
    }
    return true;
}

bool isDirectory(const std::string& p) {
    std::error_code ec;
    return fs::is_directory(util::pathFromUtf8(p), ec);
}

bool granted(const AccessEntry& e) { return e.state == AccessState::Objective || e.state == AccessState::Always; }

// La cible accordée est-elle toujours là, sous son chemin réel et du même type ? Lit le disque : à n'appeler qu'au
// moment de transmettre.
bool intact(const AccessEntry& e) { return realPath(e.path) == e.path && isDirectory(e.path) == e.dir; }

// Autre chose a pris sa place. Une cible simplement absente (volume débranché) n'est pas « remplacée ».
bool replaced(const AccessEntry& e) {
    std::error_code ec;
    if (fs::is_symlink(util::pathFromUtf8(e.path), ec)) return true;
    return !realPath(e.path).empty() && !intact(e);
}

const char* stateKey(AccessState s) {
    switch (s) {
        case AccessState::Objective: return "objective";
        case AccessState::Always: return "always";
        case AccessState::Refused: return "refused";
        default: return "pending";
    }
}

}  // namespace

std::string userHome() {
#ifdef _WIN32
    const char* h = std::getenv("USERPROFILE");
#else
    const char* h = std::getenv("HOME");
#endif
    return h ? std::string(h) : std::string();
}

AccessAsk parseAccessAsk(const std::string& body) {
    AccessAsk a;
    for (const std::string& raw : util::splitLines(body)) {
        std::string l = util::trim(raw);
        if (l.empty()) continue;
        if (a.path.empty()) {
            while (l.size() > 1 && (l.front() == '`' || l.front() == '"' || l.front() == '\'') && l.back() == l.front())
                l = l.substr(1, l.size() - 2);
            a.path = l;
        } else
            a.reason += (a.reason.empty() ? "" : " ") + l;
    }
    return a;
}

std::string sensitiveWarning(const std::string& real, const std::string& home) {
    const fs::path p = util::pathFromUtf8(real);
    const std::string h = home.empty() ? std::string() : realPath(home);
    const fs::path hp = util::pathFromUtf8(h);
    if (p == p.root_path()) return "Racine du disque : tous vos fichiers deviennent lisibles.";
    if (!h.empty() && p == hp) return "Tout votre dossier personnel : documents, clés et identifiants compris.";
    if (!h.empty() && within(hp, p)) return "Contient tout votre dossier personnel.";
    for (const fs::path& part : p) {
        const std::string n = lower(util::pathToUtf8(part));
        if (n == ".ssh" || n == ".aws" || n == ".gnupg") return "Contient des clés privées ou des identifiants (" + n + ").";
        if (n == "keychains") return "Trousseaux : mots de passe enregistrés.";
    }
    const std::string name = lower(util::pathToUtf8(p.filename()));
    if (name.ends_with(".keychain") || name.ends_with(".keychain-db")) return "Trousseau : mots de passe enregistrés.";
    if (name == ".env" || name.starts_with(".env.")) return "Fichier .env : il contient souvent des mots de passe et des clés.";
    if (name == ".claude.json" || name == ".credentials.json" || (!h.empty() && within(p, hp / ".claude")))
        return "Identifiants et conversations de Claude.";
    if (isDirectory(real)) {
        for (const char* s : {".env", ".ssh", ".aws", ".gnupg"}) {
            std::error_code ec;
            if (fs::exists(p / s, ec)) return std::string("Ce dossier contient « ") + s + " » : mots de passe ou clés.";
        }
    }
    return {};
}

bool fileRuleExpressible(const std::string& path) {
    // Le CLI sépare les règles sur les virgules et les espaces hors parenthèses, sans compter leur profondeur ; les
    // jokers gitignore élargiraient la règle.
    bool closed = false;
    for (char c : util::pathToUtf8(util::pathFromUtf8(path).generic_string())) {
        if (c == ',' || c == '*' || c == '?' || c == '[' || c == ']' || c == '\\' || (unsigned char)c < 32) return false;
        if (c == ')') closed = true;
        else if (c == '(') closed = false;
        else if (c == ' ' && closed) return false;
    }
    return true;
}

std::string readRule(const std::string& real) {
    std::string s = real;
    std::replace(s.begin(), s.end(), '\\', '/');
#ifdef _WIN32
    if (s.size() > 1 && s[1] == ':') s = "/" + std::string(1, (char)std::tolower((unsigned char)s[0])) + s.substr(2);
#endif
    return "Read(/" + s + ")";
}

bool AccessBook::request(const AccessAsk& ask, const std::vector<std::string>& readable, const std::string& home) {
    auto answer = [&](const std::string& text) {
        replies.push_back("`" + ask.path + "` : " + text);
        return false;
    };
    if (ask.path.empty()) return answer("demande sans chemin : écris « @@ACCES <chemin absolu> ».");
    if (!util::pathFromUtf8(ask.path).is_absolute()) return answer("chemin relatif. Donne un chemin absolu.");
    const std::string real = realPath(ask.path);
    if (real.empty()) return answer("introuvable. Vérifie le chemin.");
    const fs::path p = util::pathFromUtf8(real);
    const std::string named = real == ask.path ? std::string() : " (chemin réel : `" + real + "`)";
    const bool dir = isDirectory(real);
    std::string inside;
    for (const AccessEntry& e : entries) {
        const fs::path ep = util::pathFromUtf8(e.path);
        const bool covers = ep == p || (e.dir && within(p, ep));
        if (e.state == AccessState::Refused) {
            if (covers) return answer("déjà refusé par l'utilisateur" + named + ". Ne le redemande pas et ne le contourne pas.");
            if (dir && within(ep, p)) inside = e.path;
        } else if (e.state == AccessState::Pending) {
            if (ep == p) return false;  // la même demande attend déjà (un élément d'un dossier en attente reste à part)
        } else if (covers) {
            return answer("déjà lisible" + named + ". Lis-le directement.");
        }
    }
    for (const std::string& r : readable)
        if (const std::string rr = realPath(r); !rr.empty() && within(p, util::pathFromUtf8(rr)))
            return answer("déjà lisible" + named + ". Lis-le directement.");
    if (!dir) {
        std::error_code ec;
        if (!fs::is_regular_file(p, ec)) return answer("ni un fichier ni un dossier : accès impossible.");
        if (!fileRuleExpressible(real))
            return answer("ce nom de fichier ne peut pas être autorisé seul (caractères spéciaux)" + named +
                          ". Demande son dossier si c'est nécessaire.");
    }
    AccessEntry e;
    e.id = nextId++;
    e.path = real;
    e.dir = dir;
    e.reason = ask.reason;
    e.warning = sensitiveWarning(real, home);
    if (!inside.empty())
        e.warning += (e.warning.empty() ? "" : " ") + std::string("Ce dossier contient un élément que vous avez refusé : ") + inside;
    entries.push_back(std::move(e));
    return true;
}

bool AccessBook::decide(int id, AccessState state) {
    for (AccessEntry& e : entries) {
        if (e.id != id || e.state != AccessState::Pending || state == AccessState::Pending) continue;
        const std::string what = std::string(e.dir ? "dossier" : "fichier") + " `" + e.path + "`";
        if (state != AccessState::Refused && (realPath(e.path) != e.path || isDirectory(e.path) != e.dir)) {
            replies.push_back(what + " : il a changé depuis la demande, rien n'a été accordé.");
            entries.erase(entries.begin() + (&e - entries.data()));
            return false;
        }
        e.state = state;
        replies.push_back(what + (state == AccessState::Refused
                                      ? " : REFUSÉ par l'utilisateur. Ne le redemande pas, ne le contourne ni par un autre "
                                        "outil ni par un agent ; poursuis sans."
                                      : state == AccessState::Always ? " : accordé en lecture, pour ce projet."
                                                                     : " : accordé en lecture, pour cet objectif."));
        dirty = true;
        return true;
    }
    return false;
}

bool AccessBook::revoke(int id) {
    const size_t n = entries.size();
    std::erase_if(entries, [&](const AccessEntry& e) {
        return e.id == id && (e.state == AccessState::Objective || e.state == AccessState::Always);
    });
    if (entries.size() == n) return false;
    dirty = true;
    return true;
}

void AccessBook::recheck() {
    std::erase_if(entries, [&](const AccessEntry& e) {
        if (!granted(e) || !replaced(e)) return false;
        const std::string what = std::string(e.dir ? "dossier" : "fichier") + " `" + e.path + "`";
        replies.push_back(what + " : il a changé depuis l'accord (lien ou autre type), l'accord est retiré.");
        notices.push_back("Lecture : l'accord est retiré, la cible a changé : " + e.path);
        dirty = true;
        return true;
    });
}

void AccessBook::endObjective() {
    replies.clear();
    const size_t n = entries.size();
    std::erase_if(entries, [](const AccessEntry& e) { return e.state != AccessState::Always; });
    if (entries.size() != n) dirty = true;
}

bool AccessBook::hasPending() const {
    return std::any_of(entries.begin(), entries.end(), [](const AccessEntry& e) { return e.state == AccessState::Pending; });
}

std::vector<AccessEntry> AccessBook::pending() const {
    std::vector<AccessEntry> v;
    for (const AccessEntry& e : entries)
        if (e.state == AccessState::Pending) v.push_back(e);
    return v;
}

std::vector<std::string> AccessBook::dirs() const {
    std::vector<std::string> v;
    for (const AccessEntry& e : entries)
        if (e.dir && granted(e) && intact(e)) v.push_back(e.path);
    return v;
}

std::vector<std::string> AccessBook::readRules() const {
    std::vector<std::string> v;
    for (const AccessEntry& e : entries)
        if (!e.dir && granted(e) && intact(e)) v.push_back(readRule(e.path));
    return v;
}

std::vector<std::string> AccessBook::denyEditRules() const {
    std::vector<std::string> v;
    for (const AccessEntry& e : entries) {
        if (!granted(e)) continue;
        std::string r = "Edit" + readRule(e.path).substr(4);
        if (e.dir) r.insert(r.size() - 1, r[r.size() - 2] == '/' ? "**" : "/**");
        v.push_back(std::move(r));
    }
    return v;
}

bool AccessBook::wasIssued(const std::string& s) const {
    return std::find(issued.begin(), issued.end(), s) != issued.end();
}

void AccessBook::noteIssued(const std::vector<std::string>& values) {
    for (const std::string& s : values)
        if (!wasIssued(s)) issued.push_back(s);
}

std::string AccessBook::takeReplies() {
    recheck();
    if (replies.empty()) return {};
    std::string s = "# Accès en lecture demandés\n";
    for (const std::string& r : replies) s += "- " + r + "\n";
    for (const AccessEntry& e : entries)
        if (e.state == AccessState::Pending) s += "- `" + e.path + "` : en attente de l'utilisateur.\n";
    replies.clear();
    return s;
}

json AccessBook::toJson() const {
    json list = json::array();
    for (const AccessEntry& e : entries)
        list.push_back({{"id", e.id}, {"path", e.path}, {"dir", e.dir}, {"reason", e.reason}, {"warning", e.warning},
                        {"state", stateKey(e.state)}});
    return {{"entries", list}, {"replies", replies}, {"issued", issued}, {"nextId", nextId}, {"dirty", dirty}};
}

void AccessBook::fromJson(const json& j) {
    *this = {};
    if (!j.is_object()) return;
    for (const json& x : j.value("entries", json::array())) {
        if (!x.is_object()) continue;
        AccessEntry e;
        e.id = x.value("id", 0);
        e.path = x.value("path", std::string());
        e.dir = x.value("dir", false);
        e.reason = x.value("reason", std::string());
        e.warning = x.value("warning", std::string());
        const std::string s = x.value("state", std::string("pending"));
        e.state = s == "objective" ? AccessState::Objective
                  : s == "always"  ? AccessState::Always
                  : s == "refused" ? AccessState::Refused
                                   : AccessState::Pending;
        if (!e.path.empty()) entries.push_back(std::move(e));
    }
    replies = j.value("replies", std::vector<std::string>{});
    issued = j.value("issued", std::vector<std::string>{});
    nextId = j.value("nextId", 1);
    // Ancien enregistrement, sans l'indicateur : seuls des accords justifient de remettre les réglages à jour.
    dirty = j.value("dirty", std::any_of(entries.begin(), entries.end(), granted));
}

}  // namespace claude
