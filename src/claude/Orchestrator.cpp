#include "claude/Orchestrator.h"
#include "claude/Friction.h"
#include "claude/TaskHistory.h"

#include "claude/LocalLane.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <functional>
#include <limits>
#include <regex>

#include <nlohmann/json.hpp>

#include "claude/ProjectKind.h"
#include "util/Paths.h"
#include "util/Strings.h"

namespace claude {

bool validTaskBranch(const std::string& name) {
    if (name.empty() || name.size() > 100 || name.find("..") != std::string::npos) return false;
    if (name.front() == '/' || name.back() == '/' || name.front() == '-') return false;
    if (util::startsWith(name, "orch/") || name == "HEAD") return false;
    for (char c : name)
        if (!(std::isalnum((unsigned char)c) || c == '.' || c == '_' || c == '-' || c == '/')) return false;
    return true;
}

using json = nlohmann::json;

namespace {

// Clé de comparaison : minuscules, accents de « DÉLÉGUER » ramenés, espaces retirés.
std::string normKey(std::string s) {
    util::replaceAll(s, "É", "E");
    util::replaceAll(s, "é", "e");
    util::replaceAll(s, "È", "E");
    util::replaceAll(s, "è", "e");
    return util::toLower(util::trim(s));
}

// Retire les décorations Markdown autour d'un nom (« **02 Build** », `x`, « … »).
std::string cleanName(std::string s) {
    static const std::vector<std::string> deco = {"**", "*", "`", "\"", "'", ":", "«", "»", "<", ">", " ", "\t"};
    bool again = true;
    while (again && !s.empty()) {
        again = false;
        for (auto& d : deco) {
            if (util::startsWith(s, d)) s.erase(0, d.size()), again = true;
            if (util::endsWith(s, d)) s.erase(s.size() - d.size()), again = true;
        }
    }
    return s;
}

// Partie d'une ligne après le mot-clé (« @@DELEGUER 02 Build » -> « 02 Build »).
std::string afterKeyword(const std::string& line) {
    size_t p = line.find_first_of(" \t:");
    return p == std::string::npos ? std::string() : util::trim(line.substr(p));
}

int leadingNumber(const std::string& s) {
    size_t i = 0;
    while (i < s.size() && std::isdigit((unsigned char)s[i])) ++i;
    return i == 0 ? -1 : std::atoi(s.substr(0, i).c_str());
}

// « 02 Build | modele=opus effort=high » -> agent + paramètres.
// titre="…" : nom court de la tâche. Retiré en premier : il peut contenir « | » ou « tests= ». Guillemet jamais fermé :
// le titre s'arrête au paramètre suivant ou à « | », le reste de l'en-tête est lu normalement.
std::string takeTitle(std::string& header) {
    const std::string low = util::toLower(header);
    size_t p = low.find("titre=");
    if (p == std::string::npos) p = low.find("title=");
    if (p == std::string::npos) return {};
    size_t from = header.find_first_not_of(' ', p + 6);
    if (from == std::string::npos) from = header.size();
    std::string value;
    size_t end = std::string::npos;
    for (auto [open, close] : {std::pair<std::string, std::string>{"\"", "\""}, {"«", "»"}, {"“", "”"}}) {
        if (header.compare(from, open.size(), open) != 0) continue;
        from += open.size();
        if (size_t c = header.find(close, from); c != std::string::npos) {
            value = header.substr(from, c - from);
            end = c + close.size();
        }
        break;
    }
    if (end == std::string::npos) {
        end = std::min(header.find('|', from), header.size());
        for (const char* key : {"modele", "model", "effort", "voie", "compte", "lane", "account", "apres", "après", "after",
                                "si", "quand", "tests", "fichiers", "files", "branche", "branch", "ressource", "ressources",
                                "resource", "resources", "jusquaubout"})
            end = std::min(end, low.find(" " + std::string(key) + "=", from));
        value = header.substr(from, end - from);
    }
    header.erase(p, end - p);
    for (const char* q : {"`", "*", "\"", "«", "»", "“", "”"}) util::replaceAll(value, q, "");
    value = util::trim(value);
    return value.size() > 100 ? util::truncateUtf8(value, 100) : value;
}

void parseDelegationHeader(const std::string& full, Delegation& d) {
    std::string header = full;
    d.title = takeTitle(header);
    size_t bar = header.find('|');
    d.agent = cleanName(bar == std::string::npos ? header : header.substr(0, bar));
    if (bar == std::string::npos) return;
    std::string params = header.substr(bar + 1);
    // tests=a,b : motifs ctest (casse conservée), virgules → alternative de regex
    if (size_t p = util::toLower(params).find("tests="); p != std::string::npos) {
        size_t e = params.find_first_of(" \t|;", p + 6);
        std::string v = util::trim(params.substr(p + 6, e == std::string::npos ? std::string::npos : e - p - 6));
        for (char& c : v)
            if (c == ',') c = '|';
        while (!v.empty() && v.back() == '|') v.pop_back();
        d.tests = v;
        params.erase(p, (e == std::string::npos ? params.size() : e) - p);
    }
    // branche=exp/x (ou branch=) : casse et « / » conservés
    for (const char* key : {"branche=", "branch="}) {
        size_t p = util::toLower(params).find(key);
        if (p == std::string::npos) continue;
        size_t k = std::string(key).size();
        size_t e = params.find_first_of(" \t|;,", p + k);
        d.branch = util::trim(params.substr(p + k, e == std::string::npos ? std::string::npos : e - p - k));
        while (!d.branch.empty() && (d.branch.back() == '`' || d.branch.back() == '.')) d.branch.pop_back();
        while (!d.branch.empty() && d.branch.front() == '`') d.branch.erase(0, 1);
        params.erase(p, (e == std::string::npos ? params.size() : e) - p);
        break;
    }
    // fichiers=a.md,src/x/** (ou files=) : motifs réservés, casse et « / * » conservés
    for (const char* key : {"fichiers=", "files="}) {
        size_t p = util::toLower(params).find(key);
        if (p == std::string::npos) continue;
        size_t k = std::string(key).size();
        size_t e = params.find_first_of(" \t|;", p + k);
        std::string v = params.substr(p + k, e == std::string::npos ? std::string::npos : e - p - k);
        for (const std::string& raw : util::split(v, ',')) {
            std::string f = util::trim(raw);  // pas cleanName : il retirerait les « * » des motifs
            for (const char* q : {"`", "\"", "'", "«", "»"}) util::replaceAll(f, q, "");
            f = util::trim(f);
            if (!f.empty() && std::find(d.reserve.begin(), d.reserve.end(), f) == d.reserve.end()) d.reserve.push_back(f);
        }
        params.erase(p, (e == std::string::npos ? params.size() : e) - p);
        break;
    }
    // ressource=carte,gpu (ou ressources=, resource=) : noms libres, en minuscules
    for (const char* key : {"ressources=", "ressource=", "resources=", "resource="}) {
        size_t p = util::toLower(params).find(key);
        if (p == std::string::npos) continue;
        size_t k = std::string(key).size();
        size_t e = params.find_first_of(" \t|;", p + k);
        std::string v = params.substr(p + k, e == std::string::npos ? std::string::npos : e - p - k);
        for (const std::string& raw : util::split(v, ',')) {
            std::string r = util::toLower(cleanName(util::trim(raw)));
            if (!r.empty() && std::find(d.resources.begin(), d.resources.end(), r) == d.resources.end())
                d.resources.push_back(r);
        }
        params.erase(p, (e == std::string::npos ? params.size() : e) - p);
        break;
    }
    for (char& c : params)
        if (c == ',' || c == ';' || c == '|') c = ' ';
    for (const std::string& tok : util::split(params, ' ')) {
        size_t eq = tok.find('=');
        if (eq == std::string::npos) continue;
        std::string k = normKey(tok.substr(0, eq));
        std::string v = util::toLower(cleanName(tok.substr(eq + 1)));
        if (k == "modele" || k == "model") d.model = v;
        else if (k == "effort") d.effort = v;
        else if (k == "voie" || k == "compte" || k == "lane" || k == "account") d.lane = v;
        else if (k == "apres" || k == "après" || k == "after" || k == "si" || k == "quand") d.after = v;
        else if (k == "jusquaubout") d.solo = d.handback = v == "oui" || v == "1";
    }
}

// « @@CERVEAU modele=sonnet effort=medium » : modèle et effort que l'orchestrateur se donne pour la suite.
void parseBrainSwitch(const std::string& header, Directives& d) {
    std::string params = header;
    for (char& c : params)
        if (c == ',' || c == ';' || c == '|') c = ' ';
    for (const std::string& tok : util::split(params, ' ')) {
        size_t eq = tok.find('=');
        if (eq == std::string::npos) continue;
        std::string k = normKey(tok.substr(0, eq));
        std::string v = util::toLower(cleanName(tok.substr(eq + 1)));
        if (k == "modele" || k == "model") d.brainModel = v;
        else if (k == "effort") d.brainEffort = v;
    }
    d.brainSwitch = !d.brainModel.empty() || !d.brainEffort.empty();
}

// Ligne d'option : « - x », « * x », « • x », « 1. x », « 2) x », « A) x », « b. x ».
bool optionLine(const std::string& t, std::string& out) {
    auto rest = [&](size_t n) {
        out = util::trim(t.substr(n));
        return !out.empty();
    };
    if (util::startsWith(t, "- ") || util::startsWith(t, "* ")) return rest(2);
    if (util::startsWith(t, "• ")) return rest(std::string("• ").size());
    size_t i = 0;
    while (i < t.size() && std::isdigit((unsigned char)t[i])) ++i;
    if (i > 0 && i + 1 < t.size() && (t[i] == '.' || t[i] == ')') && t[i + 1] == ' ') return rest(i + 2);
    // « a) x », « B) x », « C. x » (lettre minuscule suivie d'un point exclue : trop ambigu)
    if (t.size() > 3 && std::isalpha((unsigned char)t[0]) && t[2] == ' ' &&
        (t[1] == ')' || (t[1] == '.' && std::isupper((unsigned char)t[0]))))
        return rest(3);
    return false;
}

int effortRank(const std::string& e) {
    static const char* order[] = {"low", "medium", "high", "xhigh", "max"};
    for (int i = 0; i < 5; ++i)
        if (e == order[i]) return i + 1;
    return 0;
}

const char* stateKey(OrchState s) {
    switch (s) {
        case OrchState::Idle: return "idle";
        case OrchState::Thinking: return "thinking";
        case OrchState::Working: return "working";
        case OrchState::WaitingHuman: return "waitingHuman";
        case OrchState::Paused: return "paused";
        case OrchState::UsagePause: return "usagePause";
        case OrchState::Finished: return "finished";
    }
    return "idle";
}

OrchState stateFromKey(const std::string& k) {
    for (OrchState s : {OrchState::Idle, OrchState::Thinking, OrchState::Working, OrchState::WaitingHuman, OrchState::Paused,
                        OrchState::UsagePause, OrchState::Finished})
        if (k == stateKey(s)) return s;
    return OrchState::Idle;
}

std::string pct(double f) { return std::to_string((int)std::lround(f * 100)) + " %"; }

}  // namespace

// ---------------------------------------------------------------------------
// Directives
// ---------------------------------------------------------------------------

namespace {

int indentOf(const std::string& line) {
    int n = 0;
    for (char c : line) {
        if (c == ' ') ++n;
        else if (c == '\t') n += 4;
        else break;
    }
    return n;
}

// Une réponse du cerveau qui change la suite (sinon : simple discussion avec l'humain).
bool hasDirectives(const Directives& d) {
    return !d.delegations.empty() || !d.newAgents.empty() || !d.localTasks.empty() || !d.localTaskErrors.empty() ||
           d.needHuman || d.finished || d.pause || d.push || !d.interrupts.empty() || !d.jobs.empty() || !d.access.empty();
}

// Réponse dont les seules directives sont des @@INTERROMPRE : l'état de l'orchestration ne change pas (une question
// en attente reste posée).
bool onlyInterrupts(const Directives& d) {
    if (d.interrupts.empty() && d.jobs.empty() && d.access.empty()) return false;  // tâches de fond : même chose, rien ne change d'état
    Directives rest = d;
    rest.interrupts.clear();
    rest.jobs.clear();
    rest.access.clear();
    return !hasDirectives(rest);
}

// « - [ ] x », « - [x] x », « [ ] x » : choix explicite.
bool checkboxLine(const std::string& t, std::string& out) {
    std::string u = t;
    if (util::startsWith(u, "- ") || util::startsWith(u, "* ")) u = util::trim(u.substr(2));
    for (const char* box : {"[ ] ", "[x] ", "[X] "})
        if (util::startsWith(u, box)) {
            out = util::trim(u.substr(4));
            return !out.empty();
        }
    return false;
}

// « 1. x » / « 2) x » (numéro seul, pour repérer des questions numérotées).
bool numberedLine(const std::string& t, std::string& out) {
    size_t i = 0;
    while (i < t.size() && std::isdigit((unsigned char)t[i])) ++i;
    if (i > 0 && i + 1 < t.size() && (t[i] == '.' || t[i] == ')') && t[i + 1] == ' ') {
        out = util::trim(t.substr(i + 2));
        return !out.empty();
    }
    return false;
}

// Intitulé court : première ligne non vide, sans décorations Markdown.
std::string questionTitle(const std::string& text) {
    for (const std::string& raw : util::splitLines(text)) {
        std::string t = util::trim(raw);
        while (!t.empty() && t[0] == '#') t.erase(0, 1);
        util::replaceAll(t, "**", "");
        util::replaceAll(t, "`", "");
        t = util::trim(t);
        if (!t.empty()) return util::truncateUtf8(t, 160);
    }
    return {};
}

// Réponses suggérées : « … » placés dans une phrase qui parle de répondre.
std::vector<std::string> suggestedReplies(const std::string& text) {
    std::vector<std::string> out;
    const std::string open = "«", close = "»";
    size_t p = 0;
    while ((p = text.find(open, p)) != std::string::npos) {
        size_t e = text.find(close, p);
        if (e == std::string::npos) break;
        size_t sentence = text.rfind('.', p);
        sentence = sentence == std::string::npos ? 0 : sentence;
        std::string before = util::toLower(text.substr(sentence, p - sentence));
        std::string q = util::trim(text.substr(p + open.size(), e - p - open.size()));
        if (before.find("répon") != std::string::npos && !q.empty() && q.size() < 120 &&
            std::find(out.begin(), out.end(), q) == out.end())
            out.push_back(q);
        p = e + close.size();
    }
    return out;
}

}  // namespace

HumanQuestion splitQuestion(const std::string& body) {
    HumanQuestion q;
    std::vector<std::string> lines = util::splitLines(body);
    for (auto& l : lines)
        if (!l.empty() && l.back() == '\r') l.pop_back();
    // 1) Cases à cocher explicites, n'importe où dans le bloc.
    std::vector<std::string> boxes;
    std::string boxText;
    for (auto& raw : lines) {
        std::string opt;
        if (indentOf(raw) < 2 && checkboxLine(util::trim(raw), opt)) boxes.push_back(opt);
        else boxText += raw + "\n";
    }
    if (boxes.size() >= 2) {
        q.options = boxes;
        q.text = util::trim(boxText);
    } else {
        // 2) Liste finale de premier niveau : rien d'autre que des options (ou leur suite indentée) après elle.
        size_t first = lines.size();
        for (size_t i = 0; i < lines.size(); ++i) {
            std::string opt;
            if (indentOf(lines[i]) < 2 && optionLine(util::trim(lines[i]), opt)) {
                first = i;
                break;
            }
        }
        std::vector<std::string> opts;
        bool trailing = first < lines.size();
        for (size_t i = first; trailing && i < lines.size(); ++i) {
            std::string t = util::trim(lines[i]), opt;
            if (t.empty()) continue;
            if (indentOf(lines[i]) < 2 && optionLine(t, opt)) opts.push_back(opt);
            else if (indentOf(lines[i]) >= 2 && !opts.empty()) opts.back() += " " + t;  // suite de l'option
            else trailing = false;
        }
        if (trailing && opts.size() >= 2) {
            q.options = opts;
            std::string text;
            for (size_t i = 0; i < first; ++i) text += lines[i] + "\n";
            q.text = util::trim(text);
        } else {
            q.text = util::trim(body);
        }
    }
    q.title = questionTitle(q.text);
    if (q.options.empty()) q.suggestions = suggestedReplies(q.text);
    return q;
}

std::vector<HumanQuestion> splitQuestions(const std::string& body) {
    std::vector<std::string> lines = util::splitLines(body);
    for (auto& l : lines)
        if (!l.empty() && l.back() == '\r') l.pop_back();
    std::vector<size_t> items;
    std::vector<std::string> heads;
    for (size_t i = 0; i < lines.size(); ++i) {
        std::string head;
        if (indentOf(lines[i]) < 2 && numberedLine(util::trim(lines[i]), head)) {
            items.push_back(i);
            heads.push_back(head);
        }
    }
    if (items.size() >= 2) {
        // Des questions plutôt que des choix : longues, interrogatives, titrées en gras ou suivies de détails.
        bool questionList = false;
        for (size_t k = 0; k < items.size(); ++k) {
            size_t next = k + 1 < items.size() ? items[k + 1] : lines.size();
            bool hasBody = false;
            for (size_t i = items[k] + 1; i < next; ++i)
                if (!util::trim(lines[i]).empty()) hasBody = true;
            const std::string& h = heads[k];
            if (h.size() > 90 || h.find('?') != std::string::npos || util::startsWith(h, "**") || hasBody) questionList = true;
        }
        if (questionList) {
            std::vector<HumanQuestion> out;
            std::string pre;
            for (size_t i = 0; i < items[0]; ++i) pre += lines[i] + "\n";
            pre = util::trim(pre);
            for (size_t k = 0; k < items.size(); ++k) {
                size_t next = k + 1 < items.size() ? items[k + 1] : lines.size();
                std::string text = heads[k] + "\n";
                for (size_t i = items[k] + 1; i < next; ++i) text += lines[i] + "\n";
                HumanQuestion q = splitQuestion(text);
                q.title = questionTitle(heads[k]);
                if (k == 0 && !pre.empty()) q.text = pre + "\n\n" + q.text;
                out.push_back(std::move(q));
            }
            return out;
        }
    }
    return {splitQuestion(body)};
}

namespace {
// « @@NOUVEAU_SUPER_AGENT », « @@NOUVEAU SUPER AGENT », « @@SUPER_AGENT », « @@CRÉER_SUPER_AGENT ».
bool superAgentKey(const std::string& k) {
    std::string first = k.substr(0, k.find_first_of(" \t"));
    bool lead = util::startsWith(k, "@@nouv") || util::startsWith(k, "@@creer") || util::startsWith(k, "@@super");
    if (!lead) return false;
    if (first.find("super") != std::string::npos) return true;
    // « @@NOUVEAU SUPER AGENT X » ; pas « @@NOUVEL_AGENT Superviseur »
    std::string rest = util::trim(k.substr(first.size()));
    if (util::startsWith(first, "@@nouvel")) return false;
    return util::startsWith(rest, "super agent") || util::startsWith(rest, "super_agent") ||
           util::startsWith(rest, "super-agent");
}
// « @@NOUVEL_AGENT », « @@NOUVEL AGENT », « @@CRÉER_AGENT »… (super agents compris)
bool newAgentKey(const std::string& k) {
    return util::startsWith(k, "@@nouvel") || util::startsWith(k, "@@creer") || superAgentKey(k);
}
std::string noCircumflex(std::string s) {
    util::replaceAll(s, "Â", "a");  // toLower ne touche pas aux lettres accentuées
    util::replaceAll(s, "â", "a");
    util::replaceAll(s, "È", "e");
    util::replaceAll(s, "è", "e");
    return s;
}
// « @@TACHE_DE_FOND », « @@TÂCHE DE FOND », « @@FOND », « @@ARRIERE_PLAN ». À tester AVANT localTaskKey.
bool jobKey(const std::string& k) {
    std::string s = noCircumflex(k);
    return util::startsWith(s, "@@tache_de_fond") || util::startsWith(s, "@@tache de fond") ||
           util::startsWith(s, "@@tache-de-fond") || util::startsWith(s, "@@fond") || util::startsWith(s, "@@arriere");
}
// « @@TACHE_LOCALE », « @@TÂCHE LOCALE », « @@LOCAL_TASK ».
bool localTaskKey(const std::string& k) {
    std::string s = noCircumflex(k);
    return !jobKey(k) && (util::startsWith(s, "@@tache") || util::startsWith(s, "@@local"));
}
// En-tête « 03 Eval | delai=6h » : agent (peut être vide) et délai en minutes (0 = défaut).
void parseJobHeader(const std::string& header, JobRequest& j) {
    std::string h = header;
    std::string agentPart = h, params;
    if (size_t bar = h.find('|'); bar != std::string::npos) {
        agentPart = h.substr(0, bar);
        params = h.substr(bar + 1);
    }
    j.agent = cleanName(util::trim(agentPart));
    for (const std::string& tok : util::split(params, ' ')) {
        size_t eq = tok.find('=');
        if (eq == std::string::npos) continue;
        std::string k = normKey(tok.substr(0, eq));
        if (k != "delai" && k != "timeout" && k != "duree") continue;
        std::string v = util::toLower(cleanName(tok.substr(eq + 1)));
        double n = std::atof(v.c_str());
        if (n <= 0) continue;
        bool hours = v.find('h') != std::string::npos;
        j.timeoutMinutes = (int)std::lround(hours ? n * 60 : n);
    }
}
// « @@TACHE_DE_FOND 03 Eval | delai=6h » → « 03 Eval | delai=6h » : ce qui suit le mot-clé, composé ou non.
std::string jobHeader(const std::string& t) {
    size_t sp = t.find_first_of(" \t");
    std::string kw = noCircumflex(normKey(t.substr(0, sp)));
    if (sp == std::string::npos || (kw != "@@tache" && kw != "@@tâche")) return afterKeyword(t);
    // « @@TACHE DE FOND … » : les mots « de fond » font partie du mot-clé
    std::string rest = util::trim(t.substr(sp));
    for (const char* w : {"de ", "fond"})
        if (util::startsWith(util::toLower(rest), w)) rest = util::trim(rest.substr(std::string(w).size()));
    return rest;
}
// Nom après le mot-clé ; « @@NOUVEL AGENT 09 Interface » laisse « AGENT 09 Interface » : on retire « agent ».
std::string newAgentName(const std::string& line) {
    std::string n = afterKeyword(line);
    if (util::startsWith(normKey(n), "agent ") || util::startsWith(normKey(n), "agent:")) n = util::trim(n.substr(6));
    size_t bar = n.find('|');
    if (bar != std::string::npos) n = n.substr(0, bar);
    return cleanAgentName(n);
}
}  // namespace

std::string cleanAgentName(const std::string& name) {
    std::string s = util::trim(name);
    while (!s.empty() && (s.back() == '.' || s.back() == ' ')) s.pop_back();  // « `Nom`. » : ponctuation de phrase
    s = cleanName(s);
    std::string out;
    for (char c : s) {
        if (c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|' ||
            (unsigned char)c < 0x20)
            c = ' ';
        if (c == ' ' && (out.empty() || out.back() == ' ')) continue;
        out += c;
    }
    out = util::trim(out);
    while (!out.empty() && (out.back() == '.' || out.back() == ' ')) out.pop_back();  // interdit en fin de nom (Windows)
    if (out.size() > 60) out = util::trim(util::truncateUtf8(out, 60));
    return out;
}

void parseSuperHeader(const std::string& header, std::string& name, std::vector<std::string>& team) {
    team.clear();
    std::string h = util::trim(header);
    // « SUPER AGENT X » (mot-clé écrit avec des espaces) : les mots du mot-clé sont retirés.
    for (const char* w : {"super_agent", "super-agent", "super", "agent"}) {
        std::string lw = util::toLower(h);
        size_t n = std::string(w).size();
        if (util::startsWith(lw, w) && (lw.size() == n || lw[n] == ' ' || lw[n] == ':' || lw[n] == '\t'))
            h = util::trim(h.substr(n));
        if (!h.empty() && h[0] == ':') h = util::trim(h.substr(1));
    }
    size_t bar = h.find('|');
    name = cleanAgentName(bar == std::string::npos ? h : h.substr(0, bar));
    if (bar == std::string::npos) return;
    std::string params = h.substr(bar + 1);
    util::replaceAll(params, "Équipe", "equipe");  // toLower ne touche pas aux lettres accentuées
    util::replaceAll(params, "équipe", "equipe");
    std::string low = util::toLower(params);
    size_t at = std::string::npos, klen = 0;
    for (const char* key : {"equipe=", "equipe :", "equipe:", "dirige=", "dirige :", "dirige:", "team="}) {
        size_t p = low.find(key);
        if (p != std::string::npos) {
            at = p;
            klen = std::string(key).size();
            break;
        }
    }
    if (at == std::string::npos) return;
    std::string v = params.substr(at + klen);
    for (const std::string& raw : util::split(v, ',')) {
        std::string n = cleanAgentName(raw);
        if (!n.empty() && std::find(team.begin(), team.end(), n) == team.end()) team.push_back(n);
    }
}

Directives parseDirectives(const std::string& text) {
    Directives d;
    enum class Mode { None, Standing, Access, Delegate, Human, Done, Wait, Pause, Push, NewAgent, LocalTask, Interrupt, Job, Brain } mode = Mode::None;
    Delegation cur;
    JobRequest jobCur;
    AgentInterrupt stopCur;
    std::string newName;
    bool newSuper = false;
    std::vector<std::string> newTeam;
    std::string body;
    auto flush = [&] {
        std::string b = util::trim(body);
        switch (mode) {
            case Mode::Delegate:
                if (!cur.agent.empty()) {
                    cur.task = b;
                    d.delegations.push_back(cur);
                }
                break;
            case Mode::NewAgent:
                if (!newName.empty()) {
                    NewAgent a{newName, b, newSuper, newTeam};
                    // Sous-équipe écrite dans le corps (« Équipe : a, b ») plutôt que dans l'en-tête.
                    if (newSuper && a.team.empty())
                        for (const std::string& l : util::splitLines(b)) {
                            std::string n, tl = util::trim(l);
                            while (!tl.empty() && (tl[0] == '-' || tl[0] == '*')) tl = util::trim(tl.substr(1));
                            util::replaceAll(tl, "**", "");
                            std::vector<std::string> team;
                            parseSuperHeader("x | " + tl, n, team);
                            if (!team.empty() && (util::startsWith(util::toLower(tl), "equipe") ||
                                                  util::startsWith(tl, "Équipe") || util::startsWith(tl, "équipe") ||
                                                  util::startsWith(util::toLower(tl), "dirige"))) {
                                a.team = team;
                                break;
                            }
                        }
                    d.newAgents.push_back(std::move(a));
                }
                break;
            case Mode::Job:
                if (!b.empty()) {
                    // Commande en bloc de code (```bash … ```) : les clôtures sont retirées.
                    std::string cmd;
                    for (const std::string& l : util::splitLines(b))
                        if (!util::startsWith(util::trim(l), "```")) cmd += (cmd.empty() ? "" : "\n") + l;
                    jobCur.command = util::trim(cmd);
                    if (!jobCur.command.empty()) d.jobs.push_back(jobCur);
                }
                break;
            case Mode::Interrupt:
                if (!stopCur.agent.empty()) {
                    stopCur.reason = util::trim(stopCur.reason + (stopCur.reason.empty() || b.empty() ? "" : "\n") + b);
                    d.interrupts.push_back(stopCur);
                }
                break;
            case Mode::Access: d.access.push_back(parseAccessAsk(b)); break;
            case Mode::Standing:
                if (!b.empty()) d.standing.push_back(b);
                break;
            case Mode::Pause:
                d.pause = true;
                d.pauseNote += (d.pauseNote.empty() ? "" : "\n\n") + b;
                break;
            case Mode::Human:
                if (looksLikePauseNotice(b)) {  // annonce de pause écrite comme une question : traitée comme @@PAUSE
                    d.pause = true;
                    d.pauseNote += (d.pauseNote.empty() ? "" : "\n\n") + b;
                } else if (!b.empty()) {
                    d.needHuman = true;
                    d.question += (d.question.empty() ? "" : "\n\n") + b;
                    for (auto& q : splitQuestions(b)) d.questions.push_back(std::move(q));
                }
                break;
            case Mode::Done:
                d.finished = true;
                d.summary += (d.summary.empty() ? "" : "\n\n") + b;
                break;
            case Mode::Wait: d.wait = true; break;
            case Mode::Brain:
                if (d.brainSwitch) d.brainSwitchNote = b;
                break;
            case Mode::Push:
                d.push = true;
                d.pushNote += (d.pushNote.empty() ? "" : "\n") + b;
                break;
            case Mode::LocalTask: {
                LocalTask t;
                std::string err;
                if (parseLocalTask(b, t, err)) d.localTasks.push_back(std::move(t));
                else d.localTaskErrors.push_back(err + (b.empty() ? "" : " : " + util::firstLine(b, 120)));
                break;
            }
            case Mode::None: break;
        }
        mode = Mode::None;
        cur = Delegation{};
        jobCur = JobRequest{};
        stopCur = AgentInterrupt{};
        newName.clear();
        newSuper = false;
        newTeam.clear();
        body.clear();
    };
    for (const std::string& raw : util::splitLines(text)) {
        std::string line = raw;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::string t = util::trim(line);
        std::string k = normKey(t);
        if (util::startsWith(k, "@@")) {
            if (util::startsWith(k, "@@fin")) {
                flush();
                continue;
            }
            if (util::startsWith(k, "@@consigne")) {
                flush();
                mode = Mode::Standing;
                body = afterKeyword(t) + "\n";
                continue;
            }
            if (util::startsWith(k, "@@pousser") || util::startsWith(k, "@@push")) {
                flush();
                mode = Mode::Push;
                body = afterKeyword(t) + "\n";
                continue;
            }
            if (util::startsWith(k, "@@deleguer")) {
                flush();
                mode = Mode::Delegate;
                parseDelegationHeader(afterKeyword(t), cur);
                continue;
            }
            if (util::startsWith(k, "@@interromp") || util::startsWith(k, "@@interrupt")) {
                // « @@INTERROMPRE <agent> [| raison] », la raison peut aussi suivre sur les lignes du bloc.
                flush();
                mode = Mode::Interrupt;
                std::string head = afterKeyword(t);
                size_t bar = head.find('|');
                if (bar != std::string::npos) {
                    stopCur.reason = util::trim(head.substr(bar + 1));
                    head = head.substr(0, bar);
                }
                stopCur.agent = cleanAgentName(head);
                continue;
            }
            if (superAgentKey(k)) {
                flush();
                mode = Mode::NewAgent;
                newSuper = true;
                parseSuperHeader(afterKeyword(t), newName, newTeam);
                continue;
            }
            if (newAgentKey(k)) {
                flush();
                mode = Mode::NewAgent;
                newName = newAgentName(t);
                continue;
            }
            if (jobKey(k)) {
                flush();
                mode = Mode::Job;
                parseJobHeader(jobHeader(t), jobCur);
                continue;
            }
            if (localTaskKey(k)) {
                flush();
                mode = Mode::LocalTask;
                body = afterKeyword(t) + "\n";
                continue;
            }
            if (util::startsWith(k, "@@humain")) {
                flush();
                mode = Mode::Human;
                body = afterKeyword(t) + "\n";
                continue;
            }
            if (util::startsWith(k, "@@termine")) {
                flush();
                mode = Mode::Done;
                body = afterKeyword(t) + "\n";
                continue;
            }
            if (util::startsWith(k, "@@cerveau") || util::startsWith(k, "@@orchestrateur") || util::startsWith(k, "@@brain")) {
                flush();
                mode = Mode::Brain;
                parseBrainSwitch(afterKeyword(t), d);
                continue;
            }
            if (util::startsWith(k, "@@acces")) {
                flush();
                mode = Mode::Access;
                body = afterKeyword(t) + "\n";
                continue;
            }
            if (util::startsWith(k, "@@attendre")) {
                flush();
                mode = Mode::Wait;
                continue;
            }
            if (util::startsWith(k, "@@pause")) {
                flush();
                mode = Mode::Pause;
                body = afterKeyword(t) + "\n";
                continue;
            }
        }
        if (mode != Mode::None) body += line + "\n";
    }
    flush();  // bloc non refermé : accepté
    return d;
}

int matchAgent(const std::string& name, const std::vector<std::string>& agents) {
    std::string n = normKey(cleanName(name));
    if (n.empty()) return -1;
    for (size_t i = 0; i < agents.size(); ++i)
        if (normKey(agents[i]) == n) return (int)i;
    // Numéro en tête (« 02 », « 2 », « 02 - Build »)
    if (int num = leadingNumber(n); num >= 0) {
        int found = -1, count = 0;
        for (size_t i = 0; i < agents.size(); ++i)
            if (leadingNumber(normKey(agents[i])) == num) found = (int)i, ++count;
        if (count == 1) return found;
    }
    // Fragment unique
    int found = -1, count = 0;
    for (size_t i = 0; i < agents.size(); ++i) {
        std::string a = normKey(agents[i]);
        if (a.find(n) != std::string::npos || n.find(a) != std::string::npos) found = (int)i, ++count;
    }
    return count == 1 ? found : -1;
}

std::string lastTurnText(const std::vector<Entry>& entries) {
    size_t start = 0;
    for (size_t i = entries.size(); i-- > 0;)
        if (entries[i].kind == EntryKind::User && entries[i].parentToolUseId.empty()) {
            start = i + 1;
            break;
        }
    std::string out;
    for (size_t i = start; i < entries.size(); ++i) {
        const Entry& e = entries[i];
        if (!e.parentToolUseId.empty()) continue;
        std::string piece;
        if (e.kind == EntryKind::Assistant) piece = e.text;
        else if (e.kind == EntryKind::Error) {
            // Certains comptes (passerelle) renvoient aussi le texte final comme résultat en erreur : pas de doublon.
            if (!util::trim(e.text).empty() && out.find(util::trim(e.text)) != std::string::npos) continue;
            piece = "[Erreur] " + e.text;
        } else continue;
        if (util::trim(piece).empty()) continue;
        if (!out.empty()) out += "\n\n";
        out += piece;
    }
    return out;
}

namespace {

size_t turnStart(const std::vector<Entry>& entries) {
    for (size_t i = entries.size(); i-- > 0;)
        if (entries[i].kind == EntryKind::User && entries[i].parentToolUseId.empty()) return i + 1;
    return 0;
}

// Le compte rendu demandé aux agents (« **Fait** : … », « Fait : », « ## Fait »).
bool hasReportMarker(const std::string& text) {
    for (const std::string& raw : util::splitLines(text)) {
        std::string l = util::trim(raw);
        size_t k = 0;
        while (k < l.size() && (l[k] == '*' || l[k] == '#' || l[k] == '-' || l[k] == ' ' || l[k] == '_')) ++k;
        if (l.compare(k, 4, "Fait") == 0) return true;
    }
    return false;
}

}  // namespace

std::string finalTurnText(const std::vector<Entry>& entries) {
    const size_t start = turnStart(entries);
    size_t from = entries.size(), lastTool = std::string::npos;
    for (size_t i = start; i < entries.size(); ++i) {
        const Entry& e = entries[i];
        if (!e.parentToolUseId.empty()) continue;
        if (e.kind == EntryKind::ToolUse) lastTool = i;
        if (e.kind == EntryKind::Assistant && hasReportMarker(e.text)) from = i;
    }
    if (from == entries.size()) from = lastTool == std::string::npos ? start : lastTool + 1;
    std::string out;
    for (size_t i = from; i < entries.size(); ++i) {
        const Entry& e = entries[i];
        if (!e.parentToolUseId.empty()) continue;
        std::string piece;
        if (e.kind == EntryKind::Assistant) piece = e.text;
        else if (e.kind == EntryKind::Error) {
            // Certains comptes (passerelle) renvoient aussi le texte final comme résultat en erreur : pas de doublon.
            if (!util::trim(e.text).empty() && out.find(util::trim(e.text)) != std::string::npos) continue;
            piece = "[Erreur] " + e.text;
        } else continue;
        if (util::trim(piece).empty()) continue;
        if (!out.empty()) out += "\n\n";
        out += piece;
    }
    return util::trim(out).empty() ? lastTurnText(entries) : out;
}

bool turnDeferredResult(const std::vector<Entry>& entries) {
    bool background = false;
    for (size_t i = turnStart(entries); i < entries.size(); ++i) {
        const Entry& e = entries[i];
        if (!e.parentToolUseId.empty() || e.kind != EntryKind::ToolUse) continue;
        // Réponse de Claude Code : « Command running in background with ID: … You will be notified when it completes. »
        if (e.toolResult.find("running in background") != std::string::npos ||
            (e.toolInput.find("\"run_in_background\": true") != std::string::npos && e.toolResult.empty()))
            background = true;
    }
    return background && !hasReportMarker(finalTurnText(entries));
}

static std::vector<FileEdit> fileToolsSince(const std::vector<Entry>& entries, int64_t since, const std::string& cwd,
                                            bool reads);

std::vector<FileEdit> fileEditsSince(const std::vector<Entry>& entries, int64_t since, const std::string& cwd) {
    return fileToolsSince(entries, since, cwd, false);
}

std::vector<FileEdit> fileReadsSince(const std::vector<Entry>& entries, int64_t since, const std::string& cwd) {
    return fileToolsSince(entries, since, cwd, true);
}

static std::string normPattern(std::string p) {
    std::replace(p.begin(), p.end(), '\\', '/');
    p = util::toLower(util::trim(p));
    while (util::startsWith(p, "./")) p.erase(0, 2);
    while (!p.empty() && p.front() == '/') p.erase(0, 1);
    if (!p.empty() && p.back() == '/') p += "**";
    return p;
}

static bool globMatch(const char* p, const char* s) {
    for (;;) {
        if (!*p) return !*s;
        if (p[0] == '*' && p[1] == '*') {
            p += 2;
            if (*p == '/') ++p;  // « a/**/b » couvre aussi « a/b »
            for (const char* t = s;; ++t) {
                if (globMatch(p, t)) return true;
                if (!*t) return false;
            }
        }
        if (*p == '*') {
            ++p;
            for (const char* t = s;; ++t) {
                if (globMatch(p, t)) return true;
                if (!*t || *t == '/') return false;
            }
        }
        if (!*s) return false;
        if (*p != '?' && *p != *s) return false;
        if (*p == '?' && *s == '/') return false;
        ++p, ++s;
    }
}

bool pathMatchesPattern(const std::string& pattern, const std::string& path) {
    std::string p = normPattern(pattern), s = normPattern(path);
    if (p.empty() || s.empty()) return false;
    if (globMatch(p.c_str(), s.c_str())) return true;
    // Sans joker : le motif peut aussi être un dossier (« docs/rapport » couvre docs/rapport/x.md).
    return p.find_first_of("*?") == std::string::npos && util::startsWith(s, p + "/");
}

bool pathPatternsOverlap(const std::string& a, const std::string& b) {
    std::string x = normPattern(a), y = normPattern(b);
    if (x.empty() || y.empty()) return false;
    if (x == y || pathMatchesPattern(x, y) || pathMatchesPattern(y, x)) return true;
    // Deux motifs à jokers : ils se recoupent peut-être si la partie fixe de l'un prolonge celle de l'autre.
    auto fixed = [](const std::string& s) { return s.substr(0, s.find_first_of("*?")); };
    bool wx = x.find_first_of("*?") != std::string::npos, wy = y.find_first_of("*?") != std::string::npos;
    if (!wx || !wy) return false;
    std::string fx = fixed(x), fy = fixed(y);
    return util::startsWith(fx, fy) || util::startsWith(fy, fx);
}

static std::vector<FileEdit> fileToolsSince(const std::vector<Entry>& entries, int64_t since, const std::string& cwd,
                                            bool reads) {
    auto norm = [](std::string p) {
        std::replace(p.begin(), p.end(), '\\', '/');
        return p;
    };
    std::string root = norm(cwd);
    while (!root.empty() && root.back() == '/') root.pop_back();
    const std::string rootKey = util::toLower(root) + "/";
    size_t first = entries.size();
    while (first > 0 && entries[first - 1].time >= since) --first;
    std::vector<FileEdit> out;
    for (size_t i = first; i < entries.size(); ++i) {
        const Entry& e = entries[i];
        if (e.kind != EntryKind::ToolUse || e.toolError) continue;
        const char* key = e.toolName == "NotebookEdit" ? "\"notebook_path\"" : "\"file_path\"";
        if (reads ? e.toolName != "Read"
                  : (e.toolName != "Edit" && e.toolName != "Write" && e.toolName != "MultiEdit" &&
                     e.toolName != "NotebookEdit"))
            continue;
        // Extraction directe de la chaîne : l'entrée d'un Write contient tout le fichier, inutile de l'analyser.
        size_t k = e.toolInput.find(key);
        if (k == std::string::npos) continue;
        size_t q = e.toolInput.find('"', e.toolInput.find(':', k) + 1);
        if (q == std::string::npos) continue;
        size_t end = q + 1;
        while (end < e.toolInput.size() && e.toolInput[end] != '"') end += e.toolInput[end] == '\\' ? 2 : 1;
        if (end >= e.toolInput.size()) continue;
        std::string path;
        try {
            path = json::parse(e.toolInput.substr(q, end - q + 1)).get<std::string>();
        } catch (...) {
            continue;
        }
        path = norm(path);
        if (!root.empty() && util::startsWith(util::toLower(path), rootKey)) path = path.substr(rootKey.size());
        if (!out.empty() && out.back().path == path) out.back().time = e.time;
        else out.push_back({path, e.time});
    }
    return out;
}

std::vector<AddedText> addedTextsSince(const std::vector<Entry>& entries, int64_t since, const std::string& cwd) {
    std::string root = cwd;
    std::replace(root.begin(), root.end(), '\\', '/');
    while (!root.empty() && root.back() == '/') root.pop_back();
    const std::string rootKey = util::toLower(root) + "/";
    auto rel = [&](std::string p) {
        std::replace(p.begin(), p.end(), '\\', '/');
        if (!root.empty() && util::startsWith(util::toLower(p), rootKey)) p = p.substr(rootKey.size());
        return p;
    };
    size_t first = entries.size();
    while (first > 0 && entries[first - 1].time >= since) --first;
    std::vector<AddedText> out;
    for (size_t i = first; i < entries.size(); ++i) {
        const Entry& e = entries[i];
        if (e.kind != EntryKind::ToolUse || e.toolError) continue;
        const std::string& n = e.toolName;
        if (n != "Write" && n != "Edit" && n != "MultiEdit" && n != "NotebookEdit" && n != "Bash") continue;
        if (n == "Bash" && e.toolInput.find("git commit") == std::string::npos) continue;
        json in = json::parse(e.toolInput, nullptr, false);
        if (!in.is_object()) continue;
        auto str = [&](const char* k) { return in.contains(k) && in[k].is_string() ? in[k].get<std::string>() : std::string(); };
        if (n == "Bash") {
            out.push_back({"(commit)", str("command")});
            continue;
        }
        std::string path = rel(str(n == "NotebookEdit" ? "notebook_path" : "file_path"));
        if (n == "Write") out.push_back({path, str("content")});
        else if (n == "Edit") out.push_back({path, str("new_string")});
        else if (n == "NotebookEdit") out.push_back({path, str("new_source")});
        else if (in.contains("edits") && in["edits"].is_array())
            for (auto& ed : in["edits"])
                if (ed.is_object() && ed.contains("new_string") && ed["new_string"].is_string())
                    out.push_back({path, ed["new_string"].get<std::string>()});
    }
    return out;
}

std::vector<std::string> steeringTraces(const std::string& text, const std::vector<std::string>& agentNames, size_t max) {
    std::vector<std::string> found;
    if (text.empty() || max == 0) return found;
    // Motifs ASCII : la recherche se fait sur le texte en minuscules (octets UTF-8 inchangés hors ASCII).
    static const std::regex agentNum(R"(\bagents?\s+\d{1,2}\b)");
    static const std::regex cycleNum(R"(\bcycles?\s+\d{1,4}\b)");
    static const std::regex tool(R"(claudedesk|\borch/[a-z0-9_-]+|t(â|a)che de l'orchestrateur)");
    // Noms d'agents numérotés (« 07 Rapport ») : les noms sans numéro sont des mots ordinaires, pas des traces.
    std::vector<std::string> names;
    for (const std::string& a : agentNames)
        if (!a.empty() && std::isdigit((unsigned char)a[0]) && a.find(' ') != std::string::npos) names.push_back(util::toLower(a));
    for (const std::string& raw : util::splitLines(text)) {
        std::string low = util::toLower(raw);
        bool hit = std::regex_search(low, agentNum) || std::regex_search(low, cycleNum) || std::regex_search(low, tool);
        for (size_t k = 0; !hit && k < names.size(); ++k) hit = low.find(names[k]) != std::string::npos;
        if (!hit) continue;
        std::string line = util::trim(raw);
        found.push_back(util::truncateUtf8(line, 100));
        if (found.size() >= max) break;
    }
    return found;
}

bool reportIsEmpty(const std::string& report) {
    std::string meaningful;
    for (const std::string& raw : util::splitLines(report)) {
        std::string l = util::trim(raw);
        if (l.empty() || util::startsWith(l, "[Erreur]")) continue;
        meaningful += l;
    }
    for (const char* deco : {"*", "#", "_", "`", "-", " "}) util::replaceAll(meaningful, deco, "");
    // Rien du tout (ou seulement une erreur de passerelle) : une réponse courte (« ok ») reste un compte rendu.
    return meaningful.empty() || meaningful == "(nocontent)" || meaningful == "(aucuntexterendu)";
}

namespace {

// Ligne de rubrique d'un compte rendu : « **Vérifié** : x », « - **Vérifié :** », « ## Vérifié », « Preuve : x »,
// ou un libellé en gras seul sur sa ligne (« **Vérifié** », puis les preuves dessous).
struct RubricLine {
    bool isRubric = false;
    bool heading = false;  // titre qui ferme la rubrique précédente (une puce ne ferme rien)
    int level = 0;         // nombre de « # » d'un titre Markdown (0 = pas un titre #)
    int bulletBold = -1;   // retrait d'une puce à libellé en gras (-1 = autre forme)
    std::string label, rest;
};

// Rubriques habituelles des comptes rendus (celles demandées aux agents, et leurs variantes). Une ligne « Libellé : x »
// sans gras ni « # » ne ferme une rubrique que si elle en est une : « Résultat : 502/502 » reste dans le contenu.
bool knownRubric(const std::string& label) {
    const std::string k = util::toLower(util::foldAccents(util::trim(label)));
    static const char* const known[] = {"commit", "message de commit", "fait", "verifie", "preuve", "commandes lancees",
                                        "tests", "resultats des tests", "verification", "fichiers", "reste",
                                        "reste / bloquant", "bloquant", "limites", "besoins", "non verifie",
                                        "ce qui n'est pas verifie", "decisions"};
    for (const char* p : known)
        if (k == p) return true;
    return false;
}

// Intitulés qui attendent une preuve : « Vérifié », « Preuve », « Vérification », « Commandes lancées », « Tests »…
bool proofLabel(const std::string& label) {
    const std::string k = util::toLower(util::foldAccents(util::trim(label)));
    for (const char* p : {"verifi", "preuve", "commandes lanc", "resultats des test"})
        if (util::startsWith(k, p)) return true;
    return k == "tests" || k == "test";
}

RubricLine parseRubricLine(const std::string& raw) {
    RubricLine r;
    std::string s = util::trim(raw);
    if (s.empty()) return r;
    if (s[0] == '#') {
        size_t k = 0;
        while (k < s.size() && (s[k] == '#' || s[k] == ' ')) {
            if (s[k] == '#') ++r.level;
            ++k;
        }
        r.label = util::trim(s.substr(k));
        while (!r.label.empty() && (r.label.back() == ':' || r.label.back() == '*')) r.label.pop_back();
        r.label = util::trim(r.label);
        r.isRubric = r.heading = !r.label.empty();
        return r;
    }
    bool bullet = false;
    if (s.size() >= 2 && (s[0] == '-' || s[0] == '*') && s[1] == ' ') {
        bullet = true;
        s = util::trim(s.substr(2));
    }
    if (util::startsWith(s, "**")) {
        const size_t close = s.find("**", 2);
        if (close == std::string::npos) return r;
        std::string inner = util::trim(s.substr(2, close - 2));
        const std::string after = util::trim(s.substr(close + 2));
        const bool colonInside = !inner.empty() && inner.back() == ':';
        if (colonInside) inner = util::trim(inner.substr(0, inner.size() - 1));
        if (inner.empty()) return r;
        const bool colon = colonInside || util::startsWith(after, ":");
        // « **Vérifié** (mac-debug) », « **Vérifié** — … » : sans « : », seulement pour un libellé connu.
        const bool noted = !colon && (util::startsWith(after, "(") || util::startsWith(after, "—") ||
                                      util::startsWith(after, "–") || util::startsWith(after, "- "));
        if (!colon && !after.empty() && !(noted && (knownRubric(inner) || proofLabel(inner)))) return r;
        r.label = inner;
        r.rest = !colonInside && colon ? after.substr(1) : after;
        if (noted) {  // la précision entre parenthèses et le tiret ne sont pas des preuves
            const size_t end = r.rest[0] == '(' ? r.rest.find(')') : std::string::npos;
            if (end != std::string::npos) r.rest = util::trim(r.rest.substr(end + 1));
            for (const char* lead : {":", "—", "–", "-"})
                if (util::startsWith(r.rest, lead)) r.rest = util::trim(r.rest.substr(std::string(lead).size()));
        }
        r.isRubric = true;
        // Seul sur sa ligne sans « : », un mot en gras ne ferme la rubrique que s'il en est une habituelle.
        r.heading = !bullet && (colon || knownRubric(inner));
        if (bullet) r.bulletBold = (int)raw.find_first_not_of(" \t");
        return r;
    }
    // Forme sans gras : « Libellé : x », libellé court, en lettres seulement.
    const size_t colon = s.find(':');
    if (colon == std::string::npos || colon == 0 || colon > 40) return r;
    const std::string label = util::trim(s.substr(0, colon));
    if (label.empty()) return r;
    for (unsigned char ch : label)
        if (!std::isalpha(ch) && ch < 0x80 && ch != ' ' && ch != '\'' && ch != '(' && ch != ')' && ch != '/' && ch != '-') return r;
    r.label = label;
    r.rest = s.substr(colon + 1);
    r.isRubric = true;
    r.heading = !bullet && knownRubric(label);
    return r;
}

// Le contenu d'une rubrique prouve-t-il quelque chose ? Vide, négatif, ou sans témoin concret (commande, chiffre,
// chemin, empreinte, capture) : non. « tout est bon » n'en est pas un.
bool bodyIsProof(const std::string& raw) {
    std::string body = raw;
    for (const char* deco : {"*", "_"}) util::replaceAll(body, deco, "");
    const std::string b = util::toLower(util::foldAccents(util::trim(body)));
    if (b.size() < 8) return false;
    size_t w = 0;
    while (w < b.size() && std::isalpha((unsigned char)b[w])) ++w;
    const auto digit = [](const std::string& s) {
        return std::any_of(s.begin(), s.end(), [](char c) { return std::isdigit((unsigned char)c) != 0; });
    };
    const auto holds = [](const std::string& s, std::initializer_list<const char*> markers) {
        return std::any_of(markers.begin(), markers.end(), [&](const char* m) { return s.find(m) != std::string::npos; });
    };
    // Un premier mot négatif (« aucun échec, ctest 502/502 ») n'annule rien si un chiffre ou une commande suit.
    const std::string first = b.substr(0, w);
    if ((first == "non" || first == "rien" || first == "aucun" || first == "aucune" || first == "pas") && !digit(b) &&
        !holds(b, {"`", "ctest", "cmake", "pytest", ".py"}))
        return false;
    // Les propositions « non lancé » sans chiffre à la suite ne prouvent rien ; le reste de la rubrique est jugé seul.
    std::string clauses = b;
    for (const char* sep : {". ", " ; ", "; "}) util::replaceAll(clauses, sep, "\n");
    std::string kept;
    for (const std::string& clause : util::splitLines(clauses)) {
        size_t at = std::string::npos;
        for (const char* neg : {"non lance", "non relance", "non execute", "pas lance", "pas ete lance", "pas ete relance",
                                "pas ete execute"})
            at = std::min(at, clause.find(neg));
        if (at == std::string::npos || digit(clause.substr(at))) kept += clause + "\n";
    }
    return digit(kept) || holds(kept, {"`", "/", "\\", "→", "=", "sha", "hash", "ctest", "cmake", "pytest", "build", "compil",
                                       "test", "capture", ".png", ".bmp"});
}

}  // namespace

bool reportHasProof(const std::string& report) {
    const std::vector<std::string> lines = util::splitLines(report);
    for (size_t i = 0; i < lines.size(); ++i) {
        const RubricLine r = parseRubricLine(lines[i]);
        if (!r.isRubric || !proofLabel(r.label)) continue;
        // Toute la rubrique : le reste de la ligne, puis les lignes suivantes jusqu'au titre suivant (vides comprises).
        // Un titre « # » ne ferme que s'il est de même niveau ou plus haut que le sien ; un titre en gras, non.
        const int openLevel = r.level > 0 ? r.level : 99;
        std::string body = r.rest;
        for (size_t j = i + 1; j < lines.size(); ++j) {
            const RubricLine next = parseRubricLine(lines[j]);
            if (next.heading && (next.level == 0 || next.level <= openLevel)) break;
            // Rubriques écrites en puces : la puce voisine « **Fichiers** » termine « **Vérifié** ».
            if (r.bulletBold >= 0 && next.bulletBold >= 0 && next.bulletBold <= r.bulletBold && knownRubric(next.label))
                break;
            body += "\n" + lines[j];
        }
        if (bodyIsProof(body)) return true;
    }
    return false;
}

bool taskNeedsShell(const std::string& task) {
    std::string t = " " + util::toLower(task) + " ";
    static const char* const words[] = {" lance",  "lancer", "exécute", "execute", "compile", " build", "ctest",
                                        "pytest",  "cmake",  " npm ",   " git ",   "flash",   "commande",
                                        "script",  "mesure", " test",   "bench",   "python ", ".py",
                                        ".sh",     ".bat",   "make "};
    for (const char* w : words)
        if (t.find(w) != std::string::npos) return true;
    return false;
}

std::string repoDirSetting(const std::string& raw) {
    std::string s = util::trim(raw);
    std::replace(s.begin(), s.end(), '\\', '/');
    while (s.size() > 1 && s.back() == '/' && !(s.size() == 3 && s[1] == ':')) s.pop_back();
    return s == "." ? std::string() : s;
}

// Chemin du réglage rapporté au projet, sans regarder le disque (les consignes doivent rester stables).
static std::string joinRepoDir(const std::string& projectDir, const std::string& setting) {
    std::filesystem::path p = util::pathFromUtf8(setting);
    if (p.is_relative()) {
        if (projectDir.empty()) return {};
        p = util::pathFromUtf8(projectDir) / p;
    }
    std::string s = util::pathToUtf8(p.lexically_normal());
    std::replace(s.begin(), s.end(), '\\', '/');
    while (s.size() > 1 && s.back() == '/') s.pop_back();
    return s;
}

std::string resolveRepoDir(const std::string& projectDir, const std::string& setting, std::string& error) {
    error.clear();
    const std::string set = repoDirSetting(setting);
    if (set.empty()) return projectDir;
    const std::string dir = joinRepoDir(projectDir, set);
    std::error_code ec;
    if (!dir.empty() && std::filesystem::is_directory(util::pathFromUtf8(dir), ec)) return dir;
    error = "Dossier du dépôt introuvable : « " + (dir.empty() ? set : dir) +
            " ». Corrigez « Dossier du dépôt » (Réglages › Exécution).";
    return {};
}

bool insideGitRepo(const std::string& dir) {
    if (dir.empty()) return false;
    std::error_code ec;
    for (std::filesystem::path p = util::pathFromUtf8(dir); !p.empty(); p = p.parent_path()) {
        if (std::filesystem::exists(p / ".git", ec)) return true;
        if (p == p.parent_path()) break;
    }
    return false;
}

std::vector<std::string> repoSubfolders(const std::string& projectDir) {
    std::vector<std::string> out;
    if (projectDir.empty()) return out;
    std::error_code ec;
    for (std::filesystem::directory_iterator it(util::pathFromUtf8(projectDir), ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code e2;
        if (it->is_directory(e2) && std::filesystem::exists(it->path() / ".git", e2))
            out.push_back(util::pathToUtf8(it->path().filename()));
    }
    std::sort(out.begin(), out.end());
    return out;
}

// Chemin tel qu'on l'écrit dans une commande : entre guillemets s'il contient autre chose que des caractères sûrs.
std::string shellArg(const std::string& s) {
    for (unsigned char c : s)
        if (c < 128 && !std::isalnum(c) && std::string("_-./:").find((char)c) == std::string::npos)
            return "\"" + s + "\"";
    return s;
}

// « compte/dépôt » d'une adresse GitHub ("" sinon).
static std::string githubSlug(const std::string& url) {
    const size_t at = url.find("github.com");
    if (at == std::string::npos || at + 11 >= url.size()) return {};
    std::string slug = url.substr(at + 11);
    while (!slug.empty() && slug.back() == '/') slug.pop_back();
    if (util::endsWith(slug, ".git")) slug.resize(slug.size() - 4);
    bool ok = std::count(slug.begin(), slug.end(), '/') == 1;
    for (unsigned char c : slug) ok = ok && (std::isalnum(c) || std::string("_-./").find((char)c) != std::string::npos);
    return ok ? slug : std::string();
}

// Dossier qui porte la configuration : `.git`, ou pour un worktree (`.git` est un fichier) celui que désignent
// `gitdir:` puis `commondir`.
static std::filesystem::path gitConfigDir(const std::filesystem::path& dotGit) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(dotGit, ec)) return dotGit;
    std::string text;
    util::readFile(dotGit, text);
    text = util::trim(text);
    if (!util::startsWith(text, "gitdir:")) return dotGit;
    auto resolve = [](const std::filesystem::path& base, const std::string& to) {
        const std::filesystem::path p = util::pathFromUtf8(to);
        return p.is_absolute() ? p : (base / p).lexically_normal();
    };
    const std::filesystem::path dir = resolve(dotGit.parent_path(), util::trim(text.substr(7)));
    std::string common;
    if (!util::readFile(dir / "commondir", common) || util::trim(common).empty()) return dir;
    return resolve(dir, util::trim(common));
}

// Branche courante ("" = HEAD détaché) : HEAD est propre à chaque worktree, pas dans le dossier commun.
static std::string currentBranch(const std::filesystem::path& dotGit) {
    std::filesystem::path dir = dotGit;
    std::string text;
    std::error_code ec;
    if (std::filesystem::is_regular_file(dotGit, ec) && util::readFile(dotGit, text)) {
        text = util::trim(text);
        if (util::startsWith(text, "gitdir:")) {
            const std::filesystem::path to = util::pathFromUtf8(util::trim(text.substr(7)));
            dir = to.is_absolute() ? to : (dotGit.parent_path() / to).lexically_normal();
        }
    }
    std::string head;
    util::readFile(dir / "HEAD", head);
    head = util::trim(head);
    return util::startsWith(head, "ref: refs/heads/") ? head.substr(16) : std::string();
}

// « compte/dépôt » GitHub du distant où la publication envoie ("" = pas sur GitHub) : `gh` le reçoit par -R.
// Même choix qu'elle : le distant de la branche courante, sinon « origin », sinon le premier.
static std::string githubRepo(const std::string& dir) {
    std::error_code ec;
    for (std::filesystem::path p = util::pathFromUtf8(dir); !p.empty(); p = p.parent_path()) {
        if (std::filesystem::exists(p / ".git", ec)) {
            std::string text, section, upstream;
            std::vector<std::pair<std::string, std::string>> remotes;  // nom, adresse
            util::readFile(gitConfigDir(p / ".git") / "config", text);
            const std::string branchSection = "[branch \"" + currentBranch(p / ".git") + "\"]";
            for (const std::string& raw : util::splitLines(text)) {
                const std::string line = util::trim(raw);
                if (util::startsWith(line, "[")) {
                    section = line;
                    continue;
                }
                const size_t eq = line.find('=');
                if (eq == std::string::npos) continue;
                const std::string key = util::trim(line.substr(0, eq)), value = util::trim(line.substr(eq + 1));
                if (section == branchSection && key == "remote") upstream = value;
                if (util::startsWith(section, "[remote \"") && util::endsWith(section, "\"]") && key == "url")
                    remotes.emplace_back(section.substr(9, section.size() - 11), value);
            }
            for (const std::string& wanted : {upstream, std::string("origin")})
                for (auto it = remotes.rbegin(); it != remotes.rend(); ++it)
                    if (it->first == wanted) return githubSlug(it->second);
            return remotes.empty() ? std::string() : githubSlug(remotes.front().second);
        }
        if (p == p.parent_path()) break;
    }
    return {};
}

std::vector<ContextFile> autoLoadedFiles(const std::string& projectDir) {
    std::vector<ContextFile> out;
    if (projectDir.empty()) return out;
    namespace fs = std::filesystem;
    const fs::path root = util::pathFromUtf8(projectDir);
    std::vector<std::string> seen;
    // Fichier chargé + ses imports « @chemin » (deux niveaux, comme les imports de Claude Code, hors blocs de code).
    std::function<void(const fs::path&, int)> add = [&](const fs::path& f, int depth) {
        std::error_code ec;
        if (!fs::is_regular_file(f, ec)) return;
        fs::path canon = fs::weakly_canonical(f, ec);
        std::string key = util::toLower(util::pathToUtf8(ec ? f : canon));
        if (std::find(seen.begin(), seen.end(), key) != seen.end()) return;
        seen.push_back(key);
        uint64_t size = fs::file_size(f, ec);
        std::string rel = util::pathToUtf8(f.lexically_relative(root));
        if (rel.empty() || util::startsWith(rel, "..")) rel = util::pathToUtf8(f);
        std::replace(rel.begin(), rel.end(), '\\', '/');
        out.push_back({rel, ec ? 0 : size});
        if (depth >= 2) return;
        std::string text;
        if (!util::readFile(f, text)) return;
        bool code = false;
        for (const std::string& raw : util::splitLines(text)) {
            std::string l = util::trim(raw);
            if (util::startsWith(l, "```")) {
                code = !code;
                continue;
            }
            if (code) continue;
            for (size_t p = l.find('@'); p != std::string::npos; p = l.find('@', p + 1)) {
                if (p > 0 && !std::isspace((unsigned char)l[p - 1]) && l[p - 1] != '(') continue;
                size_t e = p + 1;
                while (e < l.size() && !std::isspace((unsigned char)l[e]) && l[e] != ')' && l[e] != '`') ++e;
                std::string ref = l.substr(p + 1, e - p - 1);
                while (!ref.empty() && (ref.back() == '.' || ref.back() == ',' || ref.back() == ';' || ref.back() == ':'))
                    ref.pop_back();
                if (ref.size() < 3 || ref.find('.') == std::string::npos) continue;  // pas un fichier (« @alice »)
                fs::path target = ref[0] == '~' ? util::pathFromUtf8(util::pathToUtf8(util::homeDir()) + ref.substr(1))
                                                : f.parent_path() / util::pathFromUtf8(ref);
                add(target, depth + 1);
            }
        }
    };
    add(root / "CLAUDE.md", 0);
    add(root / "CLAUDE.local.md", 0);
    add(root / ".claude" / "CLAUDE.md", 0);
    return out;
}

bool looksLikePauseNotice(const std::string& body) {
    std::string b = util::trim(body);
    if (b.empty() || b.find('?') != std::string::npos) return false;
    // De vrais choix (« - [ ] … ») ou une réponse suggérée : c'est une question. Une simple liste (plan de reprise) non.
    if (b.find("[ ]") != std::string::npos) return false;
    for (auto& q : splitQuestions(b))
        if (!q.suggestions.empty()) return false;
    std::string l = util::toLower(b);
    for (const char* w : {"en pause", "mettre en pause", "mets en pause", "relance-moi", "relancez-moi", "relance moi",
                          "relancez moi", "réinitialisation du quota", "reinitialisation du quota"})
        if (l.find(w) != std::string::npos) return true;
    return false;
}

JobRequest parseJobBlock(const std::string& header, const std::string& body) {
    Directives d = parseDirectives("@@TACHE_DE_FOND " + header + "\n" + body + "\n@@FIN");
    if (!d.jobs.empty()) return d.jobs.front();
    JobRequest j;  // bloc sans commande
    parseJobHeader(header, j);
    return j;
}

bool chainsCommands(const std::string& command) {
    if (util::startsWith(util::trim(command), "set -e")) return false;  // la première erreur arrête tout
    char quote = 0;
    int depth = 0;           // boucles, conditions, parenthèses : leurs « ; » ne séparent pas deux résultats
    bool pending = false;    // un séparateur a été vu après une commande
    bool started = false;    // au moins une commande
    bool atStart = true;     // le prochain mot est en tête de commande
    std::string word;
    auto endWord = [&] {
        if (word.empty()) return false;
        bool chained = false;
        if (atStart) {
            if (word == "done" || word == "fi" || word == "esac" || word == "}") {
                if (depth > 0) --depth;
            } else if (pending && depth == 0 && word != "then" && word != "do") {
                chained = true;
            }
            if (word == "for" || word == "while" || word == "until" || word == "if" || word == "case" || word == "{")
                ++depth;
            atStart = word == "if" || word == "while" || word == "until" || word == "then" || word == "do" ||
                      word == "else" || word == "{";
        }
        started = true;
        word.clear();
        return chained;
    };
    for (size_t i = 0; i < command.size(); ++i) {
        const char ch = command[i];
        if (quote) {
            if (ch == '\\' && quote == '"') ++i;
            else if (ch == quote) quote = 0;
            continue;
        }
        if (ch == '\\') {
            if (i + 1 < command.size() && command[i + 1] != '\n' && command[i + 1] != '\r') word += ch;
            if (i + 1 < command.size() && command[i + 1] == '\r') ++i;
            ++i;
            continue;
        }
        if (ch == '#' && word.empty()) {
            while (i + 1 < command.size() && command[i + 1] != '\n') ++i;
            continue;
        }
        if (ch == '<' && i + 1 < command.size() && command[i + 1] == '<') return false;
        if (ch == '"' || ch == '\'' || ch == ' ' || ch == '\t' || ch == '\r' || ch == ';' || ch == '\n' || ch == '&' ||
            ch == '|' || ch == '(' || ch == ')') {
            if (ch == '"' || ch == '\'') {
                if (word.empty()) word = "\"";  // un mot commence, quel que soit son contenu
                quote = ch;
                continue;
            }
            if (endWord()) return true;
            if (ch == '(') ++depth, atStart = true;
            else if (ch == ')') depth -= depth > 0 ? 1 : 0;
            else if (ch == ';' || ch == '\n') {
                // « && », « || » ou « | » en fin de ligne : la commande continue.
                size_t p = command.find_last_not_of(" \t\r", i ? i - 1 : 0);
                const bool continued = ch == '\n' && i && p != std::string::npos && (command[p] == '&' || command[p] == '|');
                if (started && !continued) pending = true;
                atStart = true;
            } else if (ch == '&' || ch == '|') {
                atStart = true;
                // Ces suites ne sont pas des enchaînements, mais un « ; » placé avant reste compté.
            }
            continue;
        }
        word += ch;
    }
    return endWord();
}

std::vector<TextSegment> splitDirectiveSegments(const std::string& text) {
    std::vector<TextSegment> out;
    TextSegment cur;
    auto flush = [&] {
        cur.body = util::trim(cur.body);
        if (cur.kind == TextSegment::Human && looksLikePauseNotice(cur.body)) cur.kind = TextSegment::Pause;
        if (cur.kind != TextSegment::Text || !cur.body.empty()) out.push_back(cur);
        cur = TextSegment{};
    };
    for (const std::string& raw : util::splitLines(text)) {
        std::string line = raw;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::string t = util::trim(line);
        std::string k = normKey(t);
        if (util::startsWith(k, "@@")) {
            TextSegment::Kind kind = TextSegment::Text;
            if (util::startsWith(k, "@@fin")) {
                flush();
                continue;
            }
            if (util::startsWith(k, "@@deleguer")) kind = TextSegment::Delegate;
            else if (newAgentKey(k)) kind = TextSegment::NewAgent;
            else if (jobKey(k)) kind = TextSegment::Job;
            else if (localTaskKey(k)) kind = TextSegment::LocalTask;
            else if (util::startsWith(k, "@@humain")) kind = TextSegment::Human;
            else if (util::startsWith(k, "@@termine")) kind = TextSegment::Done;
            else if (util::startsWith(k, "@@attendre")) kind = TextSegment::Wait;
            else if (util::startsWith(k, "@@pause")) kind = TextSegment::Pause;
            else if (util::startsWith(k, "@@consigne")) kind = TextSegment::Standing;
            else if (util::startsWith(k, "@@acces")) kind = TextSegment::Access;
            if (kind != TextSegment::Text) {
                flush();
                cur.kind = kind;
                cur.header = kind == TextSegment::Job ? jobHeader(t) : afterKeyword(t);
                continue;
            }
        }
        cur.body += line + "\n";
    }
    flush();
    return out;
}

static std::tm localTm(int64_t unixSeconds) {
    const std::time_t t = (std::time_t)unixSeconds;
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    return tm;
}

std::string clockLine(int64_t unixSeconds) {
    static const char* const kDays[] = {"dimanche", "lundi", "mardi", "mercredi", "jeudi", "vendredi", "samedi"};
    static const char* const kMonths[] = {"janvier", "février", "mars",      "avril",   "mai",      "juin",
                                          "juillet", "août",    "septembre", "octobre", "novembre", "décembre"};
    const std::tm tm = localTm(unixSeconds);
    const std::string minutes = (tm.tm_min < 10 ? "0" : "") + std::to_string(tm.tm_min);
    return std::string("Nous sommes le ") + kDays[tm.tm_wday] + " " + std::to_string(tm.tm_mday) +
           (tm.tm_mday == 1 ? "er " : " ") + kMonths[tm.tm_mon] + " " + std::to_string(tm.tm_year + 1900) + ", " +
           std::to_string(tm.tm_hour) + " h " + minutes + ".";
}

std::string hourLabel(int64_t unixSeconds) {
    const std::tm tm = localTm(unixSeconds);
    char out[16];
    std::snprintf(out, sizeof out, "%02d h %02d", tm.tm_hour, tm.tm_min);
    return out;
}

int64_t nextTimeOfDay(int64_t now, int hour, int minute) {
    std::tm tm = localTm(now);
    tm.tm_hour = hour;
    tm.tm_min = minute;
    tm.tm_sec = 0;
    tm.tm_isdst = -1;  // le changement d'heure de la nuit est pris en compte
    std::tm tomorrow = tm;
    int64_t at = (int64_t)std::mktime(&tm);
    if (at > now) return at;
    ++tomorrow.tm_mday;
    return (int64_t)std::mktime(&tomorrow);
}

std::string orchestratorMessageTitle(const std::string& userText) {
    std::string t = util::trim(userText);
    if (util::startsWith(t, "_(Relance de l'orchestration")) return "Relance de l'orchestration";
    if (util::startsWith(t, "_(Reprise après interruption")) return "Reprise après interruption";
    if (util::startsWith(t, "# Objectif")) return "Mission : objectif, équipe et moyens";
    if (util::startsWith(t, "# Comptes rendus")) {
        std::string first = util::firstLine(t, 120);
        size_t p = first.find("cycle");
        return "Comptes rendus de l'équipe" + (p == std::string::npos ? std::string() : " — " + first.substr(p));
    }
    if (util::startsWith(t, "# Reprise après ta pause")) return "Reprise après sa pause (limite de 5 h réinitialisée)";
    if (util::startsWith(t, "# Compte rendu intermédiaire")) {
        std::string first = util::firstLine(t, 120);
        size_t p = first.find("cycle");
        return "Compte rendu intermédiaire" + (p == std::string::npos ? std::string() : " — " + first.substr(p));
    }
    if (util::startsWith(t, "Ta réponse ne contient aucune directive")) return "Relance : consigne attendue";
    if (util::startsWith(t, "Reprends là où tu en étais")) return "Reprise";
    return {};
}

// ---------------------------------------------------------------------------
// Modèles et effort
// ---------------------------------------------------------------------------

int modelTier(const std::string& model) {
    std::string m = util::toLower(model);
    if (m.find("haiku") != std::string::npos) return 1;
    if (m.find("sonnet") != std::string::npos) return 2;
    if (m.find("opus") != std::string::npos) return 3;
    if (m.find("fable") != std::string::npos) return 4;
    return 0;
}

std::vector<std::string> usableModels(const std::vector<std::string>& allowed, const std::vector<std::string>& blocked) {
    if (blocked.empty()) return allowed;
    std::vector<std::string> base = allowed.empty() ? std::vector<std::string>{"haiku", "sonnet", "opus", "fable"} : allowed;
    std::vector<std::string> out;
    for (auto& m : base) {
        bool bad = false;
        for (auto& b : blocked)
            if (modelTier(m) == modelTier(b)) bad = true;
        if (!bad) out.push_back(m);
    }
    return out.empty() ? allowed : out;
}

std::string clampModel(const std::string& requested, const std::vector<std::string>& allowed) {
    std::map<int, std::string> byTier;  // gamme -> modèle autorisé
    for (auto& a : allowed)
        if (int t = modelTier(a); t > 0 && !byTier.count(t)) byTier[t] = a;
    bool restricted = !byTier.empty() && byTier.size() < 4;
    int tier = modelTier(requested);
    if (requested.empty() || tier == 0) return restricted ? byTier.rbegin()->second : requested;
    if (!restricted || byTier.count(tier)) return requested;
    // Le plus capable des modèles autorisés qui ne dépasse pas la demande, sinon le plus modeste.
    std::string best;
    for (auto& [t, m] : byTier)
        if (t <= tier) best = m;
    return best.empty() ? byTier.begin()->second : best;
}

std::string qualityModel(const std::string& requested, const std::string& quality, const std::vector<std::string>& allowed,
                         const std::vector<std::string>& blocked) {
    if (quality != kQualityExcellence) return clampModel(requested, usableModels(allowed, blocked));
    auto has = [](const std::vector<std::string>& v, int tier) {
        return std::any_of(v.begin(), v.end(), [&](const std::string& m) { return modelTier(m) == tier; });
    };
    const bool opus = !has(blocked, 3);
    const bool fable = !has(blocked, 4) && (allowed.empty() || has(allowed, 4));
    const int tier = modelTier(requested);
    if (tier == 4 && fable) return requested;
    if (opus) return tier == 3 ? requested : "opus";
    return fable ? "fable" : "";
}

std::string clampEffort(const std::string& requested, const std::string& maxEffort) {
    int r = effortRank(requested);
    if (r == 0) return {};
    int m = effortRank(maxEffort);
    if (m > 0 && r > m) return maxEffort;
    return requested;
}

// ---------------------------------------------------------------------------
// Économie de contexte et de cache
// ---------------------------------------------------------------------------

std::string kTokens(int64_t n) {
    char buf[32];
    if (n < 1000) std::snprintf(buf, sizeof buf, "%lld", (long long)n);
    else if (n < 1000000) std::snprintf(buf, sizeof buf, "%lld k", (long long)((n + 500) / 1000));
    else {
        std::snprintf(buf, sizeof buf, "%.1f M", n / 1e6);
        for (char* c = buf; *c; ++c)
            if (*c == '.') *c = ',';
    }
    return buf;
}

static size_t utf8Start(const std::string& s, size_t i) {  // recule sur le début d'un caractère UTF-8
    while (i > 0 && i < s.size() && ((unsigned char)s[i] & 0xC0) == 0x80) --i;
    return i;
}

// Raccourcit à `max` octets au plus en finissant sur une ligne ou une phrase entière. Aucune fin de phrase avant
// `max` : on va jusqu'à la suivante plutôt que de couper au milieu.
static std::string cutAtSentence(const std::string& s, size_t max) {
    if (s.size() <= max) return s;
    auto endsAt = [&](size_t i) {  // i : dernier caractère gardé
        return s[i] == '\n' || ((s[i] == '.' || s[i] == '!' || s[i] == '?' || s[i] == ';') &&
                                (i + 1 >= s.size() || s[i + 1] == ' ' || s[i + 1] == '\n'));
    };
    for (size_t i = max; i-- > 0;)
        if (endsAt(i)) return s.substr(0, i + 1);
    for (size_t i = max; i < s.size(); ++i)
        if (endsAt(i)) return s.substr(0, i + 1);
    return s;
}

const char* const kRetouchTitle = "\n\n— Retouche demandée ensuite : retrait de mentions —\n";

std::string clipReport(const std::string& rep, size_t cap) {
    // Faible dépassement : transmis entier. Une coupe n'épargne alors que quelques centaines de caractères, et relire
    // le fichier (consigne comprise) en coûte plusieurs milliers, plus un tour.
    if (rep.size() <= cap + cap / 2) return rep;
    // Retouche : le premier texte est coupé comme s'il était seul (ses chiffres ne paient pas la suite), le reste à part.
    if (const size_t at = rep.find(kRetouchTitle); at != std::string::npos)
        return clipReport(rep.substr(0, at), cap) + kRetouchTitle +
               clipReport(rep.substr(at + std::strlen(kRetouchTitle)), std::max<size_t>(500, cap / 3));
    const std::string mark = "\n(… omis — texte complet dans la conversation de l'agent)\n";
    if (cap > mark.size() + 200) cap -= mark.size();  // le marqueur compte dans le plafond

    // Rubriques qui décident de la suite (Reste / bloquant, Décisions, Vérifié / preuve, chiffres retenus, Commit,
    // Branche) : gardées entières, le reste (préambule, Fait, Fichiers…) est raccourci.
    struct Part {
        std::string text;
        bool keep = false;
    };
    std::vector<Part> parts;
    bool anyKept = false;
    for (const std::string& line : util::splitLines(rep)) {
        std::string l = util::trim(line);
        const bool heading = util::startsWith(l, "#");
        while (!l.empty() && (l[0] == '-' || l[0] == '#' || l[0] == ' ')) l.erase(0, 1);
        const bool bold = util::startsWith(l, "**");
        if (bold || heading || parts.empty()) {
            if (bold) l.erase(0, 2);
            const std::string key = normKey(util::truncateUtf8(l, 24));
            bool keep = false;
            if (bold || heading)
                for (const char* k : {"reste", "bloqu", "decision", "verifi", "preuve", "chiffre", "mesure", "resultat",
                                      "commit", "branche", "message de commit"})
                    if (util::startsWith(key, k)) keep = true;
            anyKept = anyKept || keep;
            parts.push_back({line + "\n", keep});
        } else {
            parts.back().text += line + "\n";
        }
    }
    if (anyKept) {
        size_t kept = 0;
        for (auto& p : parts)
            if (p.keep) {
                if (p.text.size() > cap) p.text = cutAtSentence(p.text, cap) + "\n" + mark;
                kept += p.text.size();
            }
        size_t room = cap > kept ? cap - kept : 0;
        std::string out;
        bool marked = false;
        for (auto& p : parts) {
            if (p.keep || p.text.size() <= room / 2) {
                out += p.text;
                if (!p.keep) room -= p.text.size();
                continue;
            }
            const size_t n = std::max<size_t>(60, room / 2);
            out += util::truncateUtf8(p.text, n) + "\n";
            room -= std::min(room, n);
            if (!marked) out += mark;
            marked = true;
        }
        return out;
    }
    // Sans rubrique : la section finale (« **Fait** … ») si elle tient, sinon un tiers au début et le reste à la fin.
    size_t head, tail = rep.rfind("**Fait**");
    if (tail != std::string::npos && rep.size() - tail + 200 <= cap) {
        head = cap - (rep.size() - tail);
    } else {
        head = cap / 3;
        tail = rep.size() - (cap - head);
    }
    head = utf8Start(rep, head);
    tail = utf8Start(rep, tail);
    if (tail <= head) return rep.substr(0, utf8Start(rep, cap));
    return rep.substr(0, head) + mark + rep.substr(tail);
}

const std::vector<std::string>& brainReadCommands() {
    // Consultation seulement : rien qui écrive, compile ou lance un programme du projet. `git show` couvre
    // `--stat`, `<rév>:<fichier>` et orch/integration ; ls/tail/head/wc servent aux journaux et aux sorties des
    // agents (`_fond/`, worktrees). Retour de l'orchestrateur d'AIDGE (17/12) : `git ls-tree`, `git show <rév>:<f>`,
    // `git worktree list` et `tail` refusés lui coûtaient un tour à chaque essai.
    static const std::vector<std::string> v = {
        "Bash(git status:*)",        "Bash(git log:*)",           "Bash(git diff --stat:*)",
        "Bash(git diff --name-only:*)", "Bash(git show:*)",       "Bash(git ls-tree:*)",
        "Bash(git worktree list:*)", "Bash(git branch --list:*)", "Bash(gh run list:*)",
        "Bash(gh run view:*)",       "Bash(ls:*)",                "Bash(tail:*)",
        "Bash(head:*)",              "Bash(wc:*)"};
    return v;
}

// Les mêmes, sous la forme qui vise le dépôt réglé : `git -C <dépôt>` et `gh … -R <compte/dépôt>` (rien sans GitHub).
static std::vector<std::string> brainReadCommandsFor(const std::string& repoArg, const std::string& ghRepo) {
    if (repoArg.empty()) return brainReadCommands();
    std::vector<std::string> out;
    for (std::string r : brainReadCommands()) {
        if (util::startsWith(r, "Bash(git ")) r.insert(9, "-C " + repoArg + " ");
        else if (util::startsWith(r, "Bash(gh ")) {
            if (ghRepo.empty()) continue;
            r.insert(r.size() - 3, " -R " + ghRepo);
        }
        out.push_back(r);
    }
    return out;
}

// « `git status`, `git log`, … » : la liste exacte des commandes permises, pour le prompt du cerveau.
static std::string brainCommandList(const std::string& repoArg, const std::string& ghRepo) {
    std::string s;
    for (const std::string& r : brainReadCommandsFor(repoArg, ghRepo)) {
        std::string c = r;
        if (util::startsWith(c, "Bash(")) c = c.substr(5);
        if (util::endsWith(c, ":*)")) c.resize(c.size() - 3);
        else if (!c.empty() && c.back() == ')') c.pop_back();
        s += (s.empty() ? "`" : ", `") + c + "`";
    }
    return s;
}

const std::vector<std::string>& brainDocRules() {
    static const std::vector<std::string> v = {"Edit(docs/**)", "Write(docs/**)"};
    return v;
}

// Reconnaît les formes que brainReadCommandsFor fabrique, quel que soit le dossier ou le dépôt réglés.
bool isBrainReadRule(const std::string& rule) {
    for (const std::vector<std::string>* v : {&brainReadCommands(), &brainDocRules()})
        if (std::find(v->begin(), v->end(), rule) != v->end()) return true;
    // `Bash(git -C <dossier> <reste>` : le dossier peut contenir des espaces, donc on cherche la fin connue.
    static const std::string gitC = "Bash(git -C ";
    if (util::startsWith(rule, gitC)) {
        for (const std::string& base : brainReadCommands()) {
            if (!util::startsWith(base, "Bash(git ")) continue;
            const std::string tail = " " + base.substr(9);  // « status:*) »
            if (rule.size() > gitC.size() + tail.size() && util::endsWith(rule, tail)) return true;
        }
        return false;
    }
    // `Bash(gh <reste> -R <dépôt>:*)` : base `Bash(gh <reste>:*)`.
    if (util::startsWith(rule, "Bash(gh ") && util::endsWith(rule, ":*)")) {
        const std::size_t p = rule.find(" -R ");
        if (p == std::string::npos || rule.size() - 3 <= p + 4) return false;
        const std::string base = rule.substr(0, p) + ":*)";
        return std::find(brainReadCommands().begin(), brainReadCommands().end(), base) != brainReadCommands().end();
    }
    return false;
}

std::vector<std::string> withoutBrainRules(const std::vector<std::string>& rules, const std::vector<std::string>& issued) {
    std::vector<std::string> kept;
    for (const std::string& r : rules)
        if (!isBrainReadRule(r) && std::find(issued.begin(), issued.end(), r) == issued.end()) kept.push_back(r);
    return kept;
}

// Conversation remplacée parce que trop chargée (et non froide ou changeant de modèle) : une friction.
// Taille d'une tâche, en jetons de contexte : l'agent est averti à chaque seuil, le cerveau au-delà du second.
constexpr int64_t kContextWarn = 100000;
constexpr int64_t kContextStop = 150000;
constexpr const char* kTooBig = "tâche trop grosse : découper la suite";

static int contextLevel(int64_t tokens) { return tokens > kContextStop ? 2 : tokens > kContextWarn ? 1 : 0; }

static bool overloaded(const OrchestratorSettings& s, const ParticipantStatus& st) {
    return s.rotateAtTokens > 0 && st.contextTokens >= s.rotateAtTokens;
}

std::string rotationReason(const OrchestratorSettings& s, const ParticipantStatus& st, int tasksInConv, bool isBrain,
                           int64_t now, int64_t ttlSeconds, const std::string& nextModel, const std::string& nextEffort) {
    if (!s.contextRotation) return {};
    const int64_t ctx = st.contextTokens;
    if (s.rotateAtTokens > 0 && ctx >= s.rotateAtTokens)
        return "contexte de " + kTokens(ctx) + " (seuil " + kTokens(s.rotateAtTokens) + ")";
    if (!isBrain && s.rotateAfterTasks > 0 && tasksInConv >= s.rotateAfterTasks)
        return std::to_string(tasksInConv) + " tâches dans la même conversation";
    // Conversation froide : son cache a expiré, le prochain appel réécrirait tout le contexte.
    if (s.rotateWhenCold && ttlSeconds > 0 && st.lastTurnAt > 0 && ctx >= s.coldRotateTokens &&
        now - st.lastTurnAt >= ttlSeconds)
        return "cache expiré (inactive depuis " + util::humanDuration(now - st.lastTurnAt) + ", " + kTokens(ctx) +
               " à réécrire)";
    // Changement de modèle ou d'effort : le cache ne sert plus.
    if (s.rotateOnSwitch && ctx >= s.switchRotateTokens) {
        int from = modelTier(st.model), to = modelTier(nextModel);
        if (!nextModel.empty() && from > 0 && to > 0 && from != to)
            return "changement de modèle (" + st.model + " → " + nextModel + ") sur " + kTokens(ctx) +
                   " de contexte : le cache est propre au modèle";
        if (!nextEffort.empty() && nextEffort != st.effort && !st.effort.empty())
            return "changement de réflexion (" + st.effort + " → " + nextEffort + ") sur " + kTokens(ctx) + " de contexte";
    }
    return {};
}

const char* orchStateLabel(OrchState s) {
    switch (s) {
        case OrchState::Idle: return "Prêt";
        case OrchState::Thinking: return "L'orchestrateur réfléchit";
        case OrchState::Working: return "Les agents travaillent";
        case OrchState::WaitingHuman: return "Attend votre réponse";
        case OrchState::Paused: return "En pause";
        case OrchState::UsagePause: return "Pause : limite d'usage";
        case OrchState::Finished: return "Terminé";
    }
    return "";
}

// ---------------------------------------------------------------------------
// Niveaux de budget
// ---------------------------------------------------------------------------

namespace {

struct PresetValues {
    double share, usd, pause5h, pauseWeek;
    std::vector<std::string> models;
    const char *maxEffort, *workerModel, *workerEffort, *brainModel, *brainEffort;
    int parallel, cycles;
};

const PresetValues& presetValues(BudgetPreset p) {
    // Haiku en réflexion élevée : mieux que faible pour un coût proche (docs/journal.md, « vraies demandes rejouées »).
    static const PresetValues low{0.25, 5.0, 0.90, 0.90, {"haiku", "sonnet"}, "high", "haiku", "high", "sonnet", "medium", 2, 10};
    static const PresetValues medium{0.50, 20.0, 0.90, 0.95, {"haiku", "sonnet", "opus"}, "high", "sonnet", "medium", "opus", "medium", 3, 20};
    static const PresetValues high{1.0, 60.0, 0.92, 0.95, {"haiku", "sonnet", "opus", "fable"}, "xhigh", "sonnet", "medium", "opus", "high", 3, 40};
    static const PresetValues max{0.0, 200.0, 0.98, 0.98, {"haiku", "sonnet", "opus", "fable"}, "", "sonnet", "medium", "opus", "high", 4, 0};
    switch (p) {
        case BudgetPreset::Low: return low;
        case BudgetPreset::Medium: return medium;
        case BudgetPreset::High: return high;
        case BudgetPreset::Max: return max;
    }
    return medium;
}

const char* effortWord(const std::string& e) {
    if (e == "low") return "faible";
    if (e == "medium") return "moyenne";
    if (e == "high") return "élevée";
    if (e == "xhigh") return "très élevée";
    if (e == "max") return "maximale";
    return "libre";
}

std::string capitalized(const std::string& m) {
    if (m.empty()) return m;
    std::string r = m;
    r[0] = (char)std::toupper((unsigned char)r[0]);
    return r;
}

}  // namespace

const char* budgetPresetLabel(BudgetPreset p, bool subscription) {
    switch (p) {
        case BudgetPreset::Low: return "Bas budget";
        case BudgetPreset::Medium: return "Budget moyen";
        case BudgetPreset::High: return "Budget élevé";
        case BudgetPreset::Max: return subscription ? "Max abonnement" : "Budget au maximum";
    }
    return "";
}

std::string budgetPresetSummary(BudgetPreset p, bool subscription, double remaining) {
    const PresetValues& v = presetValues(p);
    std::string first;
    if (subscription) {
        if (v.share <= 0) first = "Sans limite : continue d'une période de 5 h à la suivante (pause à " + pct(v.pause5h) + ")";
        else if (v.share >= 1.0) first = "Tout ce qui reste (limite de 5 h)";
        else first = pct(v.share) + " de ce qui reste (limite de 5 h)";
        if (v.share > 0 && remaining >= 0) first += " (≈ " + pct(v.share * remaining) + " de la limite de 5 h)";
    } else
        first = util::formatUsd(v.usd) + " maximum";
    std::string models;
    for (auto& m : v.models) models += (models.empty() ? "" : " · ") + capitalized(m);
    std::string second = "Permis : " + models + " · réflexion " + (std::string(v.maxEffort).empty() ? "libre" : std::string("≤ ") + effortWord(v.maxEffort)) +
                         " · " + std::to_string(v.parallel) + " agents";
    return first + "\n" + second;
}

void applyBudgetPreset(OrchestratorSettings& s, BudgetPreset p) {
    const PresetValues& v = presetValues(p);
    s.sessionShare = v.share;
    s.budgetEnd = s.toleranceEnd = -1;  // un niveau remplace les repères posés à la main
    s.maxCostUsd = v.usd;
    s.usagePause = v.pause5h;
    s.weeklyPause = v.pauseWeek;
    s.strictBudget = true;
    s.allowedModels = v.models;
    s.maxEffort = v.maxEffort;
    s.defaultWorkerModel = v.workerModel;
    s.defaultWorkerEffort = v.workerEffort;
    s.brainModel = v.brainModel;
    s.brainEffort = v.brainEffort;
    s.maxParallel = v.parallel;
    s.maxCycles = v.cycles;
}

void upgradeLowBudget(OrchestratorSettings& s) {
    OrchestratorSettings old = s;
    applyBudgetPreset(old, BudgetPreset::Low);
    old.maxEffort = "medium";
    old.defaultWorkerEffort = "low";
    if (sameBudget(s, old)) applyBudgetPreset(s, BudgetPreset::Low);
}

void copyBudget(const OrchestratorSettings& from, OrchestratorSettings& to) {
    to.sessionShare = from.sessionShare;
    to.budgetEnd = from.budgetEnd;
    to.toleranceEnd = from.toleranceEnd;
    to.maxCostUsd = from.maxCostUsd;
    to.usagePause = from.usagePause;
    to.weeklyPause = from.weeklyPause;
    to.strictBudget = from.strictBudget;
    to.allowedModels = from.allowedModels;
    to.maxEffort = from.maxEffort;
    to.defaultWorkerModel = from.defaultWorkerModel;
    to.defaultWorkerEffort = from.defaultWorkerEffort;
    to.brainModel = from.brainModel;
    to.brainEffort = from.brainEffort;
    to.maxParallel = from.maxParallel;
    to.maxCycles = from.maxCycles;
}

bool sameBudget(const OrchestratorSettings& s, const OrchestratorSettings& ref) {
    auto sameModels = [](std::vector<std::string> a, std::vector<std::string> b) {
        std::sort(a.begin(), a.end());
        std::sort(b.begin(), b.end());
        return a == b;
    };
    auto near = [](double a, double b) { return std::abs(a - b) < 1e-6; };
    return near(s.sessionShare, ref.sessionShare) && near(s.budgetEnd, ref.budgetEnd) &&
           near(s.toleranceEnd, ref.toleranceEnd) && near(s.maxCostUsd, ref.maxCostUsd) &&
           near(s.usagePause, ref.usagePause) && near(s.weeklyPause, ref.weeklyPause) && s.strictBudget == ref.strictBudget &&
           sameModels(s.allowedModels, ref.allowedModels) && s.maxEffort == ref.maxEffort &&
           s.defaultWorkerModel == ref.defaultWorkerModel && s.defaultWorkerEffort == ref.defaultWorkerEffort &&
           s.brainModel == ref.brainModel && s.brainEffort == ref.brainEffort && s.maxParallel == ref.maxParallel &&
           s.maxCycles == ref.maxCycles;
}

bool budgetPresetMatches(const OrchestratorSettings& s, BudgetPreset p) {
    OrchestratorSettings ref = s;
    applyBudgetPreset(ref, p);  // efface les repères : un repère posé à la main ne correspond à aucun niveau
    return sameBudget(s, ref);
}

bool isCustomBudget(const OrchestratorSettings& s, const BudgetChoice& c) {
    if (c.custom) return true;
    for (BudgetPreset p : kBudgetPresets)
        if (budgetPresetMatches(s, p)) return false;
    return true;
}

void chooseBudgetPreset(OrchestratorSettings& s, BudgetChoice& c, BudgetPreset p) {
    if (isCustomBudget(s, c)) c.kept = s;
    c.custom = false;
    if (!budgetPresetMatches(s, p)) applyBudgetPreset(s, p);
}

void chooseCustomBudget(OrchestratorSettings& s, BudgetChoice& c) {
    // Depuis un niveau : les derniers réglages personnalisés ; sinon les valeurs en cours restent.
    if (!isCustomBudget(s, c) && c.kept) copyBudget(*c.kept, s);
    c.custom = true;
}

BudgetMarkers moveBudgetMarker(BudgetMarker which, double v, double used, double others, double zoneEnd, double tolEnd,
                               double ceiling, bool hasTol) {
    // Chaque repère est un seuil fixe dans la session : il ne bouge que si un autre le pousse au contact.
    constexpr double kGap = 0.01;
    BudgetMarkers m;
    v = std::clamp(v, 0.0, 1.0);
    const double lo = std::max(used, others + 0.01);  // le budget ne descend jamais sous le consommé
    if (which == BudgetMarker::Budget) {
        v = std::clamp(v, lo, std::max(lo, ceiling - (hasTol ? 2 * kGap : kGap)));
        m.budgetEnd = v;
        if (hasTol && tolEnd < v + kGap) m.tolEnd = v + kGap;  // la tolérance est poussée vers la droite
    } else if (which == BudgetMarker::Tolerance) {
        const double tlo = std::min(lo + kGap, ceiling - kGap);
        v = std::clamp(v, tlo, std::max(tlo, ceiling - kGap));
        m.tolEnd = v;
        if (zoneEnd > v - kGap) m.budgetEnd = std::max(lo, v - kGap);  // le budget recule au contact
    } else {
        v = std::clamp(v, std::min(1.0, lo + (hasTol ? 2 * kGap : kGap)), 1.0);
        m.ceiling = v;
        if (hasTol) {  // au contact du plafond, la tolérance recule, puis le budget
            if (tolEnd > v - kGap) m.tolEnd = v - kGap;
            if (zoneEnd > v - 2 * kGap) m.budgetEnd = std::max(lo, v - 2 * kGap);
        }
    }
    return m;
}

void applyBudgetMarkers(OrchestratorSettings& s, const BudgetMarkers& m, double others, double roomBase, double allowance,
                        double tolerance) {
    // La barre place ses zones depuis son propre « hors orchestration » (others) ; le moteur depuis roomBase.
    auto toEngine = [&](double v) { return roomBase + (v - others); };
    if (m.budgetEnd >= 0 || m.tolEnd >= 0) {
        // Repère posé à la main : fins ABSOLUES dans la session (elles ne suivent plus l'usage global).
        if (s.budgetEnd < 0) s.budgetEnd = roomBase + allowance;
        // Sans allocation (budget « sans limite »), la tolérance reste une part du budget.
        if (s.toleranceEnd < 0 && allowance > 0) s.toleranceEnd = roomBase + allowance * (1.0 + std::max(0.0, tolerance));
        if (m.budgetEnd >= 0) s.budgetEnd = toEngine(m.budgetEnd);
        if (m.tolEnd >= 0) s.toleranceEnd = toEngine(m.tolEnd);
        if (s.toleranceEnd >= 0) s.toleranceEnd = std::max(s.toleranceEnd, s.budgetEnd);
        if (s.sessionShare <= 0) s.sessionShare = 0.5;  // « limité » (la part n'est plus utilisée)
    }
    if (m.ceiling >= 0) {
        s.usagePause = m.ceiling;
        if (s.budgetEnd >= 0) {
            s.budgetEnd = std::min(s.budgetEnd, m.ceiling);
        } else if (allowance > 0) {  // part proportionnelle : le budget garde sa taille
            const double room = m.ceiling - roomBase;
            if (room > 1e-6) s.sessionShare = std::clamp(allowance / room, 0.01, 1.0);
        }
    }
}

std::string budgetCustomSummary(const OrchestratorSettings& s, bool subscription, double used) {
    if (!subscription) return s.maxCostUsd > 0 ? util::formatUsd(s.maxCostUsd) + " maximum" : "Sans limite de dépense";
    const std::string cap = s.usagePause > 0 ? "limite " + pct(s.usagePause) : "sans limite";
    if (s.sessionShare <= 0) return s.usagePause > 0 ? "Sans budget fixe · " + cap : std::string("Sans limite");
    if (s.budgetEnd >= 0) {
        std::string out = "Budget jusqu'à " + pct(s.budgetEnd) + " de la limite de 5 h";
        if (used >= 0) out += " (≈ " + pct(std::max(0.0, s.budgetEnd - used)) + " pour l'orchestration)";
        if (s.toleranceEnd > s.budgetEnd + 1e-9) out += " · marge " + pct(std::min(1.0, s.toleranceEnd));
        return out + " · " + cap;
    }
    std::string out = pct(s.sessionShare) + " de ce qui reste (limite de 5 h)";
    if (used >= 0) {
        const double ceiling = s.usagePause > 0 ? s.usagePause : 1.0;
        out += " (≈ " + pct(s.sessionShare * std::max(0.0, ceiling - used)) + " au total)";
    }
    return out + " · " + cap;
}

// ---------------------------------------------------------------------------
// Budget
// ---------------------------------------------------------------------------

bool Orchestrator::resolveSubscription(const OrchestratorSettings& s, bool hostSubscription) {
    if (s.budgetMode == "subscription") return true;
    if (s.budgetMode == "api") return false;
    return hostSubscription;
}

void Orchestrator::beginWindow(double usage) {
    windowBase = std::max(0.0, usage);
    windowSpent = 0;
    allowanceOverride_ = -1;  // nouvelle session : part recalculée normalement
    sessionGrant_ = -1;
    ++windowSerial_;
    changed = true;
}

void Orchestrator::absorbUntracked(OrchestratorHost& h) {
    double u = h.utilization("five_hour");
    if (u < 0 || windowBase < 0) return;
    if (lastFiveHour_ >= 0 && u > lastFiveHour_ + 1e-9) {
        windowBase += u - lastFiveHour_;  // consommé hors orchestration (elle ne travaillait pas)
        changed = true;
    }
    if (lastFiveHour_ < 0 || u > lastFiveHour_) lastFiveHour_ = u;
    // (une baisse est laissée à trackUsage : nouvelle session de 5 h ou bruit de mesure)
}

void Orchestrator::resetBudget(OrchestratorHost& h) {
    if (subscription && windowSpent <= 1e-9 && budgetOverridden()) {
        // Rien de consommé depuis la dernière relance : on revient à la part normale du niveau.
        absorbUntracked(h);
        allowanceOverride_ = -1;
        finalRequested_ = false;
        changed = true;
        addLog(&h, "Budget recalculé : " + pct(sessionAllowance()) + " de la limite de 5 h (part du niveau sur ce qui reste).", true);
        return;
    }
    if (subscription) {
        double keep = normalAllowance();  // la limite actuelle (hors partage) est conservée…
        double u = h.utilization("five_hour");
        if (u < 0) u = std::max(0.0, windowBase) + windowSpent;
        // Repères ancrés : ils avancent avec le compteur remis à 0 (même taille de budget et de tolérance).
        double shift = settings.budgetEnd >= 0 ? u - std::max(0.0, windowBase) : 0.0;
        beginWindow(u);
        lastFiveHour_ = u;
        if (settings.budgetEnd >= 0) {
            settings.budgetEnd = std::min(ceiling(), settings.budgetEnd + shift);
            if (settings.toleranceEnd >= 0) settings.toleranceEnd = std::min(1.0, settings.toleranceEnd + shift);
        } else if (settings.sessionShare > 0) {
            allowanceOverride_ = keep;  // …dans la limite de ce qui reste (voir sessionAllowance)
            overrideShare_ = settings.sessionShare;
        }
        addLog(&h, "Budget relancé : compteur à 0, budget de " + pct(sessionAllowance()) + " de la limite de 5 h.", true);
    } else {
        costBaseline_ = spentUsd;
        addLog(&h, "Budget relancé : compteur à 0 $, limite " + util::formatUsd(settings.maxCostUsd) + ".", true);
    }
    finalRequested_ = false;
    changed = true;
}

double Orchestrator::allowanceFor(double base) const {
    base = std::max(0.0, base);
    double room = std::max(0.0, ceiling() - base);  // ce que la session laisse à l'orchestration
    if (settings.budgetEnd >= 0) return std::clamp(settings.budgetEnd - base, 0.0, room);  // fin fixe dans la session
    return settings.sessionShare * room;
}

double Orchestrator::toleranceFor(double base) const {
    double tol = std::max(0.0, settings.budgetTolerance);
    if (settings.budgetEnd < 0 || settings.toleranceEnd < 0) return tol;
    double a = allowanceFor(base);
    if (a <= 1e-6) return tol;
    return std::max(0.0, (std::min(settings.toleranceEnd, 1.0) - std::max(0.0, base)) / a - 1.0);
}

double Orchestrator::tolerance() const {
    return subscription && windowBase >= 0 ? toleranceFor(windowBase) : std::max(0.0, settings.budgetTolerance);
}

double Orchestrator::sessionAllowance() const {
    return windowBase >= 0 && sessionGrant_ >= 0 ? sessionGrant_ : normalAllowance();
}

double Orchestrator::normalAllowance() const {
    if (windowBase < 0) return 0;
    double room = std::max(0.0, ceiling() - windowBase);
    if (settings.budgetEnd < 0 && allowanceOverride_ >= 0 && std::abs(overrideShare_ - settings.sessionShare) < 1e-9)
        return std::min(allowanceOverride_, room);
    return allowanceFor(windowBase);
}

bool Orchestrator::reservesSession() const {
    return subscription && settings.sessionShare > 0 && windowBase >= 0 &&
           (state == OrchState::Thinking || state == OrchState::Working || state == OrchState::WaitingHuman ||
            state == OrchState::UsagePause);
}

double Orchestrator::busyWeight(const std::function<ParticipantStatus(const std::string&)>& status) const {
    const QuotaPacer defaults;  // rien appris : coûts par défaut
    double weight = -1;
    auto add = [&](const std::string& conv, const std::string& asked) {
        if (conv.empty()) return;
        const ParticipantStatus st = status(conv);
        if (!st.busy) return;
        weight = std::max(0.0, weight);
        if (st.freeAccount) return;
        std::string model = asked.empty() ? st.model : asked;
        for (const char* family : {"haiku", "sonnet", "opus", "fable"})
            if (model.find(family) != std::string::npos) model = family;
        weight += defaults.estimatedCost(model);
    };
    add(brainConvId, brainModelNow());
    for (auto& t : tasks)
        if (t.sent && !t.done) add(t.convId, t.model);
    return weight;
}

double Orchestrator::usageWeight(const std::function<ParticipantStatus(const std::string&)>& status, int64_t now) const {
    if (state == OrchState::Idle || state == OrchState::Finished) return -1;
    const double w = busyWeight(status);
    if (w >= 0) return w;
    return (double)now - lastActiveAt_ <= 30 ? teamWeight_ : -1;  // vient de travailler (voir teamActive)
}

void Orchestrator::refreshGrant(OrchestratorHost& h) {
    const bool live = state != OrchState::Idle && state != OrchState::Finished;
    const double before = loggedGrant_ >= 0 ? loggedGrant_ : normalAllowance();
    sessionGrant_ = live ? h.sessionGrant() : -1;
    if (!live || (sessionGrant_ < 0 && loggedGrant_ < 0)) {
        loggedGrant_ = -1;
        return;
    }
    const double now = sessionAllowance();
    if (std::abs(now - before) > 0.01) {
        addLog(&h, "Part de la limite de 5 h : " + pct(now) + " (" +
                       (sessionGrant_ >= 0 ? "partagée entre orchestrations" : "plus de partage") + ").");
        loggedGrant_ = sessionGrant_ >= 0 ? now : -1;
    } else {
        loggedGrant_ = sessionGrant_ >= 0 ? before : -1;
    }
}

// L'orchestrateur ou un agent de l'équipe travaille (ou vient de travailler : la mesure d'usage
// arrive parfois juste après la fin du tour).
bool Orchestrator::teamActive(OrchestratorHost& h) {
    bool busy = !brainConvId.empty() && h.status(brainConvId).busy;
    for (auto& t : tasks)
        if (!busy && t.sent && !t.done && !t.convId.empty() && h.status(t.convId).busy) busy = true;
    if (busy) lastActiveAt_ = (double)h.now();
    return busy || (double)h.now() - lastActiveAt_ <= 30;
}

double Orchestrator::budgetFraction() const {
    if (subscription) {
        if (settings.sessionShare <= 0) return -1;
        if (windowBase < 0) return 0;  // pas encore de mesure
        double a = sessionAllowance();
        if (a <= 1e-6) return 1.0;
        return windowSpent / a;
    }
    return settings.maxCostUsd > 0 ? budgetSpentUsd() / settings.maxCostUsd : -1;
}

std::string Orchestrator::budgetLabel() const {
    if (subscription) {
        std::string s = pct(windowSpent);
        if (settings.sessionShare > 0) s += " / " + pct(sessionAllowance());
        return s + " de la limite de 5 h";
    }
    std::string s = util::formatUsd(budgetSpentUsd());
    if (settings.maxCostUsd > 0) s += " / " + util::formatUsd(settings.maxCostUsd);
    return s;
}

void Orchestrator::snapshotQuota(OrchestratorHost& h) {
    quota5h_ = h.utilization("five_hour");
    quota7d_ = h.utilization("seven_day");
    reset5h_ = h.resetsAt("five_hour");
    snapNow_ = h.now();
    lanesNote_ = h.lanesNote();
}

std::string Orchestrator::remoteRepoName(const std::string& dir) const {
    std::string base = util::trim(settings.remoteName);
    if (base.empty()) base = std::filesystem::path(dir).filename().string();
    std::string out;
    for (char c : util::toLower(base)) {
        if (std::isalnum((unsigned char)c) || c == '-' || c == '_' || c == '.') out += c;
        else if (!out.empty() && out.back() != '-') out += '-';
    }
    while (!out.empty() && out.back() == '-') out.pop_back();
    return out.empty() ? std::string("projet") : out;
}

std::string ghExe() {
#ifdef _WIN32
    std::error_code ec;
    const char* full = "C:/Program Files/GitHub CLI/gh.exe";
    if (std::filesystem::exists(full, ec)) return full;
#endif
    return "gh";
}

// --- Contrôle des secrets ----------------------------------------------------------------------------------------

namespace {

// Préfixe + au moins `min` caractères de jeton. Comparaison à la main : std::regex déborde la pile sur les lignes
// très longues. Les préfixes servent aussi de motif à `git log -G`.
struct SecretRule {
    const char* prefix;
    size_t min;
    const char* kind;
};
constexpr SecretRule kSecretRules[] = {
    {"sk-ant-", 16, "clé Anthropic"},      {"sk-proj-", 24, "clé OpenAI"},       {"sk-", 32, "clé d'API"},
    {"ghp_", 30, "jeton GitHub"},          {"gho_", 30, "jeton GitHub"},         {"ghu_", 30, "jeton GitHub"},
    {"ghs_", 30, "jeton GitHub"},          {"ghr_", 30, "jeton GitHub"},         {"github_pat_", 30, "jeton GitHub"},
    {"glpat-", 20, "jeton GitLab"},        {"AKIA", 16, "clé d'accès AWS"},      {"AIza", 30, "clé Google"},
    {"xoxb-", 20, "jeton Slack"},          {"xoxp-", 20, "jeton Slack"},         {"hf_", 30, "jeton Hugging Face"},
};
constexpr const char* kPrivateKeyMark = "PRIVATE KEY-----";

bool tokenChar(char c) { return std::isalnum((unsigned char)c) || c == '-' || c == '_'; }

// Première valeur sensible de la ligne à partir de `from` : position, longueur, type.
bool findSecret(const std::string& line, size_t from, size_t& pos, size_t& len, const char*& kind) {
    pos = std::string::npos;
    for (const SecretRule& r : kSecretRules) {
        const size_t n = std::strlen(r.prefix);
        for (size_t at = line.find(r.prefix, from); at != std::string::npos && at < pos; at = line.find(r.prefix, at + 1)) {
            if (at > 0 && std::isalnum((unsigned char)line[at - 1])) continue;  // « risk-… » n'est pas une clé
            size_t end = at + n;
            while (end < line.size() && tokenChar(line[end])) ++end;
            if (end - at - n < r.min) continue;
            pos = at, len = end - at, kind = r.kind;
            break;
        }
    }
    size_t mark = line.find(kPrivateKeyMark, from);
    if (mark != std::string::npos) {
        size_t begin = line.rfind("-----BEGIN ", mark);
        if (begin != std::string::npos && begin >= from && begin < pos)
            pos = begin, len = mark + std::strlen(kPrivateKeyMark) - begin, kind = "clé privée";
    }
    return pos != std::string::npos;
}

json publishToJson(const PublishRequest& r) {
    json w = json::array();
    for (auto& x : r.warnings) w.push_back({{"file", x.file}, {"commit", x.commit}, {"kind", x.kind}});
    return {{"state", (int)r.state},       {"summary", r.summary},       {"sha", r.sha},
            {"branch", r.branch},          {"remoteBranch", r.remoteBranch}, {"remote", r.remote},
            {"remoteUrl", r.remoteUrl},    {"createRepo", r.createRepo}, {"repoName", r.repoName},
            {"commitCount", r.commitCount}, {"commits", r.commits},      {"verified", r.verified},
            {"verification", r.verification}, {"blocked", r.blocked},    {"uncommittedCount", r.uncommittedCount},
            {"uncommitted", r.uncommitted}, {"warnings", w},             {"approved", r.approved},
            {"overridden", r.overridden},  {"failure", (int)r.failure},  {"message", r.message},
            {"detail", r.detail},          {"at", r.at},                 {"told", r.told},
            {"unconfirmed", r.unconfirmed}, {"rechecks", r.rechecks},
            {"ci", {{"state", (int)r.ci.state}, {"sha", r.ci.sha}, {"repo", r.ci.repo}, {"detail", r.ci.detail},
                    {"since", r.ci.since}, {"told", r.ci.told}}}};
}

PublishRequest publishFromJson(const json& j) {
    PublishRequest r;
    if (!j.is_object()) return r;
    r.state = (PublishState)std::clamp(j.value("state", 0), 0, (int)PublishState::Refused);
    r.summary = j.value("summary", std::string());
    r.sha = j.value("sha", std::string());
    r.branch = j.value("branch", std::string());
    r.remoteBranch = j.value("remoteBranch", std::string());
    r.remote = j.value("remote", std::string());
    r.remoteUrl = j.value("remoteUrl", std::string());
    r.createRepo = j.value("createRepo", false);
    r.repoName = j.value("repoName", std::string());
    r.commitCount = j.value("commitCount", 0);
    r.commits = j.value("commits", std::vector<std::string>());
    r.verified = j.value("verified", false);
    r.verification = j.value("verification", std::string());
    r.blocked = j.value("blocked", std::string());
    r.uncommittedCount = j.value("uncommittedCount", 0);
    r.uncommitted = j.value("uncommitted", std::vector<std::string>());
    for (auto& w : j.value("warnings", json::array()))
        r.warnings.push_back({w.value("file", std::string()), w.value("commit", std::string()), w.value("kind", std::string())});
    r.approved = j.value("approved", false);
    r.overridden = j.value("overridden", false);
    r.failure = (PublishFailure)std::clamp(j.value("failure", 0), 0, (int)PublishFailure::Other);
    r.message = j.value("message", std::string());
    r.detail = j.value("detail", std::string());
    r.at = j.value("at", (int64_t)0);
    r.told = j.value("told", true);  // fichier d'une version précédente : rien à redire
    r.unconfirmed = j.value("unconfirmed", false);
    r.rechecks = j.value("rechecks", 0);
    if (const json c = j.value("ci", json::object()); c.is_object()) {
        r.ci.state = (CiState)std::clamp(c.value("state", 0), 0, (int)CiState::Timeout);
        r.ci.sha = c.value("sha", std::string());
        r.ci.repo = c.value("repo", std::string());
        r.ci.detail = c.value("detail", std::string());
        r.ci.since = c.value("since", (int64_t)0);
        r.ci.told = c.value("told", false);
    }
    return r;
}

// Adresse d'un dépôt sans identifiants (« https://nom:jeton@hote/… »).
std::string cleanUrl(std::string url) {
    size_t scheme = url.find("://");
    if (scheme == std::string::npos) return url;
    size_t at = url.find('@', scheme + 3), slash = url.find('/', scheme + 3);
    if (at != std::string::npos && (slash == std::string::npos || at < slash)) url.erase(scheme + 3, at - scheme - 2);
    return url;
}

// `git log --format=%x01%h` découpé : {sha court, lignes qui suivent}.
std::vector<std::pair<std::string, std::vector<std::string>>> logRecords(const std::string& out) {
    std::vector<std::pair<std::string, std::vector<std::string>>> recs;
    for (std::string line : util::splitLines(out)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!line.empty() && line[0] == '\x01') recs.push_back({line.substr(1), {}});
        else if (!recs.empty()) recs.back().second.push_back(line);
    }
    return recs;
}

constexpr size_t kOutputCap = 4u << 20;  // au-delà, ProcessRunner coupe la sortie

// Sha de la branche dans la sortie de `git ls-remote` ("" = absente).
std::string onlineHead(const std::string& out, const std::string& branch, size_t len) {
    std::string online;
    for (const std::string& line : util::splitLines(out))
        if (util::endsWith(util::trim(line), "\trefs/heads/" + branch)) online = util::trim(line).substr(0, len);
    return online;
}

std::string mismatchText(const std::string& branch, const std::string& online, const std::string& sha) {
    return "Après l'envoi, la branche « " + branch + " » en ligne n'est pas à la version validée (" +
           (online.empty() ? std::string("introuvable") : online.substr(0, 8) + " au lieu de " + sha.substr(0, 8)) + ").";
}

// Erreur de `gh` qui peut passer d'elle-même (réseau, serveur, quota) : on réessaie plus longtemps.
bool ghTransient(const std::string& out) {
    if (classifyPublishFailure(out) == PublishFailure::Network) return true;
    for (const char* mark : {"error connecting to", "dial tcp", "i/o timeout", "TLS handshake timeout", "connection reset",
                             "EOF", "HTTP 500", "HTTP 502", "HTTP 503", "HTTP 504", "rate limit"})
        if (out.find(mark) != std::string::npos) return true;
    return false;
}

std::string publishedText(const PublishRequest& p) {
    return "Publié sur « " + p.remote + " », branche « " + p.remoteBranch + " ».";
}

}  // namespace

std::string secretSearchRegex() {
    std::string re;
    for (const SecretRule& r : kSecretRules) re += std::string(r.prefix) + "|";
    return re + kPrivateKeyMark;
}

std::string secretKindIn(const std::string& line) {
    size_t pos = 0, len = 0;
    const char* kind = "";
    return findSecret(line, 0, pos, len, kind) ? kind : "";
}

std::string maskSecrets(std::string text) {
    size_t from = 0, pos = 0, len = 0;
    const char* kind = "";
    while (findSecret(text, from, pos, len, kind)) {
        text.replace(pos, len, "***");
        from = pos + 3;
    }
    return text;
}

std::string sensitiveFileKind(const std::string& path) {
    std::string name = path.substr(path.find_last_of('/') + 1);
    for (char& c : name) c = (char)std::tolower((unsigned char)c);
    auto ends = [&](const char* s) {
        const size_t n = std::strlen(s);
        return name.size() >= n && name.compare(name.size() - n, n, s) == 0;
    };
    if (ends(".example") || ends(".sample") || ends(".template") || ends(".pub")) return "";
    if (name == ".env" || util::startsWith(name, ".env.") || ends(".env")) return "fichier .env";
    if (name == "id_rsa" || name == "id_ed25519" || name == "id_ecdsa" || ends(".pem") || ends(".p12") || ends(".pfx"))
        return "fichier de clé";
    if (name == "credentials.json" || name == ".credentials.json" || name == "secrets.json" || name == ".netrc" ||
        name == ".git-credentials")
        return "fichier d'identifiants";
    return "";
}

PublishFailure classifyPublishFailure(const std::string& out) {
    auto has = [&](std::initializer_list<const char*> marks) {
        for (const char* m : marks)
            if (out.find(m) != std::string::npos) return true;
        return false;
    };
    if (has({"No configured push destination", "does not appear to be a git repository", "No such remote"}))
        return PublishFailure::NoRemote;
    if (has({"Could not resolve host", "Failed to connect", "Connection timed out", "Connection refused",
             "Network is unreachable", "Operation timed out", "Could not connect", "délai dépassé"}))
        return PublishFailure::Network;
    if (has({"Authentication failed", "could not read Username", "could not read Password", "terminal prompts disabled",
             "Permission denied", "Permission to ", "error: 401", "error: 403", "Repository not found",
             "interactivity has been disabled", "Cannot prompt", "gh auth login"}))
        return PublishFailure::Auth;
    if (has({"non-fast-forward", "fetch first", "Updates were rejected"})) return PublishFailure::RemoteAhead;
    if (has({"unable to access", "Could not read from remote repository"})) return PublishFailure::Network;
    return PublishFailure::Other;
}

const char* publishFailureText(PublishFailure f) {
    switch (f) {
        case PublishFailure::NoRemote: return "Ce projet n'a pas encore de dépôt en ligne où publier.";
        case PublishFailure::Auth:
            return "La connexion à GitHub est absente ou refusée : connectez-vous à GitHub sur cet ordinateur, puis réessayez.";
        case PublishFailure::RemoteAhead:
            return "La version en ligne contient des changements que vous n'avez pas encore : il faut les récupérer avant "
                   "de publier.";
        case PublishFailure::Network: return "Le serveur est injoignable : vérifiez la connexion internet, puis réessayez.";
        case PublishFailure::Other: return "La publication a échoué.";
        case PublishFailure::None: break;
    }
    return "";
}

std::vector<EnvOverride> quietGitEnv(bool sshBatch) {
    std::vector<EnvOverride> env = {{"GIT_TERMINAL_PROMPT", "0"}, {"GCM_INTERACTIVE", "never"}, {"GIT_ASKPASS", ""},
                                    {"SSH_ASKPASS_REQUIRE", "never"}, {"GH_PROMPT_DISABLED", "1"},
                                    {"LC_ALL", "C"}};  // messages en anglais : c'est ce qu'on classe
    if (sshBatch && !std::getenv("GIT_SSH_COMMAND") && !std::getenv("GIT_SSH"))
        env.push_back({"GIT_SSH_COMMAND", "ssh -o BatchMode=yes"});
    return env;
}

// --- Publication -------------------------------------------------------------------------------------------------

struct Orchestrator::PublishRun {
    CommandRunner& runner;
    std::string dir;
    PublishJob& job;
    size_t next = 0;
    std::vector<EnvOverride> env = quietGitEnv(false);
    // Résultat de la commande suivante de la suite ; nullptr : elle vient d'être lancée (ou tourne), on s'arrête là.
    const CommandResult* cmd(const std::string& exe, const std::vector<std::string>& args, int timeout = 60) {
        if (next < job.results.size()) return &job.results[next++];
        if (job.op < 0) job.op = runner.startWithEnv(exe, args, dir, timeout, env);
        return nullptr;
    }
    const CommandResult* git(std::vector<std::string> args, int timeout = 60) {
        args.insert(args.begin(), {"-c", "core.quotePath=false"});
        return cmd("git", args, timeout);
    }
};

void Orchestrator::publishStart(bool send) {
    pubJob_ = std::make_unique<PublishJob>();
    pubJob_->send = send;
}

void Orchestrator::publishCancel(OrchestratorHost& h) {
    if (pubJob_ && pubJob_->op >= 0)
        if (CommandRunner* r = h.gitRunner()) r->cancel(pubJob_->op);
    pubJob_.reset();
}

void Orchestrator::startPush(OrchestratorHost& h, const std::string& reason) {
    changed = true;
    if (!brainPushes()) {
        const bool agentsPush = settings.publish != kPublishNever && settings.agentGit == "push";
        refuseDirective(h, "@@POUSSER", agentsPush ? "les agents poussent eux-mêmes" : "publication non autorisée",
                        agentsPush ? "@@POUSSER ignoré : dans ce projet, ce sont les agents qui poussent leur propre travail."
                                   : "@@POUSSER refusé : l'humain ne t'a pas autorisé à publier dans ce projet.");
        return;
    }
    if (!h.gitRunner() || h.projectDir().empty()) {
        refuseDirective(h, "@@POUSSER", "dossier du projet inconnu",
                        "Publication impossible : dossier de travail du projet inconnu.");
        return;
    }
    const std::string summary = maskSecrets(util::truncateUtf8(util::trim(reason), 600));
    if (publish_.state == PublishState::Sending) {
        publishNote_ = "Un envoi est déjà en cours : attends son résultat avant de proposer la suite.";
        friction(h, "directive", "cerveau", "@@POUSSER", "envoi déjà en cours", summary);
        return;
    }
    publishCancel(h);
    // La nouvelle demande remplace la précédente : l'accord est à redonner, sauf si rien n'a changé (voir publishReady).
    if (publish_.state != PublishState::Pending) {
        const PublishCi ci = publish_.ci;
        publish_ = {};
        publish_.ci = ci;
    }
    publish_.state = PublishState::Checking;
    publish_.summary = summary;
    publish_.at = h.now();
    publishAsked_ = true;
    publishStart(false);
    addLog(&h, "Publication proposée par l'orchestrateur" +
                   (summary.empty() ? std::string() : " : " + util::firstLine(summary, 160)) + ".");
}

void Orchestrator::tickPush(OrchestratorHost& h) {
    CommandRunner* r = h.gitRunner();
    if (!r) return;
    // Demande bloquée (votre branche attend) : réexaminée de temps en temps.
    if (!pubJob_ && publish_.state == PublishState::Pending && !publish_.blocked.empty() && h.now() - publish_.at >= 10) {
        publish_.at = h.now();
        publishAsked_ = false;
        publishStart(false);
    }
    if (!pubJob_) return;
    if (pubJob_->op >= 0) {
        CommandResult res;
        if (!r->poll(pubJob_->op, res)) return;
        pubJob_->op = -1;
        pubJob_->results.push_back(std::move(res));
    }
    if (h.projectDir().empty()) return;
    std::string error;
    const std::string dir = gitDir(h.projectDir(), error);
    if (!error.empty()) return publishFail(h, PublishFailure::Other, "", error);
    PublishRun run{*r, dir, *pubJob_};
    if (pubJob_->send) publishSend(h, run);
    else publishInspect(h, run);
}

void Orchestrator::publishFail(OrchestratorHost& h, PublishFailure f, const std::string& detail, const std::string& message) {
    publish_.state = PublishState::Failed;
    if (publishAsked_) ++nudges_;  // demande du cerveau restée sans effet
    publish_.failure = f;
    publish_.message = message.empty() ? std::string(publishFailureText(f)) : message;
    publish_.detail = maskSecrets(util::truncateUtf8(util::trim(detail), 400));
    publish_.at = h.now();
    // Le distant a avancé : une fois ses changements récupérés, la version à envoyer n'est plus la même. « Réessayer »
    // refait alors la demande au lieu de renvoyer l'ancienne.
    if (f == PublishFailure::RemoteAhead) publish_.approved = false;
    publishNote_ = "Publication en échec : " + publish_.message +
                   (publish_.detail.empty() ? std::string() : " (" + publish_.detail + ")") +
                   (f == PublishFailure::NoRemote ? " Ne la redemande pas : l'humain ajoutera un dépôt s'il le souhaite."
                    : f == PublishFailure::RemoteAhead
                        ? " Ne force jamais. Les commits du dépôt distant doivent d'abord être récupérés (`git pull "
                          "--rebase`, sans conflit résolu à l'aveugle), puis propose de nouveau."
                        : " Elle reste réessayable par l'humain : ne force jamais, ne la redemande pas.");
    publishHold_ = false;
    changed = true;
    publish_.told = false;
    if (pubJob_ && pubJob_->send) publishWake_ = true;
    pubJob_.reset();
    addLog(&h, "Publication en échec : " + publish_.message, true);
}

void Orchestrator::publishInspect(OrchestratorHost& h, PublishRun& run) {
    const bool isolated = isolationOn(h);
    PublishRequest d;
    d.summary = publish_.summary;
    const CommandResult* r = nullptr;
    auto text = [&] { return util::trim(r->output); };

    // Branche et sha à publier.
    const std::string noRepo = "« " + run.dir + " » n'est pas un dépôt git : indiquez le « Dossier du dépôt » "
                               "(Réglages › Exécution).";
    if (!(r = run.git({"rev-parse", "--git-dir"}))) return;
    if (!r->ok()) return publishFail(h, PublishFailure::Other, r->output, noRepo);
    if (isolated) {
        d.branch = integ.target;
        if (d.branch.empty()) {
            if (!(r = run.git({"symbolic-ref", "--short", "-q", "HEAD"}))) return;
            d.branch = text();
        }
    } else {
        if (!(r = run.git({"symbolic-ref", "--short", "-q", "HEAD"}))) return;
        if (!r->ok()) return publishFail(h, PublishFailure::Other, r->output, "Le dépôt n'est sur aucune branche (HEAD détachée) : rien à publier.");
        d.branch = text();
    }
    if (!(r = run.git({"rev-parse", "--verify", "-q", "refs/heads/" + d.branch + "^{commit}"}))) return;
    if (!r->ok()) return publishFail(h, PublishFailure::Other, r->output, "Ce projet n'a encore aucun commit à publier.");
    d.sha = text();

    if (isolated) {
        // Ne part que ce qui est vérifié ET arrivé sur votre branche.
        const std::string verified = integ.verifiedHead;
        if (verified.empty()) {
            d.blocked = "Rien n'a encore été vérifié.";
        } else {
            if (!(r = run.git({"rev-list", "--count", d.branch + ".." + verified}))) return;
            const int waiting = r->ok() ? std::atoi(text().c_str()) : 0;
            if (waiting > 0) {
                d.sha = verified;
                d.blocked = "Votre branche « " + d.branch + " » n'a pas encore reçu le travail vérifié : " +
                            (integ.targetNote.empty() ? std::string("elle doit d'abord être avancée.") : integ.targetNote + ".");
            } else {
                if (!(r = run.git({"merge-base", d.branch, verified}))) return;
                if (r->ok() && !text().empty()) d.sha = text();
            }
        }
        d.verified = !verified.empty() && (!settings.isolation.verifyCommand.empty());
        for (auto& [name, l] : integ.lanes) {
            if (l.verifyNote.empty()) continue;
            d.verification = l.verifyNote;
            if (l.verifyNote.find("non vérifiée") == std::string::npos) d.verified = !verified.empty();
        }
        if (d.verification.empty())
            d.verification = d.verified ? "vérifiée après fusion" : "aucune vérification configurée";
    } else {
        d.verification = "non vérifiée par ClaudeDesk (voir les comptes rendus)";
    }

    if (!(r = run.git({"status", "--porcelain"}))) return;
    for (const std::string& line : util::splitLines(r->output)) {
        if (line.size() < 4) continue;
        if (++d.uncommittedCount <= 5) d.uncommitted.push_back(util::trim(line.substr(3)));
    }

    // Dépôt distant : celui que suit la branche, sinon « origin », sinon le premier.
    if (!(r = run.git({"remote"}))) return;
    std::vector<std::string> remotes;
    for (const std::string& line : util::splitLines(r->output))
        if (!util::trim(line).empty()) remotes.push_back(util::trim(line));
    if (!(r = run.git({"config", "--get", "branch." + d.branch + ".remote"}))) return;
    const std::string upstream = r->ok() ? text() : std::string();
    if (!(r = run.git({"config", "--get", "branch." + d.branch + ".merge"}))) return;
    const std::string merge = r->ok() ? text() : std::string();
    d.remoteBranch = d.branch;
    if (std::find(remotes.begin(), remotes.end(), upstream) != remotes.end()) {
        d.remote = upstream;
        if (util::startsWith(merge, "refs/heads/")) d.remoteBranch = merge.substr(11);
    } else if (!remotes.empty()) {
        d.remote = std::find(remotes.begin(), remotes.end(), "origin") != remotes.end() ? "origin" : remotes.front();
    } else if (settings.createRemote) {
        d.createRepo = true;
        d.remote = "origin";
        d.repoName = remoteRepoName(run.dir);
    } else {
        publish_.sha = d.sha;
        publish_.branch = d.branch;
        publish_.approved = false;
        return publishFail(h, PublishFailure::NoRemote, "");
    }

    std::vector<std::string> known;  // ce que le dépôt distant a déjà
    if (!d.createRepo) {
        if (!(r = run.git({"remote", "get-url", "--push", d.remote}))) return;
        d.remoteUrl = cleanUrl(text());
        if (!(r = run.git({"config", "--get", "core.sshCommand"}))) return;
        run.env = quietGitEnv(!r->ok());
        if (!(r = run.git({"ls-remote", "--heads", d.remote}, 60))) return;
        if (r->ok()) {
            for (const std::string& line : util::splitLines(r->output))
                if (line.size() > 40 && known.size() < 200) known.push_back(line.substr(0, 40));
        } else {
            known = {"--remotes=" + d.remote};  // injoignable : ce qu'on en sait ; l'envoi recontrôlera
        }
    }
    std::vector<std::string> range = {d.sha, "--not"};
    range.insert(range.end(), known.begin(), known.end());
    auto log = [&](std::vector<std::string> args) {
        args.insert(args.begin(), "log");
        args.push_back("--ignore-missing");
        args.insert(args.end(), range.begin(), range.end());
        return run.git(args, 180);
    };

    std::vector<std::string> count = {"rev-list", "--count", "--ignore-missing"};
    count.insert(count.end(), range.begin(), range.end());
    if (!(r = run.git(count))) return;
    if (!r->ok()) return publishFail(h, PublishFailure::Other, r->output);
    d.commitCount = std::atoi(text().c_str());

    // Contrôle de tout l'historique à envoyer : messages, noms de fichiers, lignes ajoutées.
    auto warn = [&](const std::string& file, const std::string& commit, const std::string& kind) {
        PublishWarning w{file, commit, kind};
        if (d.warnings.size() < 50 && std::find(d.warnings.begin(), d.warnings.end(), w) == d.warnings.end())
            d.warnings.push_back(std::move(w));
    };
    bool scanFailed = false, truncated = false;
    auto check = [&](const CommandResult* res) {
        if (!res->ok()) scanFailed = true;
        if (res->output.size() >= kOutputCap) truncated = true;
    };
    if (!(r = log({"--format=%x01%h%n%B"}))) return;
    check(r);
    for (auto& [commit, lines] : logRecords(r->output)) {
        if (!lines.empty() && d.commits.size() < 30) d.commits.push_back(maskSecrets(util::truncateUtf8(lines.front(), 120)));
        for (auto& line : lines)
            if (std::string k = secretKindIn(line); !k.empty()) warn("(message du commit)", commit, k);
    }
    if (!(r = log({"--name-only", "--diff-filter=AMR", "--diff-merges=first-parent", "--format=%x01%h"}))) return;
    check(r);
    for (auto& [commit, lines] : logRecords(r->output))
        for (auto& line : lines)
            if (std::string k = sensitiveFileKind(line); !k.empty()) warn(line, commit, k);
    if (!(r = log({"-p", "-U0", "--text", "--no-color", "--no-ext-diff", "--no-textconv", "--diff-merges=first-parent",
                   "-G" + secretSearchRegex(), "--format=%x01%h"})))
        return;
    check(r);
    for (auto& [commit, lines] : logRecords(r->output)) {
        std::string file;
        bool header = false;
        for (auto& line : lines) {
            if (util::startsWith(line, "diff --git ")) header = true, file.clear();
            else if (header && util::startsWith(line, "+++ "))
                file = util::startsWith(line, "+++ b/") ? line.substr(6) : line.substr(4);
            else if (util::startsWith(line, "@@")) header = false;
            else if (!header && !line.empty() && line[0] == '+')
                if (std::string k = secretKindIn(line); !k.empty()) warn(file, commit, k);
        }
    }
    if (scanFailed) return publishFail(h, PublishFailure::Other, "", "Le contrôle avant publication a échoué : rien ne part.");
    if (truncated) warn("", "", "contrôle incomplet (trop de contenu à relire)");
    publishReady(h, std::move(d));
}

void Orchestrator::publishReady(OrchestratorHost& h, PublishRequest d) {
    const bool asked = publishAsked_;
    const PublishRequest old = publish_;
    const bool same = old.sha == d.sha && old.branch == d.branch && old.remote == d.remote && old.blocked == d.blocked &&
                      old.warnings == d.warnings;
    pubJob_.reset();
    changed = true;
    d.at = h.now();
    d.ci = old.ci;  // le suivi du dernier envoi continue
    const std::string shortSha = d.sha.substr(0, 8);
    if (d.commitCount == 0 && d.blocked.empty() && !d.createRepo) {
        d.state = PublishState::Published;
        d.message = "Rien de nouveau à publier : le dépôt en ligne est à jour.";
        if (asked) ++nudges_;
        publish_ = d;
        publishNote_ = d.message;
        publishHold_ = false;
        addLog(&h, d.message);
        return;
    }
    d.state = PublishState::Pending;
    publish_ = d;
    // Redemandée à l'identique : inutile de le lui redire, on attend l'humain.
    if (asked && same && !old.sha.empty()) {
        publishHold_ = true;
        return;
    }
    publishHold_ = false;
    if (settings.publish == kPublishAuto && d.blocked.empty() && d.warnings.empty()) {
        publish_.approved = true;
        publish_.state = PublishState::Sending;
        publishStart(true);
        return;
    }
    if (same && !asked) return;  // réexamen sans changement
    if (asked) nudges_ = 0;      // demande valable, devant l'utilisateur
    std::string what = std::to_string(d.commitCount) + " commit(s), branche « " + d.branch + " », " + shortSha;
    if (!d.blocked.empty()) {
        publishNote_ = "La publication (" + what + ") ne peut pas partir encore. " + d.blocked;
    } else if (!d.warnings.empty()) {
        std::string list;
        for (size_t i = 0; i < d.warnings.size() && i < 8; ++i)
            list += (list.empty() ? "" : " ; ") + d.warnings[i].kind + " dans " +
                    (d.warnings[i].file.empty() ? std::string("l'envoi") : d.warnings[i].file) + " (" + d.warnings[i].commit + ")";
        publishNote_ = "La publication (" + what + ") est retenue, contenu sensible possible : " + list +
                       ". L'humain en décide. Si c'est un vrai secret, fais-le retirer de l'historique non publié.";
    } else {
        publishNote_ = "Publication proposée à l'humain (" + what + ") : elle attend son accord dans l'application. Ne la "
                       "redemande pas ; si l'objectif est atteint, termine par @@TERMINE.";
    }
    addLog(&h, !d.blocked.empty() ? "Publication en attente : " + d.blocked
               : !d.warnings.empty() ? std::string("Publication retenue : contenu sensible possible, à vous de décider.")
                                     : "Publication prête (" + what + ") : elle attend votre accord.",
           true);
}

void Orchestrator::publishSend(OrchestratorHost& h, PublishRun& run) {
    PublishRequest& p = publish_;
    const CommandResult* r = nullptr;
    auto text = [&] { return util::trim(r->output); };
    auto failed = [&](const CommandResult* res) {
        const std::string out = res->output + "\n" + res->error;
        publishFail(h, classifyPublishFailure(out), util::trim(res->output).empty() ? res->error : res->output);
    };

    if (!(r = run.git({"merge-base", "--is-ancestor", p.sha, "refs/heads/" + p.branch}))) return;
    if (!r->ok()) {
        p.approved = false;  // « Réessayer » refait la demande sur la branche telle qu'elle est
        return publishFail(h, PublishFailure::Other, "",
                           "La branche « " + p.branch + " » a changé depuis votre accord : demandez une nouvelle publication.");
    }
    if (!(r = run.git({"config", "--get", "core.sshCommand"}))) return;
    run.env = quietGitEnv(!r->ok());

    bool create = false;
    if (p.createRepo) {
        if (!(r = run.git({"remote"}))) return;
        create = text().empty();
    }
    if (create) {
        if (!(r = run.cmd(ghExe(), {"repo", "create", p.repoName, "--private", "--source", run.dir, "--remote", "origin"}, 180)))
            return;
        if (!r->ok()) {
            const PublishFailure f = classifyPublishFailure(r->output + "\n" + r->error);
            return publishFail(h, f, r->output.empty() ? r->error : r->output,
                               "Impossible de créer le dépôt GitHub « " + p.repoName + " » : rien n'a été publié.");
        }
    } else {
        // Contrôle refait sur ce que le dépôt distant a réellement maintenant.
        if (!(r = run.git({"ls-remote", "--heads", p.remote}, 90))) return;
        if (!r->ok()) return failed(r);
        std::vector<std::string> args = {"log", "--ignore-missing", "--name-only", "--diff-merges=first-parent",
                                         "--diff-filter=AMR", "--format=%x01%h", p.sha, "--not"};
        std::vector<std::string> known;
        for (const std::string& line : util::splitLines(r->output))
            if (line.size() > 40 && known.size() < 200) known.push_back(line.substr(0, 40));
        args.insert(args.end(), known.begin(), known.end());
        if (!p.overridden) {
            auto log = [&](std::vector<std::string> head) {
                head.insert(head.begin(), {"log", "--ignore-missing"});
                head.push_back(p.sha);
                head.push_back("--not");
                head.insert(head.end(), known.begin(), known.end());
                return run.git(head, 180);
            };
            bool found = false;
            if (!(r = run.git(args, 180))) return;
            if (!r->ok() || r->output.size() >= kOutputCap) found = true;
            for (auto& [commit, lines] : logRecords(r->output))
                for (auto& line : lines) found = found || !sensitiveFileKind(line).empty();
            if (!(r = log({"-p", "-U0", "--text", "--no-color", "--no-ext-diff", "--no-textconv",
                           "--diff-merges=first-parent", "-G" + secretSearchRegex(), "--format=%x01%h"})))
                return;
            if (!r->ok() || r->output.size() >= kOutputCap) found = true;
            for (auto& line : util::splitLines(r->output))
                found = found || (!line.empty() && line[0] == '+' && !secretKindIn(line).empty());
            if (!(r = log({"--format=%B"}))) return;
            for (auto& line : util::splitLines(r->output)) found = found || !secretKindIn(line).empty();
            if (found) {  // apparu depuis la demande : on la refait, avec ses avertissements
                p.state = PublishState::Checking;
                p.approved = false;
                publishAsked_ = false;
                changed = true;
                publishStart(false);
                return;
            }
        }
    }

    // Exactement le sha validé, jamais forcé.
    if (!(r = run.git({"push", "--porcelain", "--no-follow-tags", p.remote, p.sha + ":refs/heads/" + p.remoteBranch}, 180)))
        return;
    if (!r->ok()) return failed(r);
    if (!(r = run.git({"config", "--get", "branch." + p.branch + ".remote"}))) return;
    if (!r->ok() && !(r = run.git({"branch", "--set-upstream-to=" + p.remote + "/" + p.remoteBranch, p.branch}))) return;
    // Le code de sortie ne suffit pas : on relit la branche en ligne.
    if (!(r = run.git({"ls-remote", "--heads", p.remote, "refs/heads/" + p.remoteBranch}, 90))) return;
    // L'envoi a réussi : une relecture impossible ne veut pas dire que rien n'est parti.
    const bool unread = !r->ok();
    if (!unread) {
        const std::string online = onlineHead(r->output, p.remoteBranch, p.sha.size());
        if (online != p.sha)
            return publishFail(h, PublishFailure::Other, "", mismatchText(p.remoteBranch, online, p.sha));
    }
    // Adresse telle qu'elle est configurée : c'est elle qui dit si le dépôt est sur GitHub.
    if (!(r = run.git({"config", "--get", "remote." + p.remote + ".url"}))) return;
    const std::string slug = r->ok() ? githubSlug(text()) : std::string();
    p.ci = {};
    if (!slug.empty()) p.ci = {CiState::Watching, p.sha, slug, "", h.now(), false};
    p.told = false;
    ciNext_ = 0;
    ciAnnounced_ = false;

    p.state = PublishState::Published;
    nudges_ = 0;
    p.failure = PublishFailure::None;
    p.detail.clear();
    p.unconfirmed = unread;
    p.rechecks = unread ? kConfirmTries : 0;
    confirmNext_ = h.now() + kConfirmSeconds;
    p.message = unread ? "Envoyée, non confirmée : la version en ligne sera relue dans un moment." : publishedText(p);
    p.at = h.now();
    publishNote_ = std::string(unread ? "Publication envoyée, non confirmée (relecture impossible pour l'instant)"
                                      : "Publication faite") +
                   " : « " + p.branch + " » → « " + p.remote + " » (" + p.sha.substr(0, 8) + ")." +
                   (create ? " Dépôt GitHub privé « " + p.repoName + " » créé et relié sous « origin »." : "") +
                   (p.ci.state == CiState::Watching
                        ? " ClaudeDesk suit les tests en ligne et te donnera leur résultat : ne les surveille pas toi-même."
                        : "");
    publishHold_ = false;
    changed = true;
    pubJob_.reset();
    addLog(&h, p.message, true);
}

bool Orchestrator::publishAccept(OrchestratorHost& h) {
    if (!publish_.warnings.empty()) return false;
    return publishAcceptDespiteWarnings(h);
}

bool Orchestrator::publishAcceptDespiteWarnings(OrchestratorHost& h) {
    if (settings.publish == kPublishNever || !publish_.sendable() || !h.gitRunner()) return false;
    publishCancel(h);
    nudges_ = 0;  // l'utilisateur a tranché
    publish_.approved = true;
    publish_.overridden = !publish_.warnings.empty();
    publish_.state = PublishState::Sending;
    publish_.at = h.now();
    publish_.told = false;
    publishHold_ = false;
    changed = true;
    publishStart(true);
    addLog(&h, publish_.overridden ? "Publication acceptée malgré l'avertissement." : "Publication acceptée.");
    return true;
}

bool Orchestrator::publishRefuse(OrchestratorHost& h) {
    if (publish_.state != PublishState::Pending && publish_.state != PublishState::Failed) return false;
    publishCancel(h);
    publish_.state = PublishState::Refused;
    nudges_ = 0;
    publish_.approved = false;
    publish_.at = h.now();
    publishNote_ = "L'humain a refusé la publication : ne la redemande pas, sauf après un nouveau travail.";
    publishHold_ = false;
    publish_.told = false;
    publishWake_ = true;
    changed = true;
    addLog(&h, "Publication refusée.");
    return true;
}

bool Orchestrator::publishRetry(OrchestratorHost& h) {
    if (settings.publish == kPublishNever || !h.gitRunner()) return false;
    const bool blocked = publish_.state == PublishState::Pending && !publish_.blocked.empty();
    if (publish_.state != PublishState::Failed && !blocked) return false;
    publishCancel(h);
    publish_.failure = PublishFailure::None;
    publish_.message.clear();
    publish_.detail.clear();
    publish_.at = h.now();
    publish_.told = false;
    publishWake_ = false;
    // Accord déjà donné pour ce sha : on renvoie ; sinon on refait la demande.
    const bool send = !blocked && publish_.approved;
    publish_.state = send ? PublishState::Sending : PublishState::Checking;
    publishAsked_ = false;
    publishStart(send);
    changed = true;
    return true;
}

namespace {

std::string ciText(const PublishCi& ci) {
    switch (ci.state) {
        case CiState::Watching: return "tests en ligne en cours";
        case CiState::Success: return "tests en ligne réussis";
        case CiState::Failure: return "tests en ligne en échec";
        case CiState::NoRuns: return "pas de tests en ligne";
        case CiState::Unavailable: return "tests en ligne non suivis : " + (ci.detail.empty() ? "`gh` indisponible" : ci.detail);
        case CiState::Timeout: return "tests en ligne non terminés dans le délai, suivi arrêté";
        case CiState::None: break;
    }
    return "";
}

}  // namespace

void Orchestrator::tickConfirm(OrchestratorHost& h) {
    CommandRunner* r = h.gitRunner();
    if (!r) return;
    PublishRequest& p = publish_;
    const bool due = p.state == PublishState::Published && p.unconfirmed && p.rechecks > 0;
    if (confirmOp_ >= 0 && (!due || p.sha != confirmSha_)) {  // remplacé entre-temps
        r->cancel(confirmOp_);
        confirmOp_ = -1;
        confirmNext_ = 0;
    }
    if (!due) return;
    // Trois commandes au plus : relire la branche, puis, si elle a changé, la rapatrier et y chercher la version envoyée.
    // false : la commande n'a pas démarré, l'essai est perdu (délai et nombre d'essais comme les autres).
    auto run = [&](ConfirmStep step, const std::vector<std::string>& args) {
        std::string error;
        const std::string dir = gitDir(h.projectDir(), error);
        confirmStep_ = step;
        confirmOp_ = error.empty() ? r->startWithEnv("git", args, dir, 90, quietGitEnv(false)) : -1;
        return confirmOp_ >= 0;
    };
    CommandResult res;
    bool unstarted = false;
    if (confirmOp_ < 0) {
        if (h.now() < confirmNext_ || h.projectDir().empty()) return;
        confirmSha_ = p.sha;
        if (run(ConfirmStep::Read, {"ls-remote", "--heads", p.remote, "refs/heads/" + p.remoteBranch})) return;
        unstarted = true;
    } else {
        if (!r->poll(confirmOp_, res)) return;
        confirmOp_ = -1;
    }
    if (!unstarted && confirmStep_ == ConfirmStep::Read && res.ok()) {
        const std::string online = onlineHead(res.output, p.remoteBranch, p.sha.size());
        if (!online.empty() && online != p.sha) {
            confirmOnline_ = online;
            // Objets seuls : ni branche, ni référence de suivi, ni fichier touché.
            if (run(ConfirmStep::Fetch, {"fetch", "--quiet", "--no-tags", "--no-write-fetch-head",
                                         "--no-recurse-submodules", "--refmap=", p.remote, "refs/heads/" + p.remoteBranch}))
                return;
            unstarted = true;
        }
    } else if (!unstarted && confirmStep_ == ConfirmStep::Fetch && res.ok()) {
        if (run(ConfirmStep::Ancestor, {"merge-base", "--is-ancestor", p.sha, confirmOnline_})) return;
        unstarted = true;
    }
    confirmNext_ = h.now() + kConfirmSeconds;
    changed = true;
    --p.rechecks;
    bool online = false, absent = false;  // ni l'un ni l'autre : relecture impossible
    if (unstarted) {
        // relecture impossible
    } else if (confirmStep_ == ConfirmStep::Read && res.ok()) {
        online = onlineHead(res.output, p.remoteBranch, p.sha.size()) == p.sha;
        absent = !online;
    } else if (confirmStep_ == ConfirmStep::Ancestor) {
        online = res.ok();
        absent = res.exitCode == 1;
    }
    if (online) {
        p.unconfirmed = false;
        p.told = false;
        p.message = publishedText(p);
        addLog(&h, p.message, true);
        return;
    }
    // Jamais un échec : l'envoi a réussi.
    if (p.rechecks > 0) return;
    p.message = absent ? "Envoyée, non confirmée : la branche « " + p.remoteBranch +
                             " » en ligne ne contient pas la version envoyée."
                       : std::string("Envoyée, non confirmée : la version en ligne n'a pas pu être relue.");
    if (absent) p.told = false, publishWake_ = true, publishNote_ = p.message;  // la raison, au cerveau aussi
    addLog(&h, p.message, true);
}

void Orchestrator::tickCi(OrchestratorHost& h) {
    CommandRunner* r = h.gitRunner();
    if (!r) return;
    PublishCi& ci = publish_.ci;
    if (ciOp_ >= 0 && (ci.state != CiState::Watching || ci.sha != ciOpSha_)) {  // remplacé entre-temps
        r->cancel(ciOp_);
        ciOp_ = -1;
        ciNext_ = 0;
    }
    if (ci.state != CiState::Watching) return;
    if (ciOp_ < 0) {
        if (h.now() < ciNext_ || h.projectDir().empty()) return;
        if (ciOpSha_ != ci.sha) ciErrors_ = 0, ciNoCommit_ = false, ciSeen_.clear();
        std::vector<std::string> args = {"run", "list", "-R", ci.repo, "--json", "name,status,conclusion,url", "-L", "50"};
        if (ciNoCommit_) args[5] += ",headSha", args[7] = "100";
        else args.insert(args.begin() + 2, {"--commit", ci.sha});
        ciOp_ = r->startWithEnv(ghExe(), args, h.projectDir(), 60, quietGitEnv(false));
        ciOpSha_ = ci.sha;
        return;
    }
    CommandResult res;
    if (!r->poll(ciOp_, res)) return;
    ciOp_ = -1;
    ciNext_ = h.now() + kCiPollSeconds;

    auto conclude = [&](CiState result, const std::string& detail, const std::string& logText) {
        ci.state = result;
        ci.detail = detail;
        ci.told = false;
        if (publish_.state == PublishState::Published && publish_.sha == ci.sha) {
            publish_.told = false;
            if (result == CiState::Failure) publish_.at = h.now();  // une carte fermée revient
        }
        if (result == CiState::Success || result == CiState::Failure || result == CiState::Unavailable) publishWake_ = true;
        changed = true;
        addLog(&h, logText, true);
    };
    const int64_t elapsed = h.now() - ci.since;
    json runs;
    if (res.ok())
        if (const size_t at = res.output.find('['); at != std::string::npos)
            runs = json::parse(res.output.substr(at), nullptr, false);
    auto unavailable = [&](const std::string& why) {
        conclude(CiState::Unavailable, why, "Tests en ligne non suivis : " + why + ". La publication est faite.");
    };
    if (!res.ok()) {
        const std::string out = res.output + "\n" + res.error;
        if (!ciNoCommit_ && out.find("unknown flag: --commit") != std::string::npos) {
            ciNoCommit_ = true;
            ciNext_ = 0;
            return;
        }
        if ((!res.error.empty() && res.error.find("délai") == std::string::npos) || res.exitCode == 127 ||
            classifyPublishFailure(res.output) == PublishFailure::Auth)
            return unavailable("`gh` absent ou non connecté");
        const bool transient = ghTransient(out);
        if (++ciErrors_ >= (transient ? kCiNetworkTries : kCiErrorTries)) {
            std::string said = util::firstLine(util::trim(util::trim(res.output).empty() ? res.error : res.output), 160);
            if (said.empty()) said = "code " + std::to_string(res.exitCode);
            return unavailable((transient ? "GitHub injoignable (" : "`gh` répond en erreur (") + maskSecrets(said) + ")");
        }
    } else
        ciErrors_ = 0;

    bool any = false, unfinished = false, succeeded = false;
    std::string names, detail;
    std::vector<std::string> listed;  // pour comparer deux relevés, quel que soit leur ordre
    if (runs.is_array())
        for (const json& run : runs) {
            if (!run.is_object()) continue;
            auto field = [&](const char* key) {
                const auto it = run.find(key);
                std::string v = it != run.end() && it->is_string() ? it->get<std::string>() : std::string();
                std::replace(v.begin(), v.end(), '\n', ' ');
                return maskSecrets(util::truncateUtf8(v, 200));
            };
            if (ciNoCommit_ && field("headSha") != ci.sha) continue;
            any = true;
            listed.push_back(field("name") + "\t" + field("url") + "\t" + field("status") + "\t" + field("conclusion"));
            if (field("status") != "completed") {
                unfinished = true;
                continue;
            }
            const std::string end = field("conclusion");
            succeeded = succeeded || end == "success";
            if (end == "success" || end == "skipped" || end == "neutral") continue;
            names += (names.empty() ? "" : ", ") + field("name");
            detail += (detail.empty() ? "- " : "\n- ") + field("name") + " : " + field("url");
        }
    std::sort(listed.begin(), listed.end());
    std::string seen;
    for (const std::string& line : listed) seen += line + "\n";
    const bool stable = seen == ciSeen_;
    ciSeen_ = seen;
    const bool pending = !any || unfinished;
    if (runs.is_array() && !any && elapsed >= kCiNoRunSeconds)
        return conclude(CiState::NoRuns, "", "Pas de tests en ligne pour la version publiée.");
    if (pending && elapsed < kCiTimeoutSeconds) return;
    if (!detail.empty()) return conclude(CiState::Failure, detail, "Tests en ligne en échec : " + names);
    if (pending)
        return conclude(CiState::Timeout, "",
                        "Tests en ligne : pas de résultat après " + std::to_string(kCiTimeoutSeconds / 60) + " min, suivi arrêté.");
    if (!succeeded) {  // tout ignoré : la vraie suite n'est peut-être pas encore inscrite
        if (elapsed < kCiNoRunSeconds) return;
        return conclude(CiState::NoRuns, "", "Pas de tests en ligne pour la version publiée : toutes les exécutions sont ignorées.");
    }
    // Un échec se dit tout de suite ; un succès attend que la liste ne bouge plus.
    if ((!stable || elapsed < kCiSettleSeconds) && elapsed < kCiTimeoutSeconds) return;
    conclude(CiState::Success, "", "Tests en ligne réussis.");
}

const char* Orchestrator::publishStage() const {
    const PublishRequest& p = publish_;
    if (settings.publish != kPublishNever) {
        if (p.state == PublishState::Checking) return "Publication en préparation";
        if (p.state == PublishState::Pending)
            return p.blocked.empty() ? "Attend votre accord de publication" : "Publication retenue, à vous de voir";
        if (p.state == PublishState::Sending) return "Envoi en cours";
    }
    if (p.ci.state == CiState::Watching) return "Tests en ligne en cours";
    if (p.state == PublishState::Published && p.unconfirmed && p.rechecks > 0) return "Envoi en cours de vérification";
    return "";
}

const char* Orchestrator::publishWaitLabel() const {
    return state == OrchState::Working && tasksInFlight() == 0 && jobsRunning() == 0 ? publishStage() : "";
}

bool Orchestrator::publishNews() const {
    const PublishRequest& p = publish_;
    const bool final = p.state == PublishState::Failed || p.state == PublishState::Refused ||
                       (p.state == PublishState::Published && !*publishStage());
    const bool ciDone = p.ci.state != CiState::None && p.ci.state != CiState::Watching;
    return publishWake_ || !publishNote_.empty() || (final && !p.told) || (ciDone && !p.ci.told);
}

// Dans le message, jamais dans les consignes (cache). Une conclusion n'est dite qu'une fois.
std::string Orchestrator::publicationSection() {
    using S = PublishState;
    PublishRequest& p = publish_;
    PublishCi& ci = p.ci;
    const bool ciDone = ci.state != CiState::None && ci.state != CiState::Watching;
    const bool sameCi = p.state == S::Published && ci.sha == p.sha && ci.state != CiState::None;
    const bool concluded = p.state == S::Failed || p.state == S::Refused ||
                           (p.state == S::Published && !(sameCi && ci.state == CiState::Watching));
    std::string line;
    if (p.state != S::None && (!concluded || !p.told || (ciDone && !ci.told))) {
        switch (p.state) {
            case S::Checking: line = "en préparation"; break;
            case S::Pending: line = "en attente d'accord"; break;
            case S::Sending: line = "envoi en cours"; break;
            case S::Published: line = p.unconfirmed ? "envoyée, non confirmée" : "envoyée"; break;
            case S::Refused: line = "refusée"; break;
            case S::Failed: line = "échec : " + maskSecrets(p.message); break;
            case S::None: break;
        }
        line = "Publication : " + line;
        auto failed = [&] { return ci.state == CiState::Failure ? " :\n" + ci.detail : std::string(); };
        if (sameCi) line += " (" + ciText(ci) + ")" + failed();
        else if (ciDone && !ci.told) line += "\nVersion " + ci.sha.substr(0, 8) + ", envoyée plus tôt : " + ciText(ci) + failed();
        if (concluded) p.told = true;
        if (ciDone) ci.told = true;
        if (ci.state == CiState::Watching) ciAnnounced_ = true;
    }
    if (!publishNote_.empty()) line += (line.empty() ? "" : "\n") + publishNote_;
    publishNote_.clear();
    publishWake_ = false;
    return line;
}

std::string Orchestrator::applyPrepared(const json& p) {
    if (!p.is_object()) return {};
    std::string what;
    if (p.contains("settings") && p["settings"].is_object() && !p["settings"].empty()) {
        json full = toJson();
        full["settings"].merge_patch(p["settings"]);
        // Un objectif préparé est un objectif écrit : il remplace la demande de propositions et la saisie en attente.
        if (p["settings"].contains("objective") && !p["settings"].contains("suggest"))
            for (const char* k : {"suggest", "nextSuggest", "nextObjective"}) full["settings"].erase(k);
        // Des réglages préparés qui activent un mode d'économie (sans parler de qualité) quittent Excellence.
        if (!p["settings"].contains("quality") && p["settings"].contains("localModes") &&
            p["settings"]["localModes"].value("mode", std::string("standard")) != "standard")
            full["settings"]["quality"] = kQualityBalanced;
        if (p["settings"].contains("brainPush") && !p["settings"].contains("publish")) full["settings"].erase("publish");
        fromJson(full);
        for (auto& [k, v] : p["settings"].items()) what += (what.empty() ? "" : ", ") + k;
        what = "réglages (" + what + ")";
    }
    std::string note = util::trim(p.value("note", std::string()));
    if (!note.empty()) {
        preparedNote_ += (preparedNote_.empty() ? "" : "\n\n") + note;
        what += std::string(what.empty() ? "" : " et ") + "une consigne pour l'orchestrateur (jointe à son prochain message)";
    }
    if (what.empty()) return {};
    changed = true;
    addLog(nullptr, "Préparé pour cette session : " + what + ".", true);
    return what;
}

namespace {
// Le quota est arrondi au pour cent et partagé avec les autres conversations du compte : une mesure ne compte qu'à
// partir de 5 % de fenêtre, et il en faut plusieurs pour annoncer un chiffre.
constexpr double kRatioMinWindow = 0.05, kRatioMinCost = 0.5;
constexpr size_t kRatioMin = 3, kRatioKept = 40;
constexpr size_t kCostsKept = 200;  // par sorte de tâche
constexpr size_t kEnoughTasks = 4;  // en deçà : pas de fourchette

std::string costKey(const OrchTask& t) {
    return (t.model.empty() ? std::string("modèle par défaut") : t.model) + (t.effort.empty() ? std::string() : "/" + t.effort);
}

// Compte gratuit ou local : son coût est un équivalent Claude fictif (sans cache), hors budget. Mêlé aux autres, il
// faussait la moyenne (une tâche NVIDIA NIM à 5 $ pour des sonnet/low à 0,3 $).
bool countsForCosts(const OrchTask& t) { return t.done && !t.failed && !t.freeAccount && t.cost > 0; }

// « 2 à 5 % » : l'unité n'est écrite qu'une fois ; un seul chiffre quand les deux bornes s'écrivent pareil.
std::string range(const std::string& lo, const std::string& hi) {
    if (lo == hi) return hi;
    const size_t unit = lo.find_last_of(' ');
    return lo.substr(0, unit) + " à " + hi;
}

// Deux décimales dans une fourchette : « 0,60 à 1,30 $ » (formatUsd en donne quatre sous un dollar).
std::string cents(double usd) {
    char b[32];
    std::snprintf(b, sizeof b, "%.2f $", usd);
    std::string s = b;
    if (const size_t dot = s.find('.'); dot != std::string::npos) s[dot] = ',';
    return s;
}
}  // namespace

void Orchestrator::learnRatio() {
    if (!subscription) return;
    auto restart = [&] {
        ratioAnchorUsage_ = usageSpent;
        ratioAnchorCost_ = ratioSeenCost_ = spentUsd;
    };
    if (usageSpent < ratioAnchorUsage_ - 1e-9 || spentUsd < ratioAnchorCost_ - 1e-9) return restart();  // remis à zéro
    // Le coût n'est connu qu'en fin de tour, l'usage monte en continu : on ne mesure qu'à l'arrivée d'un coût.
    if (spentUsd <= ratioSeenCost_ + 1e-9) return;
    ratioSeenCost_ = spentUsd;
    const double window = usageSpent - ratioAnchorUsage_, cost = spentUsd - ratioAnchorCost_;
    if (window < kRatioMinWindow - 1e-9 || cost < kRatioMinCost) return;  // trop petit : on continue de cumuler
    ratioSamples.push_back({window, cost});
    if (ratioSamples.size() > kRatioKept) ratioSamples.erase(ratioSamples.begin());
    restart();
    changed = true;
}

double Orchestrator::windowPerUsd() const {
    if (!subscription || ratioSamples.size() < kRatioMin) return -1;
    // Rapport des sommes, sans les mesures extrêmes (un cinquième de chaque côté) : usage d'ailleurs, coût tardif.
    std::vector<RatioSample> v = ratioSamples;
    std::sort(v.begin(), v.end(), [](auto& a, auto& b) { return a.window * b.cost < b.window * a.cost; });
    const size_t trim = v.size() / 5;
    double window = 0, cost = 0;
    for (size_t i = trim; i < v.size() - trim; ++i) window += v[i].window, cost += v[i].cost;
    return cost > 0 ? window / cost : -1;
}

void Orchestrator::archiveCost(const OrchTask& t) {
    if (!countsForCosts(t)) return;
    auto& v = costHistory[costKey(t)];
    v.push_back(t.cost);
    if (v.size() > kCostsKept) v.erase(v.begin());
}

std::string Orchestrator::observedCostsNote() const {
    std::map<std::string, std::vector<double>> all = costHistory;
    int freeTasks = 0;
    for (auto& t : tasks) {
        if (countsForCosts(t)) all[costKey(t)].push_back(t.cost);
        else if (t.done && !t.failed && t.freeAccount && t.cost > 0) ++freeTasks;
    }
    std::vector<std::pair<std::string, std::vector<double>>> groups(all.begin(), all.end());
    size_t total = 0;
    for (auto& g : groups) total += g.second.size();
    if (total < 2) return {};
    std::stable_sort(groups.begin(), groups.end(), [](auto& a, auto& b) { return a.second.size() > b.second.size(); });
    const double wpu = windowPerUsd();
    std::string n = "Coûts observés par tâche dans cette orchestration (équivalent API" +
                    std::string(wpu > 0 ? ", part de fenêtre de 5 h estimée" : subscription ? ", part de fenêtre : estimation incertaine" : "") +
                    ") : ";
    std::string left;
    for (size_t i = 0; i < groups.size() && i < 6; ++i) {
        auto& [key, costs] = groups[i];
        std::sort(costs.begin(), costs.end());
        const std::string count = std::to_string(costs.size()) + (costs.size() > 1 ? " tâches" : " tâche");
        n += (i ? " ; " : "") + key;
        if (costs.size() < kEnoughTasks) {
            n += " : estimation incertaine (" + count + ")";
            continue;
        }
        // Les trois cinquièmes du milieu : une tâche hors norme ne fait pas la fourchette.
        const double lo = costs[(costs.size() - 1) / 5], hi = costs[costs.size() - 1 - (costs.size() - 1) / 5];
        n += " : " + range(cents(lo), cents(hi));
        if (wpu > 0) n += " (" + range(pct(lo * wpu), pct(hi * wpu)) + ")";
        n += " sur " + count;
        // La sorte la plus fréquente sert d'unité pour ce qui tient encore avant la pause.
        const double limit = pauseLimit("five_hour");  // plafond commun et mode ultra low compris
        if (left.empty() && wpu > 0 && limit > 0 && quota5h_ >= 0 && lo > 0) {
            const double room = std::max(0.0, limit - quota5h_);
            const int few = (int)(room / (hi * wpu)), many = (int)(room / (lo * wpu));
            left = " Encore environ " + (few == many ? std::to_string(many) : std::to_string(few) + " à " + std::to_string(many)) +
                   " tâches " + key + " avant la pause automatique.";
        }
    }
    n += "." + left + " Sers-t'en pour doser un cycle avant de le lancer.";
    if (freeTasks > 0)
        n += " (Hors moyennes : " + std::to_string(freeTasks) + " tâche(s) servie(s) par un compte gratuit, hors budget.)";
    return n;
}

std::string Orchestrator::budgetNotes(bool brief) const {
    std::string n;
    double f = budgetFraction();
    const bool fast = settings.pace == kPaceFast;  // plus aucune phrase qui pousse à économiser
    if (subscription) {
        if (settings.sessionShare > 0)
            n = "Budget de cette session de 5 h : " + pct(windowSpent) + " consommés par cette orchestration depuis son dernier départ ou la réinitialisation, sur " + pct(sessionAllowance()) +
                " de la fenêtre alloués à l'orchestration (" + pct(settings.sessionShare) +
                " de ce qui restait). Reste avant la cible : " + pct(std::max(0.0, sessionAllowance() - windowSpent)) +
                " de la fenêtre. Le budget se renouvelle à chaque nouvelle session.";
        else
            n = "Budget : aucune limite fixée par l'utilisateur (consommé par cette orchestration depuis son dernier départ ou "
                "la réinitialisation : " + pct(windowSpent) + " de la fenêtre de 5 h).";
        if (!brief && !fast) n += " Un modèle plus puissant ou un effort plus élevé consomme le quota plus vite.";
        if (quota5h_ >= 0) {
            n += "\nQuota du compte : fenêtre de 5 h à " + pct(quota5h_);
            const double limit = pauseLimit("five_hour");
            if (limit > 0) n += " (pause automatique à " + pct(limit) + ")";
            if (reset5h_ > snapNow_ && snapNow_ > 0) n += ", réinitialisée dans " + util::humanDuration(reset5h_ - snapNow_);
            if (quota7d_ >= 0) {
                n += " ; semaine à " + pct(quota7d_);
                if (settings.weeklyPause > 0) n += " (pause à " + pct(settings.weeklyPause) + ")";
            }
            n += ".";
            if (!fast && limit > 0 && limit - quota5h_ < 0.10)
                n += "\n**Marge faible** : il reste " + pct(std::max(0.0, limit - quota5h_)) +
                     " avant la pause automatique. Préfère des tâches courtes" + std::string(settings.excellence() ? "" : " et des modèles économiques") + " ; "
                     "l'orchestration reprendra seule après la réinitialisation de la fenêtre. Si rien d'utile ne tient "
                     "dans cette marge, réponds @@PAUSE (état + plan de reprise) plutôt qu'@@HUMAIN.";
        }
    } else {
        n = settings.maxCostUsd > 0 ? "Budget : " + util::formatUsd(budgetSpentUsd()) + " dépensés sur " + util::formatUsd(settings.maxCostUsd) + "."
                                    : "Budget : aucune limite fixée (dépensé : " + util::formatUsd(budgetSpentUsd()) + ").";
    }
    if (!brief && !fast)
        n += std::string("\nLe budget est un maximum : optimise dans tous les cas (") +
             (settings.excellence() ? "l'effort juste nécessaire" : "le modèle le plus économique qui suffit") +
             " à chaque tâche).";
    if (brainSpentUsd > 0) {
        n += "\nToi (orchestrateur, " + (settings.brainModel.empty() ? std::string("modèle par défaut") : settings.brainModel) +
             ") : ≈ " + util::formatUsd(brainSpentUsd) + " d'équivalent API sur " + util::formatUsd(spentUsd) + " au total";
        if (double wpu = windowPerUsd(); wpu > 0) n += ", soit ≈ " + pct(brainSpentUsd * wpu) + " de fenêtre de 5 h";
        n += brief || fast ? "." : ". Chacun de tes tours relit toute ta discussion : réponses brèves, pas de relectures inutiles.";
    }
    if (std::string oc = observedCostsNote(); !oc.empty()) n += "\n" + oc;
    if (!lanesNote_.empty() && !settings.excellence()) n += "\n" + lanesNote_;
    if (settings.excellence()) {
        const std::string top = effectiveModel("fable");
        n += std::string("\nQualité Excellence : opus au minimum pour tous") +
             (modelTier(top) == 4 && modelTier(effectiveModel("opus")) == 3 ? ", fable si nécessaire" : "") +
             " · effort maximal : " + (settings.maxEffort.empty() ? std::string("aucun plafond") : settings.maxEffort) + ".";
    }
    std::string models;
    for (auto& m : usableModels(settings.allowedModels, blockedModels)) models += (models.empty() ? "" : ", ") + m;
    if (!settings.excellence()) n += "\nModèles autorisés : " + (models.empty() ? std::string("tous") : models);
    if (!settings.excellence() && !blockedModels.empty()) {
        std::string b;
        for (auto& m : blockedModels) b += (b.empty() ? "" : ", ") + m;
        n += " (hors abonnement de l'utilisateur, ne pas demander : " + b + ")";
    }
    if (!settings.excellence())
        n += " · effort maximal : " + (settings.maxEffort.empty() ? std::string("aucun plafond") : settings.maxEffort) + ".";
    double tol = tolerance();
    if (f >= 0 && tol > 0 && !brief)
        n += "\nTolérance : la cible peut être dépassée de " + pct(tol) + " du budget pour terminer proprement ; ne bâcle "
             "jamais le travail pour rester pile dans la cible.";
    if (settings.strictBudget && finalRequested_) {
        n += "\n\n**BUDGET ÉPUISÉ** (cible et tolérance) : aucune nouvelle délégation ne sera envoyée. Réponds par "
             "@@TERMINE avec un bilan honnête : ce qui est livré et vérifié, ce qui manque, et comment poursuivre.";
    } else if (f >= 1.0) {
        n += "\n\n**Cible atteinte** (" + pct(f) + " du budget) : la marge de tolérance sert à TERMINER PROPREMENT ce qui "
             "est en cours — corrections, vérifications, conclusion. Ne lance pas de nouveau chantier ; ne bâcle rien ; "
             "conclus (@@TERMINE) dès que l'essentiel est livré et vérifié. Arrêt ferme à " + pct(1.0 + tol) + " du budget.";
    } else if (f >= 0.75) {
        n += "\n\n**Phase finale** : environ " + pct(std::max(0.0, 1.0 - f)) + " du budget avant la cible. Réduis le "
             "périmètre plutôt que la qualité : termine proprement ce qui est commencé, ne délègue que l'essentiel, "
             "" + std::string(fast ? "" : settings.excellence() ? "baisse l'effort, " : "préfère les modèles économiques, ") +
             (fast ? "" : "et ") + "prévois de conclure (@@TERMINE)" +
             (tol > 0 ? std::string(" — une marge de ") + pct(tol) + " au-delà de la cible permet de finir sans te précipiter."
                      : std::string(" avant l'épuisement."));
    }
    // Le rythme s'efface devant un plafond atteint ; « au plus vite » se tait dès la phase finale.
    const bool exhausted = (settings.strictBudget && finalRequested_) || f >= 1.0;
    if (settings.pace == kPaceSave && !exhausted)
        n += std::string("\nRythme « Économiser » : une tâche à la fois sauf nécessité, ") +
             (settings.excellence() ? "effort juste nécessaire" : "modèles économiques") + ", pas de travail facultatif.";
    if (fast && !exhausted && f < 0.75) {
        n += "\nRythme « Au plus vite » : l'utilisateur veut ";
        if (subscription) {
            n += "utiliser le quota disponible avant sa réinitialisation";
            if (reset5h_ > snapNow_ && snapNow_ > 0) n += " (dans " + util::humanDuration(reset5h_ - snapNow_) + ")";
            n += " : ce qui n'est pas utilisé est perdu.";
        } else {
            n += "avancer au plus vite.";
        }
        n += " Occupe les agents libres avec du travail utile et indépendant, sans remplissage. Ne conclus pas tant qu'il "
             "reste du travail utile dans l'objectif. Les plafonds (budget, pause automatique, modèles, effort) restent stricts.";
    }
    return n;
}

// ---------------------------------------------------------------------------
// Messages
// ---------------------------------------------------------------------------

std::vector<std::string> Orchestrator::brainTools() const {
    if (brainWritesDocs()) return {"Read", "Glob", "Grep", "Bash", "Edit", "Write"};
    if (settings.brainReadOnly) return {"Read", "Glob", "Grep", "Bash"};
    return {};
}

// Lecture seule : Bash n'est là que pour les commandes de consultation (état du dépôt, CI). En mode dontAsk, toute
// autre commande est refusée sans question (vérifié : `git status` passe, `cmake --version` est refusé). Sans ce
// mode, le classifieur du mode auto aurait pu laisser passer un build. Avant : l'orchestrateur de Harvest finissait
// « à l'aveugle », sans savoir si un commit était poussé ni si la CI était verte.
std::string Orchestrator::brainGhRepo(const std::string& projectDir) const {
    const std::string set = repoDirSetting(settings.repoDir);
    if (set.empty()) {
        brainGh_ = {};
        return {};
    }
    const std::string dir = joinRepoDir(projectDir, set);
    if (brainGh_.first != dir) brainGh_ = {dir, githubRepo(dir)};
    return brainGh_.second;
}

std::vector<std::string> Orchestrator::brainAllowRules(const std::string& projectDir) const {
    const std::vector<std::string> files = access.readRules();  // fichiers accordés un à un
    if (!settings.brainReadOnly) return files;
    const std::string set = repoDirSetting(settings.repoDir);
    std::vector<std::string> r =
        set.empty() ? brainReadCommands()
                    : brainReadCommandsFor(shellArg(set), brainGhRepo(projectDir));
    if (brainWritesDocs()) r.insert(r.end(), brainDocRules().begin(), brainDocRules().end());
    r.insert(r.end(), files.begin(), files.end());
    return r;
}

std::vector<std::string> Orchestrator::brainDirs(const std::string& projectDir) const {
    std::vector<std::string> dirs;
    // Dépôt réglé hors du dossier du projet : il faut pouvoir le lire.
    if (const std::string set = repoDirSetting(settings.repoDir); !set.empty() && !projectDir.empty()) {
        const std::string repo = joinRepoDir(projectDir, set);
        const std::string rel = util::pathToUtf8(util::pathFromUtf8(repo).lexically_relative(util::pathFromUtf8(projectDir)));
        if (rel.empty() || util::startsWith(rel, "..")) dirs.push_back(repo);
    }
    if (settings.isolation.enabled)
        if (std::string root = integ.worktreeRoot(); !root.empty()) dirs.push_back(root);
    for (const std::string& d : settings.brainExtraDirs) {
        std::string t = util::trim(d);
        if (!t.empty() && std::find(dirs.begin(), dirs.end(), t) == dirs.end()) dirs.push_back(t);
    }
    for (const std::string& d : access.dirs())
        if (std::find(dirs.begin(), dirs.end(), d) == dirs.end()) dirs.push_back(d);
    return dirs;
}

std::vector<std::string> Orchestrator::mergeBrainDirs(const std::vector<std::string>& current,
                                                      const std::vector<std::string>& brain) {
    std::vector<std::string> dirs;
    for (const std::string& d : current)
        if (!util::endsWith(d, ".agents") && !util::endsWith(d, ".agents/") &&
            std::find(brain.begin(), brain.end(), d) == brain.end())
            dirs.push_back(d);
    dirs.insert(dirs.end(), brain.begin(), brain.end());
    return dirs;
}

std::string Orchestrator::brainPermissionMode() const {
    return settings.brainReadOnly ? "dontAsk" : settings.brainMode;
}

int64_t Orchestrator::cacheTtlSeconds(bool brain) const {
    if (settings.cacheTtlMinutes > 0) return (int64_t)settings.cacheTtlMinutes * 60;
    return subscription || (brain && settings.brainLongCache) ? 55 * 60 : 4 * 60;
}

namespace {

// Consignes du cerveau en Excellence : mêmes consignes, où tout conseil de modèle plus modeste est remplacé. Un test
// vérifie qu'aucune mention de ces modèles ne subsiste.
std::string excellencePrompt(std::string p) {
    const std::string section = "## Choisir le modèle et l'effort de chaque tâche\n";
    const size_t from = p.find(section), to = p.find("## Économie de contexte");
    if (from != std::string::npos && to != std::string::npos && to > from)
        p.replace(from, to - from,
                  section +
                      "Qualité **Excellence** demandée par l'humain : chaque agent, super agent et toi-même tournez en Opus "
                      "au minimum (ClaudeDesk relève tout modèle inférieur). Indique « | modele=… effort=… » à CHAQUE "
                      "délégation :\n"
                      "- opus par défaut ;\n"
                      "- effort low ou medium pour le mécanique (renommage, documentation, mise en forme, vérification simple) "
                      "et l'exécution d'un plan établi ;\n"
                      "- effort high pour la conception, l'architecture et le débogage ;\n"
                      "- fable (s'il figure parmi les modèles autorisés) ou effort xhigh seulement si nécessaire.\n"
                      "La qualité passe avant l'économie ; le budget reste un plafond : ne lance que le travail utile.\n\n");
    static const std::pair<const char*, const char*> kSwaps[] = {
        {"(souvent haiku, effort low : ", "(effort low : "},
        {"modele=sonnet apres=02", "modele=opus apres=02"},
        {"@@CERVEAU modele=<sonnet|opus|…>", "@@CERVEAU modele=<opus|fable>"},
        {"(synchroniser, committer, pousser, relayer des comptes rendus, attendre), passe sur sonnet ; reviens sur opus pour "
         "concevoir, arbitrer ou diagnostiquer.",
         "(synchroniser, committer, pousser, relayer des comptes rendus, attendre), baisse ton effort ; remonte-le pour "
         "concevoir, arbitrer ou diagnostiquer."},
        {"sur son modèle (sonnet par défaut) plutôt que sur le tien.", "à son effort plutôt qu'au tien."},
        {"sonnet/medium suffit le plus souvent, opus si la mission", "opus/medium suffit le plus souvent, effort high si la mission"},
        {"@@DELEGUER <nom exact de l'agent> | modele=<haiku|sonnet|opus|fable>", "@@DELEGUER <nom exact de l'agent> | modele=<opus|fable>"},
        {"petites tâches mécaniques sur un agent déjà réglé sur haiku plutôt que de basculer un agent sonnet très chargé.\n"
         "  Pour du code, organise l'équipe en conséquence : les tests d'abord (sonnet), puis l'implémentation par un agent\n"
         "  réglé sur haiku.",
         "petites tâches sur un agent déjà réglé au bon effort plutôt que de basculer un agent très chargé.\n"
         "  Pour du code : les tests d'abord, puis l'implémentation."},
        {"« @@DELEGUER 02 Mine | modele=haiku", "« @@DELEGUER 02 Mine | modele=opus"},
        {"modele=sonnet branche=exp/tuiles", "modele=opus branche=exp/tuiles"},
        {"à UN seul agent (haiku, effort low)", "à UN seul agent (effort low)"},
    };
    for (auto& [from_, to_] : kSwaps) util::replaceAll(p, from_, to_);
    return p;
}

// Règles `permissions.deny` des réglages Claude Code du dossier de travail : les agents les subissent, une tâche qui
// les enfreint est perdue. Lecture seule ; fichier absent, illisible ou trop gros : ignoré.
std::string deniedRulesNote(const std::string& projectDir) {
    if (projectDir.empty()) return {};
    constexpr size_t kMaxRules = 20, kMaxChars = 600;
    std::vector<std::string> rules;
    for (const char* name : {"settings.json", "settings.local.json"}) {
        std::string text;
        if (!util::readFile(util::pathFromUtf8(projectDir) / ".claude" / name, text) || text.size() > 256 * 1024) continue;
        const json j = json::parse(text, nullptr, false);
        if (!j.is_object()) continue;
        const auto perms = j.find("permissions");
        if (perms == j.end() || !perms->is_object()) continue;
        const auto deny = perms->find("deny");
        if (deny == perms->end() || !deny->is_array()) continue;
        for (const auto& r : *deny) {
            if (!r.is_string()) continue;
            std::string rule = util::truncateUtf8(util::firstLine(r.get<std::string>(), 120), 120);
            if (!rule.empty() && std::find(rules.begin(), rules.end(), rule) == rules.end()) rules.push_back(rule);
        }
    }
    if (rules.empty()) return {};
    std::string list;
    size_t shown = 0;
    for (; shown < rules.size() && shown < kMaxRules; ++shown) {
        if (shown && list.size() + rules[shown].size() > kMaxChars) break;
        list += (shown ? ", `" : "`") + rules[shown] + "`";
    }
    if (shown < rules.size()) list += " et " + std::to_string(rules.size() - shown) + " autre(s)";
    return "\n\n## Interdits du projet\nLes réglages du dossier de travail (`.claude/settings*.json`) refusent : " + list +
           ".\nNe confie à aucun agent une action interdite (la tâche serait perdue) : si elle est nécessaire, dis-le à "
           "l'humain.";
}

// Texte fixe : les accords n'y figurent jamais, sinon le cache du prompt serait réécrit à chaque décision.
std::string accessPrompt() {
    return "\n\n## Lire hors du projet (@@ACCES)\n"
           "Pour lire un fichier ou un dossier hors du projet, demande-le à l'humain, qui autorise ou refuse :\n"
           "@@ACCES /chemin/absolu\nLa raison, en une phrase.\n@@FIN\n"
           "Plusieurs blocs dans une même réponse : regroupe tes demandes. Ne demande que l'utile (un fichier plutôt que "
           "son dossier). Lecture seulement. La réponse arrive dans un message suivant ; tes délégations partent sans "
           "attendre. Un refus est définitif : ne le redemande pas, et ne le contourne ni par un autre outil ni par un "
           "agent.";
}

}  // namespace

std::string Orchestrator::brainPrompt(const std::string& projectDir) const {
    const std::string set = repoDirSetting(settings.repoDir);
    const std::string repoArg = set.empty() ? std::string() : shellArg(set);
    const std::string ghRepo = brainGhRepo(projectDir);
    const std::string ghList = "gh run list" + (ghRepo.empty() ? std::string() : " -R " + ghRepo);
    std::string p = systemPrompt(settings.brainReadOnly, settings.allowNewAgents, settings.visualChecks, settings.projectKind,
                                 settings.agentGit, settings.isolation.enabled, settings.isolation.maxFixRounds,
                                 brainPushes(), repoArg, ghRepo);
    p += accessPrompt();
    if (!set.empty())
        p += "\n\n## Dépôt git\nLe dépôt du projet est dans `" + joinRepoDir(projectDir, set) +
             "`, pas à la racine du dossier de travail : lance git avec `git -C " + repoArg + " …`" +
             (ghRepo.empty() ? std::string(". Aucun dépôt GitHub distant connu : `gh` ne s'applique pas ici.")
                             : ", et `gh` avec `-R " + ghRepo + "`.");
    // Retours de l'audit d'AIDGE (176 cycles) : preuves comparables, suites sans relais, ressources matérielles,
    // modèle de l'orchestrateur par phase, produit sans traces de pilotage.
    p += "\n\n## Preuves\n"
         "Une affirmation d'agent (« 58/58 identiques », « binaires de référence copiés ») n'est pas une preuve. Exige "
         "dans la tâche la preuve COMPARABLE et contrôle-la : sortie de commande résumée avec ses chiffres, diff du "
         "résultat contre la référence, sha256 des fichiers copiés comparés à leur source, chemin d'une capture. "
         "ClaudeDesk signale sous un compte rendu l'absence de preuve dans « Vérifié ». Une copie de fichiers de "
         "référence se vérifie toujours par sha (ou par un build relié à sa source).\n"
         "\n## Suites conditionnelles et ressources\n"
         "- `titre=\"…\"` (facultatif) dans une délégation : nom court de la tâche, affiché partout à la place du résumé automatique.\n"
         "- `apres=<agent>` dans une délégation : la tâche part dès que la tâche en cours (ou en file) de cet agent a "
         "RÉUSSI, sans repasser par toi ; si celle-ci échoue ou est interrompue, la suite est annulée et tu reçois les "
         "deux comptes rendus. Exemple : « @@DELEGUER 03 Mesure | modele=sonnet apres=02 ». Le compte rendu de la "
         "première tâche ne te réveille pas : il arrive avec le suivant. Sers-t'en pour enchaîner sans tour de relais "
         "(préparer → mesurer, corriger → vérifier, synchroniser → committer).\n"
         "- `ressource=<nom>` (ex. `ressource=carte`, plusieurs séparées par des virgules) : matériel ou service qu'une "
         "seule tâche à la fois peut utiliser, réservé pour TOUTE la durée de la tâche (pas seulement le temps d'une "
         "commande). Une autre tâche qui le réclame attend la fin de celle-ci.\n";
    if (settings.brainSelfModel)
        p += "\n## Ton propre modèle\n"
             "Tu peux changer de modèle pour la phase qui commence, par un bloc :\n"
             "@@CERVEAU modele=<sonnet|opus|…> effort=<low|medium|high>\n<raison en une ligne>\n@@FIN\n"
             "Chacun de tes tours relit tout ton contexte sur TON modèle : dans une phase mécanique (synchroniser, "
             "committer, pousser, relayer des comptes rendus, attendre), passe sur sonnet ; reviens sur opus pour "
             "concevoir, arbitrer ou diagnostiquer. Le changement vaut à partir de ton message suivant ; il fait repartir "
             "ta conversation d'un récap si elle est chargée : ne bascule pas à chaque tour, seulement aux changements "
             "de phase.\n";
    if (settings.cleanProduct)
        p += "\n## Produit propre\n"
             "Le produit (code, documents, messages de commit) ne doit garder aucune trace du pilotage : ni nom ou numéro "
             "d'agent, ni numéro de cycle, ni « orchestrateur », « ClaudeDesk » ou branches `orch/…`. Dans tes tâches et "
             "dans les documents que tu fais tenir, date les faits par date (AAAA-MM-JJ) ou par version, jamais par cycle, "
             "et rattache-les aux exigences. Les documents de pilotage (fiches d'agents, plan de coordination) peuvent "
             "nommer les agents ; le reste non. ClaudeDesk contrôle ce que chaque tâche ajoute, renvoie une fois à l'agent "
             "les traces trouvées et te signale celles qui restent.\n"
             "Garde CLAUDE.md et les fichiers qu'il importe (`@…`) courts : ils sont relus par chaque agent à chaque appel. "
             "Les mesures, l'historique des versions et le déroulé vont dans un journal lu à la demande, jamais dans ces "
             "fichiers.\n";
    if (settings.brainInterrupts)
        p += "\n\n## Interrompre un agent\n"
             "@@INTERROMPRE <nom exact de l'agent>\n<raison, en une phrase>\n@@FIN\n"
             "arrête sa tâche en cours (et annule celles en file pour lui). À réserver aux cas où la laisser finir "
             "gaspillerait du budget ou gênerait l'équipe : elle est devenue inutile (un autre compte rendu l'a rendue "
             "caduque, l'humain a changé d'avis), elle part manifestement dans une mauvaise direction, ou elle s'emballe "
             "(« Toujours en cours » : durée, appels et coût sans rapport avec la tâche). Dans le doute, laisse-la finir. "
             "Son travail partiel n'est pas intégré ; tu reçois son compte rendu marqué INTERROMPUE. Tu peux, dans la "
             "même réponse, confier à cet agent une tâche corrigée (@@DELEGUER) : elle part dès que l'interruption est "
             "faite. L'humain peut lui aussi interrompre un agent : son compte rendu le dit, avec sa raison.";
    if (!settings.superAgents.empty() || settings.allowSuperAgents) {
        p += "\n\n## Super agents\n"
             "Un super agent est un agent de l'équipe qui en dirige d'autres (sa sous-équipe). Tu lui confies une MISSION "
             "par @@DELEGUER <super agent>, comme une tâche : objectif, périmètre, critère de fin vérifiable. Il la "
             "découpe, délègue à sa sous-équipe, relit leurs comptes rendus, fait corriger, puis te rend UN compte rendu "
             "de mission (ou une question remontée, que tu tranches ou poses à l'humain). Tu ne vois pas les échanges "
             "de sa sous-équipe : ton contexte reste léger, et les allers-retours se font sur son modèle (sonnet par "
             "défaut) plutôt que sur le tien.\n"
             "- Quand : un sous-objectif de plusieurs tâches enchaînées dans le domaine de sa sous-équipe (faire → "
             "vérifier → corriger), que tu n'as pas besoin de suivre pas à pas.\n"
             "- Quand ne pas : une tâche unique (délègue directement au membre concerné : un super agent ajoute une "
             "conversation et un tour de plus), un travail à cheval sur plusieurs domaines, une décision qui te revient.\n"
             "- Pendant sa mission, ne délègue pas toi-même aux membres de sa sous-équipe (leurs tâches se "
             "succéderaient sans qu'il le sache). Il ne prend pas de place parmi les agents en parallèle ; sa "
             "sous-équipe, si." +
             std::string(settings.brainInterrupts ? " Tu peux l'interrompre (@@INTERROMPRE) : sa mission s'arrête, les "
                                                    "tâches déjà lancées finissent et te reviennent."
                                                  : "") +
             "\n"
             "- Indique « | modele=… effort=… » pour lui aussi : sonnet/medium suffit le plus souvent, opus si la "
             "mission demande un vrai jugement (conception, diagnostic).";
        if (settings.allowSuperAgents)
            p += "\n- Créer un super agent (rare : seulement si plusieurs missions de ce type sont à venir) :\n"
                 "@@NOUVEAU_SUPER_AGENT <nom> | equipe=<agent>, <agent>[, …]\n"
                 "Pourquoi : <le besoin, en une phrase>\n<sa fiche : domaine, ce qu'il coordonne, comment il vérifie>\n"
                 "@@FIN\n"
                 "Sa sous-équipe : au moins deux agents existants, ordinaires, qu'aucun autre super agent ne dirige. "
                 "L'humain doit l'accepter, comme un nouvel agent.";
    }
    p += deniedRulesNote(projectDir);
    if (!settings.browserAgents.empty()) {
        p += "\n\n## Agents équipés du navigateur (🌐)\n";
        for (auto& a : settings.browserAgents) p += "- " + a + "\n";
        p += "Eux seuls peuvent ouvrir une page web dans Chrome (rendu, clics, console, captures).";
    }
    if (brainPushes())
        p += std::string("\n\n## Publication (dépôt distant)\n") +
             (settings.publish == kPublishAuto
                  ? "L'humain t'autorise à publier sans lui demander. "
                  : "Rien ne part sans l'accord de l'humain : tu proposes, il valide dans l'application. ") +
             (settings.isolation.enabled ? "ClaudeDesk committe et fusionne le travail des agents"
                                         : "Les agents committent leur travail") +
             " ; quand l'objectif est atteint et vérifié, propose sa publication par un bloc\n"
             "@@POUSSER\n<ce qui sera publié, en mots simples, pour quelqu'un qui ne connaît pas git>\n@@FIN\n"
             "avant ton @@TERMINE, ou dans la même réponse. ClaudeDesk contrôle ce qui partirait puis " +
             (settings.publish == kPublishAuto ? "l'envoie" : "attend l'accord") +
             " (jamais forcé) ; tu apprends le résultat avec ton message suivant, sans avoir à l'attendre. Seul ce qui "
             "est enregistré dans un commit" +
             (settings.isolation.enabled ? ", vérifié et arrivé sur la branche de l'humain" : "") +
             " part. Propose aussi un jalon intermédiaire quand sa publication est utile (CI du dépôt, `" + ghList +
             " -L 3`), jamais un état cassé ni chaque commit. Ne demande jamais aux agents de pousser, et ne redemande pas "
             "une publication refusée ou déjà en attente. " +
             (settings.createRemote
                  ? "S'il n'existe encore aucun dépôt distant, la première publication le crée (l'humain l'autorise) : "
                    "dépôt GitHub PRIVÉ " +
                        (util::trim(settings.remoteName).empty() ? std::string(set.empty() ? "nommé d'après le dossier de travail" : "nommé d'après le dossier du dépôt")
                                                                 : "« " + remoteRepoName("") + " »") +
                        ", relié sous « origin »."
                  : std::string("S'il n'y a pas de dépôt distant, ClaudeDesk te le dira : ne le redemande pas."));
    if (brainWritesDocs())
        p += "\n\n## Documents de coordination : tu les tiens à jour toi-même\n"
             "Seule exception à la lecture seule : Edit et Write dans `docs/` (tout autre chemin est refusé). Sers-t'en "
             "pour ce qui ne mérite pas une tâche d'agent : cocher un jalon de `docs/PLAN.md`, préciser une fiche "
             "`docs/agents/…`, corriger ou compléter un contrat, noter une mesure de référence. Des retouches courtes "
             "(Edit plutôt que réécrire tout le fichier) : ce que tu lis et écris reste dans ton contexte. Le code, les "
             "tests, le build et les longs documents restent délégués ; ne touche pas un document qu'un agent est en "
             "train de modifier. Dis en une ligne ce que tu as changé : les agents le liront à leur prochaine tâche, "
             "et tu ne commites pas toi-même.";
    if (settings.isolation.enabled) {
        std::string shared;
        for (auto& d : settings.isolation.sharedDirs) shared += (shared.empty() ? "`" : ", `") + d + "/`";
        p += "\n\n## Ce que les agents produisent hors de git\n"
             "Chaque agent travaille dans son worktree, `<dépôt>.agents/<agent>/` (à côté du dépôt), que tu peux lire "
             "(Read, Glob, Grep, `ls`, `tail`) : c'est là que restent les fichiers non versionnés qu'il produit "
             "(documents générés, journaux, résultats)." +
             (shared.empty() ? std::string()
                             : " Ces dossiers sont communs au dépôt et à tous les worktrees : " + shared +
                                   " — un fichier qu'un agent y dépose se lit directement à la racine du dépôt.");
    }
    if (settings.backgroundJobs)
        p += "\n\n## Tâches de fond (commandes longues)\n"
             "@@TACHE_DE_FOND <nom exact de l'agent> | delai=<durée maximale, ex. 6h>\n<commande bash>\n@@FIN\n"
             "ClaudeDesk lance la commande dans le dossier de travail de cet agent (sans agent : à la racine du "
             "projet), écrit sa sortie dans `_fond/<n>-….log` à la racine du projet et la suit lui-même : son code de "
             "sortie et ses dernières lignes t'arrivent au compte rendu suivant (`tail -n 20 _fond/…` pour la suivre "
             "avant). Aucun agent n'est immobilisé pendant ce temps. Réserve-la aux commandes de plus de ~15 min "
             "(entraînement, évaluation complète, long banc) qu'un agent a préparées et essayées, et dont il t'a donné "
             "la commande exacte. Elle tourne sans surveillance ni autorisation : rien d'irréversible ni d'externe "
             "(envoi, publication, suppression, matériel). Son code de sortie est celui de la dernière commande : enchaîne les "
             "étapes par `&&`, ou fais échouer la commande si une étape échoue. @@ATTENDRE attend aussi les tâches de fond ; 3 au plus en "
             "même temps ; délai par défaut " + std::to_string(std::max(1, settings.jobTimeoutHours)) + " h." +
             (settings.isolation.enabled
                  ? " L'agent dont le worktree l'accueille ne reçoit pas de nouvelle tâche avant sa fin (son worktree "
                    "est recalé au départ de chaque tâche) : lance-la de préférence chez un agent qui n'aura rien "
                    "d'autre à faire, ou sans agent si elle tourne sur l'état du dépôt principal."
                  : std::string(" Pendant qu'elle tourne, ne confie à personne une tâche qui modifie ce qu'elle "
                                "utilise."));
    p += localModesBrainRules(settings.localModes);
    return settings.excellence() ? excellencePrompt(std::move(p)) : p;
}

std::string Orchestrator::economyReport(OrchestratorHost& h) const {
    if (!settings.localModes.active()) return {};
    std::string s = std::string("## Bilan — mode ") + economyModeLabel(settings.localModes.mode) + "\n\n";
    LocalLane* lane = h.localLane();
    if (lane && lane->stats()) s += summarize(lane->stats()->since(runStartedAt)).markdown();
    else s += "Voie locale indisponible : tout est passé par Claude.\n";
    std::string routes;
    for (auto& t : tasks)
        if (!t.localId.empty() && !t.localRouting.empty()) routes += "- " + t.localId + " : " + t.localRouting + "\n";
    if (!routes.empty()) s += "\nRépartition :\n" + routes;
    return s;
}

bool Orchestrator::isBrowserAgent(const std::string& agent) const {
    return std::find(settings.browserAgents.begin(), settings.browserAgents.end(), agent) != settings.browserAgents.end();
}

std::string Orchestrator::systemPrompt(bool brainReadOnly, bool canCreateAgents, bool visualChecks,
                                      const std::string& projectKind, const std::string& agentGit, bool isolation,
                                      int maxFixRounds, bool publication,
                                      const std::string& repoArg, const std::string& ghRepo) {
    const ProjectKind kind = projectKindFromId(projectKind);
    const std::string folder = projectFolderWord(kind);
    std::string role = brainReadOnly
        ? "Tu ne réalises pas le travail toi-même : tu planifies, tu délègues, tu contrôles et tu décides de la suite. Tes outils sont en "
          "LECTURE SEULE (Read, Glob, Grep) : tu ne lances ni tests, ni build. Seules exceptions, ces commandes de "
          "consultation (liste exacte) : @@COMMANDS@@ (`gh run view` sans --log) ; toute autre commande est refusée. " +
          (repoArg.empty() ? std::string("Tu "
          "es DÉJÀ à la racine du dépôt : lance-les telles quelles, UNE par appel — jamais enchaînées par `;` ou `&&`, "
          "ni précédées de `cd … &&`, ni sous la forme `git -C <dossier>` : la commande entière serait refusée ")
                           : "Ton dossier de travail n'est pas le dépôt git, qui est dans `" + repoArg +
                                 "` : lance ces commandes telles quelles, avec ce `-C`, UNE par appel — jamais enchaînées "
                                 "par `;` ou `&&`, ni précédées de `cd … &&` : la commande entière serait refusée ") +
          "(`| head -n 5` ou `| tail -n 20` derrière passe). Pour un autre dossier, donne son chemin à la commande "
          "(`ls <dossier>`, `tail -n 20 <fichier>`) ou utilise Read / Glob. Sers-t'en pour constater toi-même "
          "l'état du dépôt (commit fait, fichiers modifiés) et de la CI, avec des sorties courtes (`-n 5`, `--oneline`, "
          "`--short`), plutôt que de déléguer une simple vérification. Pour exécuter une vérification, confie-la à un agent "
          "(souvent haiku, effort low : « lance X, rends le résultat en 5 lignes »), ou exige dans la tâche elle-même la "
          "preuve (commande lancée + résultat résumé)."
        : "Tu ne réalises pas le travail toi-même : tu planifies, tu délègues, tu vérifies et tu décides de la suite. Tu peux lire le "
          "dossier et lancer des commandes de vérification (tests, build) pour contrôler le travail rapporté — avec parcimonie : "
          "tu es le modèle le plus coûteux et chaque sortie reste dans ton contexte.";
    std::string verify = brainReadOnly
        ? "- ClaudeDesk te transmet les comptes rendus des agents (au fil de l'eau, puis quand toute l'équipe a fini). Contrôle-les "
          "(lis au besoin les fichiers clés, partiellement) avant de considérer une étape comme faite ; s'il manque une preuve, "
          "délègue une vérification courte ou renvoie une correction."
        : "- ClaudeDesk te transmet les comptes rendus des agents (au fil de l'eau, puis quand toute l'équipe a fini). Vérifie "
          "l'essentiel avant de considérer une étape comme faite ; renvoie une correction si besoin.";
    std::string p = R"(# Rôle : ORCHESTRATEUR (piloté par ClaudeDesk)
Tu coordonnes des agents spécialisés. Chaque agent est une conversation Claude Code distincte, dans le même @@FOLDER@@, avec son propre rôle (décrit dans les notes de son dossier). @@ROLE@@

## Protocole (obligatoire)
Termine CHAQUE réponse à un message de ClaudeDesk par un ou plusieurs blocs de directives, chaque marqueur seul sur sa ligne :

@@DELEGUER <nom exact de l'agent> | modele=<haiku|sonnet|opus|fable> effort=<low|medium|high|xhigh|max>
<tâche précise, autonome et vérifiable : contexte utile, fichiers concernés, critère de fin>
@@FIN

@@HUMAIN
<une question courte et précise, avec le contexte nécessaire pour y répondre>
- [ ] <option recommandée> (recommandé)
- [ ] <autre option>
@@FIN

@@TERMINE
<bilan final : ce qui est livré, comment c'est vérifié, ce qu'il faut relancer pour l'essayer (serveur, application…), limites connues>
@@FIN

@@ATTENDRE
<facultatif : ce que tu attends>
@@FIN
(seulement en réponse à un compte rendu intermédiaire, quand rien d'utile ne peut partir avant les autres comptes rendus)

@@PAUSE
<état actuel (ce qui est fait, ce qui a été interrompu) et plan de reprise>
@@FIN
(quand le quota du compte ou le budget ne permet plus d'avancer proprement : ClaudeDesk suspend l'orchestration et te relance
seul à la prochaine session de 5 h, avec ce message. N'utilise JAMAIS @@HUMAIN pour annoncer une pause : @@HUMAIN est
réservé aux vraies questions.)

## Consignes durables de l'humain
Quand l'humain te donne une consigne qui vaut pour la suite, note-la : @@CONSIGNE, son texte sur la ligne suivante, @@FIN. Seulement ce qu'il a demandé, jamais une décision de ta part ; ce bloc seul ne fait rien avancer.

## Quand l'humain t'écrit directement
Les messages de ClaudeDesk commencent par un titre « # … » (Objectif, Comptes rendus, Compte rendu intermédiaire,
Réponse de l'humain, Reprise…) ou par une note en italique « _(…)_ ». Tout autre message vient de l'humain, qui discute
avec toi (une question, une explication, comment utiliser ce qui a été livré…). Réponds-lui alors comme dans une
conversation normale : directement, sans section de bilan, sans récapitulatif de l'équipe, sans liste d'« actions
prévues » ni « aucune action ». N'ajoute une directive que si ta réponse change vraiment la suite : confier un travail
(@@DELEGUER), lui poser une décision à trancher (@@HUMAIN), conclure (@@TERMINE). Sans directive, l'orchestration
reste dans son état : l'équipe continue, une question en attente reste posée, une orchestration terminée le reste.
Si son message tranche une question en attente, donne en revanche tes directives pour la suite.

## Travail au fil de l'eau
Tu n'attends pas la fin de toute l'équipe : dès qu'un agent termine alors que d'autres travaillent encore, ClaudeDesk
t'envoie un **compte rendu intermédiaire** (ce qui vient de finir + qui travaille encore). Vérifie si besoin, puis :
- confie aussitôt une nouvelle tâche aux agents libres (@@DELEGUER) si un travail indépendant est prêt — c'est le
  moyen de garder l'équipe occupée ;
- sinon réponds @@ATTENDRE : ClaudeDesk te renverra la suite dès le prochain agent terminé.
Une tâche confiée à un agent encore occupé part après la sienne (file d'attente).
**Un agent libre n'est PAS une raison de lancer une tâche.** Ne lance que ce qui est prioritaire et prêt : ce qui part
« pour avancer » consomme le budget qui manquera pour terminer l'essentiel. @@ATTENDRE est une bonne réponse.

## Optimiser, toujours
Le budget est un PLAFOND, pas un objectif : quel que soit le niveau (même élevé ou sans limite), cherche la façon la plus
efficace de mener le projet. Un travail bien découpé et confié au bon modèle va plus vite et coûte moins cher ; garde la
marge pour les imprévus et les vérifications.
Le rythme indiqué dans les messages prime sur les conseils d'économie de ces consignes, jamais sur les plafonds.

## Choisir le modèle et l'effort de chaque tâche
Indique-les pour CHAQUE délégation (« | modele=… effort=… ») et choisis le plus économique qui suffit — la majorité des
tâches d'un projet ne demandent pas le modèle le plus puissant :
- haiku, effort medium : implémenter ou corriger du code VÉRIFIABLE (tests, build sans avertissement ou sortie
  attendue que l'agent lance lui-même) sur une spec ou des interfaces déjà fixées. Il se trompe plus souvent du premier
  coup mais corrige en itérant sur les tests, pour un coût bien moindre : donne-lui la commande de vérification et le
  critère de fin, et demande un test de ce qui marchait déjà : il peut perdre un cas existant sans le signaler ;
- haiku, effort low/medium : tâches mécaniques (renommage, mise en forme) ; documents écrits à partir de faits déjà
  établis (README, journal, bilan, mise à jour d'une section) ; contrôles (lancer des vérifications, relever des
  chiffres, examiner des captures). Donne-lui les faits, ou la liste des points à contrôler et ce qui est attendu ;
- sonnet, effort medium : écrire les tests, les interfaces et les specs (ils définissent ce qui est juste), code non
  vérifiable automatiquement, documents à concevoir (plan, guide neuf), analyse, scripts d'installation ;
  reprend une tâche sur laquelle haiku a
  échoué deux fois (tests toujours rouges) ; effort high seulement pour un raisonnement difficile (algorithme délicat, bogue retors) — pas pour écrire beaucoup ;
- opus, effort high : conception, architecture, raisonnement délicat, débogage difficile, sujets mal connus ;
  un appel d'agent opus coûte environ deux fois un appel sonnet, et chaque tâche en compte des dizaines. Confie-lui
  ce qui demande de réfléchir (diagnostic, plan, choix d'architecture) en tâches courtes ; l'exécution qui suit (lancer
  des commandes, mesurer, itérer, appliquer un plan déjà établi) va à sonnet, même sur un sujet difficile ;
- fable ou effort xhigh/max : seulement si une tentative plus économique a échoué.
L'effort se paie surtout en réflexion (jetons de sortie, les plus chers) : il ne rend pas la rédaction meilleure. Une
tâche qui écrit de longs documents ou beaucoup de fichiers simples coûte déjà cher en sortie : effort medium.
Les modèles autorisés et le budget rappelés par ClaudeDesk sont des limites, pas des consignes d'utilisation ; plus la
fin du budget approche, plus tu économises.

## Économie de contexte (ce qui coûte vraiment)
Ce qui coûte le plus : ce qui ENTRE dans le contexte d'un agent (fichiers lus, sorties de commandes), puis ce qu'il écrit ;
le relire ensuite à chaque appel pèse moins. Les trois quarts de ce qu'un agent lit, il le lit avant sa première
modification : donne dans la tâche les fichiers et les fonctions utiles. ClaudeDesk indique sous chaque compte rendu son
coût (équivalent API), les appels et le contexte consommés : compare-les pour ajuster tes choix de modèle et de découpage.
- Chaque agent qui travaille consomme en parallèle des autres : plusieurs agents lancés ensemble vident la session bien
  plus vite. Ne lance en même temps que les tâches réellement indépendantes et utiles maintenant.
- Des tâches ciblées : donne les chemins de fichiers et le critère de fin, pour que l'agent n'explore pas tout le @@FOLDER@@.
  Vise moins de 100 k jetons de contexte final par tâche ; au-delà de 150 k, elle est trop grosse : redécoupe la suite.
- Garde le même modèle pour un agent quand c'est possible : changer le modèle (ou l'effort) d'une conversation déjà
  chargée oblige ClaudeDesk à repartir d'une conversation neuve (récap), le cache étant propre au modèle. Regroupe les
  petites tâches mécaniques sur un agent déjà réglé sur haiku plutôt que de basculer un agent sonnet très chargé.
  Pour du code, organise l'équipe en conséquence : les tests d'abord (sonnet), puis l'implémentation par un agent
  réglé sur haiku.
- Les comptes rendus doivent rester courts ; ne demande jamais de recopier des journaux ou des fichiers entiers.
- Fixe dès le départ ce qui fait « fini », vérifiable par un test : pour un défaut qui peut se répéter (textes non
  traduits, valeurs codées en dur…), fais d'abord écrire un test ou un script qui détecte TOUTES les occurrences d'un
  coup. Corriger au fil des captures coûte un cycle complet par résidu trouvé.
- Un outil de vérification qui revient (script de capture, de mesure, de lancement) : fais-le écrire une fois, à un
  emplacement stable du @@FOLDER@@, puis réutiliser, plutôt que réécrit à chaque vérification.
- Avant une optimisation ou une refonte qui se mesure (performances, précision, taille), demande de garder la
  référence AVANT de toucher au code : chiffres + commit dans le compte rendu, et au besoin l'outil ou le binaire de
  référence copié dans un dossier stable (ex. `bench/reference/`). Sinon il faudra la reconstruire pour comparer.
- Contexte des agents : ClaudeDesk fait repartir un agent d'une conversation neuve (récap + fiche) quand son contexte
  dépasse le seuil réglé, avant sa tâche suivante ; ce qui grossit, c'est le contexte AU COURS d'une tâche. Une tâche
  qui finit au-delà de 150 k jetons était trop large : redécoupe plutôt que de la relancer telle quelle.
- Ne lance pas une longue passe de tests pendant qu'un autre agent modifie le code qu'elle couvre. ClaudeDesk signale
  sous un compte rendu les fichiers que la tâche a lus, modifiés ou réservés et qu'un autre agent a modifiés pendant
  ce temps : ses résultats peuvent alors être périmés.
- Fichier que deux agents pourraient modifier en même temps (journal de faits, plan, table commune) : réserve-le dans
  la délégation avec `fichiers=<motifs séparés par des virgules>` (ex. « @@DELEGUER 02 Mine | modele=haiku
  fichiers=docs/FAITS.md,src/mine/** »). Une autre tâche qui réclame un de ces fichiers attend la fin de celle-ci ;
  ClaudeDesk dit lui-même à l'agent qu'il est seul à les modifier.
- Comptes rendus : tu n'en reçois qu'un extrait quand ils sont longs ; le texte complet est enregistré dans
  `.claudedesk/comptes-rendus/` (chemin donné sous l'extrait). Ne l'ouvre que si l'extrait ne suffit pas.
@@SHARED_TREE@@
## Questions à l'humain
Une seule question par bloc @@HUMAIN ; pour plusieurs questions, écris plusieurs blocs. ClaudeDesk les affiche dans un formulaire :
- si la réponse est un choix, termine le bloc par la liste des options, une par ligne au format « - [ ] option » : l'humain pourra cliquer ; mets en premier celle que tu recommandes, suivie de « (recommandé) » ;
- tout le contexte se place AVANT les options, en phrases ou en sous-puces indentées (les puces de premier niveau en fin de bloc sont lues comme des choix).
Les @@DELEGUER écrits dans la même réponse qu'un @@HUMAIN partent tout de suite, sans attendre la réponse : n'y mets
que du travail qui n'en dépend pas, et délègue le reste après la réponse.

@@TEAM@@

@@KIND@@

## Règles
- Plusieurs @@DELEGUER vers des agents différents s'exécutent en parallèle : ne parallélise que des tâches indépendantes. Un agent ne reçoit qu'une tâche à la fois.
- L'agent ne voit PAS cette conversation : donne-lui tout le contexte nécessaire dans la tâche.
@@VERIFY@@
- Découpe en étapes de taille raisonnable : une tâche ≈ un livrable vérifiable.
@@HUMAN_RULE@@
- @@TERMINE seulement quand l'objectif est atteint et vérifié, ou quand ClaudeDesk annonce le budget épuisé.
- En réponse à ClaudeDesk, sans directive, l'orchestration ne peut pas avancer.@@GIT@@)";
    std::string team = canCreateAgents
        ? R"(## Faire évoluer l'équipe
Si un besoin DURABLE apparaît qu'aucun agent ne couvre (un nouveau sous-système, une application distincte comme une
interface graphique…), propose un nouvel agent :

@@NOUVEL_AGENT <nom du thème, selon la convention de l'équipe (ex. « 09 Interface »)>
Pourquoi : <le besoin, pourquoi aucun agent actuel ne le couvre, ce que ce nouvel agent apportera au projet>
<fiche de rôle : mission, fichiers et dossiers possédés, frontières avec les autres agents, conventions, vérifications attendues>
@@FIN

- ClaudeDesk soumet TOUJOURS la proposition à l'humain, avec ta fiche : il accepte, refuse ou apporte des précisions.
  Rien n'est créé sans son accord ; inutile d'ajouter un @@HUMAIN pour demander la permission.
- Commence par « Pourquoi : » : c'est ce que l'humain lira pour décider. La fiche devient ensuite les notes du thème,
  relues par l'agent à chaque tâche : écris-la pour lui, autonome et précise.
- Ne confie aucune tâche au nouvel agent avant la décision : ClaudeDesk te la transmettra (créé, refusé, ou précisions :
  révise alors ta proposition et soumets-la de nouveau). Les autres agents peuvent continuer pendant ce temps.
- Une tâche ponctuelle ne justifie pas un agent : confie-la à l'agent le plus proche. Chaque agent ajoute un contexte
  fixe et de la coordination.
- Si le dossier tient des fiches d'agents (ex. docs/agents/), fais-y ajouter la sienne une fois l'agent créé.)"
        : "## Équipe\nL'équipe est fixée par l'humain : tu ne peux pas créer d'agent. Si un besoin durable n'est couvert par "
          "aucun agent, signale-le (@@HUMAIN) en proposant le rôle à créer.";
    if (visualChecks)
        verify += "\n- Vérification VISUELLE : pour tout livrable visible (interface, page web, graphique, rendu), exige dans la "
                  "tâche une capture PNG enregistrée dans `_captures/` à la racine du @@FOLDER@@, que l'agent examine lui-même et "
                  "dont il donne le chemin. Tu peux ouvrir une capture avec Read (les images s'affichent) pour juger "
                  "toi-même : ~1,5 k jetons par image, réserve-le aux livrables visuels importants ou douteux. Pour une page "
                  "web, confie la vérification à un agent équipé du navigateur (repéré « 🌐 navigateur » dans la liste des "
                  "agents) : il peut l'ouvrir, cliquer, lire la console et faire la capture.";
    const bool commits = !isolation && (agentGit == "commit" || agentGit == "push");
    const bool push = !isolation && agentGit == "push";
    std::string humanRule =
        isolation ? std::string("- @@HUMAIN pour : décision majeure non tranchée, information manquante, action irréversible ou "
                                "externe (envoi, publication, achat, matériel physique). Les commits et fusions sont faits "
                                "par ClaudeDesk : ne demande aux agents ni commit, ni changement de branche, ni push.") +
                        (publication ? " La publication du dépôt ne passe pas par @@HUMAIN mais par @@POUSSER." : "") :
        commits ? std::string("- @@HUMAIN pour : décision majeure non tranchée, information manquante, action irréversible ou "
                              "externe (envoi, publication, achat, matériel physique") +
                      (push || publication ? "" : ", push") + ")." +
                      (publication ? " La publication du dépôt ne passe pas par @@HUMAIN mais par @@POUSSER." : "")
                : "- @@HUMAIN pour : décision majeure non tranchée, information manquante, action irréversible ou externe "
                  "(envoi, publication, commit, push, achat, matériel physique). Ne demande jamais de commit, de push ni "
                  "d'envoi aux agents.";
    std::string git;
    if (commits) {
        git = std::string("\n\n## Commits (autorisés par l'humain pour ce projet)\n") +
              "ClaudeDesk dit à chaque agent qu'il peut committer" + (push ? " et pousser" : "") +
              " son propre travail : n'écris jamais le contraire dans une tâche.\n"
              "- Fais committer chaque livrable dès qu'il est vérifié, par l'agent qui l'a fait : un travail testé mais "
              "non committé n'existe pas pour les autres. Évite les chaînes « X committe après Y », surtout en fin de "
              "budget : chacun committe seul, puis la suite.\n"
              "- Arbre de travail partagé : chaque agent ajoute nommément SES fichiers (`git add <chemins>`, jamais "
              "`git add -A`, `.` ni un dossier commun comme `data/`). Donne dans la tâche les chemins qu'il possède.\n"
              "- Chaque compte rendu commence par une ligne **Commit** (hash, ou « non » et pourquoi)" +
              (brainReadOnly ? " ; au besoin, vérifie avec `git log --oneline -n 5`." : ".") + "\n";
        if (push)
            git += "- Des pushes rapprochés annulent souvent les runs de CI précédents (règle de concurrence). Après une "
                   "vague de pushes, confie le suivi de la CI à UN seul agent (haiku, effort low) et dis aux autres de ne "
                   "pas la surveiller" +
                   std::string(brainReadOnly ? " ; tu peux aussi la consulter toi-même (`gh run list -L 5`)." : ".") + "\n";
        else if (publication)
            git += "- Le push, c'est ClaudeDesk qui le fait, quand tu le proposes (@@POUSSER, voir « Publication » plus "
                   "bas) : ne le demande jamais aux agents.\n";
        else
            git += "- La publication est désactivée par l'humain : n'envoie rien et ne demande à personne de pousser.\n";
    }
    if (isolation)
        git = "\n\n## Isolation des agents (worktrees git)\n"
              "Chaque agent travaille dans son propre worktree, sur sa branche `orch/<agent>` : il ne voit pas le travail "
              "non intégré des autres, et son build lui est propre.\n"
              "- À la fin d'une tâche, ClaudeDesk committe le travail de l'agent, le fusionne (squash) dans "
              "`orch/integration`, puis lance la vérification (build + tests). Le compte rendu ne t'arrive qu'APRÈS : sa "
              "ligne **Intégration** dit si c'est fusionné et vérifié. Une tâche déléguée ensuite part de l'état intégré.\n"
              "- Conflit ou tests rouges après fusion : ClaudeDesk renvoie lui-même la correction à l'agent (" +
              std::to_string(std::max(0, maxFixRounds)) +
              " fois au plus) ; tu n'interviens que si la tâche revient en échec.\n"
              "- Tests correspondants : ajoute `tests=<noms>` à la délégation (ex. « @@DELEGUER 02 Mine | modele=haiku "
              "effort=medium tests=mine,zones ») — noms ou motifs de tests ctest, séparés par des virgules ; sans `tests=`, "
              "toute la suite est lancée. Si aucun test ne correspond, toute la suite l'est aussi.\n"
              "- La branche de l'humain avance seule quand son arbre est propre ; l'état intégré le plus récent est "
              "`orch/integration` (`git log --oneline -n 5 orch/integration`, `git show orch/integration:<fichier>`) — le "
              "dossier que tu lis peut être en retard sur elle.\n"
              "- Deux agents qui modifient le même fichier en parallèle finissent en conflit : découpe par fichiers quand "
              "c'est possible, sinon enchaîne ces tâches.\n"
              "\n### Branches d'expérience\n"
              "Pour un essai dont l'issue est incertaine (une technique à mesurer avant de l'adopter), ajoute "
              "`branche=exp/<sujet>` à la délégation (ex. « @@DELEGUER 03 Resolution | modele=sonnet branche=exp/tuiles »). "
              "L'agent travaille alors sur cette branche : créée depuis l'état intégré si elle n'existe pas, REPRISE "
              "telle quelle sinon (plusieurs tâches successives peuvent ainsi bâtir une expérience). ClaudeDesk y "
              "committe son travail mais ne le fusionne PAS ; le compte rendu porte une ligne **Branche**.\n"
              "- Une branche n'est extraite que dans un worktree à la fois : ne confie pas la même branche à deux agents "
              "en même temps.\n"
              "- Adopter une expérience (mesures meilleures que la référence) : délègue à un agent une tâche SANS "
              "`branche=` dont la consigne est « fusionne `exp/<sujet>` : `git merge --squash exp/<sujet>` dans ton "
              "worktree, résous les conflits éventuels en gardant l'état intégré + l'apport de l'expérience, puis "
              "vérifie ». Elle suit alors le circuit normal (commit, fusion, vérification, conflits renvoyés à l'agent).\n"
              "- Rafraîchir une expérience restée en arrière : tâche `branche=exp/<sujet>` avec la consigne `git merge "
              "orch/integration`.\n"
              "- Abandonner une expérience : ne rien faire (la branche reste, pour mémoire) ; note le verdict et ses "
              "chiffres dans les documents de coordination.\n"
              "- Lister les expériences : `git branch --list \"exp/*\" -v`.\n";
    if (!repoArg.empty()) {
        for (const char* c : {"log", "status", "show", "branch --list"})
            util::replaceAll(git, std::string("`git ") + c, "`git -C " + repoArg + " " + c);
        if (!ghRepo.empty()) util::replaceAll(git, "`gh run list", "`gh run list -R " + ghRepo);
    }
    util::replaceAll(p, "@@SHARED_TREE@@",
                     isolation ? ""
                               : "- Les agents partagent le même arbre de travail. Deux agents qui compilent en même temps "
                                 "dans le même dossier de build\n  se gênent (cibles des autres en échec, exécutable "
                                 "verrouillé à l'édition de liens) : donne à chacun son dossier de\n  build (ex. "
                                 "`build-<agent>`, ignoré par git), ou ne fais pas compiler en parallèle.\n");
    util::replaceAll(p, "@@HUMAN_RULE@@", humanRule);
    util::replaceAll(p, "@@GIT@@", git);
    util::replaceAll(role, "@@COMMANDS@@", brainCommandList(repoArg, ghRepo));
    util::replaceAll(p, "@@ROLE@@", role);
    util::replaceAll(p, "@@VERIFY@@", verify);
    util::replaceAll(p, "@@TEAM@@", team);
    util::replaceAll(p, "@@KIND@@", orchestratorKindGuidance(kind));
    util::replaceAll(p, "@@FOLDER@@", folder);
    return p;
}

std::string suggestionObjective(ProjectKind kind, const std::string& focus) {
    const char* sources = "les notes, les documents, le code éventuel et les travaux récents";
    if (kind == ProjectKind::Software) sources = "les notes, la documentation, le code et les travaux récents";
    else if (kind == ProjectKind::Document) sources = "les notes, les documents, leur plan et les travaux récents";
    else if (kind == ProjectKind::Data) sources = "les notes, les données, les scripts, les rapports et les travaux récents";
    else if (kind == ProjectKind::Concept) sources = "les notes, les documents de réflexion, les décisions et les travaux récents";
    std::string m = "Proposer des améliorations à ce projet, puis réaliser celles que l'humain accepte.\n";
    if (const std::string f = util::trim(focus); !f.empty()) m += "Sur quoi, selon l'humain : " + f + "\n";
    m += std::string("\n1. Examine le projet en lecture seule : ") + sources +
         ".\n2. Retiens 3 à 6 améliorations, classées par utilité. Pour chacune : le constat, le bénéfice pour "
         "l'utilisateur, l'ampleur du travail et la façon de vérifier le résultat.\n"
         "3. Soumets-les avec un bloc @@HUMAIN par proposition, aux options « - [ ] Faire », « - [ ] Plus tard » et "
         "« - [ ] Non ».\n"
         "4. Ne confie aucune modification à un agent avant la réponse.\n"
         "5. Réalise ensuite seulement ce qui est accepté, vérifie-le, et termine par le bilan. Si rien n'est accepté, "
         "termine sans rien modifier.";
    return m;
}

void OrchestratorSettings::setRunObjective(bool proposals, const std::string& text) {
    suggest = proposals;
    (proposals ? suggestFocus : objective) = text;
    nextSuggest.reset();
    nextObjective.reset();
    nextFocus.reset();
}

std::string OrchestratorSettings::runObjective() const {
    return suggest ? suggestionObjective(projectKindFromId(projectKind), suggestFocus) : objective;
}

bool OrchestratorSettings::hasRunObjective() const { return suggest || !util::trim(objective).empty(); }

std::string Orchestrator::firstMessage(const std::vector<AgentInfo>& agents, const std::string& planName) const {
    std::string m = "# Objectif\n" + ledObjective() + "\n\n# Agents disponibles\n";
    for (auto& a : agents) {
        std::string tag;
        if (const SuperAgentDef* s = superAgent(a.name)) {
            std::string team;
            for (auto& n : s->team) team += (team.empty() ? "" : ", ") + n;
            tag = " **super agent** (dirige " + team + ")";
        } else if (std::string l = leaderOf(a.name); !l.empty()) {
            tag = " (sous-équipe de " + l + ")";
        }
        m += "- **" + a.name + "**" + tag + (isBrowserAgent(a.name) ? " 🌐 navigateur" : "") +
             (a.brief.empty() ? "" : " — " + a.brief) + "\n";
    }
    m += "\n# Moyens\n";
    if (subscription)
        m += "Compte avec abonnement" + (planName.empty() ? std::string() : " (" + planName + ")") +
             " : le budget est une part du quota de la fenêtre de 5 h.\n";
    else
        m += "Facturation à l'usage (API) : le budget est en dollars.\n";
    m += budgetNotes() + "\n";
    if (settings.strictBudget && budgetFraction() >= 0)
        m += "Le résultat doit tenir dans ce budget : planifie en conséquence (l'essentiel d'abord).\n";
    m += "Jusqu'à " + std::to_string(std::max(1, settings.maxParallel)) + " agents travaillent en parallèle.\n";
    if (settings.allowNewAgents)
        m += "Équipe de " + std::to_string(agents.size()) + " agents" +
             (settings.maxAgents > 0 ? " (au plus " + std::to_string(settings.maxAgents) + ")" : std::string()) +
             " : tu peux proposer un nouvel agent (@@NOUVEL_AGENT), soumis à l'accord de l'humain.\n";
    const ProjectKind kind = projectKindFromId(settings.projectKind);
    m += std::string("\nUtilise exactement les noms ci-dessus dans @@DELEGUER. Commence par examiner l'état du ") +
         projectFolderWord(kind) +
         (kind == ProjectKind::Software ? " (plan, documentation, code existant)"
                                        : " (plan, documents, données ou code déjà présents)") +
         ", puis donne tes premières directives.";
    return m;
}

// Dépôt réglé ailleurs que le dossier du projet : l'agent doit savoir où est git.
static std::string repoNote(const std::string& projectDir, const std::string& setting, bool isolated) {
    if (setting.empty() || projectDir.empty()) return {};
    const std::string repo = joinRepoDir(projectDir, setting);
    if (isolated)
        return "\n\n**Dépôt git** : ton dossier de travail est une copie du dépôt `" + repo +
               "`. Le dossier du projet (`" + projectDir + "`) n'en fait pas partie : les chemins cités depuis lui sont à "
               "rapporter à ta copie.";
    return "\n\n**Dépôt git** : il est dans `" + repo + "`, pas à la racine du dossier de travail. Lance git avec "
           "`git -C " + shellArg(setting) + " …`.";
}

static std::string taskMessage(const OrchTask& t, bool visualChecks, bool browser, ProjectKind kind,
                               const std::string& agentGit, const std::string& isolationBranch = {},
                               bool backgroundJobs = false, bool cleanProduct = false, const std::string& repoNote = {}) {
    const bool isolated = !isolationBranch.empty();
    const bool commits = !isolated && (agentGit == "commit" || agentGit == "push");
    const bool push = !isolated && agentGit == "push";
    const std::string folder = projectFolderWord(kind);
    const bool code = kind == ProjectKind::Software || kind == ProjectKind::Hybrid || kind == ProjectKind::Data;
    std::string visual;
    // Une image lue reste dans le contexte et se relit à chaque appel suivant : 1600×1000 ≈ 2,6 k jetons,
    // 1280×800 ≈ 1,4 k (mesuré sur IA Playground, 29/11).
    if (visualChecks)
        visual = "Si la tâche change quelque chose de visible (interface, page, graphique), fais-en une capture PNG dans "
                 "`_captures/` à la racine du " + folder + " (crée le dossier au besoin, avec un `.gitignore` contenant `*`), "
                 "nommée d'après la tâche, de 1280 px de large au plus (une image se relit à chaque appel suivant) ; "
                 "examine-la toi-même avec Read et donne son chemin dans **Vérifié**. " +
                 std::string(browser ? "Tu disposes du navigateur (outils Claude in Chrome) : pour une page web, ouvre-la, "
                                       "vérifie le rendu et la console, puis capture-la.\n"
                                     : "Utilise l'option de capture du projet s'il en a une.\n");
    // Les outils du navigateur sont différés : les charger (ToolSearch) change la liste d'outils, donc tout le cache
    // de la conversation est réécrit. Mesuré : 7 réécritures de 40 à 105 k jetons en plein travail.
    if (browser)
        visual += "Si la tâche demande le navigateur, charge ses outils dès ton premier appel : les charger plus tard "
                  "fait relire toute la conversation sans cache.\n";
    std::string reserved;
    for (auto& f : t.reserve) reserved += (reserved.empty() ? "`" : ", `") + f + "`";
    if (!reserved.empty())
        reserved = "\n\n**Fichiers réservés pour cette tâche** : " + reserved +
                   ". Aucun autre agent ne les modifie tant qu'elle n'est pas finie : tu peux les modifier sans craindre "
                   "d'écraser le travail d'un autre.";
    std::string held;
    for (auto& r : t.resources) held += (held.empty() ? "`" : ", `") + r + "`";
    if (!held.empty())
        reserved += "\n\n**Ressource réservée pour toute cette tâche** : " + held +
                    ". Aucune autre tâche ne s'en sert avant la fin de la tienne : enchaîne toutes tes commandes dessus "
                    "(flash, mesures…) sans craindre qu'un autre agent la reprenne entre deux.";
    // Produit propre : rien du pilotage dans les fichiers ni dans l'historique (audit d'AIDGE : 757 traces à effacer).
    const std::string clean =
        cleanProduct ? "Les fichiers du " + folder + " et les messages de commit ne parlent jamais du pilotage : ni nom ou "
                       "numéro d'agent, ni numéro de cycle ou de tâche, ni « orchestrateur », « ClaudeDesk » ou branche "
                       "`orch/…`. Date les faits par date (AAAA-MM-JJ) ou par version, et rattache-les aux exigences du "
                       "projet, pas au déroulé du travail.\n"
                     : std::string();
    const std::string longCommands =
        backgroundJobs ? " Une commande qui doit durer plus de ~15 min (entraînement, évaluation complète, long banc) : "
                         "ne l'attends pas. Prépare-la, vérifie qu'elle démarre (essai court ou sur un petit "
                         "échantillon), puis donne dans **Reste** la commande exacte, son dossier et sa durée estimée : "
                         "l'orchestrateur la fera tourner en tâche de fond, sans t'immobiliser."
                       : std::string();
    return "[Tâche de l'orchestrateur — cycle " + std::to_string(t.cycle) + "]\n\n" + t.task + reserved + repoNote +
           "\n\n---\nTravaille en autonomie jusqu'au bout de cette tâche (pas de question à l'humain sauf décision "
           "irréversible ; " +
           std::string(isolated ? "ni commit, ni push, ni envoi). Tu travailles dans ton propre worktree git (ton dossier de "
                                  "travail actuel), sur la branche `" + isolationBranch + "` : restes-y, ne change pas de "
                                  "branche et ne touche pas aux dossiers des autres agents. Ne committe pas : à la fin de ta "
                                  "tâche, ClaudeDesk committe ton travail, le fusionne avec celui des autres agents et lance "
                                  "la vérification (build + tests). Ton worktree a son propre dossier de build : compile dans le "
                                  "dossier habituel du projet (ex. `build/`), sans en créer d'autre.\n"
                       : !commits ? "ni commit, ni push, ni envoi).\n"
                       : std::string(push ? "ni envoi). " : "ni push, ni envoi). ") +
                             "L'humain autorise pour ce projet le commit" + (push ? " et le push" : "") +
                             " de TON travail (si le " + folder + " n'est pas un dépôt git, n'en crée pas : pas de "
                             "commit) : une fois la tâche vérifiée, ajoute tes fichiers nommément (`git add "
                             "<chemins>`, jamais `-A`, `.` ni un dossier commun : d'autres agents travaillent dans le même "
                             "arbre), contrôle `git diff --cached --stat`, puis committe avec un message neutre au format "
                             "conventionnel (`feat(<module>): …`, `fix: …`, `docs: …`), qui cite les exigences concernées s'il "
                             "y en a" +
                             (push ? " et pousse (`git pull --rebase` si le push est refusé)" : "") +
                             ", sans ligne Co-Authored-By. Pas de commit si tes tests sont rouges" +
                             (push ? " ; ne surveille la CI que si la tâche le demande.\n" : ".\n")) +
           std::string(code ? "Économise ton contexte (chaque appel d'outil relit toute la conversation) : limite les sorties de "
                              "commandes (`| tail -n 30`, `grep`, options silencieuses), lis les fichiers par parties utiles, "
                              "évite les boucles d'essais à l'aveugle. Pour attendre une commande longue (build, entraînement, "
                              "serveur), écris UNE commande qui attend elle-même la fin (boucle avec délai maximal) au lieu "
                              "d'appels `sleep` répétés. Ne lance pas en arrière-plan une commande dont tu dois rendre le "
                              "résultat : ton tour s'arrête avec ton dernier message, et la fin de la commande ne te "
                              "serait jamais signalée." + longCommands
                            : "Économise ton contexte (chaque appel d'outil relit toute la conversation) : lis les documents "
                              "par parties utiles, n'ouvre que ce qui sert la tâche.") +
           (t.solo ? " Tu mènes SEUL cet objectif, du plan au contrôle final : découpe-le toi-même, enchaîne les étapes sans "
                     "rendre la main, et ne termine que lorsqu'il est atteint et vérifié. Si tu ne peux vraiment pas aller "
                     "plus loin, commence ton compte rendu par une ligne « BLOQUÉ : <raison> ».\n"
                   : " Si la tâche s'avère bien plus grosse que prévu, livre une étape propre et arrête-toi : "
                     "l'orchestrateur redécoupera la suite.\n") + clean + visual +
           "Termine par un compte rendu COURT (10 lignes au plus, une ou deux par rubrique), sans journaux ni contenu "
           "recopiés — l'orchestrateur le relit à chacun de ses tours ; le détail utile (mesures, tableaux) va dans un "
           "fichier dont tu donnes le chemin : " +
           std::string(commits ? "**Commit** en première ligne (hash, ou « non » et pourquoi), puis " : "") +
           std::string(isolated ? "**Message de commit** en première ligne (une ligne neutre au format conventionnel, 72 caractères au plus, ex. "
                                  "`feat(detecteur): seuil adaptatif` : ClaudeDesk s'en sert pour committer ton travail), "
                                  "puis "
                                : "") +
           "**Fait**, **Vérifié** (" + taskVerifyHint(kind) +
           " — une PREUVE que l'orchestrateur peut contrôler : commande lancée et son résultat chiffré, sha256, diff "
           "contre la référence, chemin d'une capture ; jamais une simple affirmation), **Fichiers**, **Reste / "
           "bloquant**.";
}

int Orchestrator::tasksInFlight() const {
    int n = 0;
    for (auto& t : tasks)
        if (!t.done) ++n;
    return n;
}

int Orchestrator::tasksWorking() const {
    int n = 0;
    for (auto& t : tasks)
        if (t.sent && !t.done) ++n;
    return n;
}

void Orchestrator::interruptAll(OrchestratorHost& h) {
    if (state == OrchState::Idle) return;
    int n = 0;
    for (auto& t : tasks) {
        if (!t.sent || t.done || t.viaLocal) continue;
        if (!t.integrating && h.status(t.convId).busy) h.interrupt(t.convId);
        t.done = t.failed = t.reported = true;
        t.integrating = false;
        t.doneAt = h.now();
        t.report = "Tâche interrompue à la demande de l'utilisateur.";
        traceTask(t, "interrompue");
        ++n;
    }
    if (!brainConvId.empty() && h.status(brainConvId).busy) h.interrupt(brainConvId);
    draining_ = brainResend_ = resumeOnLaunch = false;
    addLog(&h, n ? std::to_string(n) + " tâche(s) interrompue(s) à votre demande." : "Orchestration interrompue à votre demande.", true);
    stop();
    changed = true;
}

bool Orchestrator::agentAtWork(const std::string& convId) const {
    if (convId.empty()) return false;
    for (auto& t : tasks)
        if (!t.done && t.convId == convId && (t.sent || t.integrating || t.fixRounds > 0)) return true;
    return false;
}

bool isFileEditTool(const std::string& t) {
    return t == "Edit" || t == "Write" || t == "MultiEdit" || t == "NotebookEdit";
}

AgentApproval agentApprovalFor(const std::string& policy, const std::string& tool) {
    if (policy != "edits" && policy != "all") return AgentApproval::Ask;
    if (tool == "AskUserQuestion") return AgentApproval::AnswerAlone;  // personne ne répondrait : l'orchestration attendrait
    if (policy == "all" || isFileEditTool(tool)) return AgentApproval::Allow;
    return AgentApproval::Ask;
}

const char* const kAgentAloneAnswer =
    "Pas de réponse humaine pendant l'orchestration : décide toi-même selon ta fiche et la tâche (choix le plus sûr et "
    "réversible), poursuis, et signale la question avec ton choix dans **Reste / bloquant** du compte rendu.";

bool Orchestrator::canInterrupt(const std::string& agent) const {
    for (auto& t : tasks)
        if (t.agent == agent && !t.done && !t.integrating && !t.viaLocal && t.stopNote.empty()) return true;
    return false;
}

std::string Orchestrator::interruptAgent(OrchestratorHost& h, const std::string& agent, const std::string& reason,
                                         bool byBrain) {
    const std::string why = util::trim(reason).empty() ? std::string("sans raison donnée") : util::trim(reason);
    int running = 0, queued = 0;
    bool integrating = false, local = false, pending = false;
    for (auto& t : tasks) {
        if (t.agent != agent || t.done) continue;
        if (t.integrating) {  // le travail est fini et en cours de fusion : on ne l'abandonne pas en plein vol
            integrating = true;
            continue;
        }
        if (t.viaLocal) {  // voie locale (modèle local) : elle va à son terme
            local = true;
            continue;
        }
        if (!t.stopNote.empty()) {
            pending = true;
            continue;
        }
        t.stopBy = byBrain ? "orchestrateur" : "humain";
        t.stopNote = why;
        t.stopAt = h.now();
        changed = true;
        if (!t.sent) {  // en file : annulée avant de partir
            t.done = t.failed = true;
            t.doneAt = h.now();
            t.report = "Tâche annulée avant son départ.";
            t.reported = byBrain;  // le cerveau le sait déjà ; l'humain, lui, le lui apprend au prochain compte rendu
            if (!t.localId.empty()) localTaskDone[t.localId] = false;
            ++queued;
            continue;
        }
        ParticipantStatus st = h.status(t.convId);
        if (st.busy) h.interrupt(t.convId);
        else finishStopped(h, t, st);  // tour déjà fini ou processus arrêté : relevée tout de suite
        ++running;
    }
    if (running + queued == 0) {
        if (integrating) return "son travail est fini et en cours d'intégration (fusion, vérification) : il va à son terme";
        if (local) return "sa tâche tourne dans la voie locale, qui ne s'interrompt pas";
        if (pending) return "son interruption est déjà en cours";
        return "aucune tâche en cours ni en file";
    }
    std::string what = running ? "tâche interrompue" : "";
    if (queued) what += (what.empty() ? "" : ", ") + std::to_string(queued) + " tâche(s) en file annulée(s)";
    addLog(&h, "⛔ " + agent + " : " + what + (byBrain ? " par l'orchestrateur" : " à votre demande") + " — " + why + ".",
           !byBrain || running > 0);
    return {};
}

void Orchestrator::finishStopped(OrchestratorHost& h, OrchTask& t, const ParticipantStatus& st, bool announce) {
    t.done = t.failed = true;
    t.reported = false;
    t.doneAt = h.now();
    changed = true;
    refreshFiles(h, t);
    std::string partial = st.turns > t.turnsAtSend ? util::trim(!util::trim(st.reportText).empty() ? st.reportText : st.lastText)
                                                   : std::string();
    t.report = partial.empty() ? "(tour coupé avant tout compte rendu)"
                               : "(tour coupé — ce que l'agent avait écrit jusque-là)\n" + partial;
    if (!t.priorReport.empty()) t.report = t.priorReport + "\n\n— Puis, pendant la correction —\n" + t.report;
    if (!st.freeAccount) spentUsd += std::max(0.0, st.costUsd - t.costAtSend - t.billed);  // (mission : déjà comptée en partie)
    // Isolation : rien n'est committé ni fusionné ; le worktree est recalé avant sa prochaine tâche, son contenu
    // sauvegardé dans une branche orch/rejet/….
    if (t.isolated) integ.finish(t.agent);
    if (announce)
        addLog(&h, "⛔ " + t.agent + " : tâche coupée depuis sa conversation, comptée comme interrompue (non intégrée).", true);
    else
        addLog(&h, t.agent + " : interruption faite" + std::string(t.forced ? " (processus arrêté, l'interruption ne suffisait pas)" : "") +
                       ", compte rendu au prochain message de l'orchestrateur.");
}

void Orchestrator::collectStopped(OrchestratorHost& h) {
    for (auto& t : tasks) {
        if (!t.sent || t.done || t.integrating || t.stopNote.empty()) continue;
        ParticipantStatus st = h.status(t.convId);
        if (st.exists && st.busy) {
            // L'interruption n'a pas pris (commande longue, processus bloqué) : au bout de 30 s, le processus est
            // arrêté ; la conversation repartira (--resume) au prochain message.
            if (!t.forced && t.stopAt > 0 && h.now() - t.stopAt >= 30) {
                t.forced = true;
                changed = true;
                h.forceStop(t.convId);
            }
            continue;
        }
        finishStopped(h, t, st);
    }
    releaseEndedMissions(h);  // super agent interrompu : sa sous-équipe rend compte au cerveau
}

void Orchestrator::applyInterrupts(OrchestratorHost& h, const Directives& d) {
    if (d.interrupts.empty()) return;
    std::vector<std::string> names;
    for (auto& a : h.agents()) names.push_back(a.name);
    for (auto& ai : d.interrupts) {
        if (!settings.brainInterrupts) {
            refuseDirective(h, "@@INTERROMPRE", "interruption non autorisée",
                            "@@INTERROMPRE " + ai.agent + " ignoré : l'humain n'autorise pas l'orchestrateur à interrompre "
                            "un agent.");
            continue;
        }
        int idx = matchAgent(ai.agent, names);
        if (idx < 0) {
            refuseDirective(h, "@@INTERROMPRE", "agent inconnu",
                            "@@INTERROMPRE : agent « " + ai.agent + " » inconnu, rien n'a été interrompu.");
            continue;
        }
        if (std::string err = interruptAgent(h, names[idx], ai.reason, true); !err.empty())
            refuseDirective(h, "@@INTERROMPRE", "sans effet", "@@INTERROMPRE " + names[idx] + " sans effet : " + err + ".");
    }
    changed = true;
}

void Orchestrator::finishThenPause(OrchestratorHost& h) {
    if (!running()) return;
    pause("les agents finissent leur tâche en cours ; aucune nouvelle tâche ne partira");
    draining_ = tasksWorking() > 0 || (!brainConvId.empty() && h.status(brainConvId).busy);
    resumeOnLaunch = false;
    changed = true;
}

void Orchestrator::suspend(OrchestratorHost& h, bool forLaunch) {
    if (!running() && state != OrchState::Paused) return;
    int n = 0;
    for (auto& t : tasks) {
        if (!t.sent || t.done || t.viaLocal || t.integrating) continue;  // une intégration en cours va à son terme
        if (t.mission && t.awaiting) continue;  // super agent qui attend sa sous-équipe : rien à couper
        if (h.status(t.convId).busy) h.interrupt(t.convId);
        t.sent = false;  // repartira à la reprise, précédée de « Reprise après interruption » (sentAt > 0)
        ++n;
    }
    if (!brainConvId.empty() && h.status(brainConvId).busy) {
        h.interrupt(brainConvId);
        brainResend_ = true;
    }
    draining_ = false;
    const std::string why = "état sauvegardé : " +
                            (n ? std::to_string(n) + " tâche(s) interrompue(s) repartiront" : std::string("tout reprendra")) +
                            (forLaunch ? " au prochain lancement" : " à la reprise");
    if (state == OrchState::Paused) {
        pauseReason = why;
        addLog(&h, "Pause : " + why, true);
    } else {
        pause(why);
    }
    resumeOnLaunch = forLaunch;
    changed = true;
}

void Orchestrator::markReported() {
    for (auto& t : tasks)
        if (t.done && !t.forParent) {  // celles des super agents leur reviennent
            if (!t.reported) {
                std::string outcome = !t.stopNote.empty() ? "interrompue" : t.failed ? "échec" : !t.guardNote.empty() ? "coupée" : "réussie";
                const std::string what = outcome == "réussie" ? (t.title.empty() ? deliveredSummary(t.titleReport(), t.task, t.commit)
                                                                               : t.title + (t.commit.empty() ? std::string() : " (" + t.commit + ")"))
                                                              : taskName(t);
                doneLog_.push_back("cycle " + std::to_string(t.cycle) + " · " + t.agent + " · " + outcome + " · " + what);
                while (doneLog_.size() > 40) doneLog_.pop_front();
            }
            if (!t.reported && t.doneAt > 0) toDeliver_.push_back({t.agent, taskName(t), t.doneAt, t.heldBy});
            t.reported = true;
        }
    for (auto& j : jobs)
        if (!j.running()) j.reported = true;
    jobs.erase(std::remove_if(jobs.begin(), jobs.end(), [](const BackgroundJob& j) { return j.reported; }), jobs.end());
    teamNotes_.clear();
    changed = true;
}

// Relevé à chaque passage : ce qui retient un compte rendu terminé. Plusieurs causes successives sont cumulées.
void Orchestrator::noteDeliveryWait(OrchestratorHost& h) {
    std::string why;
    for (auto& t : tasks) {
        if (!t.done || t.reported || t.forParent || t.doneAt <= 0 || h.now() <= t.doneAt) continue;
        if (why.empty())
            why = state == OrchState::Paused         ? "orchestration en pause"
                  : state == OrchState::UsagePause   ? "pause du quota ou du budget"
                  : state == OrchState::WaitingHuman ? "question à l'utilisateur en attente"
                  : !pendingBrain_.empty()           ? "résumé de l'orchestrateur avant de repartir à neuf"
                  : h.status(brainConvId).busy       ? "orchestrateur occupé"
                  : tasksInFlight() > 0              ? "regroupé avec les tâches encore en cours"
                  : jobsRunning() > 0                ? "tâche de fond en cours"
                  : state == OrchState::Finished     ? "orchestration terminée"
                                                     : "envoi différé (quota, budget, cycles ou publication)";
        if (t.heldBy.find(why) == std::string::npos) t.heldBy += (t.heldBy.empty() ? "" : ", puis ") + why;
    }
}

void Orchestrator::logDeliveries(OrchestratorHost& h) {
    for (const Delivery& d : toDeliver_) {
        const int64_t late = h.now() - d.doneAt;
        std::string line = "Remise de " + d.agent + " (" + util::firstLine(d.name, 60) + ") : tâche finie à " +
                           util::humanDate(d.doneAt) + ", remise à l'orchestrateur à " + util::humanDate(h.now());
        if (late > 10)
            line += " — retard de " + util::humanDuration(late) + " : " + (d.why.empty() ? "raison non relevée" : d.why);
        addLog(&h, line + ".");
    }
    toDeliver_.clear();
}

// Comptes rendus pas encore transmis, puis les agents toujours au travail (ou en file).
std::string Orchestrator::progressSection(int64_t now) const {
    std::string r;
    bool any = false;
    for (auto& t : tasks) {
        if (!t.done || t.reported || t.forParent) continue;
        any = true;
        r += "## " + t.agent + (t.mission ? " (super agent) — MISSION" : "") +
             (t.parent.empty() ? std::string() : " (tâche lancée par " + t.parent + ", dont la mission est finie)") +
             (!t.stopNote.empty() ? (t.stopBy == "orchestrateur" ? " — INTERROMPUE (à ta demande)" : " — INTERROMPUE PAR L'HUMAIN")
              : t.failed          ? " — ÉCHEC"
              : !t.guardNote.empty() ? " — INTERROMPUE"
                                     : " — terminé");
        if (!t.model.empty() || !t.effort.empty())
            r += " (" + (t.model.empty() ? std::string("modèle par défaut") : t.model) +
                 (t.effort.empty() ? "" : ", effort " + t.effort) + ")";
        r += "\n**Tâche :** " + util::firstLine(taskName(t), 200) + "\n";
        if (!t.account.empty())
            r += "_Servie par le compte « " + t.account + "»" +
                 (t.freeAccount ? " (gratuit : son coût ci-dessous est l'équivalent Claude, hors budget)" : "") + "._\n";
        if (t.calls > 0)
            r += "_Coût : " + (t.cost > 0 ? "≈ " + util::formatUsd(t.cost) + " équiv. API · " : std::string()) +
                 callsSummary(t.calls, t.tools) + " · contexte final " + kTokens(t.contextEnd) + " · " +
                 kTokens(t.cacheRead) + " relus en cache · " + kTokens(t.cacheWrite) + " écrits" +
                 (settings.contextRotation && settings.rotateAtTokens > 0 && t.contextEnd >= settings.rotateAtTokens
                      ? " · repartira d'une conversation neuve (récap) à sa prochaine tâche"
                      : "") +
                 "_\n";
        if (t.calls > 0 && t.contextEnd - t.contextAtSend > kContextStop) r += std::string("_⚠ ") + kTooBig + "._\n";
        if (!t.guardNote.empty())
            r += "**⚠ Interrompue par ClaudeDesk : " + t.guardNote +
                 ".** Le travail est partiel : vérifie l'état, puis confie la suite en tâches plus petites et plus ciblées.\n";
        if (!t.stopNote.empty()) {
            if (t.stopBy == "orchestrateur")
                r += "**Interrompue par ton @@INTERROMPRE : " + t.stopNote + ".**";
            else
                r += "**Interrompue par l'humain : " + t.stopNote +
                     ".** Ne la relance pas telle quelle : tiens compte de sa raison ; si elle ne suffit pas à décider de "
                     "la suite, demande-lui (@@HUMAIN).";
            if (!t.sent) r += " Elle n'était pas encore partie.";
            else if (t.isolated)
                r += " Son travail partiel n'est PAS intégré (sauvegardé dans une branche orch/rejet/… avant sa prochaine tâche).";
            else
                r += " Ses modifications partielles restent dans le dossier : fais-les vérifier avant de bâtir dessus.";
            r += "\n";
        }
        if (!t.integNote.empty()) r += t.integNote + "\n";
        r += concurrentEditsNote(t);
        if (!t.traces.empty()) {
            r += "**⚠ Traces de pilotage laissées dans le produit**" +
                 std::string(t.traceFix ? " (malgré une demande de retrait)" : "") + " :\n";
            for (auto& tr : t.traces) r += "- " + tr + "\n";
            r += "Fais-les retirer (date ou version, exigences) avant qu'elles ne se multiplient.\n";
        }
        if (!t.failed && t.stopNote.empty() && t.guardNote.empty() && !t.mission && !reportHasProof(t.report))
            r += "_⚠ Pas de preuve dans « Vérifié » (commande et résultat, sha, diff, capture) : ne considère pas l'étape "
                 "comme faite sur la seule affirmation de l'agent._\n";
        r += "\n";
        std::string rep = util::trim(t.report).empty() ? "(aucun texte rendu)" : t.report;
        const size_t cap = (size_t)std::max(500, settings.reportMaxChars);
        const std::string shown = clipReport(rep, cap);
        r += shown + "\n";
        if (shown.size() < rep.size() && !t.reportFile.empty())
            r += "_(Texte complet : `" + t.reportFile + "` — à lire avec Read seulement si l'extrait ne suffit pas.)_\n";
        r += outsideReserveNote(t);
        r += "\n";
    }
    if (std::string j = jobsSection(now, false); !j.empty()) {
        any = true;
        r += j;
    }
    if (!teamNotes_.empty()) {
        any = true;
        r += "## Équipe\n";
        for (auto& n : teamNotes_) r += "- " + n + "\n";
        r += "\n";
    }
    if (!any) r += "_(Aucun nouveau compte rendu depuis le précédent.)_\n\n";
    // Délégations sans modèle : le défaut a servi partout. Rappel pour que le cerveau optimise.
    std::string unchosen;
    for (auto& t : tasks)
        if (t.done && !t.reported && t.sent && !t.modelChosen && !t.forParent && !t.mission)
            unchosen += (unchosen.empty() ? "" : ", ") + t.agent;
    if (!unchosen.empty())
        r += "**Rappel** : tu n'as pas choisi de modèle pour " + unchosen + " — le défaut des agents (" +
             (settings.defaultWorkerModel.empty() ? std::string("celui de leur conversation") : settings.defaultWorkerModel) +
             ") a été appliqué. Indique « | modele=… effort=… » à CHAQUE délégation : " +
             (settings.excellence()
                  ? "opus, effort low ou medium pour le mécanique, high pour la conception et le débogage.\n\n"
                  : "haiku pour la mécanique, les documents à partir de faits établis, les contrôles et le code vérifiable par des "
                    "tests, sonnet pour les tests, les interfaces et "
                    "le non vérifiable, opus pour le difficile (conception, débogage, sujets mal connus).\n\n");
    std::string running;
    int queued = 0;
    for (auto& t : tasks) {
        if (t.done) continue;
        running += "- **" + t.agent + "**" + (t.forParent ? " (pour " + t.parent + ")" : std::string()) + " — ";
        if (t.mission && t.sent) {
            int subs = 0;
            for (auto& s : tasks)
                if (s.forParent && s.parent == t.agent && !s.done) ++subs;
            int64_t mins = t.sentAt > 0 && now > t.sentAt ? (now - t.sentAt) / 60 : 0;
            running += "super agent, mission en cours depuis " + std::to_string(mins) + " min (" +
                       std::to_string(t.subTasks) + " sous-tâche(s) lancée(s), " + std::to_string(subs) +
                       " en cours, série " + std::to_string(t.rounds) + ") : " + util::firstLine(taskName(t), 160) + "\n";
            continue;
        }
        if (t.integrating) {
            const AgentLane* l = integ.findLane(t.agent);
            running += "travail fini, en intégration (" +
                       std::string(l ? agentStageId(l->stage) : "?") + ")";
        } else if (t.sent && !t.stopNote.empty()) {
            running += "interruption en cours (" + t.stopNote + ")";
        } else if (t.sent) {
            int64_t mins = t.sentAt > 0 && now > t.sentAt ? (now - t.sentAt) / 60 : 0;
            running += "au travail depuis " + std::to_string(mins) + " min";
            // Ce que la tâche a déjà consommé : le cerveau estime ce qui est engagé avant de lancer autre chose.
            if (t.calls > 0)
                running += " (" + callsSummary(t.calls, t.tools) + ", contexte " + kTokens(t.contextEnd) +
                           (t.cost > 0 ? ", ≈ " + util::formatUsd(t.cost) + " jusqu'ici" : std::string()) + ")";
            if (t.contextEnd - t.contextAtSend > kContextStop) running += std::string(" — ⚠ ") + kTooBig;
        } else {
            running += "en file, position " + std::to_string(++queued) + (t.waitReason.empty() ? "" : " : " + t.waitReason);
        }
        running += " : " + util::firstLine(taskName(t), 160) + "\n";
    }
    for (auto& j : jobs) {
        if (!j.running()) continue;
        int64_t mins = j.startedAt > 0 && now > j.startedAt ? (now - j.startedAt) / 60 : 0;
        running += "- **Tâche de fond n° " + std::to_string(j.id) + "**" + (j.agent.empty() ? "" : " (" + j.agent + ")") +
                   " — depuis " + std::to_string(mins) + " min : `" + util::firstLine(j.command, 120) + "` ; sortie `" +
                   j.output + "`\n";
    }
    if (!running.empty()) r += "## Toujours en cours\n" + running + "\n";
    return r;
}

std::string Orchestrator::buildReport(bool partial, int64_t now) const {
    // Plusieurs comptes rendus dans un même cycle (intermédiaires, puis final) : numérotés, sinon le même titre
    // revenait deux fois (« cycle 11 », Harvest).
    std::string r = (partial ? "# Compte rendu intermédiaire — cycle " : "# Comptes rendus — cycle ") + std::to_string(cycle) +
                    (reportsThisCycle_ > 0 ? ", n° " + std::to_string(reportsThisCycle_ + 1) : std::string()) +
                    "\n\n" + progressSection(now);
    r += "---\n" + budgetNotes(true) + "\nCycle " + std::to_string(cycle);
    if (settings.maxCycles > 0) r += " / " + std::to_string(settings.maxCycles);
    if (partial)
        r += ".\nLes agents « toujours en cours » continuent : ne leur confie rien qui dépende de leur résultat. Vérifie ce "
             "qui doit l'être, puis relance dès maintenant les agents libres (@@DELEGUER), pose une question (@@HUMAIN) ou "
             "attends les comptes rendus suivants (@@ATTENDRE … @@FIN).";
    else
        r += ".\nVérifie ce qui doit l'être, puis donne tes directives (@@DELEGUER / @@HUMAIN / @@TERMINE).";
    return r;
}

// ---------------------------------------------------------------------------
// Moteur
// ---------------------------------------------------------------------------

bool Orchestrator::running() const {
    return state == OrchState::Thinking || state == OrchState::Working || state == OrchState::WaitingHuman ||
           state == OrchState::UsagePause;
}

void Orchestrator::friction(OrchestratorHost& h, const char* type, const std::string& actor, const std::string& target,
                            const std::string& reason, const std::string& excerpt) {
    if (!frictionFile.empty()) appendFriction(frictionFile, {h.now(), type, actor, target, reason, excerpt});
}

void Orchestrator::noteRefusals(const std::string& convId, const std::vector<ToolRefusal>& list, int64_t now) {
    if (frictionFile.empty() || convId.empty()) return;
    std::string actor = convId == brainConvId ? "cerveau" : "";
    for (auto& t : tasks)
        if (actor.empty() && t.convId == convId) actor = t.agent;
    for (auto& [agent, id] : agentConv)
        if (actor.empty() && id == convId) actor = agent;
    if (actor.empty()) return;
    for (auto& r : list) appendFriction(frictionFile, {now, "outil_refuse", actor, r.tool, r.reason, r.excerpt});
}

void Orchestrator::refuseDirective(OrchestratorHost& h, const char* directive, const char* reason, const std::string& note) {
    teamNotes_.push_back(note);
    friction(h, "directive", "cerveau", directive, reason, note);
}

void Orchestrator::addLog(OrchestratorHost* h, const std::string& text, bool important) {
    log.push_back({h ? h->now() : util::nowUnix(), text, important});
    while (log.size() > 500) log.pop_front();
    changed = true;
    if (h) h->onEvent(text, important);
}

// Budget épuisé sans « résultat dans le budget » : sous abonnement, on attend la prochaine session de 5 h
// (le budget s'y renouvelle) ; en API, pause jusqu'à ce que l'utilisateur relève le budget.
void Orchestrator::budgetPause(OrchestratorHost& h) {
    if (subscription && settings.sessionShare > 0) {
        if (state != OrchState::UsagePause) resumeState_ = state;
        state = OrchState::UsagePause;
        usageWindow_ = "budget";
        int64_t r = h.resetsAt("five_hour");
        pauseDeadline = r > h.now() ? r : 0;
        pauseReason = "budget atteint (" + budgetLabel() +
                      ") : reprise automatique à la réinitialisation de la limite de 5 h" +
                      (pauseDeadline ? std::string(" (dans ") + kRemaining + ")" : std::string());
        changed = true;
        addLog(&h, "Pause : " + pauseReasonAt(h.now()), true);
        recapTeam(h, "pause du budget");
        return;
    }
    pauseFrom(state, "budget épuisé (" + budgetLabel() + ") — augmentez-le puis reprenez", &h);
}

// L'orchestrateur suspend lui-même (@@PAUSE) : pas de question pour l'humain, reprise automatique à la prochaine
// session de 5 h, avec son plan de reprise.
void Orchestrator::brainPause(OrchestratorHost& h, const std::string& note) {
    ParticipantStatus st = h.status(brainConvId);
    brainTurnsAtSend_ = st.turns;  // reprise : le message de reprise partira (aucune réponse en attente)
    brainCostAtSend_ = st.costUsd;
    pauseNote = util::trim(note).empty() ? std::string("(pause sans précision)") : util::trim(note);
    int64_t r = h.resetsAt("five_hour");
    pauseUntil = r > h.now() ? r : (windowResetsAt_ > h.now() ? windowResetsAt_ : 0);
    resumeState_ = OrchState::Thinking;
    state = OrchState::UsagePause;
    usageWindow_ = "brain";
    pauseDeadline = pauseUntil > h.now() ? pauseUntil : 0;
    pauseReason = pauseDeadline
                      ? std::string("l'orchestrateur s'est mis en pause : reprise automatique à la réinitialisation de la limite de 5 h "
                                    "(dans ") + kRemaining + ")"
                      : "l'orchestrateur s'est mis en pause : reprise automatique dès que la limite de 5 h sera réinitialisée (ou "
                        "cliquez sur Reprendre)";
    changed = true;
    addLog(&h, "⏸ L'orchestrateur se met en pause : " + util::firstLine(pauseNote, 150), true);
    recapTeam(h, "pause");
}

void Orchestrator::recapTeam(OrchestratorHost& h, const std::string& why) {
    if (!settings.recapOnPhaseEnd) return;
    std::vector<std::string> ids;
    auto add = [&](const std::string& id) {
        if (id.empty() || std::find(ids.begin(), ids.end(), id) != ids.end()) return;
        ParticipantStatus st = h.status(id);
        if (st.busy) return;  // encore au travail : son récap se fera à sa prochaine rotation
        ids.push_back(id);
    };
    add(brainConvId);
    for (auto& [agent, id] : agentConv) add(id);
    if (ids.empty()) return;
    addLog(&h, "Fin de phase (" + why + ") : résumés de l'équipe pour la mémoire du projet (" + std::to_string(ids.size()) +
                   " conversation(s), celles déjà à jour sont ignorées).");
    h.recapConversations(ids);
}

std::string Orchestrator::resumeAfterPauseMessage() const {
    std::string quoted;
    for (auto& l : util::splitLines(pauseNote)) quoted += "> " + l + "\n";
    return "# Reprise après ta pause\n\nTu avais suspendu l'orchestration avec ce message :\n\n" + quoted + "\n" +
           jobsSection(snapNow_, true) + budgetNotes(true) +
           "\n\nDes agents ont pu être interrompus pendant la pause : vérifie l'état du dépôt, puis reprends ton plan "
           "(@@DELEGUER / @@HUMAIN / @@PAUSE / @@TERMINE).";
}

void Orchestrator::pauseFrom(OrchState from, const std::string& reason, OrchestratorHost* h) {
    resumeState_ = from;
    state = OrchState::Paused;
    pauseReason = reason;
    cyclePause_ = false;
    pausedDirectivesTurn_ = -1;
    changed = true;
    addLog(h, "Pause : " + reason, true);
}

std::string Orchestrator::gitDir(const std::string& projectDir, std::string& error) const {
    return resolveRepoDir(projectDir, integ.repoSetting, error);
}

// Dossier du dépôt changé : l'état git connu (intégrateur, publication) appartient à l'ancien. Tant que des agents
// travaillent dans leurs copies, on reste sur l'ancien et aucune nouvelle tâche isolée ne part.
void Orchestrator::syncRepoDir(OrchestratorHost& h) {
    const std::string wanted = repoDirSetting(settings.repoDir);
    if (wanted == integ.repoSetting) {
        repoSwitchNoted_ = false;
        return;
    }
    bool busy = !integ.idle() || !integ.queue.empty() || (pubJob_ && pubJob_->send);
    for (auto& t : tasks) busy = busy || (t.isolated && t.sent && !t.done);
    if (busy) {
        if (!repoSwitchNoted_)
            addLog(&h, "Dossier du dépôt modifié : il s'appliquera quand les agents et l'envoi en cours auront fini.", true);
        repoSwitchNoted_ = true;
        return;
    }
    publishCancel(h);
    publish_ = {};
    publishNote_.clear();
    publishHold_ = false;
    publishWake_ = false;
    isolationPaused_ = false;
    repoSwitchNoted_ = false;
    integ.switchRepo(wanted);
    changed = true;
    addLog(&h, "Dossier du dépôt : " + (wanted.empty() ? std::string("le dossier du projet") : "« " + wanted + " »") + ".");
}

void Orchestrator::beginIntegrator(OrchestratorHost& h) {
    std::string error;
    const std::string dir = gitDir(h.projectDir(), error);
    if (error.empty()) return integ.begin(dir);
    integ.repo = Integrator::Repo::Error;
    integ.repoError = error;
    addLog(&h, "Isolation des agents impossible : " + error, true);
}

bool Orchestrator::start(OrchestratorHost& h) {
    if (!settings.hasRunObjective()) {
        addLog(&h, "Indiquez d'abord l'objectif de l'orchestration.", true);
        return false;
    }
    std::vector<AgentInfo> ag = h.agents();
    if (ag.empty()) {
        addLog(&h, "Ce projet n'a aucun thème : créez un dossier par agent.", true);
        return false;
    }
    if (std::string why = h.launchRefusal(); !why.empty()) {
        addLog(&h, why, true);
        return false;
    }
    cycle = 0;
    runStartedAt = h.now();
    toDeliver_.clear();
    isolationPaused_ = false;
    if (settings.isolation.enabled) {
        if (!h.gitRunner()) {
            addLog(&h, "Isolation des agents indisponible ici : les agents partagent le même dossier.", true);
        } else {
            integ.settings = settings.isolation;
    integ.settings.neutralCommits = settings.cleanProduct;
            syncRepoDir(h);
            beginIntegrator(h);
        }
    }
    if (settings.localModes.mode == EconomyMode::UltraLow) {
        pacer = QuotaPacer{};
        pacer.settings = settings.localModes.ultraLow.pacing;
        pacer.activate({h.utilization("five_hour"), h.usageMeasuredAt(), h.resetsAt("five_hour"), h.utilization("seven_day")},
                       h.now());
        lastPacer = pacer.decide(h.now());
        lastUsageRefresh_ = 0;
    }
    spentUsd = 0;
    brainSpentUsd = 0;
    costBaseline_ = 0;
    usageSpent = 0;
    windowBase = -1;
    windowSpent = 0;
    sessionGrant_ = loggedGrant_ = -1;
    teamWeight_ = 0;
    traceDoneTasks();
    for (auto& t : tasks) archiveCost(t);
    tasks.clear();
    doneLog_.clear();
    jobs.erase(std::remove_if(jobs.begin(), jobs.end(), [](const BackgroundJob& j) { return !j.running(); }), jobs.end());
    log.clear();
    finalSummary.clear();
    humanQuestion.clear();
    questions.clear();
    pendingAgents.clear();
    access.endObjective();
    teamNotes_.clear();
    const PublishState ps = publish_.state;
    const CiState cs = publish_.ci.state;
    const bool publicationOpen = ps == PublishState::Checking || ps == PublishState::Pending || ps == PublishState::Sending ||
                                 (ps != PublishState::None && !publish_.told) || cs == CiState::Watching ||
                                 (cs != CiState::None && !publish_.ci.told);
    if (!publicationOpen) {
        publishCancel(h);
        publish_ = {};
        publishNote_.clear();
        publishWake_ = false;
    }
    publishHold_ = false;
    ciAnnounced_ = false;
    brainGh_ = {};
    pauseReason.clear();
    pauseNote.clear();
    pauseUntil = 0;
    nudges_ = 0;
    finalRequested_ = false;
    brainRotating_ = false;
    soloBrainIdle_ = false;
    soloReport_.clear();
    openObjective_ = false;
    openNotes_.clear();
    leadAgent_.clear();
    lead_ = Lead::None;
    pendingBrain_.clear();
    rulesDue_ = true;
    quietSpent_ = false;
    quietNudged_.clear();
    subscription = resolveSubscription(settings, h.isSubscription());
    lastFiveHour_ = h.utilization("five_hour");
    if (lastFiveHour_ >= 0) beginWindow(lastFiveHour_);
    std::string id = h.openBrain(brainConvId, brainPrompt(h.projectDir()), brainTools(), brainAllowRules(h.projectDir()), brainDirs(h.projectDir()));
    if (id.empty()) {
        addLog(&h, "Impossible d'ouvrir la conversation de l'orchestrateur.", true);
        return false;
    }
    brainConvId = id;
    std::string what = settings.objective;
    if (settings.suggest)
        what = "Proposer des améliorations" + (util::trim(settings.suggestFocus).empty() ? std::string() : " : " + settings.suggestFocus);
    addLog(&h, "Démarrage — " + util::firstLine(what, 120) + " (" + std::to_string(ag.size()) + " agents, budget " +
                   (subscription ? "abonnement" : "API") + ")",
           true);
    snapshotQuota(h);
    contextWarned_.clear();
    if (const std::string solo = soloAgentName(h, ag); !solo.empty()) return startSolo(h, solo);
    return autoLeadApplies() ? startAuto(h) : startTeam(h);
}

bool Orchestrator::startTeam(OrchestratorHost& h) {
    std::string first = firstMessage(h.agents(), h.planName());
    if (std::string cf = contextFilesNote(h); !cf.empty()) first += "\n\n" + cf;
    if (h.status(brainConvId).turns > 0)
        first = "_(Relance de l'orchestration. Cette conversation contient déjà ton travail précédent : repars de l'état "
                "actuel du dépôt, sans refaire ce qui est fait.)_\n\n" + first;
    if (!usageOk(h)) {
        // Reprise automatique : le premier message partira à la levée de la pause.
        lastBrainMessage_ = first;
        brainTurnsAtSend_ = h.status(brainConvId).turns;
        resumeState_ = OrchState::Thinking;
        return true;
    }
    return sendBrain(h, first);
}

std::string Orchestrator::soloAgentName(OrchestratorHost& h, const std::vector<AgentInfo>& agents) {
    if (settings.soloAgent.empty()) return {};
    const char* why = settings.suggest ? "proposer des améliorations demande l'orchestrateur"
                      : isSuperAgent(settings.soloAgent) ? "un super agent dirige une sous-équipe"
                                                         : "cet agent n'existe plus";
    if (!settings.suggest && !isSuperAgent(settings.soloAgent))
        for (auto& a : agents)
            if (a.name == settings.soloAgent) return a.name;
    addLog(&h, "Un seul agent (« " + settings.soloAgent + " ») : " + why + ". L'équipe complète démarre.", true);
    return {};
}

// L'objectif part tel quel à l'agent : aucun tour du cerveau, qui reste disponible (échec, blocage, discussion).
bool Orchestrator::startSolo(OrchestratorHost& h, const std::string& agent) {
    const ParticipantStatus st = h.status(brainConvId);
    brainTurnsAtSend_ = brainSeenTurns_ = st.turns;
    brainCostAtSend_ = st.costUsd;
    lastBrainMessage_.clear();
    soloBrainIdle_ = true;
    Delegation d;
    d.agent = agent;
    d.task = ledObjective();
    d.solo = true;
    d.model = unledModel();
    addLog(&h, agent + " mène seul l'objectif ; l'orchestrateur n'interviendra qu'en cas de blocage.", true);
    return delegate(h, {d});
}

// L'orchestrateur garde la main quand il apporte autre chose qu'un partage : propositions, super agents, voie locale,
// Excellence (relecture par le meilleur modèle).
bool Orchestrator::autoLeadApplies() const {
    return settings.autoLead && settings.soloAgent.empty() && !settings.suggest && settings.superAgents.empty() &&
           settings.localModes.mode == EconomyMode::Standard && !settings.excellence();
}

std::string Orchestrator::unledModel() const {
    // Sans réglage, la conversation garderait son modèle, souvent le plus cher : Sonnet suffit (mesuré).
    const auto& m = settings.allowedModels;
    return settings.autoLead && settings.defaultWorkerModel.empty() && std::find(m.begin(), m.end(), "sonnet") != m.end()
               ? "sonnet"
               : "";
}

bool Orchestrator::startAuto(OrchestratorHost& h) {
    const ParticipantStatus st = h.status(brainConvId);
    brainTurnsAtSend_ = brainSeenTurns_ = st.turns;
    brainCostAtSend_ = st.costUsd;
    lastBrainMessage_.clear();
    const std::vector<AgentInfo> ag = h.agents();
    if (ag.size() == 1) return startSolo(h, ag.front().name);
    if (!h.askQuick(leadPrompt(settings.runObjective(), ag, settings.maxParallel))) {
        addLog(&h, "Choix automatique indisponible : un seul agent.", true);
        return startSolo(h, ag.front().name);
    }
    lead_ = Lead::Asking;
    leadAskedAt_ = h.now();
    state = OrchState::Working;
    changed = true;
    addLog(&h, "Choix automatique : un agent seul, des lots en parallèle ou l'orchestrateur…");
    return true;
}

void Orchestrator::pollLead(OrchestratorHost& h) {
    const QuickAnswer a = h.quickAnswer();
    if (a.state == QuickAnswer::State::None) {  // application relancée entre-temps : la question est reposée
        startAuto(h);
        return;
    }
    if (a.state == QuickAnswer::State::Pending && h.now() - leadAskedAt_ < kLeadWaitSeconds) return;
    const std::vector<AgentInfo> ag = h.agents();
    if (ag.empty()) {
        pauseFrom(OrchState::Working, "ce projet n'a plus aucun agent", &h);
        return;
    }
    spentUsd += a.costUsd;
    const bool answered = a.state == QuickAnswer::State::Done;
    LeadPlan plan = parseLead(answered ? a.text : std::string(), ag, settings.maxParallel);
    if (plan.why.empty()) plan.why = answered ? "réponse illisible" : "pas de réponse";
    lead_ = Lead::None;
    changed = true;
    if (plan.mode != LeadMode::Split) {
        openObjective_ = plan.mode == LeadMode::Open;
        addLog(&h, std::string("Choix automatique : un seul agent") + (openObjective_ ? ", qui se relira" : "") + " — " + plan.why + ".",
               true);
        if (openObjective_ && !quiet(h.now()) && h.askQuick(openQuestionsPrompt(settings.runObjective()))) {
            lead_ = Lead::Questions;
            leadAgent_ = plan.agent;
            leadAskedAt_ = h.now();
            return;
        }
        startSolo(h, plan.agent);
        return;
    }
    addLog(&h, "Choix automatique : " + std::to_string(plan.parts.size()) + " lots en parallèle — " + plan.why + ".", true);
    std::vector<Delegation> dels;
    for (auto& p : plan.parts) {
        std::string others;
        for (auto& o : plan.parts)
            if (o.agent != p.agent) others += "- " + o.agent + " : " + o.task + "\n";
        Delegation d;
        d.agent = p.agent;
        d.title = p.title;
        d.part = true;
        d.model = unledModel();
        d.task = "# Objectif d'ensemble\n" + util::trim(settings.runObjective()) + "\n\n# Ton lot, et lui seul\n" + p.task +
                 "\n\nEn même temps, dans le même projet :\n" + others +
                 "Ne touche ni à leurs fichiers ni aux fichiers communs (README, index, liste de compilation) : donne dans "
                 "ton compte rendu ce qu'il faut y ajouter. Ne vérifie que ton lot : un agent assemblera et contrôlera "
                 "l'ensemble après.";
        dels.push_back(std::move(d));
    }
    lead_ = Lead::Parts;
    soloBrainIdle_ = true;
    delegate(h, dels);
}

std::string Orchestrator::ledObjective() const {
    return util::trim(settings.runObjective()) + (openNotes_.empty() ? "" : "\n\n" + openNotes_);
}

void Orchestrator::pollQuestions(OrchestratorHost& h) {
    const QuickAnswer a = h.quickAnswer();
    if (a.state == QuickAnswer::State::Pending && h.now() - leadAskedAt_ < kLeadWaitSeconds) return;
    spentUsd += a.costUsd;
    changed = true;
    const std::vector<std::string> asked =
        a.state == QuickAnswer::State::Done && !quiet(h.now()) ? parseOpenQuestions(a.text) : std::vector<std::string>();
    if (asked.empty()) {
        startAnswered(h, "");
        return;
    }
    std::string raw;  // numérotées dans un seul bloc : même découpage à la relecture du fichier
    for (size_t i = 0; i < asked.size(); ++i) raw += (i ? "\n" : "") + std::to_string(i + 1) + ". " + asked[i];
    const Directives d = parseDirectives("@@HUMAIN\n" + raw + "\n@@FIN");
    if (d.questions.empty()) {
        startAnswered(h, "");
        return;
    }
    askHuman(h, d.question, d.questions, "");
    lead_ = Lead::Answers;
    leadAskedAt_ = h.now();
}

bool Orchestrator::startAnswered(OrchestratorHost& h, const std::string& answer) {
    lead_ = Lead::None;
    if (!answer.empty())
        openNotes_ = "# Précisions données au départ\n\nQuestions :\n" + humanQuestion + "\n\nRéponses :\n" + util::trim(answer);
    questions.clear();
    humanQuestion.clear();
    state = OrchState::Working;
    changed = true;
    std::string agent = leadAgent_;
    leadAgent_.clear();
    const std::vector<AgentInfo> ag = h.agents();
    if (ag.empty()) {
        pauseFrom(OrchState::Working, "ce projet n'a plus aucun agent", &h);
        return false;
    }
    // Retiré ou renommé pendant l'attente : le premier.
    if (std::none_of(ag.begin(), ag.end(), [&](const AgentInfo& x) { return x.name == agent; })) agent = ag.front().name;
    return startSolo(h, agent);
}

static bool saysBlocked(const std::string& report) {
    for (auto& line : util::split(report, '\n')) {
        std::string l = util::trim(line);
        while (!l.empty() && (l[0] == '*' || l[0] == '#' || l[0] == ' ')) l.erase(0, 1);
        if (util::startsWith(l, "BLOQUÉ")) return true;
    }
    return false;
}

// Un lot en échec ou bloqué : faux, l'orchestrateur reçoit les comptes rendus.
bool Orchestrator::assembleParts(OrchestratorHost& h) {
    if (lead_ != Lead::Parts) return false;
    lead_ = Lead::None;
    changed = true;
    if (jobsRunning() > 0 || !teamNotes_.empty() || access.hasPending()) return false;
    OrchTask* light = nullptr;  // le contexte le plus court : chaque appel suivant le relit
    for (auto& t : tasks) {
        if (t.reported || t.forParent) continue;
        if (!t.part || !t.done || t.failed || !t.guardNote.empty() || !t.stopNote.empty() || saysBlocked(t.report)) return false;
        if (!light || t.contextEnd < light->contextEnd) light = &t;
    }
    if (!light) return false;
    std::string others;
    int64_t written = 0;
    for (auto& t : tasks) {
        if (t.reported || t.forParent) continue;
        if (t.reportFile.empty()) saveFullReport(h, t);
        written += t.output;
        if (&t != light) others += "\n## " + t.agent + " — " + taskName(t) + "\n" + util::trim(t.report) + "\n";
    }
    Delegation d;
    d.agent = light->agent;
    d.title = "Assembler et vérifier";
    d.priorOutput = written;
    d.model = unledModel();
    d.solo = true;
    d.task = "Tous les lots de l'objectif d'ensemble sont finis. Assemble-les : complète les fichiers communs, lance une fois la "
             "vérification d'ensemble, corrige ce qui manque ou se contredit, sans relire ni refaire ce qui est prouvé. Ton "
             "compte rendu porte sur l'objectif entier.\n\n# Comptes rendus des autres lots\n" + others;
    markReported();
    addLog(&h, "Lots terminés : " + d.agent + " assemble et vérifie l'ensemble.", true);
    delegate(h, {d});
    return true;
}

bool Orchestrator::concludeSolo(OrchestratorHost& h) {
    if (jobsRunning() > 0 || !teamNotes_.empty() || access.hasPending()) return false;
    OrchTask* only = nullptr;
    for (auto& t : tasks) {
        if (t.reported) continue;
        if (only || !t.solo) return false;  // autre travail confié depuis : l'orchestrateur suit
        only = &t;
    }
    if (!only || !only->done || (!soloBrainIdle_ && !only->handback)) return false;
    // Relecture arrêtée par l'utilisateur : l'objectif était déjà atteint.
    const bool cut = only->review && only->stopBy == "humain";
    if (!cut && (only->failed || !only->guardNote.empty() || !only->stopNote.empty() || saysBlocked(only->report))) return false;
    if (only->reportFile.empty()) saveFullReport(h, *only);
    const std::string report = only->report + (only->integNote.empty() ? std::string() : "\n\n" + only->integNote);
    if (!only->review && startReview(h, *only)) return true;
    finalSummary = !only->review ? report
                                 : soloReport_ + "\n\n## Relecture\n\n" +
                                       (cut ? "Arrêtée à votre demande : vérifiez ses dernières modifications." : report);
    soloReport_.clear();
    const std::string by = only->agent;
    const bool reviewed = only->review, handback = only->handback;
    markReported();
    // La dernière réponse du cerveau (celle qui a rendu la main) est déjà appliquée : tickFinished ne doit pas la relire.
    const ParticipantStatus brain = h.status(brainConvId);
    brainTurnsAtSend_ = brainSeenTurns_ = brain.turns;
    brainCostAtSend_ = brain.costUsd;
    state = OrchState::Finished;
    changed = true;
    addLog(&h, reviewed ? cut ? "Relecture arrêtée ; l'objectif était atteint." : "Objectif atteint et relu par " + by + ", sans tour d'orchestrateur."
             : handback ? "Objectif atteint par " + by + " ; l'orchestrateur n'est intervenu que pour débloquer."
                        : "Objectif atteint par " + by + ", sans tour d'orchestrateur.", true);
    recapTeam(h, "objectif atteint");
    return true;
}

std::string reviewMission() {
    return "Relis maintenant ton propre travail avec un regard neuf : cherche par des essais les défauts de comportement, de "
           "robustesse, de mémoire et de vitesse que tes tests ne voient pas, puis corrige-les, avec un test pour chacun. "
           "Mets-toi à la place de la personne qui s'en servira : fautes de frappe, saisies ambiguës ou mal formées, erreurs de "
           "manipulation à rattraper, valeurs limites, fichier abîmé. Rien ne doit être accepté de travers en silence, ni "
           "détruit sans retour possible. Ne réécris rien sans défaut constaté, n'ajoute aucune fonction. Terminé quand tous "
           "les tests passent et que ton compte rendu liste les défauts corrigés, ou dit qu'il n'y en a pas.";
}

// Mesuré (docs/journal.md, 2026-12-28) : l'auteur, qui connaît déjà le code, trouve plus de défauts qu'un second agent pour
// le même prix ; avec cette relecture, un agent seul vaut une équipe, même sur un objectif ouvert.
bool Orchestrator::startReview(OrchestratorHost& h, OrchTask& done) {
    const ProjectKind kind = projectKindFromId(settings.projectKind);
    if (!autoLeadApplies() || settings.soloReviewTokens <= 0 ||
        (!openObjective_ && done.output + done.priorOutput < settings.soloReviewTokens) ||
        (kind != ProjectKind::Software && kind != ProjectKind::Hybrid))
        return false;
    if (exhausted() || (settings.maxCycles > 0 && cycle >= settings.maxCycles)) {
        addLog(&h, "Relecture non faite : limite de l'orchestration atteinte.", true);
        return false;
    }
    soloReport_ = done.report + (done.integNote.empty() ? std::string() : "\n\n" + done.integNote);
    Delegation d;
    d.agent = done.agent;
    d.title = "Relire et corriger";
    d.task = reviewMission();
    d.solo = d.review = true;
    d.model = unledModel();
    markReported();
    addLog(&h, (openObjective_ ? "Objectif ouvert : " : "Gros objectif : ") + d.agent + " relit son travail et le corrige.", true);
    delegate(h, {d});
    return true;
}

// `told` : consignes déjà reçues par ce destinataire ; `due` : à redire (départ, reprise, conversation neuve) ;
// `quietTold` : fin de « ne pas déranger » qui lui a été annoncée.
std::string Orchestrator::liveNotes(int64_t now, const std::string& told, bool due, int64_t quietTold) const {
    const std::string rules = util::trim(settings.standingRules);
    std::string out;
    if (!rules.empty() && (due || rules != told))
        out += "\n\n# Consignes permanentes de l'utilisateur\n" +
               std::string(!told.empty() && rules != told ? "Cette liste remplace la précédente.\n" : "") + rules;
    else if (rules.empty() && !told.empty())
        out += "\n\n# Consignes permanentes de l'utilisateur\nElles sont levées : ne les applique plus.";
    out += "\n\n" + clockLine(now);
    if (quiet(now))
        out += "\n\nL'utilisateur ne veut pas être dérangé jusqu'à " + hourLabel(settings.quietUntil) +
               " : ne pose pas de question, tranche avec l'option prudente et réversible et note ton choix pour le "
               "bilan ; ce qui est irréversible ou externe attend.";
    else if (quietTold > now)  // arrêté avant l'heure annoncée
        out += "\n\nL'utilisateur est de nouveau disponible : la consigne « ne pas déranger » est levée.";
    return out;
}

bool Orchestrator::sendBrain(OrchestratorHost& h, const std::string& body) {
    std::string msg = access.takeReplies();
    accessDecided_ = false;
    publishAwaited_ = false;
    msg += (msg.empty() || body.empty() ? "" : "\n") + body;
    if (soloBrainIdle_) {  // un seul agent travaillait : le cerveau découvre l'objectif avec ce message
        soloBrainIdle_ = false;
        msg = firstMessage(h.agents(), h.planName()) + "\n\n# Ce qui est déjà fait\n" +
              (settings.soloAgent.empty() ? "L'équipe a d'abord mené cet objectif sans toi."
                                          : settings.soloAgent + " a d'abord mené cet objectif seul, sans toi.") +
              " Voici ce qu'il en est : reprends à partir de là, sans refaire ce qui est fait.\n\n" +
              (soloReport_.empty() ? std::string()
                                   : "L'objectif était atteint ; sa relecture a été interrompue. Compte "
                                     "rendu d'avant la relecture :\n" + soloReport_ + "\n\n") + msg +
              "\n\n# Ton rôle ici\nTu n'es appelé que pour lever cette difficulté. Dès que le reste peut être mené d'une traite "
              "par un seul agent, rends-le-lui : `@@DELEGUER <agent> | jusquaubout=oui`, avec ta décision et ce qui reste à "
              "faire, dans une seule délégation. Son compte rendu terminera l'objectif, et tu ne seras rappelé que s'il échoue "
              "ou se dit bloqué. Garde la main seulement s'il faut vraiment plusieurs agents.";
        soloReport_.clear();
    }
    if (pauseIfNoQualityModel(h)) {  // le message est gardé : resume() le renverra
        lastBrainMessage_ = msg;
        brainTurnsAtSend_ = h.status(brainConvId).turns;
        resumeState_ = OrchState::Thinking;
        return true;
    }
    SendOptions opt{brainPermissionMode(), brainModelNow(), brainEffortNow(), settings.leanAgents};
    opt.brain = true;
    opt.noAttribution = settings.noAttribution;
    // Avant d'écrire au cerveau : s'il est trop chargé, ou froid (cache expiré pendant que l'équipe travaillait ou
    // pendant une pause), il repart d'une conversation neuve — le message attend la fin du récap (voir tick).
    // Réglages du cerveau (prompt, outils en lecture seule) tenus à jour : sans effet s'ils n'ont pas changé.
    if (!brainConvId.empty() && h.ensureOpen(brainConvId))
        h.openBrain(brainConvId, brainPrompt(h.projectDir()), brainTools(), brainAllowRules(h.projectDir()), brainDirs(h.projectDir()));
    ParticipantStatus st = h.status(brainConvId);
    if (!st.busy) {
        std::string why = rotationReasonFor(st, brainConvId, h.now(), opt.model, opt.effort);
        if (!why.empty()) {
            std::string nid = h.rotate("", brainConvId);
            if (nid.empty()) {
                if (!brainRotating_) addLog(&h, "↻ Orchestrateur : résumé avant de repartir à neuf — " + why + ".", true);
                brainRotating_ = true;
                pendingBrain_ = msg;
                lastBrainMessage_ = msg;  // rechargé en pause : resume() le renverra
                brainTurnsAtSend_ = st.turns;
                state = OrchState::Thinking;
                changed = true;
                return true;
            }
            addLog(&h, "↻ Orchestrateur : contexte allégé (résumé + nouvelle conversation) — " + why + ".", true);
            if (overloaded(settings, st)) friction(h, "contexte", "cerveau", "", "contexte trop chargé", why);
            conversationReplaced(brainConvId, nid);
            st = h.status(brainConvId);
        }
    }
    brainRotating_ = false;
    pendingBrain_.clear();
    // Le premier message porte déjà l'objectif : le rappel ne le redit pas.
    const bool hasObjective = msg.find("# Objectif\n" + util::trim(settings.runObjective()) + "\n") != std::string::npos;
    const bool refreshed = brainRefresh_;
    std::string text = refreshed ? brainRefresher(!hasObjective) + msg : msg;
    brainRefresh_ = false;
    if (!preparedNote_.empty()) {
        text = "## Consigne de l'humain, préparée pour cette session\n" + preparedNote_ + "\n\n---\n\n" + text;
        preparedNote_.clear();
    }
    if (const std::string publication = publicationSection(); !publication.empty()) {
        // Message renvoyé après une pause : son ancien rappel est remplacé.
        if (const size_t at = text.find("\n\n## Publication\nPublication : "); at != std::string::npos) {
            const size_t end = text.find("\n\n", at + 2);
            text.erase(at, end == std::string::npos ? std::string::npos : end - at);
        }
        text += "\n\n## Publication\n" + publication;
    }
    // Qualité changée en cours d'orchestration : le cerveau l'apprend avec ce message.
    if (st.turns > 0 && (qualityTold_.empty() ? std::string(kQualityBalanced) : qualityTold_) != settings.quality)
        text += settings.excellence()
                    ? "\n\n_(Qualité « Excellence » activée par l'humain : désormais opus au minimum pour toi et toute "
                      "l'équipe, effort ajusté à chaque tâche. Les consignes précédentes de choix d'un modèle plus "
                      "économique ne valent plus.)_"
                    : std::string("\n\n_(Qualité « Équilibré » rétablie par l'humain : reprends le choix du modèle ") +
                      (settings.pace == kPaceFast ? "adapté" : "le plus économique qui suffit") + " à chaque tâche.)_";
    qualityTold_ = settings.quality;
    if (st.turns > 0 && (paceTold_.empty() ? std::string(kPaceBalanced) : paceTold_) != settings.pace)
        text += settings.pace == kPaceFast
                    ? "\n\n_(Rythme « Au plus vite » choisi par l'utilisateur : utilise le quota disponible avant sa "
                      "réinitialisation, occupe les agents libres avec du travail utile, sans remplissage. Les conseils "
                      "d'économie précédents ne valent plus ; les plafonds restent stricts.)_"
                : settings.pace == kPaceSave
                    ? "\n\n_(Rythme « Économiser » choisi par l'utilisateur : une tâche à la fois sauf nécessité, pas de "
                      "travail facultatif.)_"
                    : "\n\n_(Rythme « Équilibré » rétabli par l'utilisateur : la consigne de rythme précédente ne vaut "
                      "plus.)_";
    paceTold_ = settings.pace;
    brainTurnsAtSend_ = st.turns;
    brainCostAtSend_ = st.costUsd;
    lastBrainMessage_ = text;
    brainHumanNotified_ = false;
    // Joints à l'envoi seulement, hors du message gardé : renvoyé plus tard, il reçoit l'heure et les consignes du moment.
    const std::string rules = util::trim(settings.standingRules);
    const std::string wire = text + liveNotes(h.now(), rulesTold_, rulesDue_ || refreshed || st.turns == 0, quietTold_);
    if (!sendTo(h, brainConvId, wire, opt)) {
        pauseFrom(OrchState::Thinking, "envoi impossible à l'orchestrateur (Claude Code introuvable ?)", &h);
        return false;
    }
    logDeliveries(h);
    rulesTold_ = rules;
    quietTold_ = quiet(h.now()) ? settings.quietUntil : 0;
    rulesDue_ = false;
    lastActiveAt_ = (double)h.now();
    state = OrchState::Thinking;
    changed = true;
    return true;
}

void Orchestrator::tickQuiet(OrchestratorHost& h) {
    const int64_t until = settings.quietUntil;
    if (until > h.now()) return;
    // Éteint (à l'heure dite ou par l'utilisateur) : les prochaines questions repartent de zéro.
    quietSpent_ = false;
    quietNudged_.clear();
    if (until <= 0) return;
    settings.quietUntil = 0;
    changed = true;
    std::vector<std::string> waiting;
    const bool halted = state == OrchState::Paused || state == OrchState::UsagePause;
    if ((state == OrchState::WaitingHuman || halted) && !humanQuestion.empty())
        waiting.push_back("une question (« " + util::firstLine(humanQuestion, 100) + " »)");
    if (!pendingAgents.empty()) waiting.push_back(std::to_string(pendingAgents.size()) + " nouvel agent à accepter ou refuser");
    if (const int n = h.pendingPermissions(); n > 0) waiting.push_back(std::to_string(n) + " autorisation(s) d'outil");
    if (access.hasPending()) waiting.push_back("une demande d'accès hors du projet");
    if (publish_.state == PublishState::Pending) waiting.push_back("un envoi en ligne à autoriser");
    if (waiting.empty()) return;
    std::string list;
    for (auto& w : waiting) list += (list.empty() ? "" : ", ") + w;
    const std::string text = "Fin de « ne pas déranger ». En attente : " + list + ".";
    addLog(&h, text);
    h.notifyUser(text);
}

// Question posée pendant « ne pas déranger » alors que personne ne travaille : renvoyée au cerveau. Jamais deux fois la
// même, et pas de nouvelle relance tant qu'aucune tâche n'a fini depuis la précédente : pas de boucle de messages.
bool Orchestrator::nudgeQuiet(OrchestratorHost& h) {
    // Une proposition d'agent attend l'accord de l'utilisateur : rien à trancher à sa place.
    if (!quiet(h.now()) || quietSpent_ || humanQuestion.empty() || !pendingAgents.empty() || tasksInFlight() > 0)
        return false;
    const std::string asked = util::trim(humanQuestion);
    if (quietNudged_.count(asked) || !h.ensureOpen(brainConvId)) return false;
    ParticipantStatus st = h.status(brainConvId);
    if (!st.exists || st.busy || saturatedWindow(h)) return false;  // quota : la question reste ouverte
    std::string msg = "# Ne pas déranger : décide sans l'utilisateur\n\nTu as posé cette question alors que plus aucun "
                      "agent ne travaille :\n\n" + asked +
                      "\n\nTranche avec l'option prudente et réversible et note ton choix pour le bilan, ou avance sur un "
                      "travail indépendant. Ceci n'est pas une réponse de l'utilisateur et n'accorde rien : autorisations, "
                      "accès, publication, nouvel agent et tout ce qui est irréversible ou externe attendent son accord. Si "
                      "rien d'autre n'est possible, repose ta question : elle attendra l'heure de fin.\n\n";
    bool news = !teamNotes_.empty();
    for (auto& t : tasks)
        if (t.done && !t.reported && !t.forParent) news = true;
    if (news) {
        msg += "# Avancement de l'équipe depuis la question\n\n" + progressSection(h.now());
        markReported();
    }
    quietSpent_ = true;
    quietNudged_.insert(asked);
    qaHistory.push_back({h.now(), humanQuestion, "(ne pas déranger : renvoyée à l'orchestrateur)"});
    while (qaHistory.size() > 50) qaHistory.pop_front();
    questions.clear();
    humanQuestion.clear();
    addLog(&h, "Ne pas déranger : question renvoyée à l'orchestrateur pour qu'il tranche.", true);
    sendBrain(h, msg);
    return true;
}

void Orchestrator::noteStandingRules(OrchestratorHost& h) {
    // Récap en cours : sa réponse n'est pas une consigne.
    if (state == OrchState::Idle || brainConvId.empty() || brainRotating_ || !chatRotateFrom_.empty()) return;
    const ParticipantStatus st = h.status(brainConvId);
    if (!st.exists || st.busy || st.turns <= 0) return;
    // Une réponse n'est lue qu'une fois : une consigne retirée par l'utilisateur ne revient pas.
    const std::string key = brainConvId + ":" + std::to_string(st.turns);
    if (key == rulesSeen_) return;
    rulesSeen_ = key;
    changed = true;
    for (const std::string& block : parseDirectives(st.lastText).standing)
        for (const std::string& raw : util::splitLines(block)) {
            const std::string line = util::trim(raw);
            const std::vector<std::string> kept = util::splitLines(settings.standingRules);
            if (line.empty() || std::any_of(kept.begin(), kept.end(), [&](const std::string& l) { return util::trim(l) == line; }))
                continue;
            std::string& all = settings.standingRules;
            if (!all.empty() && all.back() != '\n') all += '\n';
            all += line;
            addLog(&h, "Consigne permanente notée : " + util::firstLine(line, 150), true);
        }
}

std::string mergeStandingRules(const std::string& base, const std::string& edited, const std::string& current) {
    auto lines = [](const std::string& s) {
        std::set<std::string> out;
        for (const std::string& l : util::splitLines(s)) out.insert(util::trim(l));
        return out;
    };
    std::set<std::string> known = lines(base);
    known.merge(lines(edited));
    std::string out = edited;
    for (const std::string& raw : util::splitLines(current)) {
        const std::string line = util::trim(raw);
        if (line.empty() || !known.insert(line).second) continue;
        if (!out.empty() && out.back() != '\n') out += '\n';
        out += line;
    }
    return out;
}

std::string Orchestrator::brainModelNow() const {
    return effectiveModel(settings.excellence() && !excellenceBrainModel.empty() ? excellenceBrainModel : settings.brainModel);
}

std::string Orchestrator::brainEffortNow() const {
    return clampEffort(settings.excellence() && !excellenceBrainEffort.empty() ? excellenceBrainEffort : settings.brainEffort,
                       settings.maxEffort);
}

bool Orchestrator::pauseIfNoQualityModel(OrchestratorHost& h) {
    if (!settings.excellence() || !effectiveModel("opus").empty()) return false;
    if (state != OrchState::Paused)
        pauseFrom(state, "qualité Excellence impossible : Opus n'est pas utilisable avec votre abonnement. Rien n'est lancé "
                         "sur un modèle inférieur ; repassez en « Équilibré » ou changez d'abonnement, puis reprenez",
                  &h);
    return true;
}

bool Orchestrator::sendTo(OrchestratorHost& h, const std::string& convId, const std::string& text, SendOptions opt) {
    if (settings.excellence()) {
        opt.model = effectiveModel(opt.model);
        if (opt.model.empty()) return false;
        opt.lane = "claude";
        opt.claudeOnly = true;
    }
    return h.send(convId, text, opt);
}

bool Orchestrator::answerHuman(OrchestratorHost& h, const std::string& answer) {
    if (state != OrchState::WaitingHuman || util::trim(answer).empty()) return false;
    if (lead_ == Lead::Answers) {  // questions du départ : l'agent les reçoit avec l'objectif, sans tour d'orchestrateur
        qaHistory.push_back({h.now(), humanQuestion, answer});
        while (qaHistory.size() > 50) qaHistory.pop_front();
        addLog(&h, "Vous : " + util::firstLine(answer, 150), true);
        return startAnswered(h, answer);
    }
    h.ensureOpen(brainConvId);
    ParticipantStatus st = h.status(brainConvId);
    if (!st.exists || st.busy) return false;
    std::string asked = humanQuestion;
    for (auto& a : pendingAgents) asked += (asked.empty() ? "" : "\n\n") + agentQuestion(a).title;
    qaHistory.push_back({h.now(), asked, answer});
    while (qaHistory.size() > 50) qaHistory.pop_front();
    addLog(&h, "Vous : " + util::firstLine(answer, 150), true);
    std::string decisions = resolveAgentProposals(h, answer);  // avant d'effacer la question (précisions : à qui ?)
    questions.clear();
    humanQuestion.clear();
    nudges_ = 0;
    std::string msg = "# Réponse de l'humain\n\n" + answer + "\n\n" + decisions;
    // Pendant la question, l'équipe a continué : on joint ce qui a avancé.
    bool news = tasksInFlight() > 0 || !teamNotes_.empty();
    for (auto& t : tasks)
        if (t.done && !t.reported && !t.forParent) news = true;
    if (news) {
        msg += "# Avancement de l'équipe pendant la question\n\n" + progressSection(h.now());
        markReported();
    }
    if (tasksInFlight() == 0)  // sinon il peut attendre (@@ATTENDRE) un compte rendu qui ne viendra pas
        msg += "_(Aucun agent ne travaille en ce moment : rien n'est en cours ni en file.)_\n\n";
    return sendBrain(h, msg + "Poursuis et donne tes directives.");
}

// ---------------------------------------------------------------------------
// Équipe évolutive : propositions de nouveaux agents, toujours soumises à l'humain
// ---------------------------------------------------------------------------

std::string Orchestrator::agentAcceptLabel(const std::string& name) { return "Créer l'agent « " + name + " »"; }
std::string Orchestrator::agentRefuseLabel(const std::string& name) { return "Ne pas créer « " + name + " »"; }

HumanQuestion Orchestrator::agentQuestion(const NewAgent& a) {
    HumanQuestion q;
    if (a.super) {
        std::string team;
        for (auto& m : a.team) team += (team.empty() ? "" : ", ") + m;
        q.title = "Ajouter le super agent « " + a.name + " » (dirige " + team + ") ?";
        q.text = "**L'orchestrateur propose un super agent : « " + a.name + " »**, qui dirigerait " + team +
                 ".\n\nUn super agent reçoit une mission de l'orchestrateur, la répartit entre ces agents, relit leurs "
                 "comptes rendus et relance, puis rend un seul compte rendu. Il ne modifie rien lui-même. Coût : une "
                 "conversation de plus (sonnet par défaut), mais moins d'allers-retours pour l'orchestrateur, dont le "
                 "modèle est le plus cher.\n\n" + a.notes +
                 "\n\n_Acceptez, refusez, ou choisissez « Autre » pour préciser ce que vous attendez : l'orchestrateur "
                 "révisera sa proposition._";
        q.options = {agentAcceptLabel(a.name), agentRefuseLabel(a.name)};
        return q;
    }
    q.title = "Ajouter l'agent « " + a.name + " » à l'équipe ?";
    q.text = "**L'orchestrateur propose un nouvel agent : « " + a.name + " »**\n\n" + a.notes +
             "\n\n_Acceptez, refusez, ou choisissez « Autre » pour préciser ce que vous attendez de cet agent : "
             "l'orchestrateur révisera sa proposition et vous la soumettra de nouveau._";
    q.options = {agentAcceptLabel(a.name), agentRefuseLabel(a.name)};
    return q;
}

std::vector<HumanQuestion> Orchestrator::proposeAgents(OrchestratorHost& h, const std::vector<NewAgent>& list) {
    std::vector<HumanQuestion> qs;
    if (list.empty()) return qs;
    std::vector<std::string> names;
    std::vector<AgentInfo> ag = h.agents();
    pruneSuperAgents(ag);
    for (auto& a : ag) names.push_back(a.name);
    size_t count = names.size();
    size_t supers = settings.superAgents.size();
    for (auto& p : pendingAgents) supers += p.super ? 1 : 0;
    for (NewAgent a : list) {
        std::string why;
        bool taken = false;
        for (auto& n : names) taken = taken || normKey(n) == normKey(a.name);
        for (auto& p : pendingAgents) taken = taken || normKey(p.name) == normKey(a.name);
        if (a.super && why.empty()) {
            // Sous-équipe : des agents existants, ordinaires, sans autre super agent.
            std::vector<std::string> team, problems;
            for (auto& m : a.team) {
                int idx = matchAgent(m, names);
                if (idx < 0) {
                    problems.push_back("« " + m + " » n'existe pas");
                    continue;
                }
                const std::string& n = names[(size_t)idx];
                if (isSuperAgent(n)) problems.push_back("« " + n + " » est lui-même un super agent (un seul niveau)");
                else if (std::string l = leaderOf(n); !l.empty()) problems.push_back("« " + n + " » est déjà dirigé par " + l);
                else if (std::find(team.begin(), team.end(), n) == team.end()) team.push_back(n);
            }
            for (auto& p : pendingAgents)
                for (auto& m : p.team)
                    if (std::find(team.begin(), team.end(), m) != team.end())
                        problems.push_back("« " + m + " » est déjà dans la sous-équipe proposée pour " + p.name);
            a.team = team;
            if (!settings.allowSuperAgents)
                why = "la création de super agents est désactivée par l'humain (réglages › Exécution) : délègue "
                      "directement aux agents";
            else if (settings.maxSuperAgents > 0 && supers >= (size_t)settings.maxSuperAgents)
                why = "plafond de " + std::to_string(settings.maxSuperAgents) + " super agent(s) atteint";
            else if (!problems.empty()) {
                for (auto& p : problems) why += (why.empty() ? "" : " ; ") + p;
                why = "sous-équipe invalide : " + why;
            } else if (team.size() < 2)
                why = "sous-équipe manquante ou trop petite (« | equipe=<agent>, <agent> », deux agents au moins : pour un "
                      "seul agent, délègue-lui directement)";
        }
        // (un super agent a son propre réglage, allowSuperAgents, vérifié plus haut)
        if (!why.empty()) {
            // sous-équipe refusée
        } else if (!settings.allowNewAgents && !a.super) {
            why = "la création d'agents est désactivée par l'humain (réglages › Exécution) : répartis ce travail sur "
                  "l'équipe actuelle, ou signale le besoin par @@HUMAIN";
        } else if (a.name.empty()) {
            why = a.super ? "nom manquant (« @@NOUVEAU_SUPER_AGENT <nom> | equipe=… »)" : "nom manquant (« @@NOUVEL_AGENT <nom> »)";
        } else if (taken) {
            why = "un agent porte déjà ce nom : utilise-le, ou propose un autre nom";
        } else if (util::trim(a.notes).empty()) {
            why = "fiche de rôle vide : explique « Pourquoi : … » puis décris sa mission et ses frontières";
        } else if (settings.maxAgents > 0 && count >= (size_t)settings.maxAgents) {
            why = "l'équipe a atteint son plafond de " + std::to_string(settings.maxAgents) +
                  " agents (réglable par l'humain) : répartis ce travail sur l'équipe actuelle";
        }
        const std::string kindWord = a.super ? "super agent" : "agent";
        if (!why.empty()) {
            refuseDirective(h, a.super ? "@@NOUVEAU_SUPER_AGENT" : "@@NOUVEL_AGENT", "proposition non soumise",
                            "Proposition de " + kindWord + " « " + (a.name.empty() ? std::string("?") : a.name) +
                                " » non soumise : " + why + ".");
            addLog(&h, "Proposition de " + kindWord + " écartée (" + (a.name.empty() ? std::string("sans nom") : a.name) +
                           ") : " + util::firstLine(why, 120));
            continue;
        }
        ++count;
        if (a.super) ++supers;
        pendingAgents.push_back(a);
        qs.push_back(agentQuestion(a));
        addLog(&h, "L'orchestrateur propose un " + std::string(a.super ? "chef d'équipe" : "nouvel agent") + " : « " + a.name +
                       " » (en attente de votre accord).",
               true);
    }
    changed = true;
    return qs;
}

std::string Orchestrator::resolveAgentProposals(OrchestratorHost& h, const std::string& answer) {
    if (pendingAgents.empty()) return {};
    // Précisions libres jointes à la réponse : gardées dans la fiche de l'agent créé (s'il est seul en jeu).
    std::string extra;
    for (const std::string& l : util::splitLines(answer))
        if (util::startsWith(util::trim(l), "Précisions :")) extra = util::trim(util::trim(l).substr(std::string("Précisions :").size()));
    std::string r = "# Décision sur l'équipe\n";
    for (const NewAgent& a : pendingAgents) {
        if (answer.find(agentAcceptLabel(a.name)) != std::string::npos) {
            std::string notes = a.notes;
            if (!extra.empty() && pendingAgents.size() == 1 && util::trim(humanQuestion).empty())
                notes += "\n\n## Précisions de l'humain\n" + extra;
            std::string error;
            std::string created = h.createAgent(a.name, notes, error);
            if (!created.empty() && a.super) {
                settings.superAgents.push_back({created, a.team});
                std::string team;
                for (auto& m : a.team) team += (team.empty() ? "" : ", ") + m;
                r += "- **" + created + "** : super agent accepté et créé, il dirige " + team +
                     ". Confie-lui une MISSION (objectif + critère de fin) avec @@DELEGUER " + created + " ; tu recevras "
                     "son seul compte rendu de mission.\n";
                addLog(&h, "Chef d'équipe créé : « " + created + " » (dirige " + team + ").", true);
                h.onEvent("Nouveau chef d'équipe : « " + created + " »", true);
            } else if (!created.empty()) {
                r += "- **" + created + "** : accepté et créé (sa fiche est dans les notes de son thème). Tu peux lui "
                     "confier des tâches avec @@DELEGUER " + created + ".\n";
                addLog(&h, "Nouvel agent créé : « " + created + " ».", true);
                h.onEvent("Nouvel agent dans l'équipe : « " + created + " »", true);
            } else {
                r += "- **" + a.name + "** : accepté, mais la création a échoué (" + error +
                     "). Poursuis avec l'équipe actuelle ou propose un autre nom.\n";
                addLog(&h, "Création de l'agent « " + a.name + " » impossible : " + error, true);
            }
        } else if (answer.find(agentRefuseLabel(a.name)) != std::string::npos) {
            r += "- **" + a.name + "** : refusé par l'humain. Répartis ce travail sur les agents existants ; ne repropose "
                 "pas cet agent sans élément nouveau.\n";
            addLog(&h, "Agent « " + a.name + " » refusé.");
        } else {
            r += "- **" + a.name + "** : ni accepté ni refusé — l'agent n'est PAS créé. Si l'humain a apporté des "
                 "précisions, révise ta proposition en conséquence et soumets-la de nouveau (@@NOUVEL_AGENT) ; sinon "
                 "poursuis avec l'équipe actuelle. La création d'un agent exige toujours son accord explicite.\n";
            addLog(&h, "Agent « " + a.name + " » : précisions demandées, proposition à réviser.");
        }
    }
    pendingAgents.clear();
    changed = true;
    return r + "\n";
}

void Orchestrator::askHuman(OrchestratorHost& h, const std::string& rawQuestion, const std::vector<HumanQuestion>& qs,
                            const std::string& logExtra) {
    state = OrchState::WaitingHuman;
    humanQuestion = rawQuestion;
    questions = qs;
    ++questionSeq;
    ParticipantStatus st = h.status(brainConvId);
    brainTurnsAtSend_ = st.turns;
    brainCostAtSend_ = st.costUsd;
    if (!rawQuestion.empty() || pendingAgents.empty())
        addLog(&h, "Question pour vous : " + util::firstLine(qs.empty() ? rawQuestion : qs[0].text, 150) + logExtra, true);
    changed = true;
}

void Orchestrator::pause(const std::string& reason) {
    if (!running()) return;
    if (state != OrchState::UsagePause) resumeState_ = state;
    state = OrchState::Paused;
    pauseReason = reason;
    cyclePause_ = false;
    pausedDirectivesTurn_ = -1;
    addLog(nullptr, "Pause : " + reason, true);
}

std::string Orchestrator::pauseReasonAt(int64_t now) const {
    std::string s = pauseReason;
    size_t at = s.find(kRemaining);
    if (at == std::string::npos) return s;
    std::string left = pauseDeadline > now ? util::countdown(pauseDeadline - now) : std::string("quelques instants");
    return s.replace(at, std::char_traits<char>::length(kRemaining), left);
}

void Orchestrator::limitReached(OrchestratorHost& h, const std::string& win) {
    if (!running() && state != OrchState::Paused) return;
    const int64_t now = h.now();
    if (state == OrchState::UsagePause && usageWindow_ == win && limitUntil_ > now) return;  // déjà en pause pour ça
    int64_t r = h.resetsAt(win);
    limitUntil_ = r > now ? r + 30 : now + 600;  // réinitialisation inconnue : nouvel essai dans 10 min
    if (state == OrchState::Paused) return;      // pause manuelle : elle reste manuelle
    if (state != OrchState::UsagePause) resumeState_ = state;
    state = OrchState::UsagePause;
    usageWindow_ = win;
    std::string w = win == "seven_day" ? "quota hebdomadaire" : "limite de 5 h";
    pauseDeadline = limitUntil_;  // réinitialisation inconnue : nouvel essai dans 10 min, décomptés aussi
    pauseReason = "limite du compte atteinte (" + w + ") : reprise automatique dans " + kRemaining;
    changed = true;
    addLog(&h, "Pause : " + pauseReasonAt(now), true);
}

void Orchestrator::stop() {
    if (state == OrchState::Idle) return;
    state = OrchState::Idle;
    cyclePause_ = false;
    pausedDirectivesTurn_ = -1;
    pauseReason.clear();
    pauseNote.clear();
    pauseUntil = 0;
    limitUntil_ = 0;
    questions.clear();
    pendingAgents.clear();
    addLog(nullptr, "Orchestration arrêtée.", true);
}

void Orchestrator::resume(OrchestratorHost& h) {
    if (state != OrchState::Paused && state != OrchState::UsagePause) return;
    // Refaite à chaque reprise, automatique comprise : refusée, l'orchestration reste en pause avec la raison.
    if (std::string why = h.launchRefusal(); !why.empty()) {
        state = OrchState::Paused;
        pauseReason = why;
        changed = true;
        addLog(&h, why, true);
        return;
    }
    OrchState to = resumeState_;
    rulesDue_ = true;
    draining_ = false;
    cyclePause_ = false;
    std::string waiting = pausedDirectivesTurn_ >= 0 ? pausedDirectives_ : std::string();
    pausedDirectivesTurn_ = -1;
    pausedDirectives_.clear();
    resumeOnLaunch = false;
    limitUntil_ = 0;  // reprise (automatique ou à la main) : la limite sera de nouveau signalée si elle tient
    if (to != OrchState::Working && to != OrchState::WaitingHuman) to = OrchState::Thinking;
    pauseReason.clear();
    if (!exhausted()) finalRequested_ = false;  // budget relevé : on repart normalement
    // Conversation du cerveau perdue (identifiant vide ou fichier disparu) : une neuve prend la suite, avec le rappel de
    // l'objectif et l'état des tâches. Sans cela chaque « Reprendre » retombait aussitôt en pause.
    if (brainConvId.empty() || !h.ensureOpen(brainConvId)) {
        if (std::string id = h.openBrain(brainConvId, brainPrompt(h.projectDir()), brainTools(), brainAllowRules(h.projectDir()), brainDirs(h.projectDir())); !id.empty()) {
            brainConvId = id;
            brainRefresh_ = true;
            brainRotating_ = false;
            ParticipantStatus st = h.status(id);
            brainTurnsAtSend_ = brainSeenTurns_ = st.turns;
            brainCostAtSend_ = st.costUsd;
            addLog(&h, "Conversation de l'orchestrateur introuvable : une nouvelle prend la suite.", true);
        }
    }
    reviveTasks(h);
    absorbUntracked(h);  // usage consommé ailleurs pendant la pause : il ne revient pas à l'orchestration
    state = to;
    changed = true;
    addLog(&h, "Reprise.", true);
    // Travail confié pendant la pause (tickPaused) : il part maintenant. Sans cela, seule la DERNIÈRE réponse du
    // cerveau était relue (brainChatReply), et des directives suivies d'une simple discussion étaient perdues.
    if (to == OrchState::Working && !waiting.empty()) {
        ParticipantStatus st = h.status(brainConvId);
        brainTurnsAtSend_ = brainSeenTurns_ = st.turns;
        brainCostAtSend_ = st.costUsd;
        addLog(&h, "Travail confié pendant la pause : envoyé à l'équipe.");
        handleBrainAnswer(h, waiting);
        return;
    }
    if (to == OrchState::Thinking) {
        ParticipantStatus st = h.status(brainConvId);
        if (!st.exists) {
            pauseFrom(OrchState::Thinking, "conversation de l'orchestrateur introuvable", &h);
            return;
        }
        if (!pauseNote.empty()) {  // fin d'une pause décidée par l'orchestrateur : il reprend son plan
            snapshotQuota(h);
            std::string msg = resumeAfterPauseMessage();
            pauseNote.clear();
            pauseUntil = 0;
            if (!st.busy) sendBrain(h, msg);
        } else if (!st.busy && (st.turns <= brainTurnsAtSend_ || brainResend_)) {
            brainResend_ = false;
            // Le dernier message n'a pas obtenu de réponse (fermeture, plantage…) : on le renvoie.
            std::string msg = lastBrainMessage_.empty() ? "Reprends là où tu en étais et donne tes directives." : lastBrainMessage_;
            const std::string tag = "_(Reprise après interruption";
            if (!util::startsWith(msg, tag))
                msg = tag + " : ce message a peut-être déjà été traité en partie. Vérifie l'état du dépôt avant d'agir.)_\n\n" + msg;
            if (std::string j = jobsSection(h.now(), true); !j.empty()) msg += "\n\n" + j;
            snapshotQuota(h);
            sendBrain(h, msg);
        }
    }
}

void Orchestrator::addCyclesAndResume(OrchestratorHost& h, int extra) {
    if (state != OrchState::Paused) return;
    settings.maxCycles = extra <= 0 ? 0 : std::max(cycle, settings.maxCycles) + extra;
    addLog(&h, settings.maxCycles == 0 ? std::string("Étapes : plus de limite.")
                                       : "Étapes : limite portée à " + std::to_string(settings.maxCycles) + ".",
           true);
    resume(h);
}

// Tâches en vol (les agents travaillent aussi pendant que le cerveau réfléchit ou attend une réponse) : conversations
// rouvertes ; une tâche dont le tour n'a pas abouti (processus disparu) repart via dispatch.
void Orchestrator::reviveTasks(OrchestratorHost& h) {
    for (auto& t : tasks) {
        if (!t.sent || t.done || t.viaLocal || !t.stopNote.empty()) continue;
        h.ensureOpen(t.convId);
        if (t.mission && t.awaiting) continue;  // super agent : son tour est lu, il attend sa sous-équipe
        ParticipantStatus st = h.status(t.convId);
        if (!st.busy && st.turns <= t.turnsAtSend) t.sent = false;
    }
}

double Orchestrator::pauseLimit(const std::string& window) const {
    if (window == "seven_day") return settings.weeklyPause;
    double limit = settings.usagePause;
    if (settings.localModes.mode == EconomyMode::UltraLow)
        limit = (settings.localModes.ultraLow.pacing.targetUsagePct - settings.localModes.ultraLow.pacing.safetyMarginPct) / 100.0;
    // Plafond commun à toutes les orchestrations : le plus bas des deux, sur la fenêtre de 5 h.
    if (commonCeiling_ > 0 && (limit <= 0 || commonCeiling_ < limit)) limit = commonCeiling_;
    return limit;
}

const char* Orchestrator::saturatedWindow(OrchestratorHost& h) {
    // Clé API : les fenêtres de 5 h et de la semaine sont celles de l'abonnement, elles ne limitent plus rien (la
    // dernière mesure reste affichée, et elle bloquait tout : vu sur AIDGE, quota hebdomadaire à 98 %).
    if (h.apiKeyBilling()) return nullptr;
    commonCeiling_ = h.commonCeiling("five_hour");
    for (const char* win : {"five_hour", "seven_day"}) {
        double limit = pauseLimit(win);
        if (limit <= 0) continue;
        int64_t r = h.resetsAt(win);
        if (r > 0 && h.now() > r) continue;  // mesure périmée : la fenêtre a été réinitialisée
        if (h.utilization(win) >= limit) return win;
    }
    return nullptr;
}

bool Orchestrator::usageOk(OrchestratorHost& h) {
    const char* win = saturatedWindow(h);
    if (!win) return true;
    const double limit = pauseLimit(win), u = h.utilization(win);
    const int64_t r = h.resetsAt(win);
    if (state != OrchState::UsagePause) resumeState_ = state;
    state = OrchState::UsagePause;
    usageWindow_ = win;
    std::string w = std::string(win) == "five_hour" ? "limite de 5 h" : "quota hebdomadaire";
    pauseDeadline = r > h.now() ? r : 0;
    pauseReason = w + " à " + pct(u) + " (limite " + pct(limit) + ") : reprise automatique à sa réinitialisation" +
                  (pauseDeadline ? std::string(" (dans ") + kRemaining + ")" : std::string());
    changed = true;
    addLog(&h, "Pause : " + pauseReasonAt(h.now()), true);
    return false;
}

bool Orchestrator::windowStale(int64_t currentResetsAt, int64_t now) const {
    if (windowResetsAt_ <= 0) return false;  // fenêtre jamais mesurée : rien à comparer
    return currentResetsAt > windowResetsAt_ + 60 || now > windowResetsAt_ + 30;
}

void Orchestrator::trackUsage(OrchestratorHost& h) {
    snapshotQuota(h);
    // Retenu à chaque image : la mesure arrive parfois après la fin du tour (voir usageWeight).
    if (const double w = busyWeight([&h](const std::string& id) { return h.status(id); }); w >= 0) teamWeight_ = w;
    double u = h.utilization("five_hour");
    if (u < 0) return;
    int64_t r = h.resetsAt("five_hour");
    if (windowBase < 0 || lastFiveHour_ < 0) {  // première mesure : l'usage de départ de la session est mémorisé
        if (windowBase < 0) beginWindow(u);
        lastFiveHour_ = u;
        if (r > 0) windowResetsAt_ = r;
        return;
    }
    if (windowResetsAt_ == 0 && r > 0) windowResetsAt_ = r;
    // Nouvelle session de 5 h : sa date de réinitialisation a changé, l'ancienne est passée (et l'usage a baissé),
    // ou forte chute. Une petite baisse n'est que du bruit (mesures reçues dans le désordre par plusieurs agents).
    bool newWindow = (windowResetsAt_ > 0 && r > windowResetsAt_ + 60) ||
                     (windowResetsAt_ > 0 && h.now() > windowResetsAt_ + 30 && u < lastFiveHour_ - 1e-9) ||
                     u < lastFiveHour_ - 0.20;
    if (newWindow) {
        beginWindow(u);  // nouveau départ : l'usage actuel de la session sert de référence
        windowResetsAt_ = r;
        lastFiveHour_ = u;
        // La fin de l'ancienne fenêtre n'a pas été vue : la mesure en cours repart, sinon elle serait trop basse.
        ratioAnchorUsage_ = usageSpent;
        ratioAnchorCost_ = ratioSeenCost_ = spentUsd;
        addLog(&h, "Limite de 5 h réinitialisée : budget renouvelé (" + pct(sessionAllowance()) + " de cette limite).");
        return;
    }
    if (u > lastFiveHour_ + 1e-9) {
        // Seule la consommation faite pendant que l'équipe travaille revient à l'orchestration ; le reste (vos
        // autres conversations, une mesure périmée corrigée au lancement…) réduit simplement ce qui reste.
        double d = u - lastFiveHour_;
        // Plusieurs équipes au travail : chacune n'en prend que sa part, le reste est « hors orchestration » pour elle.
        const double p = teamActive(h) ? std::clamp(h.usageShare(), 0.0, 1.0) : 0.0;
        usageSpent += d * p;
        windowSpent += d * p;
        windowBase += d * (1.0 - p);
        lastFiveHour_ = u;
        changed = true;
    }
    // u <= lastFiveHour_ : bruit de mesure, ignoré (on garde le maximum observé).
}

void Orchestrator::traceTask(OrchTask& t, const char* state) {
    if (taskHistoryFile.empty()) return;
    TaskRecord r;
    r.id = t.id;
    r.title = t.title.empty() ? taskHistoryTitle(t.task) : t.title;
    r.agent = t.agent;
    r.sentAt = t.sentAt;
    r.doneAt = t.doneAt;
    r.cycle = t.cycle;
    r.state = state ? state : !t.stopNote.empty() || !t.guardNote.empty() ? "interrompue" : t.failed ? "échec" : "réussie";
    for (auto& f : t.files) r.files.push_back(f.path);
    r.reportFile = t.reportFile;
    r.commit = t.commit;
    recordTask(taskHistoryFile, r);  // un échec d'écriture est sans conséquence : pas de nouvel essai à chaque tour
    t.traced = true;
    changed = true;
}

void Orchestrator::traceDoneTasks() {
    for (auto& t : tasks) {
        if (!t.done || t.integrating || t.verifying) t.traced = false;  // repartie : sa ligne sera remplacée
        else if (!t.traced) {
            traceTask(t);
            if (t.sent) quietSpent_ = false;  // du travail a avancé : une autre question peut être renvoyée
        }
    }
}

void Orchestrator::tick(OrchestratorHost& h) {
    syncAccess(h);
    noteStandingRules(h);
    tickQuiet(h);
    // En sortie, quel que soit le chemin pris : les tâches finies pendant ce passage sont notées.
    struct Trace {
        Orchestrator& o;
        ~Trace() {
            o.traceDoneTasks();
            o.learnRatio();
        }
    } trace{*this};
    // Installation neuve : l'abonnement n'est connu qu'après la première réponse de Claude.
    if (settings.budgetMode == "auto" && !subscription && state != OrchState::Idle && state != OrchState::Finished &&
        h.isSubscription()) {
        subscription = true;
        usageSpent = 0;
        lastFiveHour_ = h.utilization("five_hour");
        windowBase = -1;
        if (lastFiveHour_ >= 0) beginWindow(lastFiveHour_);
        addLog(&h, "Abonnement détecté : le budget devient une part de la limite de 5 h.", true);
    }
    // Passage à une clé API en cours de route (typiquement : quota de l'abonnement atteint) : le budget repasse en
    // dollars, compté à partir de maintenant. Sans cela, la pause du quota restait en place sous clé API et les
    // délégations données par le cerveau ne partaient jamais.
    if (settings.budgetMode == "auto" && subscription && state != OrchState::Idle && state != OrchState::Finished &&
        h.apiKeyBilling()) {
        subscription = false;
        costBaseline_ = spentUsd;
        finalRequested_ = false;
        changed = true;
        addLog(&h, "Facturation par clé API : les limites de l'abonnement ne s'appliquent plus ; budget compté en dollars"
                   " à partir de maintenant" +
                       (settings.maxCostUsd > 0 ? " (limite " + util::formatUsd(settings.maxCostUsd) + ")" : std::string()) +
                       ".",
               true);
    }
    commonCeiling_ = h.commonCeiling("five_hour");
    collectStopped(h);
    syncRepoDir(h);
    if (state != OrchState::Idle) tickIsolation(h);
    tickPush(h);
    tickConfirm(h);
    tickCi(h);
    tickJobs(h);
    if (state != OrchState::Idle && state != OrchState::Finished) trackUsage(h);
    refreshGrant(h);
    if (state != OrchState::Idle && state != OrchState::Finished) tickPacer(h);
    else if (state == OrchState::Finished && subscription) absorbUntracked(h);  // affichage et reprise à jour
    // « Laisser finir » : en pause, les tâches en cours sont relevées (et intégrées) à mesure qu'elles se terminent ;
    // rien ne part. Leurs comptes rendus iront à l'orchestrateur à la reprise.
    if (state == OrchState::Paused && draining_) {
        collectTasks(h);
        if (tasksWorking() == 0 && (brainConvId.empty() || !h.status(brainConvId).busy)) {
            draining_ = false;
            changed = true;
            addLog(&h, "Les agents ont fini leur tâche : orchestration en pause (Reprendre pour continuer).", true);
        }
    }
    noteDeliveryWait(h);
    // L'équipe avance indépendamment du cerveau : on relève les tâches terminées et on envoie celles en file,
    // qu'il réfléchisse, attende une réponse humaine ou attende les agents.
    if (canDispatch()) {
        if (reviveOnTick_) {
            reviveOnTick_ = false;
            reviveTasks(h);
        }
        collectTasks(h);
        dispatch(h);
        pumpMissions(h);  // comptes rendus de sous-équipe vers les super agents
    }
    // Message au cerveau en attente de son récap (rotation) : il part dès que la nouvelle conversation est prête.
    if (state == OrchState::Thinking && !pendingBrain_.empty()) {
        std::string m = pendingBrain_;
        sendBrain(h, m);
        return;
    }
    switch (state) {
        case OrchState::Thinking: tickThinking(h); break;
        case OrchState::Working: tickWorking(h); break;
        case OrchState::Finished: tickFinished(h); break;
        case OrchState::Paused: tickPaused(h); break;
        case OrchState::WaitingHuman: {
            if (lead_ == Lead::Answers) {
                if (leadAskedAt_ == 0) leadAskedAt_ = h.now();  // application relancée : le délai repart
                if (quiet(h.now()) || h.now() - leadAskedAt_ >= kOpenWaitSeconds) {
                    addLog(&h, "Pas de réponse aux questions : l'agent commence et choisit lui-même.", true);
                    startAnswered(h, "");
                }
                break;
            }
            // Réponse donnée directement dans la conversation de l'orchestrateur.
            ParticipantStatus st = h.status(brainConvId);
            if (st.exists && !st.busy && st.turns > brainTurnsAtSend_) {
                addBrainCost(st.costUsd - brainCostAtSend_);
                Directives rd = parseDirectives(st.lastText);
                if (onlyInterrupts(rd)) {  // interruption décidée en discutant : la question reste posée
                    applyInterrupts(h, rd);
                    for (auto& jr : rd.jobs) startJob(h, jr);
                    absorbAccess(h, rd);
                    brainTurnsAtSend_ = brainSeenTurns_ = st.turns;
                    brainCostAtSend_ = st.costUsd;
                    break;
                }
                // @@ATTENDRE compte ici : le cerveau a pris la réponse (« C'est noté… ») et attend l'équipe. Sans cela,
                // la question restait affichée alors qu'il y avait répondu (vu sur Harvest : « Réponse 1 » ignorée).
                if (!hasDirectives(rd) && !rd.wait) {
                    applyBrainSwitch(h, rd);
                    // Simple discussion (une précision, une question de votre part) : la question reste posée.
                    brainTurnsAtSend_ = brainSeenTurns_ = st.turns;
                    brainCostAtSend_ = st.costUsd;
                    changed = true;
                    break;
                }
                if (!humanQuestion.empty()) qaHistory.push_back({h.now(), humanQuestion, "(répondu dans la conversation)"});
                humanQuestion.clear();
                questions.clear();
                addLog(&h, "Vous avez répondu : l'orchestrateur reprend.");
                handleBrainAnswer(h, st.lastText);
            } else
                nudgeQuiet(h);
            break;
        }
        case OrchState::UsagePause: {
            // Clé API en service : les quotas de l'abonnement (fenêtres, budget de la session, refus « limite
            // atteinte ») ne bloquent plus. Seule la pause décidée par l'orchestrateur lui-même reste. (Vu sur
            // AIDGE : passage à la clé API, « tu peux reprendre », le cerveau délègue… et rien ne partait.)
            if (usageWindow_ != "brain" && h.apiKeyBilling()) {
                limitUntil_ = 0;
                state = OrchState::Paused;
                addLog(&h, "Facturation par clé API : la pause liée au forfait de l'abonnement est levée.", true);
                resume(h);
                break;
            }
            // Directives données en discutant pendant la pause : gardées, appliquées par resume() (comme en Paused).
            // Avant, elles n'étaient ni signalées ni gardées.
            tickPaused(h);
            if (usageWindow_ == "brain") {  // pause décidée par l'orchestrateur : reprise à la session suivante
                int64_t r = h.resetsAt("five_hour");
                if (pauseUntil == 0 && r > h.now()) pauseUntil = r, changed = true;
                bool reset = pauseUntil > 0 && (h.now() > pauseUntil + 30 || r > pauseUntil + 60 ||
                                                windowResetsAt_ > pauseUntil + 60);
                if (reset) {
                    state = OrchState::Paused;
                    addLog(&h, "Limite de 5 h réinitialisée : l'orchestrateur reprend après sa pause.", true);
                    resume(h);
                }
                break;
            }
            if (usageWindow_ == "budget") {
                int64_t r = h.resetsAt("five_hour");
                if (!exhausted() || (r > 0 && h.now() > r + 30)) {
                    if (exhausted()) {  // session réinitialisée, mesure pas encore reçue
                        beginWindow(0);
                        lastFiveHour_ = 0;
                        windowResetsAt_ = 0;
                    }
                    state = OrchState::Paused;
                    addLog(&h, "Limite de 5 h réinitialisée : l'orchestration reprend.");
                    resume(h);
                }
                break;
            }
            std::string win = usageWindow_.empty() ? "five_hour" : usageWindow_;
            if (limitUntil_ > 0) {  // refus « limite atteinte » reçu : la mesure peut être périmée, on attend la date
                if (h.now() < limitUntil_) break;
                limitUntil_ = 0;
                state = OrchState::Paused;
                addLog(&h, "Limite du compte réinitialisée : l'orchestration reprend.");
                resume(h);
                break;
            }
            double limit = pauseLimit(win);
            double u = h.utilization(win);
            int64_t r = h.resetsAt(win);
            if (limit <= 0 || u < limit || (r > 0 && h.now() > r + 30)) {
                state = OrchState::Paused;  // passe par resume() : renvoie ce qui doit l'être
                addLog(&h, "Limite d'usage levée.");
                resume(h);
            }
            break;
        }
        default: break;
    }
}

void Orchestrator::tickThinking(OrchestratorHost& h) {
    ParticipantStatus st = h.status(brainConvId);
    if (!st.exists) {
        pauseFrom(OrchState::Thinking, "la conversation de l'orchestrateur a été fermée", &h);
        return;
    }
    if (st.needsHuman && !brainHumanNotified_) {
        brainHumanNotified_ = true;
        addLog(&h, "L'orchestrateur attend votre autorisation (voir sa conversation).", true);
    }
    if (st.busy) return;
    if (st.turns > brainTurnsAtSend_) {
        addBrainCost(st.costUsd - brainCostAtSend_);
        handleBrainAnswer(h, st.lastText);
        return;
    }
    pauseFrom(OrchState::Thinking, "le processus de l'orchestrateur s'est arrêté avant de répondre", &h);
}

bool Orchestrator::brainChatReply(OrchestratorHost& h) {
    ParticipantStatus st = h.status(brainConvId);
    if (!st.exists || st.busy) return false;
    if (brainSeenTurns_ < 0 || st.turns < brainSeenTurns_) {  // ancienne sauvegarde ou conversation remplacée
        brainSeenTurns_ = st.turns;
        return false;
    }
    if (st.turns == brainSeenTurns_) return false;
    addBrainCost(st.costUsd - brainCostAtSend_);
    brainCostAtSend_ = st.costUsd;
    brainSeenTurns_ = st.turns;
    changed = true;
    Directives cd = parseDirectives(st.lastText);
    if (!hasDirectives(cd)) {  // simple discussion : l'équipe continue
        applyBrainSwitch(h, cd);
        return false;
    }
    addLog(&h, "Consignes données pendant votre discussion avec l'orchestrateur.");
    brainTurnsAtSend_ = st.turns;
    handleBrainAnswer(h, st.lastText);
    return true;
}

// En pause, vous discutez avec l'orchestrateur et il confie du travail : rien ne part (c'est la pause), mais cela
// doit se voir — vu sur Harvest : plafond de cycles atteint, « Je fais ajouter ces principes » dans la discussion, et
// aucun agent ne bougeait. brainSeenTurns_ n'avance pas : resume() relira cette réponse et appliquera ses directives.
void Orchestrator::tickPaused(OrchestratorHost& h) {
    if (draining_ || brainConvId.empty()) return;
    ParticipantStatus st = h.status(brainConvId);
    if (!st.exists || st.busy || st.turns <= pausedDirectivesTurn_) return;
    if (st.turns <= std::max(brainSeenTurns_, brainTurnsAtSend_)) return;
    if (!hasDirectives(parseDirectives(st.lastText))) return;
    pausedDirectivesTurn_ = st.turns;
    pausedDirectives_ = st.lastText;  // gardé : une réponse suivante sans directive ne doit pas les faire oublier
    changed = true;
    addLog(&h, std::string("L'orchestrateur a confié du travail, mais l'orchestration est en pause") +
                   (cyclePause_ ? " (plus aucune étape disponible)" : "") + " : rien ne partira avant la reprise.",
           true);
}

// Orchestration terminée, mais vous continuez à discuter avec l'orchestrateur. S'il répond par une question
// (@@HUMAIN) ou confie du travail (@@DELEGUER), l'orchestration reprend du service ; sinon ce n'est qu'une discussion
// (un nouveau @@TERMINE met simplement le bilan à jour).
void Orchestrator::tickFinished(OrchestratorHost& h) {
    if (brainConvId.empty()) return;
    ParticipantStatus st = h.status(brainConvId);
    if (!st.exists || st.busy || st.turns <= brainTurnsAtSend_) return;
    addBrainCost(st.costUsd - brainCostAtSend_);
    Directives d = parseDirectives(st.lastText);
    if (!d.needHuman && d.delegations.empty() && d.localTasks.empty() && d.localTaskErrors.empty() &&
        d.access.empty()) {
        if (d.push) startPush(h, d.pushNote);
        applyBrainSwitch(h, d);
        applyInterrupts(h, d);
        for (auto& jr : d.jobs) startJob(h, jr);
        brainTurnsAtSend_ = brainSeenTurns_ = st.turns;
        brainCostAtSend_ = st.costUsd;
        if (d.finished && !util::trim(d.summary).empty()) finalSummary = d.summary;
        changed = true;
        return;
    }
    addLog(&h, "Vous avez repris la discussion avec l'orchestrateur : l'orchestration reprend.", true);
    nudges_ = 0;
    state = OrchState::Thinking;
    handleBrainAnswer(h, st.lastText);
}

void Orchestrator::absorbAccess(OrchestratorHost& h, const Directives& d) {
    if (d.access.empty()) return;
    std::vector<std::string> readable = brainDirs(h.projectDir());
    readable.push_back(h.projectDir());
    for (const AccessAsk& a : d.access)
        if (access.request(a, readable, userHome()))
            addLog(&h, "Accès en lecture demandé : " + access.entries.back().path, true);
    changed = true;
}

bool Orchestrator::awaitsAccess() const {
    return state == OrchState::Working && access.hasPending() && tasksInFlight() == 0 && jobsRunning() == 0;
}

bool Orchestrator::decideAccess(OrchestratorHost& h, int id, AccessState choice) {
    std::string path;
    for (const AccessEntry& e : access.entries)
        if (e.id == id) path = e.path;
    const bool ok = access.decide(id, choice);
    if (ok) accessDecided_ = true;
    changed = true;
    if (!path.empty())
        addLog(&h, (!ok ? "Accès non accordé (demande dépassée) : "
                    : choice == AccessState::Refused ? "Vous avez refusé la lecture de "
                    : choice == AccessState::Always ? "Lecture autorisée pour ce projet : "
                                                    : "Lecture autorisée pour cet objectif : ") + path,
               true);
    return ok;
}

void Orchestrator::syncAccess(OrchestratorHost& h) {
    if (state == OrchState::Finished || state == OrchState::Idle) access.endObjective();
    const bool due = access.dirty && !brainConvId.empty() && !h.status(brainConvId).busy;
    const bool open = due && h.ensureOpen(brainConvId);
    if (open) access.recheck();
    for (const std::string& n : access.notices) addLog(&h, n, true), changed = true;
    access.notices.clear();
    if (!due) return;
    // Conversation disparue : pas de nouvel essai à chaque image, le prochain message au cerveau pose les réglages.
    access.dirty = false;
    changed = true;
    if (open) h.openBrain(brainConvId, brainPrompt(h.projectDir()), brainTools(), brainAllowRules(h.projectDir()), brainDirs(h.projectDir()));
}

void Orchestrator::applyBrainSwitch(OrchestratorHost& h, const Directives& d) {
    if (!d.brainSwitch) return;
    if (!settings.brainSelfModel) {
        refuseDirective(h, "@@CERVEAU", "modèle fixé par l'humain",
                        "@@CERVEAU ignoré : ton modèle est fixé par l'humain pour cette orchestration.");
        return;
    }
    const bool top = settings.excellence();
    std::string& model = top ? excellenceBrainModel : settings.brainModel;
    std::string& effort = top ? excellenceBrainEffort : settings.brainEffort;
    const std::string current = top ? brainModelNow() : settings.brainModel;
    const std::string currentEffort = top ? brainEffortNow() : settings.brainEffort;
    std::string m = d.brainModel.empty() ? current : effectiveModel(d.brainModel);
    std::string e = d.brainEffort.empty() ? currentEffort : clampEffort(d.brainEffort, settings.maxEffort);
    if (m.empty() && top) return;  // rien d'utilisable : le prochain envoi met en pause
    if (m == current && e == currentEffort) return;
    model = m;
    effort = e;
    changed = true;
    addLog(&h, "Orchestrateur : passe sur " + (m.empty() ? std::string("le modèle par défaut") : m) +
                   (e.empty() ? std::string() : " · " + e) +
                   (d.brainSwitchNote.empty() ? std::string() : " — " + util::firstLine(d.brainSwitchNote, 100)) + ".",
           true);
}

void Orchestrator::handleBrainAnswer(OrchestratorHost& h, const std::string& text) {
    Directives d = parseDirectives(text);
    changed = true;
    applyBrainSwitch(h, d);
    if (d.push) startPush(h, d.pushNote);
    const int inFlightBefore = tasksInFlight();
    applyInterrupts(h, d);
    for (auto& jr : d.jobs) startJob(h, jr);
    absorbLocalTasks(h, d);
    absorbAccess(h, d);
    brainSeenTurns_ = h.status(brainConvId).turns;
    // Propositions restées sans décision par le formulaire (l'humain a répondu dans la conversation) : caduques.
    for (auto& a : pendingAgents)
        refuseDirective(h, "@@NOUVEL_AGENT", "restée sans décision",
                        "Proposition d'agent « " + a.name + " » restée sans décision (l'humain a répondu dans la "
                        "conversation) : rien n'a été créé ; soumets-la de nouveau si elle reste utile.");
    pendingAgents.clear();
    // Nouveaux agents : jamais créés d'office. Chaque proposition devient une question pour l'humain.
    std::vector<HumanQuestion> agentQs = proposeAgents(h, d.newAgents);
    if (!agentQs.empty() && !d.needHuman) {
        // Rien d'autre à trancher : les tâches confiées aux agents existants partent, l'humain décide pendant ce temps.
        if (d.finished && !util::trim(d.summary).empty()) finalSummary = d.summary;
        nudges_ = 0;
        if (!d.delegations.empty()) delegate(h, d.delegations);
        askHuman(h, "", agentQs, "");
        return;
    }
    if (!agentQs.empty()) d.questions.insert(d.questions.end(), agentQs.begin(), agentQs.end());
    // « J'ai fini… voulez-vous en plus … ? » : la question l'emporte (le bilan est gardé), sinon elle serait perdue.
    if (d.finished && d.needHuman && !util::trim(d.summary).empty()) finalSummary = d.summary;
    // « Terminé » avec une demande d'accès dans la même réponse : la suite dépend de sa réponse.
    const bool accessOpen = !d.access.empty() && (access.hasPending() || !access.replies.empty());
    if (d.finished && accessOpen && !util::trim(d.summary).empty()) finalSummary = d.summary;
    if (d.finished && !d.needHuman && !accessOpen) {
        state = OrchState::Finished;
        finalSummary = d.summary;
        {  // la réponse est traitée : tickFinished ne doit pas la relire
            ParticipantStatus st = h.status(brainConvId);
            brainTurnsAtSend_ = st.turns;
            brainCostAtSend_ = st.costUsd;
        }
        addLog(&h, "Objectif atteint : " + util::firstLine(d.summary, 150), true);
        if (LocalLane* lane = h.localLane(); lane && lane->stats() && settings.localModes.active()) {
            RunSummary rs = summarize(lane->stats()->since(runStartedAt));
            if (rs.tasksSucceeded > 0)
                addLog(&h, "Bilan " + std::string(economyModeLabel(settings.localModes.mode)) + " : " +
                               std::to_string(rs.tasksSucceeded) + " tâche(s) typée(s) réussie(s), dont " +
                               std::to_string(rs.tasksSucceededLocally) + " en local (" +
                               std::to_string((int)(rs.localShare() * 100 + 0.5)) + " %).",
                       true);
        }
        if (int n = tasksInFlight(); n > 0)
            addLog(&h, std::to_string(n) + " tâche(s) encore en cours ou en file : celles déjà lancées se terminent dans "
                       "leur conversation.");
        recapTeam(h, "objectif atteint");
        return;
    }
    if (d.needHuman) {
        // Les tâches écrites avec la question partent tout de suite, l'humain décide pendant ce temps : le cerveau les
        // croit lancées (« en parallèle, je vous demande… »). Avant, elles étaient jetées et le cerveau attendait des
        // comptes rendus qui ne venaient jamais (vu sur Harvest : « 01 est en train d'écrire les contrats », aucun agent).
        nudges_ = 0;
        if (!d.delegations.empty()) delegate(h, d.delegations);
        askHuman(h, d.question, d.questions, d.delegations.empty() ? "" : " (ses délégations partent pendant ce temps)");
        return;
    }
    if (d.pause) {
        nudges_ = 0;
        brainPause(h, d.pauseNote);
        return;
    }
    // Directives restées sans effet, répétées : l'utilisateur tranche au lieu d'une boucle.
    const auto repeated = [&](const char* what) {
        if (++nudges_ <= 2) return false;
        HumanQuestion q;
        q.title = q.text = std::string("L'orchestrateur ") + what + ". Que doit-il faire ?";
        askHuman(h, q.text, {q}, "");
        return true;
    };
    // Rien à attendre : le motif part aussitôt, sauf budget ou étapes épuisés (tickWorking s'en charge alors).
    const auto reportNow = [&] {
        if (tasksInFlight() == 0 && !exhausted() && (settings.maxCycles <= 0 || cycle < settings.maxCycles) && usageOk(h))
            sendReport(h, false);
    };
    // Propositions toutes écartées d'office (plafond, nom pris…), interruption sans rien à interrompre, publication qui
    // n'attend pas l'utilisateur : le motif part avec un compte rendu.
    // Un envoi en cours d'examen avance : il n'est pas compté. S'il échoue à l'examen ou n'a rien à envoyer, c'est alors
    // qu'il compte (publishFail, publishReady) ; après trois demandes perdues ainsi, équipe au repos, la suivante compte.
    const bool pushAdvances = publish_.state == PublishState::Pending || publish_.state == PublishState::Sending ||
                              (publish_.state == PublishState::Checking &&
                               (nudges_ <= 2 || tasksInFlight() > 0 || jobsRunning() > 0));
    if (d.delegations.empty() && (!d.newAgents.empty() || (!d.interrupts.empty() && inFlightBefore == 0 && jobsRunning() == 0) ||
                                  (d.push && !pushAdvances))) {
        state = OrchState::Working;
        if (!repeated("répète des directives sans effet") && !d.newAgents.empty()) reportNow();
        return;
    }
    if (d.delegations.empty() && (accessOpen || access.hasPending())) {
        state = OrchState::Working;
        // Seule une demande qui attend l'utilisateur justifie d'oublier les relances. Des réponses toutes données
        // d'office attendent l'équipe si elle travaille ; sinon elles repartent, deux fois au plus.
        if (access.hasPending()) nudges_ = 0;
        else if (tasksInFlight() == 0 && jobsRunning() == 0) repeated("redemande des accès impossibles");
        return;
    }
    if (d.delegations.empty() && !d.interrupts.empty() && tasksInFlight() == 0 && jobsRunning() == 0) {
        // @@INTERROMPRE seul (tâches en file annulées, plus rien en cours) : le compte rendu suivant part aussitôt.
        nudges_ = 0;
        state = OrchState::Working;
        return;
    }
    if (d.delegations.empty() && (tasksInFlight() > 0 || jobsRunning() > 0)) {
        // @@ATTENDRE (ou rien) alors que des agents ou des tâches de fond travaillent encore : on attend leurs résultats.
        nudges_ = 0;
        state = OrchState::Working;
        addLog(&h, tasksInFlight() > 0 ? "L'orchestrateur attend les comptes rendus des agents encore au travail."
                                       : "L'orchestrateur attend la fin des tâches de fond.");
        return;
    }
    // @@ATTENDRE admis tant qu'une publication peut avancer ou a une nouvelle à transmettre.
    if (d.delegations.empty() && d.wait && !d.push && (*publishStage() || publishNews())) {
        nudges_ = 0;
        state = OrchState::Working;
        publishAwaited_ = true;
        if (publishNews()) return;
        addLog(&h, publish_.ci.state == CiState::Watching ? std::string("L'orchestrateur attend le résultat des tests en ligne.")
                                                          : "L'orchestrateur patiente. " + std::string(publishStage()) + ".");
        return;
    }
    if (d.delegations.empty() && d.push) {
        // Demande à l'examen : le compte rendu suivant (avec son sort) part dès qu'il est connu. Le compte n'est remis à
        // zéro que par ce sort : une demande sans suite, redite sans fin, finit ainsi devant l'utilisateur.
        state = OrchState::Working;
        return;
    }
    if (d.delegations.empty()) {
        friction(h, "sans_directive", "cerveau", "", "réponse sans directive", text);
        if (++nudges_ > 2) {
            HumanQuestion q;
            q.title = q.text = "L'orchestrateur ne donne plus de consignes. Que doit-il faire ?";
            askHuman(h, q.text, {q}, "");
            return;
        }
        addLog(&h, "Réponse sans consigne : relance de l'orchestrateur.");
        sendBrain(h, std::string("Ta réponse ne contient aucune directive") +
                         (d.wait ? " exploitable : plus aucun agent ni tâche de fond ne travaille, @@ATTENDRE n'attendrait rien" : "") +
                         ". Termine par un bloc @@DELEGUER <agent> … @@FIN, @@HUMAIN … @@FIN ou @@TERMINE … @@FIN "
                         "(voir le protocole).");
        return;
    }
    // Aucune tâche recevable (agent inconnu, tâche refusée) : compté comme une réponse sans effet.
    if (delegate(h, d.delegations)) nudges_ = 0;
    else if (!repeated("ne confie que des tâches impossibles")) reportNow();
}

double Orchestrator::cloudSecondsFor(const std::string& type) const {
    // Référence de max_slowdown : la durée réelle des tâches d'agents (même type d'abord, sinon toutes).
    auto it = cloudDurations_.find(type);
    if (it != cloudDurations_.end() && it->second.second > 0) return it->second.first / it->second.second;
    double sum = 0;
    int n = 0;
    for (auto& [k, v] : cloudDurations_) sum += v.first, n += v.second;
    return n > 0 ? sum / n : -1;
}

void Orchestrator::recordClaudeAttempt(OrchestratorHost& h, const OrchTask& t, bool success) {
    int64_t end = t.doneAt > 0 ? t.doneAt : h.now();
    if (t.sentAt <= 0 || end < t.sentAt) return;
    if (success) {
        auto& d = cloudDurations_[t.localType];
        d.first += (double)(end - t.sentAt);
        d.second += 1;
    }
    LocalLane* lane = h.localLane();
    if (!lane || !lane->stats() || !settings.localModes.active()) return;
    AttemptRecord r;
    r.time = end;
    r.mode = economyModeId(settings.localModes.mode);
    r.taskId = t.localId;
    r.taskType = t.localType;
    r.executor = "claude:" + (t.model.empty() ? std::string("défaut") : t.model);
    r.attempt = t.localAttempts + std::max(1, t.claudeAttempts);
    r.success = success;
    r.seconds = (double)(end - t.sentAt);
    r.usageBefore = t.usageAtSend;
    r.usageAfter = h.utilization("five_hour");
    r.inTokens = t.cacheRead + t.cacheWrite;
    r.outTokens = t.output;
    r.costUsd = t.cost;
    lane->stats()->append(r);
}

bool Orchestrator::routeLocal(OrchestratorHost& h, OrchTask& t) {
    t.localTried = true;
    changed = true;
    const LocalModesSettings& lm = settings.localModes;
    if (lm.mode != EconomyMode::Slow) return false;  // ultra low : escalade (lot B10)
    LocalTask spec = LocalTask::fromJson(t.localSpec);
    LocalLane* lane = h.localLane();
    const std::string dir = h.projectDir();
    if (!lane || dir.empty()) {
        t.localRouting = "Claude (voie locale indisponible)";
        return false;
    }
    SlowInputs in;
    RoutingStats* stats = lane->stats();
    in.localRate = stats ? stats->successRate("local", spec.type) : -1;
    in.localSeconds = stats ? stats->typicalSeconds("local", spec.type) : -1;
    if (in.localSeconds < 0) in.localSeconds = lane->scheduler().estimatedDuration(spec.type);
    in.queueWaitSeconds = lane->scheduler().estimatedWait(h.now());
    in.cloudSeconds = cloudSecondsFor(spec.type);
    if (in.cloudSeconds <= 0 && stats) {  // aucune tâche d'agent mesurée : a priori du benchmark (Claude)
        for (const char* m : {"claude:sonnet", "claude:haiku"})
            if (double s = stats->typicalSeconds(m, spec.type); s > 0) {
                in.cloudSeconds = s;
                break;
            }
    }
    LocalTaskSpec packet;
    packet.id = spec.id;
    packet.type = spec.type;
    packet.goal = spec.goal;
    packet.interfaceText = spec.interfaceText;
    packet.projectDir = dir;
    packet.writable = spec.write;
    packet.readable = spec.read;
    packet.frozen = spec.frozen;
    packet.hiddenDir = lm.verification.hiddenTestsDir;
    in.packetTokens = estimateTokens(buildTaskPacket(packet, 1 << 30));
    for (auto& o : tasks)
        if (&o != &t && !o.done && std::find(o.localDeps.begin(), o.localDeps.end(), t.localId) != o.localDeps.end())
            in.criticalPath = true;
    in.serverDown = lane->server().down();
    SlowDecision dec = slowEligibility(spec, lm.slow, lane->llm(), in);
    if (!dec.local) {
        t.localRouting = "Claude : " + dec.reason;
        addLog(&h, "Tâche « " + t.localId + " » → Claude (" + dec.reason + ").");
        return false;
    }
    LaneTask lt;
    lt.spec = spec;
    lt.projectDir = dir;
    lt.mode = "slow";
    lt.maxAttempts = std::max(1, lm.slow.localAttempts);
    lt.reviewer = lm.slow.reviewer;
    lane->submit(t.localId, lt, h.now());
    t.viaLocal = true;
    t.sent = true;
    t.sentAt = h.now();
    t.model = lane->llm().model;
    t.localRouting = dec.reason;
    lastActiveAt_ = (double)h.now();
    addLog(&h, "⚙ Tâche « " + t.localId + " » → modèle local (" + dec.reason + ").");
    return true;
}

void Orchestrator::collectLocal(OrchestratorHost& h, OrchTask& t) {
    LocalLane* lane = h.localLane();
    if (!lane || !lane->has(t.localId)) {
        // Voie perdue (ClaudeDesk relancé) : la tâche repasse par le routage habituel.
        t.viaLocal = false;
        t.sent = false;
        t.localRouting = "Claude (voie locale interrompue)";
        changed = true;
        return;
    }
    LaneOutcome o;
    if (!lane->poll(t.localId, o)) return;
    changed = true;
    if (t.verifying) {  // tentative d'un agent Claude (escalade ultra low)
        t.verifying = false;
        t.viaLocal = false;
        bool ok = o.success;
        t.doneAt = h.now();
        recordClaudeAttempt(h, t, ok);
        double after = h.utilization("five_hour");
        if (t.usageAtSend >= 0 && after >= t.usageAtSend) pacer.learnCost(t.model, (after - t.usageAtSend) * 100);
        if (ok) {
            t.done = true;
            TaskReport rep;
            rep.taskId = t.localId;
            rep.status = "success";
            rep.model = t.model;
            rep.attempts = t.localAttempts + t.claudeAttempts;
            for (auto& f : t.files) rep.filesChanged.push_back(f.path);
            rep.diffStat = "+0 -0";
            rep.summary = t.report;
            t.report = "Compte rendu (escalade vers " + t.model + ", vérifié : compilation, tests figés et cachés) :\n```json\n" +
                       rep.toJson().dump(2) + "\n```";
            localTaskDone[t.localId] = true;
            addLog(&h, "✓ Tâche « " + t.localId + " » réussie par " + t.model + " (vérifiée).");
            return;
        }
        t.doneAt = 0;
        t.sent = false;
        t.lastFailure = "Tentative " + t.model + " : " + o.failure;
        addLog(&h, "✗ Tentative de " + t.model + " sur « " + t.localId + " » refusée par la vérification.");
        return;
    }
    t.localAttempts += o.attempts;
    spentUsd += o.reviewCostUsd;
    t.cost += o.reviewCostUsd;
    if (o.success) {
        t.viaLocal = false;
        t.done = true;
        t.doneAt = h.now();
        for (auto& c : o.changes) t.files.push_back({c.path, h.now()});
        t.report = "Compte rendu de la voie locale (vérifié : compilation, tests figés et cachés, relecture) :\n```json\n" +
                   o.report.toJson().dump(2) + "\n```";
        localTaskDone[t.localId] = true;
        addLog(&h, "✓ Tâche « " + t.localId + " » réussie en local (" + std::to_string(o.attempts) + " tentative(s)).");
        return;
    }
    if (settings.localModes.mode == EconomyMode::UltraLow) {
        // Étape locale terminée en échec : marche suivante de l'escalade (sauf tour supplémentaire faute de quota).
        t.viaLocal = false;
        t.sent = false;
        t.model.clear();
        t.lastFailure = o.failure;
        if (o.serverDown) t.localRouting = "serveur local indisponible";
        if (!t.extraRound) {
            ++t.escStep;
            t.escAttempt = 0;
        }
        t.extraRound = false;
        addLog(&h, "✗ Tâche « " + t.localId + " » : " + std::to_string(o.attempts) + " tentative(s) locale(s) en échec" +
                       (o.serverDown ? " (serveur indisponible)" : "") + ".");
        return;
    }
    // Mode slow : retour au routage habituel, avec le résumé de l'échec.
    t.viaLocal = false;
    t.sent = false;
    t.model.clear();
    std::string why = o.serverDown ? localDownFallback(settings.localModes, o.failure).warning
                                   : std::to_string(o.attempts) + " tentative(s) locale(s) en échec";
    t.localRouting = "Claude après la voie locale : " + why;
    t.task += "\n\n**Tentative précédente (modèle local) en échec** — les fichiers peuvent contenir son travail partiel ; "
              "repars de l'état actuel :\n" + util::truncateUtf8(o.failure, 3000);
    addLog(&h, "↩ Tâche « " + t.localId + " » rendue à Claude : " + why + ".", o.serverDown);
}

bool Orchestrator::ultraVerifies(const OrchTask& t) const {
    return settings.localModes.mode == EconomyMode::UltraLow && !t.localSpec.is_null() && t.localType != "write_tests";
}

void Orchestrator::tickPacer(OrchestratorHost& h) {
    if (settings.localModes.mode != EconomyMode::UltraLow) return;
    pacer.settings = settings.localModes.ultraLow.pacing;  // réglages modifiables à chaud
    PacerSample s{h.utilization("five_hour"), h.usageMeasuredAt(), h.resetsAt("five_hour"), h.utilization("seven_day")};
    if (!pacer.active()) pacer.activate(s, h.now());
    pacer.observe(s);
    // Mesure forcée (/usage, gratuite) : le pilote ne décide bien qu'avec une mesure fraîche.
    if (pacer.needsRefresh(h.now()) && h.now() - lastUsageRefresh_ >= 120) {
        lastUsageRefresh_ = h.now();
        h.refreshUsage();
    }
    PacerState before = lastPacer.state;
    lastPacer = pacer.decide(h.now());
    if (lastPacer.state != before) {
        changed = true;
        addLog(&h, std::string("Pilote : ") + pacerStateLabel(lastPacer.state) + " — " + lastPacer.reason + ".",
               lastPacer.state == PacerState::Prudent || lastPacer.state == PacerState::Exhausted);
    }
}

bool Orchestrator::submitLocalStep(OrchestratorHost& h, OrchTask& t, int attempts, bool extra) {
    LocalLane* lane = h.localLane();
    LaneTask lt;
    lt.spec = LocalTask::fromJson(t.localSpec);
    lt.projectDir = h.projectDir();
    lt.mode = "ultra_low";
    lt.maxAttempts = std::max(1, attempts);
    lt.attemptOffset = t.localAttempts + t.claudeAttempts;
    lt.reviewer = settings.localModes.ultraLow.reviewer;
    lt.previousFailure = t.lastFailure;
    lane->submit(t.localId, lt, h.now());
    t.viaLocal = true;
    t.sent = true;
    t.sentAt = h.now();
    t.extraRound = extra;
    t.waitingQuota = false;
    t.model = lane->llm().model;
    t.localRouting = extra ? "local (tour de plus : Claude refusé par le pilote)" : "local";
    lastActiveAt_ = (double)h.now();
    changed = true;
    addLog(&h, "⚙ Tâche « " + t.localId + " » → modèle local" + (extra ? " (tour de plus : " + lastPacer.reason + ")" : "") +
                   ", " + std::to_string(lt.maxAttempts) + " tentative(s).");
    return true;
}

void Orchestrator::escalationExhausted(OrchestratorHost& h, OrchTask& t) {
    t.done = t.failed = true;
    t.doneAt = h.now();
    t.viaLocal = false;
    TaskReport rep;
    rep.taskId = t.localId;
    rep.status = "escalated";
    rep.model = t.model.empty() ? "aucun" : t.model;
    rep.attempts = std::max(1, t.localAttempts + t.claudeAttempts);
    for (auto& f : t.files) rep.filesChanged.push_back(f.path);
    rep.diffStat = "+0 -0";
    if (!t.lastFailure.empty()) rep.failingChecks.push_back(util::firstLine(t.lastFailure, 200));
    rep.summary = "Chaîne d'escalade épuisée : redécoupe cette tâche (plus petite, interface plus explicite) au lieu de la "
                  "renvoyer telle quelle. Dernier échec : " + t.lastFailure;
    t.report = "Tâche à redécouper (replan_by_orchestrator) :\n```json\n" + rep.toJson().dump(2) + "\n```";
    t.localRouting = "redécoupage demandé à l'orchestrateur";
    localTaskDone[t.localId] = false;
    changed = true;
    addLog(&h, "↺ Tâche « " + t.localId + " » : escalade épuisée, rendue à l'orchestrateur pour redécoupage.", true);
}

bool Orchestrator::routeUltra(OrchestratorHost& h, OrchTask& t) {
    const LocalModesSettings& lm = settings.localModes;
    const std::vector<EscalationStep> chain =
        lm.ultraLow.escalation.empty() ? UltraLowSettings::defaultEscalation() : lm.ultraLow.escalation;
    LocalLane* lane = h.localLane();
    const bool laneOk = lane && !h.projectDir().empty() && !lane->server().down();
    t.localTried = true;
    while (t.escStep < (int)chain.size()) {
        const EscalationStep& s = chain[t.escStep];
        if (s.isReplan()) {
            escalationExhausted(h, t);
            return true;
        }
        if (s.isLocal()) {
            if (laneOk) return submitLocalStep(h, t, s.attempts, false);
            // Serveur local indisponible : la marche locale est sautée (repli fallbackIfLocalDown).
            LocalFallback fb = localDownFallback(lm, lane ? lane->server().message() : "voie locale absente");
            addLog(&h, "Tâche « " + t.localId + " » : " + fb.warning, true);
            t.localRouting = "serveur local indisponible";
            ++t.escStep;
            t.escAttempt = 0;
            continue;
        }
        if (t.escAttempt >= std::max(1, s.attempts)) {
            ++t.escStep;
            t.escAttempt = 0;
            continue;
        }
        const std::string model = normalizeModelAlias(s.model.empty() ? lm.ultraLow.fallbackIfLocalDown : s.model);
        lastPacer = pacer.decide(h.now());
        if (lastPacer.cloudForWorkers && modelTier(lastPacer.maxModel) >= modelTier(model)) {
            t.waitingQuota = false;
            t.model = model;
            t.modelChosen = true;
            ++t.escAttempt;
            ++t.claudeAttempts;
            LocalTask spec = LocalTask::fromJson(t.localSpec);
            t.task = localTaskAgentMessage(spec, lm);
            if (!t.lastFailure.empty())
                t.task += "\n**Tentatives précédentes en échec** (les fichiers peuvent contenir un travail partiel ; repars "
                          "de l'état actuel, ne modifie pas les tests) :\n" + util::truncateUtf8(t.lastFailure, 3000) + "\n";
            t.localRouting = "Claude " + model + " (escalade)";
            addLog(&h, "↗ Tâche « " + t.localId + " » → " + model + " (escalade ; " + lastPacer.reason + ").");
            return false;
        }
        // Claude refusé par le pilote : local seulement, puis attente de la réinitialisation.
        if (laneOk && t.extraLocalRounds < 2) {
            ++t.extraLocalRounds;
            return submitLocalStep(h, t, 1, true);
        }
        if (!t.waitingQuota) {
            t.waitingQuota = true;
            changed = true;
            addLog(&h, "⏸ Tâche « " + t.localId + " » en attente du forfait : " + lastPacer.reason + ".");
        }
        return true;
    }
    escalationExhausted(h, t);
    return true;
}

void Orchestrator::absorbLocalTasks(OrchestratorHost& h, Directives& d) {
    if (d.localTasks.empty() && d.localTaskErrors.empty()) return;
    LocalTaskContext ctx;
    ctx.taskTypes = localTaskTypes;
    ctx.taskDone = localTaskDone;
    for (auto& a : h.agents()) ctx.agents.push_back(a.name);
    ctx.frozenTestsExist = frozenTestsExist(h.projectDir(), settings.localModes.verification.frozenPaths);
    for (auto& err : d.localTaskErrors) {
        Delegation del;
        del.localId = "?";
        del.rejected = "- " + err + "\nRéécris le bloc : un objet JSON valide entre @@TACHE_LOCALE et @@FIN.";
        d.delegations.push_back(del);
    }
    for (LocalTask& t : d.localTasks) {
        Delegation del;
        del.localId = t.id.empty() ? "?" : t.id;
        del.localType = t.type;
        del.agent = t.agent;
        std::vector<std::string> errs = validateLocalTask(t, settings.localModes, ctx);
        if (!errs.empty()) {
            for (auto& e : errs) del.rejected += "- " + e + "\n";
            d.delegations.push_back(del);
            continue;
        }
        if (del.agent.empty() && !ctx.agents.empty()) del.agent = ctx.agents.front();
        del.task = localTaskAgentMessage(t, settings.localModes);
        del.localDeps = t.dependsOn;
        del.localSpec = t.toJson();
        ctx.taskTypes[t.id] = t.type;  // une tâche du même bloc peut dépendre d'une tâche précédente
        localTaskTypes[t.id] = t.type;
        d.delegations.push_back(del);
    }
    d.localTasks.clear();
    d.localTaskErrors.clear();
}

bool Orchestrator::delegate(OrchestratorHost& h, const std::vector<Delegation>& dels) {
    std::vector<AgentInfo> ag = h.agents();
    pruneSuperAgents(ag);
    std::vector<std::string> names;
    for (auto& a : ag) names.push_back(a.name);
    std::string available;
    for (auto& n : names) available += (available.empty() ? "" : ", ") + n;
    std::vector<std::string> proposed;
    for (auto& a : pendingAgents) proposed.push_back(a.name);

    ++cycle;
    reportsThisCycle_ = 0;
    // On garde les tâches encore en cours / en file et les comptes rendus pas encore transmis.
    // (sauf une tâche dont une suite conditionnelle attend encore l'issue)
    std::vector<int> awaited;
    for (auto& o : tasks)
        if (!o.done && o.afterId != 0) awaited.push_back(o.afterId);
    traceDoneTasks();
    const auto gone = [&](const OrchTask& t) {
        return t.done && t.reported && (t.id == 0 || std::find(awaited.begin(), awaited.end(), t.id) == awaited.end());
    };
    for (auto& t : tasks)
        if (gone(t)) archiveCost(t);
    tasks.erase(std::remove_if(tasks.begin(), tasks.end(), gone), tasks.end());
    for (auto& o : tasks)
        if (o.id == 0) o.id = ++taskSeq_;
    int valid = 0;
    for (auto& del : dels) {
        OrchTask t = taskFrom(del, cycle);
        t.id = ++taskSeq_;
        int idx = matchAgent(del.agent, names);
        if (!del.after.empty())
            linkAfter(t, del.after, names, idx >= 0 ? names[idx] : del.agent,
                      [](const OrchTask&) { return true; },
                      [&](const char* why, const std::string& note) { refuseDirective(h, "apres=", why, note); });
        if (!del.branch.empty() && (!validTaskBranch(del.branch) || del.branch == integ.target)) {
            t.agent = idx >= 0 ? names[idx] : del.agent;
            t.done = t.failed = true;
            t.report = "Branche refusée « " + del.branch + " » : nom invalide, réservé (`orch/…`) ou branche de "
                       "l'humain. Utilise par exemple `branche=exp/<sujet>`.";
            addLog(&h, "Branche refusée : « " + del.branch + " »", true);
            friction(h, "directive", "cerveau", "branche=", "branche refusée", t.agent + " : " + del.branch);
        } else if (!del.rejected.empty()) {
            t.agent = del.agent.empty() ? "(tâche " + del.localId + ")" : del.agent;
            t.done = t.failed = true;
            t.report = "Tâche « " + del.localId + " » refusée :\n" + del.rejected;
            addLog(&h, "Tâche « " + del.localId + " » refusée : " + util::firstLine(del.rejected, 120), true);
            friction(h, "directive", "cerveau", "@@TACHE_LOCALE", "tâche refusée", del.localId + " : " + del.rejected);
        } else if (idx < 0) {
            t.agent = del.agent;
            t.done = t.failed = true;
            const int p = matchAgent(del.agent, proposed);
            friction(h, "directive", "cerveau", "@@DELEGUER", p >= 0 ? "agent pas encore accepté" : "agent inconnu",
                     del.agent + " : " + del.task);
            if (p >= 0) {
                t.report = "« " + proposed[p] + " » n'existe pas encore : sa création attend l'accord de l'humain. "
                           "Redélègue cette tâche une fois l'agent créé.";
                addLog(&h, "Tâche pour « " + proposed[p] + " » écartée : agent pas encore accepté.");
            } else {
                t.report = "Agent inconnu « " + del.agent + " ». Agents disponibles : " + available + ".";
                addLog(&h, "Agent inconnu : « " + del.agent + " »", true);
            }
        } else {
            t.agent = names[idx];
            t.mission = isSuperAgent(t.agent);  // super agent : une mission, menée avec sa sous-équipe
            if (t.mission) t.solo = t.handback = false;
            if (t.mission) {  // il ne travaille pas lui-même : ni branche ni fichiers réservés
                t.branch.clear();
                t.reserve.clear();
            } else if (std::string l = leaderOf(t.agent); !l.empty() && activeMission(l)) {
                teamNotes_.push_back("Tu as confié une tâche à " + t.agent + " alors que " + l +
                                     " (son super agent) est en mission : elle passe après ses tâches en cours, et " + l +
                                     " n'en saura rien.");
            }
            ++valid;
        }
        tasks.push_back(std::move(t));
    }
    state = OrchState::Working;
    if (valid == 0) return false;  // échecs immédiats : le compte rendu les porte, sous le budget et la limite d'étapes
    addLog(&h, "Étape " + std::to_string(cycle) + " : " + std::to_string(valid) + " tâche(s) confiée(s).", true);
    dispatch(h);
    return true;
}

// Suite conditionnelle : la dernière tâche de l'agent nommé (en cours, en file, ou finie mais pas encore rapportée),
// parmi celles que `eligible` retient. Rien de tel : la tâche part normalement.
void Orchestrator::linkAfter(OrchTask& t, const std::string& after, const std::vector<std::string>& names,
                             const std::string& who, const std::function<bool(const OrchTask&)>& eligible,
                             const std::function<void(const char*, const std::string&)>& refuse) const {
    const int a = matchAgent(after, names);
    if (a < 0)
        return refuse("agent inconnu", "`apres=" + after + "` : agent inconnu, la tâche de " + who + " part sans attendre.");
    const OrchTask* dep = nullptr;
    for (const std::vector<OrchTask>* list : {&tasks, &spawned_})
        for (const OrchTask& o : *list)
            if (o.agent == names[a] && !(o.done && o.reported) && eligible(o) && (!dep || o.id > dep->id)) dep = &o;
    if (!dep)
        return refuse("aucune tâche à attendre",
                      "`apres=" + after + "` : " + names[a] + " n'avait aucune tâche en cours, la suite part sans attendre.");
    t.afterId = dep->id;
}

void Orchestrator::dispatch(OrchestratorHost& h) {
    for (auto& o : tasks)
        if (o.id == 0) o.id = ++taskSeq_;  // sous-tâches des super agents, anciennes sauvegardes
    int active = 0;
    for (auto& t : tasks)
        if (t.sent && !t.done && !t.mission) ++active;  // un super agent coordonne : il ne prend pas de place
    // Raison d'attente de chaque tâche en file, recalculée à chaque passage (carte de l'agent).
    for (auto& t : tasks) {
        t.held = false;
        if (!t.sent && !t.done) t.waitReason.clear();
    }
    // Attente qu'une place libre ne lèverait pas (dépendance, réservation, agent pris).
    auto hold = [](OrchTask& t, std::string why) {
        t.held = true;
        t.waitReason = std::move(why);
    };
    auto waitAll = [&](const std::string& why) {
        for (auto& t : tasks)
            if (!t.sent && !t.done && t.waitReason.empty()) t.waitReason = why;
    };
    struct Rest {  // en sortant : les tâches sans raison attendent une place
        std::vector<OrchTask>& tasks;
        int& active;
        int max;
        ~Rest() {
            for (auto& t : tasks)
                if (!t.sent && !t.done && t.waitReason.empty())
                    t.waitReason = active >= max ? "attend une place (" + std::to_string(active) + " agents au travail)"
                                                 : "en attente";
        }
    } rest{tasks, active, std::max(1, settings.maxParallel)};
    const bool iso = isolationOn(h);
    for (auto& t : tasks) {
        if (!canDispatch()) return;
        if (t.sent || t.done) continue;
        // Plafond du compte atteint : pause jusqu'à la prochaine session (et non « budget épuisé »).
        // Question ouverte : au quota, les tâches restent en file sans changer d'état, elle accepte toujours une réponse.
        if (!finalRequested_ && ((state == OrchState::WaitingHuman && saturatedWindow(h)) || !usageOk(h))) {
            waitAll("attend le quota du compte");
            return;
        }
        if (exhausted()) {
            if (settings.strictBudget && !finalRequested_) {
                // Résultat dans le budget : plus de nouvelle tâche, le cerveau devra conclure.
                t.done = t.failed = true;
                t.report = "Non envoyée : budget épuisé.";
                changed = true;
                continue;
            }
            budgetPause(h);
            return;
        }
        if (t.afterId > 0) {  // suite conditionnelle : elle part si la tâche dont elle dépend a réussi
            if (const OrchTask* dep = dependency(t)) {
                if (!dep->done) {
                    hold(t, "attend la fin de la tâche de " + dep->agent + " (suite prévue)");
                    continue;
                }
                if (dep->failed || !dep->guardNote.empty() || !dep->stopNote.empty()) {
                    t.done = t.failed = true;
                    t.doneAt = h.now();
                    t.report = "Non lancée : elle ne devait partir que si la tâche de " + dep->agent +
                               " réussissait, et celle-ci a échoué ou été interrompue (voir son compte rendu).";
                    addLog(&h, "Suite prévue pour " + t.agent + " annulée : la tâche de " + dep->agent + " n'a pas abouti.",
                           true);
                    changed = true;
                    continue;
                }
            }
        }
        if (active >= std::max(1, settings.maxParallel) && !t.mission) continue;
        if (!t.localDeps.empty()) {  // tâche typée : ses tâches préalables (les tests) d'abord
            bool waiting = false;
            std::string failedDep;
            for (auto& dep : t.localDeps) {
                auto it = localTaskDone.find(dep);
                if (it == localTaskDone.end()) waiting = true;
                else if (!it->second) failedDep = dep;
            }
            if (!failedDep.empty()) {
                t.done = t.failed = true;
                t.report = "Non envoyée : la tâche préalable « " + failedDep + " » a échoué.";
                localTaskDone[t.localId] = false;
                changed = true;
                continue;
            }
            if (waiting) {
                hold(t, "attend ses tâches préalables");
                continue;
            }
        }
        // Place commune : demandée en dernier (rien ne la retient en attendant autre chose), et avant la voie
        // locale, qui en occupe une aussi.
        bool placed = t.mission;
        auto takePlace = [&] {
            if (!placed && !(placed = h.agentSlot(true))) t.waitReason = h.slotReason();
            return placed;
        };
        if ((ultraVerifies(t) || (!t.localTried && !t.localSpec.is_null())) && !takePlace()) continue;
        if (ultraVerifies(t)) {
            if (routeUltra(h, t)) continue;
        } else if (!t.localTried && !t.localSpec.is_null() && routeLocal(h, t)) {
            continue;
        }
        bool agentBusy = false, agentIntegrating = false;
        for (auto& o : tasks)
            if (&o != &t && o.agent == t.agent && o.sent && !o.done) {
                agentBusy = true;
                agentIntegrating = agentIntegrating || o.integrating;
            }
        if (agentBusy) {
            hold(t, agentIntegrating ? "attend la fusion de sa tâche précédente" : "attend la fin de sa tâche précédente");
            continue;
        }
        if (std::string c = reservationConflict(t); !c.empty()) {
            hold(t, "attend " + c);
            continue;
        }
        if (iso && !t.mission) {  // son worktree est recalé au départ de chaque tâche : pas sous une commande qui y tourne
            bool jobHere = false;
            for (auto& j : jobs)
                if (j.running() && j.agent == t.agent && j.dir == integ.agentWorkDir(t.agent)) jobHere = true;
            if (jobHere) {
                hold(t, "attend la fin de la tâche de fond qui tourne dans sa copie de travail");
                continue;
            }
        }
        if (!usageOk(h)) {
            waitAll("attend le quota du compte");
            return;
        }
        std::string cwd;
        if (iso && !t.mission) {  // super agent : pas de worktree, il lit le dépôt principal
            if (const AgentLane* l = integ.findLane(t.agent);
                integ.repoSetting != repoDirSetting(settings.repoDir) &&
                !(l && (l->stage == AgentStage::Preparing || l->stage == AgentStage::Ready))) {
                hold(t, "attend la fin des agents pour changer de dossier du dépôt");
                continue;
            }
            if (!integ.ready()) {
                if (integ.repo == Integrator::Repo::Error) hold(t, "isolation impossible : " + integ.repoError);
                else t.waitReason = "vérifie le dépôt git (isolation)";
                continue;
            }
            if (!integ.prepare(t.agent, t.branch)) {
                const AgentLane* l = integ.findLane(t.agent);
                if (l && l->stage == AgentStage::Error) {
                    t.done = t.failed = true;
                    t.report = "Non envoyée : worktree de l'agent impossible — " + l->detail;
                    friction(h, "worktree", t.agent, "", "préparation du worktree en échec", l->detail);
                    integ.finish(t.agent);
                    changed = true;
                    continue;
                }
                t.waitReason = "prépare sa copie de travail";
                continue;
            }
            cwd = integ.agentWorkDir(t.agent);
        }
        std::string id = h.openAgent(t.agent, agentConv.count(t.agent) ? agentConv[t.agent] : std::string(), cwd);
        if (id.empty()) {
            t.done = t.failed = true;
            t.report = "Impossible d'ouvrir la conversation de l'agent.";
            addLog(&h, t.agent + " : conversation introuvable.", true);
            continue;
        }
        agentConv[t.agent] = id;
        ParticipantStatus st = h.status(id);
        if (st.busy) {  // l'utilisateur s'en sert : la tâche partira au prochain passage
            hold(t, "sa conversation est occupée");
            continue;
        }
        // Modèle / effort : demande du cerveau, sinon défauts, dans les limites autorisées.
        std::string wantModel = !t.model.empty() ? t.model : t.mission ? settings.superModel : settings.defaultWorkerModel;
        std::string wantEffort = !t.effort.empty() ? t.effort : t.mission ? settings.superEffort : settings.defaultWorkerEffort;
        if (pauseIfNoQualityModel(h)) {
            waitAll("Opus indisponible (qualité Excellence)");
            return;
        }
        std::string model = effectiveModel(wantModel);
        std::string effort = clampEffort(wantEffort, settings.maxEffort);
        // Ultra low : Claude (opus, sonnet) donne les consignes, le local écrit ; le pilote étale la consommation de
        // Claude sur la fenêtre de 5 h. Une délégation ordinaire (hors escalade vérifiée, déjà dosée par routeUltra)
        // passe donc aussi par la courbe : sans cela, un @@DELEGUER du cerveau partait malgré « local seulement » (vu
        // sur un vrai run). Hors de la courbe, la tâche attend ; sous la courbe, elle part avec le modèle demandé.
        if (settings.localModes.mode == EconomyMode::UltraLow && pacer.active() && !ultraVerifies(t)) {
            lastPacer = pacer.decide(h.now());
            if (!lastPacer.cloudForWorkers) {
                t.waitReason = "attend le forfait (ultra low)";
                if (!t.waitingQuota) {
                    t.waitingQuota = true;
                    changed = true;
                    addLog(&h, "⏸ " + t.agent + " : tâche en attente du forfait (ultra low) — " + lastPacer.reason + ".");
                }
                continue;
            }
            if (t.waitingQuota) addLog(&h, "▶ " + t.agent + " : forfait disponible, la tâche part (" + lastPacer.reason + ").");
            t.waitingQuota = false;
        }
        if (!takePlace()) continue;
        // Conversation trop chargée, froide, ou qui changerait de modèle : on repart du récap.
        // Relecture : l'auteur garde son contexte, encore en cache ; c'est lui qui la rend efficace.
        if (std::string why = t.review ? std::string() : rotationReasonFor(st, id, h.now(), model, effort); !why.empty()) {
            std::string nid = h.rotate(t.agent, id);
            if (nid.empty()) {  // récap en cours : la tâche partira au prochain passage
                t.waitReason = "résumé de sa conversation (contexte allégé)";
                continue;
            }
            addLog(&h, "↻ " + t.agent + " : contexte allégé (résumé + nouvelle conversation) — " + why + ".");
            if (overloaded(settings, st)) friction(h, "contexte", t.agent, "", "contexte trop chargé", why);
            agentConv[t.agent] = id = nid;
            st = h.status(id);
        }
        if (!t.model.empty() && model != t.model)
            addLog(&h, t.agent + " : modèle « " + t.model + " » " +
                           (settings.excellence() ? "écarté (qualité Excellence)" : "non autorisé") + ", remplacé par « " +
                           model + " ».");
        if (!t.model.empty() && model != t.model)
            friction(h, "directive", "cerveau", "modele=", "modèle remplacé", t.agent + " : " + t.model + " → " + model);
        t.model = model;
        t.effort = effort;
        t.convId = id;
        t.turnsAtSend = st.turns;
        t.costAtSend = st.costUsd;
        t.billed = 0;  // compté à partir de cette référence
        if (ultraVerifies(t)) {  // tentative Claude de l'escalade : référence des tests figés et de l'usage
            t.frozenAtSend = json::object();
            for (auto& [k, v] : hashFrozen(h.projectDir(), LocalTask::fromJson(t.localSpec).frozen.empty()
                                                                 ? settings.localModes.verification.frozenPaths
                                                                 : LocalTask::fromJson(t.localSpec).frozen))
                t.frozenAtSend[k] = v;
            t.usageAtSend = h.utilization("five_hour");
        }
        t.callsAtSend = st.apiCalls;
        t.warned = contextLevel(st.contextTokens);
        // Reprise : le départ d'origine, sauf conversation allégée depuis.
        t.contextAtSend = t.sentAt > 0 ? std::min(t.contextAtSend, st.contextTokens) : st.contextTokens;
        t.toolsAtSend = st.toolCalls;
        t.readAtSend = st.cacheReadTokens;
        t.writeAtSend = st.cacheWriteTokens;
        t.outAtSend = st.outputTokens;
        const bool browser = isBrowserAgent(t.agent);
        std::string msg;
        if (t.mission) {
            // Renvoi après une interruption : son dernier message (mission ou comptes rendus de sa sous-équipe).
            msg = t.sentAt > 0 && !t.superMsg.empty() ? t.superMsg : missionMessage(h, t);
            t.superMsg = msg;
            t.awaiting = false;
        } else {
            msg = taskMessage(t, settings.visualChecks, browser, projectKindFromId(settings.projectKind),
                              settings.agentGit,
                              iso ? (t.branch.empty() ? integ.lane(t.agent).branch : t.branch) : std::string(),
                              settings.backgroundJobs, settings.cleanProduct,
                              repoNote(h.projectDir(), integ.repoSetting, !cwd.empty()));
        }
        if (iso && !t.branch.empty())  // (jamais pour une mission : branche retirée à la délégation)
            msg += "\n\n**Branche d'expérience** : cette tâche travaille sur `" + t.branch +
                   "` (reprise telle quelle si elle existait déjà, sinon créée depuis l'état intégré). Ton travail y "
                   "sera committé par ClaudeDesk mais PAS fusionné : c'est le cerveau qui décidera, au vu de tes "
                   "mesures, de le fusionner ou de l'abandonner. Donne donc des chiffres comparables à la référence "
                   "dans ton compte rendu.";
        else if (!iso && !t.branch.empty())
        {
            addLog(&h, t.agent + " : `branche=" + t.branch + "` ignorée (isolation des agents désactivée).", true);
            friction(h, "directive", "cerveau", "branche=", "isolation désactivée", t.agent + " : " + t.branch);
        }
        // Tâche déjà envoyée une fois (limite d'usage atteinte en plein travail, processus arrêté…) : l'agent
        // reprend là où il en était au lieu de tout refaire.
        if (t.sentAt > 0)
            msg = "_(Reprise après interruption : cette tâche a déjà été commencée. Vérifie ce qui est fait dans le " +
                  std::string(projectKindFromId(settings.projectKind) == ProjectKind::Software ? "dépôt" : "dossier") +
                  " et poursuis sans refaire.)_\n\n" + msg;
        SendOptions opt{settings.workerMode, model, effort, settings.leanAgents, browser, t.lane};
        opt.noAttribution = settings.noAttribution;
        if (opt.lean) {
            const ProjectKind kind = projectKindFromId(settings.projectKind);
            opt.tools = leanWorkerTools(browser, settings.agentApprovals == "ask",
                                        kind == ProjectKind::Data || kind == ProjectKind::Hybrid);
        }
        // Routage automatique d'une tâche à commandes : pas vers un compte qui s'est montré incapable d'en lancer.
        if ((t.lane.empty() || t.lane == "auto") && !noShellAccounts_.empty() && taskNeedsShell(t.task))
            opt.avoidAccounts = noShellAccounts_;
        if (t.mission) {
            t.model = model;  // (superSendOptions lit le modèle de la mission)
            t.effort = effort;
            opt = superSendOptions(t, h.projectDir());
        }
        const bool notesDue = t.mission || t.unled();  // sans cerveau au-dessus : heure et consignes permanentes directes
        const std::string notes = notesDue ? liveNotes(h.now(), t.rulesTold, true, t.quietTold) : std::string();
        if (!sendTo(h, id, msg + notes, opt)) {
            t.done = t.failed = true;
            t.report = "Envoi impossible (Claude Code introuvable ?).";
            addLog(&h, t.agent + " : envoi impossible.", true);
            continue;
        }
        if (notesDue) {
            t.rulesTold = util::trim(settings.standingRules);
            t.quietTold = quiet(h.now()) ? settings.quietUntil : 0;
        }
        t.sent = true;
        t.isolated = !cwd.empty();
        t.sentAt = h.now();
        convTasks_[id]++;
        lastActiveAt_ = (double)h.now();
        if (!t.mission) ++active;
        changed = true;
        {
            ParticipantStatus sent = h.status(id);
            t.account = sent.account;
            t.freeAccount = sent.freeAccount;
            t.interruptsAtSend = sent.interrupts;
        }
        std::string tag;
        if (!model.empty() || !effort.empty())
            tag = " [" + (model.empty() ? std::string("défaut") : model) + (effort.empty() ? "" : " · " + effort) + "]";
        if (!t.account.empty()) tag += " via " + t.account;
        addLog(&h, "→ " + t.agent + (t.mission ? " (chef d'équipe, mission)" : t.parent.empty() ? "" : " (pour " + t.parent + ")") +
                       tag + " : " + util::firstLine(taskName(t), 100));
    }
}

namespace {

// Ligne d'un compte rendu sans son décor Markdown (puce, titre, citation, gras, code).
std::string bareLine(std::string s) {
    util::replaceAll(s, "**", "");
    util::replaceAll(s, "`", "");
    s = util::trim(s);
    while (!s.empty() && std::string(":-*#>_ ").find(s[0]) != std::string::npos) s.erase(0, 1);
    return util::trim(s);
}

// « type(portée): texte » (format conventionnel).
bool isConventional(const std::string& s) {
    static const std::regex form(R"(^(feat|fix|docs|test|refactor|chore|perf|build|ci|style)(\([^()]*\))?!?: +\S.*)");
    return std::regex_match(s, form);
}

// « Aucun commit, push ni build effectué » : ce que l'agent n'a pas fait n'est jamais un titre.
bool saysNoCommit(const std::string& s) {
    const std::string l = util::toLower(s);
    if (l == "non" || l == "aucun" || l == "aucun.") return true;
    for (const char* start : {"non ", "aucun ", "pas de ", "pas un "})
        if (util::startsWith(l, start) && l.find("commit") != std::string::npos) return true;
    return false;
}

// Valeur de la dernière rubrique `label` (en minuscules) : « **Label** : x », « **Label :** x », « Label: x », ou un
// libellé seul suivi de la valeur à la ligne. `accept` écarte ce qui ne peut pas servir de titre.
template <class F>
std::string labelled(const std::vector<std::string>& lines, const std::string& label, F accept) {
    for (size_t i = lines.size(); i-- > 0;) {
        const std::string bare = bareLine(lines[i]);
        std::string low = util::toLower(bare);
        util::replaceAll(low, "\xC3\x89", "\xC3\xA9");  // « PROPOSÉ » : toLower ne change que l'ASCII
        if (!util::startsWith(low, label)) continue;
        std::string rest = bare.substr(label.size());
        for (const char* space : {"\xC2\xA0", "\xE2\x80\xAF"}) util::replaceAll(rest, space, " ");  // insécables
        rest = util::trim(rest);
        // Sans deux-points, seul un libellé isolé ou mis en gras compte (« Fait intéressant » n'en est pas un).
        if (!rest.empty() && rest[0] != ':') {
            std::string raw = util::toLower(lines[i]);
            util::replaceAll(raw, "\xC3\x89", "\xC3\xA9");
            if (raw.find("**" + label + "**") == std::string::npos) continue;
        }
        std::string value = bareLine(rest);
        for (size_t j = i + 1; value.empty() && j < lines.size() && j <= i + 3; ++j) value = bareLine(lines[j]);
        if (!value.empty() && !saysNoCommit(value) && accept(value)) return value;
    }
    return {};
}

}  // namespace

// Titre du commit d'une tâche, entier (`Integrator::commitMessage` le coupe) : le message proposé par l'agent, sinon
// une ligne au format conventionnel, sinon la rubrique « Fait » ; la consigne seulement en dernier recours.
std::string commitTitle(const std::string& report, const std::string& task) {
    const std::vector<std::string> lines = util::splitLines(report);
    const auto any = [](const std::string&) { return true; };
    for (const char* label : {"message de commit propos\xC3\xA9", "message de commit", "commit propos\xC3\xA9"})
        if (std::string v = labelled(lines, label, any); !v.empty()) return v;
    // « Commit » seul sert aussi à dire s'il y en a eu un : seule la forme conventionnelle est un message.
    if (std::string v = labelled(lines, "commit", isConventional); !v.empty()) return v;
    // Avec portée d'abord : « build: 0 avertissement » dans une vérification a la même forme.
    std::string unscoped;
    for (const std::string& line : lines) {
        const std::string c = bareLine(line);
        if (!isConventional(c)) continue;
        if (c.find('(') < c.find(':')) return c;
        if (unscoped.empty()) unscoped = c;
    }
    if (!unscoped.empty()) return unscoped;
    if (std::string v = labelled(lines, "fait", any); !v.empty()) return v;
    for (const std::string& line : util::splitLines(task)) {
        std::string c = bareLine(line);
        if (c.empty() || util::startsWith(util::toLower(c), "contexte")) continue;
        return c;
    }
    return bareLine(task);
}

namespace {

constexpr size_t kSummaryChars = 140;

size_t utf8Chars(const std::string& s) {
    return (size_t)std::count_if(s.begin(), s.end(), [](unsigned char c) { return (c & 0xC0) != 0x80; });
}

// `max` caractères au plus (« … » compris), coupés entre deux mots.
std::string cutAtWord(const std::string& s, size_t max) {
    if (utf8Chars(s) <= max) return s;
    size_t cut = 0, chars = 0;
    for (; cut < s.size(); ++cut)
        if (((unsigned char)s[cut] & 0xC0) != 0x80 && ++chars == max) break;
    if (const size_t space = s.rfind(' ', cut); space != std::string::npos && space > 0) cut = space;
    std::string r = s.substr(0, cut);
    while (!r.empty() && std::string(" ,;:.(-").find(r.back()) != std::string::npos) r.pop_back();
    return r + "…";
}

// Phrase qui ne dit rien du sujet : très courte, ou seulement un nombre de points ou d'appels.
bool saysNothing(const std::string& sentence) {
    if (utf8Chars(sentence) < 40) return true;
    static const char* const filler[] = {"un", "deux", "trois", "quatre", "cinq", "six", "point", "points", "appel", "appels",
                                         "d'appels", "au", "plus", "maximum", "indépendants", "à", "faire", "traiter", "en",
                                         "tout", "environ", "et", "total"};
    std::string word, all = util::toLower(sentence) + " ";
    for (char c : all) {
        if (!std::strchr(" ,;:.()!?", c)) { word += c; continue; }
        if (!word.empty() && !std::all_of(word.begin(), word.end(), [](unsigned char d) { return std::isdigit(d); }) &&
            std::find(std::begin(filler), std::end(filler), word) == std::end(filler))
            return false;
        word.clear();
    }
    return true;
}

}  // namespace

namespace {

// Valeur d'un chemin (« /Users/…», « ~/… », « C:\… », « \\serveur… ») : rien d'autre ne compte comme en-tête.
bool isPathValue(const std::string& v) {
    if (v.empty()) return false;
    if (v[0] == '/' || v[0] == '~' || util::startsWith(v, "\\\\")) return true;
    return v.size() >= 3 && std::isalpha((unsigned char)v[0]) && v[1] == ':' && (v[2] == '\\' || v[2] == '/');
}

// « Dépôt : /chemin », « Dossier : … », « Répertoire : … », « Projet : … », « Contexte : … » suivi d'un chemin, ou un chemin seul.
bool isContextLine(const std::string& l) {
    if (isPathValue(l)) return true;
    const size_t colon = l.find(':');
    if (colon == std::string::npos || colon > 14) return false;
    const std::string label = util::toLower(util::foldAccents(util::trim(l.substr(0, colon))));
    for (const char* k : {"depot", "dossier", "repertoire", "projet", "contexte"})
        if (label == k) return isPathValue(util::trim(l.substr(colon + 1)));
    return false;
}

// « Objectif : » et « Tâche : » ne sont pas le sujet : on garde ce qui suit.
std::string withoutTaskPrefix(const std::string& l) {
    const size_t colon = l.find(':');
    if (colon == std::string::npos || colon > 12) return l;
    const std::string label = util::toLower(util::foldAccents(util::trim(l.substr(0, colon))));
    if (label == "objectif" || label == "tache") return util::trim(l.substr(colon + 1));
    return l;
}

}  // namespace

std::string taskSummary(const std::string& task) {
    // Phrases d'une ligne, coupées après « . ! ? » suivi d'un espace ou de la fin de ligne.
    auto sentencesOf = [](const std::string& l) {
        std::vector<std::string> out;
        for (size_t from = 0; from < l.size();) {
            size_t end = from;
            while (end < l.size() && !(std::strchr(".!?", l[end]) && (end + 1 == l.size() || l[end + 1] == ' '))) ++end;
            const std::string sentence = util::trim(l.substr(from, end + 1 - from));
            from = end + 1;
            if (!sentence.empty()) out.push_back(sentence);
        }
        return out;
    };
    std::string all, subject;
    for (const std::string& line : util::splitLines(task)) {
        const std::string raw = bareLine(line);
        for (const std::string& sentence : sentencesOf(raw)) all += (all.empty() ? "" : " ") + sentence;
        // En-tête de contexte (dépôt, dossier…) : jamais le sujet.
        if (isContextLine(raw)) continue;
        for (const std::string& sentence : sentencesOf(withoutTaskPrefix(raw)))
            if (!subject.empty() || !saysNothing(sentence)) subject += (subject.empty() ? "" : " ") + sentence;
        if (utf8Chars(subject) > kSummaryChars) break;
    }
    return cutAtWord(subject.empty() ? all : subject, kSummaryChars);  // tout est creux : le début tel quel
}

std::string deliveredSummary(const std::string& report, const std::string& task, const std::string& ref) {
    std::string title = commitTitle(report, "");  // "" : le compte rendu ne dit pas ce qui a été livré
    title = title.empty() ? taskSummary(task) : cutAtWord(title, kSummaryChars);
    return ref.empty() ? title : title + " (" + ref + ")";
}

namespace {

// Vrai si chaque ligne non vide de `first` se retrouve telle quelle dans `second` : il le redit en entier.
bool repeatsAllLines(const std::string& second, const std::string& first) {
    std::vector<std::string> lines;
    for (const std::string& l : util::splitLines(second)) lines.push_back(util::trim(l));
    for (const std::string& l : util::splitLines(first))
        if (const std::string t = util::trim(l); !t.empty() && std::find(lines.begin(), lines.end(), t) == lines.end()) return false;
    return true;
}

// Compte rendu final d'une tâche renvoyée à l'agent : ce qu'il avait rendu avant, puis la suite, sous un titre qui dit
// pourquoi. Après un retrait de mentions, une suite qui redit tout le premier texte le remplace.
std::string afterResend(const OrchTask& t, const std::string& next) {
    if (t.priorReport.empty()) return next;
    if (t.retouching) return repeatsAllLines(next, t.priorReport) ? next : t.priorReport + kRetouchTitle + next;
    return t.priorReport + "\n\n— Après correction demandée par ClaudeDesk (" + std::to_string(t.fixRounds) + ") —\n" +
           next;
}

}  // namespace

// Isolation des agents : l'intégrateur avance (commits, fusions, vérifications, avance de la cible), puis ses
// résultats deviennent des comptes rendus — ou des corrections renvoyées à l'agent, sans passer par le cerveau.
void Orchestrator::tickIsolation(OrchestratorHost& h) {
    if (!settings.isolation.enabled) return;
    CommandRunner* runner = h.gitRunner();
    if (!runner) return;
    integ.settings = settings.isolation;
    integ.settings.neutralCommits = settings.cleanProduct;
    if (integ.repo == Integrator::Repo::Unknown) beginIntegrator(h);
    integ.tick(*runner, h.now(), [&h] {
        if (h.verifySlot()) return std::string();
        std::string why = h.verifyReason();
        return why.empty() ? std::string("attend la vérification d'un autre projet") : why;
    });
    if (!integ.events.empty()) {
        for (auto& [text, important] : integ.events) addLog(&h, text, important);
        integ.events.clear();
        changed = true;
    }
    if (integ.repo == Integrator::Repo::Error) {
        if (!isolationPaused_ && running() && state != OrchState::UsagePause) {
            isolationPaused_ = true;
            pauseFrom(state, "isolation des agents impossible : " + integ.repoError, &h);
        }
        return;
    }
    for (auto& t : tasks) {
        if (!t.integrating) continue;
        AgentLane& l = integ.lane(t.agent);
        for (std::string& f : l.changed)
            if (std::find(t.committed.begin(), t.committed.end(), f) == t.committed.end()) t.committed.push_back(std::move(f));
        l.changed.clear();
        auto finishTask = [&](bool failed, const std::string& note) {
            t.integrating = false;
            t.done = true;
            t.failed = t.failed || failed;
            t.doneAt = h.now();
            t.integNote = note;
            integ.finish(t.agent);
            changed = true;
        };
        switch (l.stage) {
            case AgentStage::Collecting:
            case AgentStage::Queued:
            case AgentStage::Merging:
            case AgentStage::Verifying: break;
            case AgentStage::Integrated:
                t.commit = l.commit;
                finishTask(false, "**Intégration** : fusionnée dans `" + integ.integBranch + "` (commit " + l.commit + "), " +
                                      l.verifyNote + ".");
                break;
            case AgentStage::NoChange: finishTask(false, "**Intégration** : aucune modification à intégrer."); break;
            case AgentStage::Branched:
                t.commit = l.commit + ", branche " + l.workBranch + " non fusionnée";
                finishTask(false, "**Branche** : travail committé sur `" + l.workBranch + "` (commit " + l.commit + ")" +
                                      (l.detail.empty() ? "" : ", " + l.detail) +
                                      ", NON fusionné. Pour l'adopter : délègue sa fusion (voir « Branches "
                                      "d'expérience »). Pour la poursuivre : une nouvelle tâche avec `branche=" +
                                      l.workBranch + "`.");
                break;
            case AgentStage::Conflict:
            case AgentStage::TestsFailed: {
                const bool conflict = l.stage == AgentStage::Conflict;
                if (t.fixRounds >= settings.isolation.maxFixRounds) {
                    finishTask(true, "**Intégration : ÉCHEC** — " +
                                         (conflict ? "conflit de fusion (" + l.detail + ")"
                                                   : "vérification en échec après fusion (" + l.verifyNote + ")") +
                                         ", après " + std::to_string(t.fixRounds) +
                                         " correction(s). Le travail n'est pas intégré ; il sera sauvegardé dans une branche "
                                         "`orch/rejet/…` avant la prochaine tâche de cet agent.");
                    friction(h, conflict ? "conflit" : "verification", t.agent, "",
                             conflict ? "conflit de fusion, intégration abandonnée" : "vérification rouge, intégration abandonnée",
                             conflict ? l.detail : l.verifyNote);
                    addLog(&h, "✗ " + t.agent + " : fusion abandonnée après " + std::to_string(t.fixRounds) +
                                   " correction(s).", true);
                    break;
                }
                ParticipantStatus st = h.status(t.convId);
                if (!st.exists || st.busy) break;  // conversation occupée : la correction partira au prochain passage
                std::string msg =
                    "[Correction demandée par ClaudeDesk — cycle " + std::to_string(t.cycle) + "]\n\n" +
                    (conflict
                         ? "Ta tâche n'a pas pu être fusionnée dans `" + integ.integBranch + "` : conflit sur " + l.detail +
                               ". D'autres agents ont été intégrés entre-temps. Dans ton worktree, lance `git merge " +
                               integ.integBranch + "`, résous les conflits en gardant les deux intentions, "
                               "puis vérifie (build + tests)."
                         : "Ta tâche a été fusionnée avec le travail intégré des autres agents, mais la vérification "
                           "échoue (" + l.verifyNote + ") :\n```\n" + util::truncateUtf8(l.detail, 2500) +
                               "\n```\nDans ton worktree, lance `git merge " + integ.integBranch +
                               "` pour retrouver cet état, reproduis l'échec, corrige, puis vérifie.") +
                    "\nNe committe pas et ne change pas de branche : ClaudeDesk conclut le merge et refait l'intégration. "
                    "Termine par le compte rendu : **Fait**, **Vérifié**, **Fichiers**, **Reste / bloquant**.";
                if (!sendTo(h, t.convId, msg,
                            SendOptions{settings.workerMode, t.model, t.effort, false, isBrowserAgent(t.agent), t.lane})) {
                    finishTask(true, "**Intégration : ÉCHEC** — correction impossible à envoyer à l'agent.");
                    break;
                }
                ++t.fixRounds;
                t.lastFailure = conflict ? "conflit sur " + l.detail : "tests rouges après fusion (" + l.verifyNote + ")";
                friction(h, conflict ? "conflit" : "verification", t.agent, "",
                         conflict ? "conflit de fusion renvoyé à l'agent" : "vérification rouge renvoyée à l'agent", t.lastFailure);
                t.integrating = false;
                t.priorReport = t.report;
                t.retouching = false;
                t.turnsAtSend = st.turns;
                // Déjà compté dans la dépense : seule la correction s'y ajoutera. `costAtSend` ne bouge pas : le coût
                // annoncé reste celui de la tâche entière, comme ses appels et ses jetons.
                t.billed = std::max(t.billed, st.costUsd - t.costAtSend);
                t.followedUp = false;
                integ.reopen(t.agent);
                addLog(&h, "↻ " + t.agent + (conflict ? " : conflit de fusion, " : " : tests rouges après fusion, ") +
                               "correction renvoyée à l'agent (" + std::to_string(t.fixRounds) + "/" +
                               std::to_string(settings.isolation.maxFixRounds) + ").", true);
                changed = true;
                break;
            }
            case AgentStage::Error: finishTask(true, "**Intégration : ÉCHEC** — " + l.detail); break;
            default:
                finishTask(true, std::string("**Intégration** : interrompue (état « ") + agentStageId(l.stage) +
                                     " ») — vérifie l'état de `" + integ.integBranch + "`.");
                break;
        }
    }
}

void Orchestrator::collectTasks(OrchestratorHost& h) {
    for (auto& t : tasks) {
        if (!t.sent || t.done || t.integrating || !t.stopNote.empty()) continue;
        if (t.viaLocal) {
            collectLocal(h, t);
            continue;
        }
        ParticipantStatus st = h.status(t.convId);
        if (!st.exists) {
            t.done = t.failed = true;
            t.doneAt = h.now();
            t.report = afterResend(t, "(conversation fermée avant la fin de la tâche)");
            addLog(&h, t.agent + " : conversation fermée.", true);
            continue;
        }
        if (st.needsHuman && !t.notifiedHuman) {
            t.notifiedHuman = true;
            addLog(&h, t.agent + " attend votre autorisation" + (st.pendingTool.empty() ? "" : " : " + st.pendingTool) + ".", true);
        }
        // Mesures en direct (affichées sur la carte de l'agent, transmises au cerveau)
        if (st.apiCalls >= t.callsAtSend) {
            t.calls = st.apiCalls - t.callsAtSend;
            if (t.toolsAtSend >= 0 && st.toolCalls >= t.toolsAtSend) t.tools = st.toolCalls - t.toolsAtSend;
            t.cacheRead = std::max<int64_t>(0, st.cacheReadTokens - t.readAtSend);
            t.cacheWrite = std::max<int64_t>(0, st.cacheWriteTokens - t.writeAtSend);
            t.output = std::max<int64_t>(0, st.outputTokens - t.outAtSend);
            t.contextEnd = st.contextTokens;
            t.cost = std::max(0.0, st.costUsd - t.costAtSend);
        }
        if (st.busy) {
            // Garde-fous : une tâche qui s'emballe (boucle d'essais, contexte qui enfle) est interrompue. Une mission
            // dure plusieurs tours (ses appels se cumulent) : seul le contexte compte pour elle.
            if (t.guardNote.empty()) {
                // Un seul agent : il mène l'objectif entier (Claude Code résume lui-même un contexte plein).
                const int callLimit = settings.maxCallsPerTask * (t.unled() ? 3 : 1);
                if (callLimit > 0 && t.calls >= callLimit && !t.mission)
                    t.guardNote = std::to_string(t.calls) + " appels API pour cette seule tâche (limite " +
                                  std::to_string(callLimit) + ")";
                else if (settings.taskContextLimit > 0 && st.contextTokens >= settings.taskContextLimit && !t.unled())
                    t.guardNote = "contexte de " + kTokens(st.contextTokens) + " (limite " + kTokens(settings.taskContextLimit) + ")";
                if (!t.guardNote.empty()) {
                    h.interrupt(t.convId);
                    addLog(&h, "⛔ " + t.agent + " interrompu : " + t.guardNote + ".", true);
                    changed = true;
                }
            }
            if (t.guardNote.empty()) warnContext(h, t, st);
            continue;
        }
        // Tour coupé par l'humain depuis la conversation de l'agent (Échap, bouton Arrêter) : une interruption, pas
        // une fin de tâche — son travail partiel n'est pas intégré, le cerveau l'apprend comme tel.
        if (st.interrupts > t.interruptsAtSend && t.guardNote.empty()) {
            t.stopBy = "humain";
            t.stopNote = "coupée depuis sa conversation";
            t.stopAt = h.now();
            finishStopped(h, t, st, true);
            continue;
        }
        // Tour fini sur « je rendrai le résultat une fois le run terminé » (commande en arrière-plan) : sous
        // `claude -p` ce résultat n'arrive jamais. Mesuré sur E7 Twin : deux cycles perdus ainsi, chacun relancé par
        // le cerveau. ClaudeDesk relance l'agent lui-même, une fois, sans passer par le cerveau.
        if (t.mission) {  // super agent : directives à sa sous-équipe, ou fin de mission
            if (!t.guardNote.empty() && !t.awaiting) {
                double c = std::max(0.0, st.costUsd - t.costAtSend);
                if (!st.freeAccount && c > t.billed) spentUsd += c - t.billed;
                t.billed = std::max(t.billed, c);
                endMission(h, t, "(mission interrompue par ClaudeDesk : " + t.guardNote + ")\n" + st.lastText, true);
                continue;
            }
            collectMission(h, t, st);
            continue;
        }
        if (st.turns > t.turnsAtSend && st.deferredResult && !t.followedUp && t.guardNote.empty()) {
            t.followedUp = true;
            changed = true;
            std::string msg = "[Suite de la tâche de l'orchestrateur — cycle " + std::to_string(t.cycle) +
                              "]\n\nTon tour s'est terminé pendant que ta commande tournait en arrière-plan : son résultat "
                              "ne te parviendra pas de lui-même, et l'orchestrateur attend ton compte rendu. Attends sa fin "
                              "sans la relancer, en UNE commande qui attend elle-même (boucle sur son fichier de sortie, "
                              "avec un délai maximal), puis termine par le compte rendu demandé : **Fait**, **Vérifié**, "
                              "**Fichiers**, **Reste / bloquant**.";
            if (sendTo(h, t.convId, msg,
                       SendOptions{settings.workerMode, t.model, t.effort, false, isBrowserAgent(t.agent), t.lane})) {
                t.turnsAtSend = st.turns;
                friction(h, "compte_rendu", t.agent, "", "rendu avant la fin d'une commande, relancé", st.lastText);
                addLog(&h, "↻ " + t.agent + " a rendu la main avant la fin de sa commande en arrière-plan : "
                           "ClaudeDesk lui demande d'attendre le résultat.");
                continue;
            }
        }
        // Compte rendu vide (ou compte gratuit qui n'a lancé aucune commande) : relancé une fois sans passer par le
        // cerveau — sur Claude s'il venait d'un compte gratuit. Audit d'AIDGE : deux comptes rendus vides de NVIDIA NIM
        // transmis comme des succès, chacun un cycle perdu et un tour d'orchestrateur pour le constater.
        if (st.turns > t.turnsAtSend && t.guardNote.empty() && retryEmptyReport(h, t, st)) continue;
        // Produit propre : traces de pilotage écrites dans les fichiers renvoyées une fois à l'agent, AVANT l'intégration.
        if (st.turns > t.turnsAtSend && t.guardNote.empty() && settings.cleanProduct) {
            scanTraces(h, t);
            bool inFiles = false;
            for (auto& tr : t.traces)
                if (!util::startsWith(tr, "(commit)")) inFiles = true;
            if (inFiles && !t.traceFix) {
                t.traceFix = true;
                changed = true;
                std::string list;
                for (auto& tr : t.traces) list += "- " + tr + "\n";
                std::string msg = "[Suite de la tâche de l'orchestrateur — produit propre]\n\nAvant que ton travail soit "
                                  "repris, ces lignes que tu as écrites parlent du pilotage (agents, cycles, orchestrateur, "
                                  "ClaudeDesk, branches orch/) — le produit ne doit en garder aucune trace :\n" + list +
                                  "\nReformule-les sans ces mentions (date AAAA-MM-JJ ou version, exigences du projet), sans "
                                  "rien changer d'autre, puis rends de nouveau ton compte rendu complet, au même format.";
                SendOptions opt{settings.workerMode, t.model, t.effort, false, isBrowserAgent(t.agent), t.lane};
                opt.noAttribution = settings.noAttribution;
                if (sendTo(h, t.convId, msg, opt)) {
                    // Ce qu'il a déjà rendu est gardé : sa réponse à la retouche ne le redit pas forcément.
                    t.priorReport = afterResend(t, !util::trim(st.reportText).empty() ? st.reportText : st.lastText);
                    t.retouching = true;
                    t.turnsAtSend = st.turns;
                    friction(h, "compte_rendu", t.agent, "", "traces de pilotage, relancé", t.traces.front());
                    addLog(&h, "✎ " + t.agent + " : traces de pilotage dans ses fichiers, renvoyé pour les retirer (" +
                                   std::to_string(t.traces.size()) + ").");
                    continue;
                }
            }
        }
        t.done = true;
        t.doneAt = h.now();
        changed = true;
        refreshFiles(h, t);
        if (st.turns > t.turnsAtSend) {
            t.report = !util::trim(st.reportText).empty() ? st.reportText : st.lastText;
            if (reportIsEmpty(t.report) && t.retries > 0) {
                t.failed = !t.retouching || t.priorReport.empty();  // retouche muette : le travail est déjà rendu
                friction(h, "compte_rendu", t.agent, "", "compte rendu vide après relance", t.task);
                t.report = "(compte rendu vide, même après une relance automatique" +
                           std::string(t.account.empty() ? "" : " — compte « " + t.account + " »") + ")\n" + t.report;
            }
            t.report = afterResend(t, t.report);
            // Compte gratuit ou local : le coût affiché est l'équivalent Claude, il ne consomme pas le budget.
            if (!st.freeAccount) spentUsd += std::max(0.0, st.costUsd - t.costAtSend - t.billed);
            addLog(&h, "✓ " + t.agent + " a terminé" + (t.account.empty() ? std::string() : " (via " + t.account + ")") + ".");
        } else {
            t.failed = true;
            t.report = afterResend(t, "(le processus de l'agent s'est arrêté avant la fin du tour)");
            addLog(&h, t.agent + " : processus arrêté.", true);
        }
        if (t.isolated && isolationOn(h) && !t.failed && integ.ready()) {
            // Isolation : le compte rendu attend l'intégration (commit, fusion, vérification).
            t.done = false;
            t.integrating = true;
            integ.submit(t.agent, commitTitle(t.titleReport(), t.title.empty() ? t.task : t.title), t.tests);
            continue;
        }
        if (t.isolated) integ.finish(t.agent);
        if (ultraVerifies(t)) {
            LocalLane* lane = h.localLane();
            if (!t.failed && lane && !h.projectDir().empty()) {
                LaneTask lt;
                lt.spec = LocalTask::fromJson(t.localSpec);
                lt.projectDir = h.projectDir();
                lt.mode = "ultra_low";
                if (t.frozenAtSend.is_object())
                    for (auto& [k, v] : t.frozenAtSend.items())
                        if (v.is_string()) lt.frozenBefore[k] = v.get<std::string>();
                lane->submitVerify(t.localId, lt, h.now());
                t.done = false;
                t.verifying = true;
                t.viaLocal = true;
                addLog(&h, "Vérification de la tentative de " + t.agent + " (tâche « " + t.localId + " »).");
                continue;
            }
            if (t.failed) {  // processus arrêté : tentative échouée, l'escalade continue
                recordClaudeAttempt(h, t, false);
                t.lastFailure = "Tentative " + t.model + " interrompue : " + t.report;
                t.done = t.failed = false;
                t.sent = false;
                continue;
            }
        }
        if (!t.localId.empty()) {
            localTaskDone[t.localId] = !t.failed;
            recordClaudeAttempt(h, t, !t.failed);
        }
    }
    // Sous-tâches déléguées par les super agents pendant le parcours : ajoutées maintenant (le parcours tenait des
    // références sur `tasks`), envoyées par le prochain dispatch.
    if (!spawned_.empty()) {
        for (auto& t : spawned_) tasks.push_back(std::move(t));
        spawned_.clear();
        changed = true;
    }
    releaseEndedMissions(h);
}

void Orchestrator::refreshFiles(OrchestratorHost& h, OrchTask& t) {
    projectRoot_ = h.projectDir();
    if (!t.sent || t.convId.empty() || t.sentAt <= 0) return;
    auto upTo = [&](std::vector<FileEdit> v) {
        if (t.done && t.doneAt > 0)
            v.erase(std::remove_if(v.begin(), v.end(), [&](const FileEdit& e) { return e.time > t.doneAt; }), v.end());
        if (v.size() > 300) v.erase(v.begin(), v.end() - 300);
        return v;
    };
    auto edits = upTo(h.editsSince(t.convId, t.sentAt));
    if (!edits.empty() || t.done) t.files = std::move(edits);
    auto reads = upTo(h.readsSince(t.convId, t.sentAt));
    if (!reads.empty() || t.done) t.reads = std::move(reads);
}

namespace {
// Documents (notes, plans, journaux) : modifiés par un autre agent, ils ne concernent une tâche que si elle les a lus.
bool isDocumentPath(const std::string& p) {
    std::string l = util::toLower(p);
    for (const char* ext : {".md", ".markdown", ".txt", ".rst", ".adoc", ".org", ".log"})
        if (util::endsWith(l, ext)) return true;
    return false;
}
}  // namespace

// Ce qu'un autre agent a modifié pendant la tâche. Arbre partagé : signalé si la tâche a lu, modifié ou réservé ce
// fichier ; le code modifié ailleurs (non lu) est rappelé à part, en une ligne : une passe de tests a pu porter dessus ;
// les documents non lus sont tus. Tâche dans son propre worktree : le travail non intégré des autres n'a pas pu fausser
// ses tests, seul un fichier modifié des deux côtés compte (conflit possible à la fusion). Les fichiers hors du dossier
// de travail (chemin absolu ailleurs : /tmp…) ne sont jamais cités. Retour d'AIDGE (17/12) : 02 était averti pour PISTES.md en ne touchant qu'à lire_dual.py.
std::string Orchestrator::concurrentEditsNote(const OrchTask& t) const {
    if (t.sentAt <= 0) return {};
    const int64_t end = t.doneAt > 0 ? t.doneAt : std::numeric_limits<int64_t>::max();
    auto key = [](const std::string& p) { return util::toLower(p); };
    std::vector<std::string> edited, read;
    for (auto& f : t.files) edited.push_back(key(f.path));
    for (auto& f : t.reads) read.push_back(key(f.path));
    auto has = [](const std::vector<std::string>& v, const std::string& k) { return std::find(v.begin(), v.end(), k) != v.end(); };
    auto reserved = [&](const std::string& p) {
        for (auto& r : t.reserve)
            if (pathMatchesPattern(r, p)) return true;
        return false;
    };
    using Found = std::vector<std::pair<std::string, std::string>>;  // fichier, agents
    Found touched, elsewhere;
    std::string root = key(projectRoot_);
    std::replace(root.begin(), root.end(), '\\', '/');
    if (!root.empty() && root.back() != '/') root += '/';
    auto outside = [&](const std::string& p) {
        const bool absolute = util::startsWith(p, "/") || (p.size() > 1 && p[1] == ':');
        return absolute && (root.empty() || !util::startsWith(key(p), root));
    };
    auto add = [&](Found& list, const std::string& path, const std::string& agent) {
        auto it = std::find_if(list.begin(), list.end(), [&](auto& p) { return key(p.first) == key(path); });
        if (it == list.end()) list.push_back({path, agent});
        else if (it->second.find(agent) == std::string::npos) it->second += ", " + agent;
    };
    for (auto& o : tasks) {
        if (&o == &t || o.agent == t.agent) continue;
        for (auto& f : o.files) {
            if (f.time < t.sentAt || f.time > end || outside(f.path)) continue;
            const std::string k = key(f.path);
            if (t.isolated) {
                if (has(edited, k)) add(touched, f.path, o.agent);
            } else if (has(edited, k) || has(read, k) || reserved(f.path)) add(touched, f.path, o.agent);
            else if (!isDocumentPath(f.path)) add(elsewhere, f.path, o.agent);
        }
    }
    auto list = [&](const Found& v, size_t max, bool tag) {
        std::string r;
        const size_t shown = std::min<size_t>(v.size(), max);
        for (size_t i = 0; i < shown; ++i) {
            const std::string k = key(v[i].first);
            std::string what = !tag ? std::string()
                               : has(edited, k) ? ", modifié aussi par cette tâche"
                               : has(read, k)   ? ", lu par cette tâche"
                                                : ", réservé par cette tâche";
            r += (i ? ", `" : "`") + v[i].first + "` (" + v[i].second + what + ")";
        }
        if (v.size() > shown) r += " et " + std::to_string(v.size() - shown) + " autre(s)";
        return r;
    };
    // Les conflits (modifiés aussi par cette tâche) d'abord.
    std::stable_partition(touched.begin(), touched.end(), [&](auto& p) { return has(edited, key(p.first)); });
    std::string r;
    if (t.isolated) {
        if (!touched.empty())
            r += "**⚠ Même fichier modifié par un autre agent pendant cette tâche :** " + list(touched, 8, false) +
                 " — risque de conflit à la fusion.\n";
        return r;
    }
    if (!touched.empty())
        r += "**⚠ Modifiés par d'autres agents pendant cette tâche :** " + list(touched, 8, true) +
             ". Ses tests et vérifications ont pu porter sur une version qui a changé depuis.\n";
    if (!elsewhere.empty())
        r += "_Code modifié ailleurs pendant la tâche (qu'elle n'a pas lu ; à considérer seulement si elle a lancé des "
             "tests) : " + list(elsewhere, 4, false) + "._\n";
    return r;
}

// Écart signalé sans rien bloquer. Les captures et les fichiers de travail du pilotage ne comptent pas, ni ce qui est
// hors du dossier du projet (/tmp…).
std::string Orchestrator::outsideReserveNote(const OrchTask& t) const {
    if (t.reserve.empty()) return {};
    auto slashes = [](std::string p) {
        std::replace(p.begin(), p.end(), '\\', '/');
        return p;
    };
    std::string root = util::toLower(slashes(projectRoot_));
    if (!root.empty() && root.back() != '/') root += '/';
    std::vector<std::string> paths = t.committed, seen, out;
    for (auto& f : t.files) paths.push_back(f.path);
    // Les fichiers d'un commit sont nommés depuis le dépôt : la réserve peut les nommer depuis le projet.
    std::string repo = slashes(repoDirSetting(settings.repoDir));
    if (!repo.empty() && repo.back() != '/') repo += '/';
    for (size_t i = 0; i < paths.size(); ++i) {
        const std::string& raw = paths[i];
        const bool committed = i < t.committed.size();
        std::string p = slashes(raw);
        if (!root.empty() && util::startsWith(util::toLower(p), root)) p = p.substr(root.size());
        const std::string k = util::toLower(p);
        if (p.empty() || p[0] == '/' || (p.size() > 1 && p[1] == ':') || util::startsWith(k, "../") ||
            util::startsWith(k, "_captures/") || util::startsWith(k, ".claudedesk/"))
            continue;
        if (std::find(seen.begin(), seen.end(), k) != seen.end()) continue;
        seen.push_back(k);
        if (std::none_of(t.reserve.begin(), t.reserve.end(), [&](const std::string& r) {
                return pathMatchesPattern(r, p) || (committed && !repo.empty() && pathMatchesPattern(r, repo + p));
            }))
            out.push_back(p);
    }
    if (out.empty()) return {};
    std::string r = "Hors des fichiers réservés : ";
    for (size_t i = 0; i < out.size() && i < 5; ++i) r += (i ? ", `" : "`") + out[i] + "`";
    if (out.size() > 5) r += " et " + std::to_string(out.size() - 5) + " autre(s)";
    return r + "\n";
}

std::string Orchestrator::reservationConflict(const OrchTask& t) const {
    if (t.reserve.empty() && t.resources.empty()) return {};
    for (auto& o : tasks) {
        if (&o == &t || !o.sent || o.done) continue;
        for (auto& r : t.resources)
            if (std::find(o.resources.begin(), o.resources.end(), r) != o.resources.end())
                return "la ressource « " + r + " » (utilisée par " + o.agent + ")";
        if (o.reserve.empty()) continue;
        for (auto& a : t.reserve)
            for (auto& b : o.reserve)
                if (pathPatternsOverlap(a, b)) return "`" + a + "` (réservé par " + o.agent + ")";
    }
    return {};
}

std::string fileSlug(const std::string& s) {
    std::string out;
    for (unsigned char c : util::toLower(util::foldAccents(s))) {
        if (std::isalnum(c)) out += (char)std::tolower(c);
        else if (!out.empty() && out.back() != '-') out += '-';
    }
    while (!out.empty() && out.back() == '-') out.pop_back();
    if (out.size() > 40) out.resize(40);
    return out.empty() ? std::string("x") : out;
}

// Dossier non versionné du projet (`_fond/`, `.claudedesk/comptes-rendus/`) : créé avec un .gitignore « * ».
static bool ensureIgnoredDir(const std::filesystem::path& dir) {
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    if (!std::filesystem::is_directory(dir, ec)) return false;
    auto gi = dir / ".gitignore";
    if (!std::filesystem::exists(gi, ec)) util::writeFileAtomic(gi, "*\n");
    return true;
}

const OrchTask* Orchestrator::dependency(const OrchTask& t) const {
    if (t.afterId <= 0) return nullptr;
    for (auto& o : tasks)
        if (o.id == t.afterId && &o != &t) return &o;
    return nullptr;
}

void Orchestrator::warnContext(OrchestratorHost& h, OrchTask& t, const ParticipantStatus& st) {
    const int level = contextLevel(st.contextTokens);
    if (level <= t.warned || t.mission || t.unled() || !t.stopNote.empty() || !st.toolRunning) return;
    const std::string msg =
        "[Message automatique — taille de la tâche]\n\nLe contexte total de ta conversation (travail antérieur compris) dépasse " +
        kTokens(level == 2 ? kContextStop : kContextWarn) + " jetons. " +
        (level == 2 ? "Arrête-toi à un état qui compile et rends ton compte rendu, avec ce qui reste à faire."
                    : "Termine l'essentiel, n'ouvre pas de nouveau sujet.") +
        " Si ton compte rendu est déjà écrit, redis-le en entier.";
    if (!h.steer(t.convId, msg)) return;  // prochain passage
    t.warned = level;
    changed = true;
    addLog(&h, t.agent + " : averti, contexte à " + kTokens(st.contextTokens) + ".");
}

bool Orchestrator::chainedFollowUp(const OrchTask& d) const {
    if (d.id <= 0 || !d.done || d.failed || !d.guardNote.empty() || !d.stopNote.empty()) return false;
    for (auto& o : tasks)
        if (o.afterId == d.id && !o.done && !o.held) return true;  // retenue ailleurs : elle ne relaie rien
    return false;
}

bool Orchestrator::retryEmptyReport(OrchestratorHost& h, OrchTask& t, const ParticipantStatus& st) {
    // (escalade des modes d'économie : elle a sa propre vérification)
    if (!settings.retryEmptyReports || t.retries >= 1 || t.mission || t.viaLocal || ultraVerifies(t)) return false;
    const std::string rep = !util::trim(st.reportText).empty() ? st.reportText : st.lastText;
    const bool empty = reportIsEmpty(rep);
    // Compte gratuit qui a répondu sans lancer le moindre outil (un seul appel) à une tâche qui demandait des commandes.
    const int calls = st.apiCalls >= t.callsAtSend ? st.apiCalls - t.callsAtSend : 0;
    const bool noShell = st.freeAccount && calls == 1 && taskNeedsShell(t.task);
    if (!empty && !noShell) return false;
    ++t.retries;
    changed = true;
    SendOptions opt{settings.workerMode, t.model, t.effort, false, isBrowserAgent(t.agent), t.lane};
    opt.noAttribution = settings.noAttribution;
    std::string msg;
    if (st.freeAccount) {
        std::string who = st.account.empty() ? std::string("gratuit") : st.account;
        if (!st.accountId.empty() && taskNeedsShell(t.task) &&
            std::find(noShellAccounts_.begin(), noShellAccounts_.end(), st.accountId) == noShellAccounts_.end()) {
            noShellAccounts_.push_back(st.accountId);
            addLog(&h, "Le compte « " + who + " » n'a lancé aucune commande : les tâches à commandes ne lui seront plus "
                       "confiées d'office.", true);
        }
        t.lane = opt.lane = "claude";
        msg = "[Suite de la tâche de l'orchestrateur — reprise sur Claude]\n\n_(Le compte « " + who +
              "» n'a rendu aucun travail exploitable" + (noShell && !empty ? " (aucune commande lancée)" : "") +
              " : la tâche est reprise ici.)_ Reprends la tâche ci-dessus en vérifiant d'abord ce qui est déjà fait, mène-la "
              "au bout, puis termine par le compte rendu demandé : **Fait**, **Vérifié** (preuve), **Fichiers**, **Reste / "
              "bloquant**.";
    } else {
        msg = "[Suite de la tâche de l'orchestrateur]\n\nTon tour s'est terminé sans compte rendu. Si la tâche n'est pas "
              "finie, termine-la ; puis rends le compte rendu demandé : **Fait**, **Vérifié** (preuve), **Fichiers**, "
              "**Reste / bloquant**.";
    }
    if (!sendTo(h, t.convId, msg, opt)) return false;
    t.turnsAtSend = st.turns;
    friction(h, "compte_rendu", t.agent, "", empty ? "compte rendu vide, relancé" : "aucune commande lancée, relancé", t.task);
    addLog(&h, "↻ " + t.agent + " : compte rendu " + (empty ? "vide" : "sans aucune commande") + ", relancé" +
                   (st.freeAccount ? " sur Claude" : "") + " (sans passer par l'orchestrateur).");
    return true;
}

void Orchestrator::scanTraces(OrchestratorHost& h, OrchTask& t) {
    t.traces.clear();
    if (!settings.cleanProduct || t.convId.empty() || t.sentAt <= 0) return;
    std::vector<std::string> names;
    for (auto& a : h.agents()) names.push_back(a.name);
    // Le dépôt de ClaudeDesk : agents, cycles et cerveau sont son sujet. Mesuré : un renvoi à tort par demande.
    if (util::toLower(util::pathToUtf8(util::pathFromUtf8(h.projectDir()).filename())) == "claudedesk") return;
    const std::string base = t.isolated && settings.isolation.enabled ? integ.agentWorkDir(t.agent) : h.projectDir();
    // ClaudeDesk lui-même (ou un projet qui s'en sert comme sujet) : son nom n'est pas une trace.
    const bool selfProject = util::toLower(base).find("claudedesk") != std::string::npos;
    std::map<std::string, std::string> disk;  // contenu actuel des fichiers (une trace déjà retirée ne compte plus)
    for (const AddedText& a : h.addedSince(t.convId, t.sentAt)) {
        bool allowed = false;
        for (auto& pat : settings.steeringAllowed) allowed = allowed || pathMatchesPattern(pat, a.path);
        if (allowed) continue;
        for (std::string tr : steeringTraces(a.text, names, 3)) {
            if (selfProject && util::toLower(tr).find("claudedesk") != std::string::npos) continue;
            std::string line = tr;
            if (util::endsWith(line, "…")) line.resize(line.size() - std::string("…").size());
            if (a.path != "(commit)" && !base.empty()) {
                auto it = disk.find(a.path);
                if (it == disk.end()) {
                    std::string content;
                    std::filesystem::path f = util::pathFromUtf8(a.path);
                    if (!f.is_absolute()) f = util::pathFromUtf8(base) / f;
                    if (!util::readFile(f, content)) content.clear();
                    it = disk.emplace(a.path, content).first;
                }
                if (it->second.find(line) == std::string::npos) continue;
            }
            std::string entry = a.path == "(commit)" ? "(commit) « " + tr + " »" : "`" + a.path + "` : « " + tr + " »";
            if (std::find(t.traces.begin(), t.traces.end(), entry) == t.traces.end()) t.traces.push_back(entry);
            if (t.traces.size() >= 6) return;
        }
    }
}

std::string Orchestrator::contextFilesNote(OrchestratorHost& h) {
    if (settings.contextFileWarnKb <= 0) return {};
    const uint64_t limit = (uint64_t)settings.contextFileWarnKb * 1024;
    std::vector<ContextFile> files = autoLoadedFiles(h.projectDir());
    uint64_t total = 0;
    for (auto& f : files) total += f.bytes;
    std::string heavy;
    bool fresh = false;
    for (auto& f : files) {
        if (f.bytes < limit) continue;
        heavy += (heavy.empty() ? "" : ", ") + std::string("`") + f.path + "` (" + std::to_string(f.bytes / 1024) + " Ko)";
        auto it = contextWarned_.find(f.path);
        // Nouveau, ou grossi d'un quart depuis le dernier signalement.
        if (it == contextWarned_.end() || f.bytes > it->second + it->second / 4) {
            contextWarned_[f.path] = f.bytes;
            fresh = true;
        }
    }
    if (!fresh) return {};
    const uint64_t tokens = total / 4;  // ~4 octets par jeton (français, Markdown)
    addLog(&h, "⚠ Consignes chargées dans chaque conversation trop lourdes : " + heavy + " — ~" + kTokens((int64_t)tokens) +
                   " jetons relus par chaque agent à chaque appel.",
           true);
    return "**⚠ Contexte fixe trop lourd** : " + heavy + " — chargés automatiquement dans CHAQUE conversation (toi et "
           "chaque agent, à chaque appel), soit ~" + kTokens((int64_t)tokens) + " jetons au total. Fais-les découper tôt "
           "(tâche courte, haiku) : n'y garder que les faits stables et les règles ; déplacer le journal (mesures, "
           "historique des versions, sha, déroulé) dans un fichier lu seulement à la demande (ex. `docs/journal.md`), "
           "cité par un simple lien SANS « @ » (un « @chemin » l'importerait de nouveau). Ne fais plus consigner de "
           "journal dans ces fichiers.";
}

// Ligne de mesure en tête du compte rendu, relue par outils/audit_orchestrateur.py. Même valeurs que la ligne « Coût » ;
// une valeur inconnue (nulle ou vide) est omise, jamais mise à 0.
// « 18 appels API · 35 outils » ; sans le nombre d'outils (ancien fichier, tools < 0) : « 18 appels API ».
std::string callsSummary(int apiCalls, int tools) {
    std::string s = std::to_string(apiCalls) + (apiCalls > 1 ? " appels API" : " appel API");
    if (tools >= 0) s += " · " + std::to_string(tools) + (tools > 1 ? " outils" : " outil");
    return s;
}

static std::string reportMeasureLine(const OrchTask& t) {
    nlohmann::ordered_json m = nlohmann::ordered_json::object();
    if (!t.model.empty()) m["modele"] = t.model;
    if (!t.effort.empty()) m["effort"] = t.effort;
    if (t.cost > 0) m["cout"] = std::round(t.cost * 10000) / 10000;
    if (t.calls > 0) m["appels"] = t.calls;
    if (t.contextEnd > 0) m["contexte"] = t.contextEnd;
    if (t.sentAt > 0 && t.doneAt >= t.sentAt) m["duree_s"] = t.doneAt - t.sentAt;
    // Même priorité que le libellé envoyé au cerveau (progressSection).
    const char* etat = !t.stopNote.empty() ? "interrompue" : t.failed ? "echec" : !t.guardNote.empty() ? "interrompue" : "reussie";
    m["etat"] = etat;
    return "<!-- mesure " + m.dump() + " -->";
}

void Orchestrator::saveFullReport(OrchestratorHost& h, OrchTask& t) {
    const std::string root = h.projectDir();
    if (root.empty() || util::trim(t.report).empty()) return;
    const std::string rel = ".claudedesk/comptes-rendus";
    auto dir = util::pathFromUtf8(root) / ".claudedesk" / "comptes-rendus";
    if (!ensureIgnoredDir(dir)) return;
    // « o<départ>- » : le cycle repart à 1 à chaque orchestration.
    std::string name = (runStartedAt > 0 ? "o" + std::to_string(runStartedAt) + "-" : std::string()) + "c" +
                       std::to_string(t.cycle) + "-" + fileSlug(t.agent) + "-" +
                       std::to_string(t.doneAt > 0 ? t.doneAt : h.now()) + ".md";
    std::string body = "# " + t.agent + " — cycle " + std::to_string(t.cycle) + "\n\n" + reportMeasureLine(t) +
                       "\n\n" + t.report +
                       "\n\n---\n\n**Tâche :**\n\n" + t.task + "\n";
    if (util::writeFileAtomic(dir / name, body)) t.reportFile = rel + "/" + name;
}

int Orchestrator::jobsRunning() const {
    int n = 0;
    for (auto& j : jobs)
        if (j.running()) ++n;
    return n;
}

bool Orchestrator::jobNews() const {
    for (auto& j : jobs)
        if (!j.running() && !j.reported) return true;
    return false;
}

// Git Bash, celui de Claude Code ("" = introuvable, ou sans objet hors de Windows).
static std::string gitBashPath() {
#ifdef _WIN32
    std::vector<std::string> candidates;
    if (const wchar_t* e = _wgetenv(L"CLAUDE_CODE_GIT_BASH_PATH")) candidates.push_back(util::narrow(e));
    candidates.push_back("C:/Program Files/Git/bin/bash.exe");
    candidates.push_back("C:/Program Files (x86)/Git/bin/bash.exe");
    for (auto& c : candidates) {
        std::error_code ec;
        if (!c.empty() && std::filesystem::exists(util::pathFromUtf8(c), ec)) return c;
    }
#endif
    return {};
}

std::string leadPrompt(const std::string& objective, const std::vector<AgentInfo>& agents, int maxParallel) {
    std::string p =
        "Tu choisis comment mener un objectif de travail. Tu ne le réalises pas : tu réponds par un seul objet JSON, sans "
        "autre texte.\n\nTrois conduites :\n"
        "- \"seul\" : un agent mène tout, du plan au contrôle. C'est le choix normal, le moins cher et souvent le plus "
        "rapide, y compris pour un travail qui touche plusieurs domaines (serveur puis interface, renommage partout), une "
        "série de petites corrections même indépendantes, un socle à poser avant le reste, des étapes qui se suivent. "
        "L'agent sait trancher seul les choix ordinaires de conception. En cas de doute : \"seul\".\n"
        "- \"parallele\" : l'objectif se partage en lots menés en même temps, plus vite mais un peu plus cher. Seulement si "
        "TOUT est vrai : chaque lot peut commencer tout de suite sans rien attendre d'un autre ; aucun fichier commun ; ce "
        "que chacun doit produire est déjà précisé ; chaque lot est gros (au moins " + std::to_string(kLeadPartLines) +
        " lignes à écrire) ; les lots sont de taille proche.\n"
        "- \"ouvert\" : un agent mène tout, puis se relit longuement, environ deux fois plus cher. Seulement si "
        "l'objectif dit lui-même qu'un choix de fond reste à faire (« je ne sais pas », « à décider »), ou s'il demande un "
        "produit sans en décrire le comportement (une simple liste de rubriques ne le décrit pas). La taille ne suffit "
        "pas : un produit entier dont le comportement est décrit, même en plusieurs parties et sur des "
        "milliers de lignes, va à \"seul\" ou \"parallele\".\n\nRéponse :\n"
        "{\"mode\":\"seul\",\"agent\":\"<nom exact>\",\"raison\":\"<12 mots au plus>\"}\n"
        "{\"mode\":\"parallele\",\"lots\":[{\"agent\":\"<nom exact>\",\"titre\":\"<court>\",\"tache\":\"<ce que ce lot "
        "couvre, et lui seul, en reprenant les noms de l'objectif>\",\"lignes\":<nombre estimé de lignes à écrire, tests "
        "compris>}],\"raison\":\"…\"}\n"
        "{\"mode\":\"ouvert\",\"agent\":\"<nom exact>\",\"raison\":\"…\"}\n"
        "\"agent\" : celui dont le rôle colle le mieux au cœur du travail. \"lots\" : de 2 à " +
        std::to_string(std::max(2, maxParallel)) +
        ", un agent différent par lot, et leur réunion couvre tout l'objectif sauf la vérification d'ensemble et les "
        "fichiers communs (README, index), faits après.\n\n# Agents\n";
    for (auto& a : agents) p += "- " + a.name + (a.brief.empty() ? "" : " — " + a.brief) + "\n";
    return p + "\n# Objectif\n" + util::trim(objective) + "\n";
}

std::string openQuestionsPrompt(const std::string& objective) {
    return "Un agent va réaliser l'objectif ci-dessous, encore ouvert. Pose à la personne les 3 questions au plus dont la "
           "réponse changerait le plus le résultat, et qu'il ne peut pas trancher seul : usage réel, contraintes, ce qu'elle ne "
           "veut pas. Courtes, sans jargon, une idée par question. Réponds par les questions seules, numérotées, une par "
           "ligne. Si l'objectif dit que la personne ne pourra pas répondre, ou ne veut pas de question, réponds seulement : "
           "AUCUNE.\n\n# Objectif\n" + util::trim(objective) + "\n";
}

std::vector<std::string> parseOpenQuestions(const std::string& answer) {
    std::vector<std::string> out;
    for (auto& line : util::splitLines(answer)) {
        std::string l = util::trim(line);
        l.erase(std::remove(l.begin(), l.end(), '*'), l.end());
        size_t i = 0;
        while (i < l.size() && l[i] >= '0' && l[i] <= '9') ++i;
        if (i == 0 || i >= l.size() || (l[i] != '.' && l[i] != ')')) continue;
        l = util::trim(l.substr(i + 1));
        if (l.empty() || util::startsWith(l, "@@")) continue;
        out.push_back(l);
        if (out.size() == 3) break;
    }
    return out;
}

LeadPlan parseLead(const std::string& answer, const std::vector<AgentInfo>& agents, int maxParallel) {
    LeadPlan plan;
    std::vector<std::string> names;
    for (auto& a : agents) names.push_back(a.name);
    if (!names.empty()) plan.agent = names.front();
    const size_t b = answer.find('{'), e = answer.rfind('}');
    const json j = b == std::string::npos || e == std::string::npos || e < b
                       ? json()
                       : json::parse(answer.substr(b, e - b + 1), nullptr, false);
    const auto str = [](const json& o, const char* k) {
        return o.is_object() && o.contains(k) && o[k].is_string() ? util::trim(o[k].get<std::string>()) : std::string();
    };
    const std::string mode = str(j, "mode");
    plan.why = util::firstLine(str(j, "raison"), 160);
    while (!plan.why.empty() && (plan.why.back() == '.' || plan.why.back() == ' ')) plan.why.pop_back();
    if (const int i = matchAgent(str(j, "agent"), names); i >= 0) plan.agent = names[i];
    if (mode == "ouvert") plan.mode = LeadMode::Open;
    if (mode != "parallele" || !j.contains("lots") || !j["lots"].is_array()) return plan;
    std::string refused;
    for (const json& l : j["lots"]) {
        LeadPart p;
        const int i = matchAgent(str(l, "agent"), names);
        if (i >= 0) p.agent = names[i];
        p.title = util::firstLine(str(l, "titre"), 80);
        p.task = str(l, "tache");
        if (l.is_object() && l.contains("lignes") && l["lignes"].is_number()) p.lines = (int)std::clamp(l["lignes"].get<double>(), 0.0, 1e6);
        const bool twice = std::any_of(plan.parts.begin(), plan.parts.end(), [&](const LeadPart& o) { return o.agent == p.agent; });
        if (p.agent.empty() || twice || p.task.empty()) refused = "lots mal répartis";
        else if (p.lines < kLeadPartLines) refused = "lots trop petits pour plusieurs agents";
        plan.parts.push_back(std::move(p));
    }
    if ((int)plan.parts.size() < 2 || (int)plan.parts.size() > maxParallel) refused = "lots mal répartis";
    if (refused.empty()) {
        plan.mode = LeadMode::Split;
        return plan;
    }
    if (!plan.parts.empty() && !plan.parts.front().agent.empty()) plan.agent = plan.parts.front().agent;
    plan.parts.clear();
    plan.why = refused;
    return plan;
}

std::vector<std::string> leanWorkerTools(bool browser, bool questions, bool notebooks) {
    std::vector<std::string> v = {"Bash", "Read", "Edit", "Write", "Glob", "Grep", "WebFetch", "WebSearch", "TaskStop"};
#ifdef _WIN32
    static const bool bash = !gitBashPath().empty();
    if (!bash) v.push_back("PowerShell");  // sans Git Bash, l'agent n'aurait plus aucune commande
#endif
    if (browser) v.push_back("ToolSearch");
    if (questions) v.push_back("AskUserQuestion");
    if (notebooks) v.push_back("NotebookEdit");
    return v;
}

// Interpréteur des tâches de fond : bash (Git Bash sous Windows, celui de Claude Code), sinon cmd.exe.
static void jobShell(const std::string& command, const std::string& outAbs, std::string& exe,
                     std::vector<std::string>& args) {
    std::string out = outAbs;
    std::replace(out.begin(), out.end(), '\\', '/');
#ifdef _WIN32
    if (const std::string bash = gitBashPath(); !bash.empty()) {
        exe = bash;
        args = {"-c", "{\n" + command + "\n} > \"" + out + "\" 2>&1"};
        return;
    }
    std::string one;
    for (auto& l : util::splitLines(command))
        if (!util::trim(l).empty()) one += (one.empty() ? "" : " & ") + util::trim(l);
    std::string win = outAbs;
    std::replace(win.begin(), win.end(), '/', '\\');
    exe = "cmd.exe";
    args = {"/d", "/s", "/c", "(" + one + ") > \"" + win + "\" 2>&1"};
#else
    exe = "/bin/sh";
    args = {"-c", "{\n" + command + "\n} > \"" + out + "\" 2>&1"};
#endif
}

void Orchestrator::startJob(OrchestratorHost& h, const JobRequest& req) {
    changed = true;
    const std::string first = util::firstLine(req.command, 100);
    if (!settings.backgroundJobs) {
        refuseDirective(h, "@@TACHE_DE_FOND", "tâches de fond non activées",
                        "@@TACHE_DE_FOND refusée : l'humain n'a pas activé les tâches de fond pour ce projet. Confie la "
                        "commande à un agent.");
        return;
    }
    CommandRunner* r = h.gitRunner();
    const std::string root = h.projectDir();
    if (!r || root.empty()) {
        refuseDirective(h, "@@TACHE_DE_FOND", "dossier du projet inconnu",
                        "Tâche de fond impossible (dossier du projet inconnu) : `" + first + "`.");
        return;
    }
    if (jobsRunning() >= 3) {
        refuseDirective(h, "@@TACHE_DE_FOND", "3 tâches de fond déjà en cours",
                        "Tâche de fond refusée (3 tournent déjà) : `" + first + "`. Relance-la quand l'une aura fini.");
        return;
    }
    std::string agent, dir = root;
    if (!util::trim(req.agent).empty()) {
        std::vector<std::string> names;
        for (auto& a : h.agents()) names.push_back(a.name);
        int idx = matchAgent(req.agent, names);
        if (idx < 0) {
            refuseDirective(h, "@@TACHE_DE_FOND", "agent inconnu",
                            "Tâche de fond refusée : agent inconnu « " + req.agent + " » (sans agent, elle tourne à la "
                            "racine du projet).");
            return;
        }
        agent = names[idx];
        if (isolationOn(h))
            if (const AgentLane* l = integ.findLane(agent); l && l->prepared) dir = integ.agentWorkDir(agent);
    }
    auto outDir = util::pathFromUtf8(root) / "_fond";
    if (!ensureIgnoredDir(outDir)) {
        refuseDirective(h, "@@TACHE_DE_FOND", "dossier _fond non créé", "Tâche de fond impossible : dossier `_fond/` non créé.");
        return;
    }
    BackgroundJob j;
    j.id = ++jobSeq;
    j.agent = agent;
    j.command = req.command;
    j.dir = dir;
    j.timeoutMinutes = req.timeoutMinutes > 0 ? req.timeoutMinutes : std::max(1, settings.jobTimeoutHours) * 60;
    const std::string file = std::to_string(j.id) + "-" + fileSlug(agent.empty() ? first : agent) + ".log";
    j.output = "_fond/" + file;
    std::string exe;
    std::vector<std::string> args;
    jobShell(req.command, util::pathToUtf8(outDir / file), exe, args);
    j.op = r->start(exe, args, dir, j.timeoutMinutes * 60);
    j.startedAt = h.now();
    addLog(&h, "⚙ Tâche de fond n° " + std::to_string(j.id) + (agent.empty() ? "" : " (" + agent + ")") + " lancée : " +
                   first + " → " + j.output,
           true);
    jobs.push_back(std::move(j));
}

namespace {
std::string exitText(const BackgroundJob& j) {
    return "code " + std::to_string(j.exitCode) + (chainsCommands(j.command) ? " de la dernière commande" : "");
}
}  // namespace

void Orchestrator::tickJobs(OrchestratorHost& h) {
    CommandRunner* r = nullptr;
    for (auto& j : jobs) {
        if (!j.running()) continue;
        if (j.op < 0) {  // suivi perdu (ClaudeDesk relancé, orchestration rechargée)
            j.endedAt = h.now();
            j.error = "suivi perdu (ClaudeDesk relancé ou orchestration rechargée) : la commande a pu être arrêtée ; "
                      "vérifie sa sortie";
            changed = true;
            continue;
        }
        if (!r) r = h.gitRunner();
        if (!r) return;
        CommandResult res;
        if (!r->poll(j.op, res)) continue;
        j.op = -1;
        j.endedAt = h.now();
        j.exitCode = res.exitCode;
        j.error = res.error;
        // Dernières lignes de la sortie (le fichier, la commande y écrit tout).
        std::string text;
        const std::string root = h.projectDir();
        if (!root.empty()) util::readFile(util::pathFromUtf8(root) / util::pathFromUtf8(j.output), text);
        if (text.size() > 4000) text = text.substr(utf8Start(text, text.size() - 4000));
        auto lines = util::splitLines(text);
        std::string tail;
        for (size_t i = lines.size() > 15 ? lines.size() - 15 : 0; i < lines.size(); ++i) tail += lines[i] + "\n";
        j.tail = util::trim(tail);
        changed = true;
        const bool ok = j.error.empty() && j.exitCode == 0;
        addLog(&h, std::string(ok ? "✓" : "⚠") + " Tâche de fond n° " + std::to_string(j.id) + " terminée" +
                       (j.error.empty() ? " (" + exitText(j) + ")" : " : " + j.error) + " en " +
                       util::humanDuration(j.endedAt - j.startedAt) + ".",
               !ok);
    }
}

std::string Orchestrator::jobsSection(int64_t now, bool running) const {
    std::string r;
    for (auto& j : jobs) {
        if (running != j.running() || (!running && j.reported)) continue;
        const std::string who = j.agent.empty() ? std::string("racine du projet") : j.agent;
        if (running) {
            int64_t mins = j.startedAt > 0 && now > j.startedAt ? (now - j.startedAt) / 60 : 0;
            r += "- n° " + std::to_string(j.id) + " (" + who + ") — depuis " + std::to_string(mins) + " min : `" +
                 util::firstLine(j.command, 120) + "` ; sortie `" + j.output + "`\n";
            continue;
        }
        const bool ok = j.error.empty() && j.exitCode == 0;
        r += "### Tâche de fond n° " + std::to_string(j.id) + " (" + who + ") — " +
             (ok ? "terminée (" + exitText(j) + ")"
                 : j.error.empty() ? "ÉCHEC (" + exitText(j) + ")" : "ÉCHEC : " + j.error) +
             " en " + util::humanDuration(std::max<int64_t>(0, j.endedAt - j.startedAt)) + "\n`" +
             util::firstLine(j.command, 160) + "`\nSortie complète : `" + j.output + "`" +
             (j.tail.empty() ? std::string(" (vide)\n") : ", dernières lignes :\n```\n" + j.tail + "\n```\n") + "\n";
    }
    if (r.empty()) return r;
    return running ? "## Tâches de fond toujours en cours\n" + r + "\n" : "## Tâches de fond terminées\n" + r;
}

// Compte rendu intermédiaire utile : quelque chose de neuf à rapporter, rien en file qui puisse partir (la place
// libre serait aussitôt prise), une place libre et au moins un agent libre — sinon le cerveau ne pourrait rien
// lancer. S'appuie sur `held`, posé par le `dispatch` du même passage.
bool Orchestrator::partialReportUseful(OrchestratorHost& h) const {
    if (!settings.rollingReports || finalRequested_ || exhausted() || lead_ == Lead::Parts) return false;
    // Ultra low hors de la courbe : le cerveau (le modèle le plus cher) reçoit les comptes rendus regroupés.
    if (settings.localModes.mode == EconomyMode::UltraLow && pacer.active() && lastPacer.state != PacerState::Below)
        return false;
    if (settings.maxCycles > 0 && cycle >= settings.maxCycles) return false;
    bool fresh = jobNews();
    int running = 0;
    std::vector<std::string> busyAgents;
    bool waiting = false;  // du travail en cours, ou en file et retenu
    for (auto& t : tasks) {
        // Travail d'un super agent (forParent) : il en reçoit les comptes rendus, mais il occupe des places.
        // Une tâche dont la suite conditionnelle vient de partir n'appelle pas le cerveau : son compte rendu attend.
        if (t.done && !t.reported && !t.forParent && !chainedFollowUp(t)) fresh = true;
        if (t.done) continue;
        if (!t.sent && !t.held && !t.forParent) return false;  // en file, prête à partir
        waiting = true;
        if (t.sent && !t.mission) ++running;  // un super agent ne prend pas de place
        // Un agent qui a une tâche en file n'est pas libre non plus.
        if (std::find(busyAgents.begin(), busyAgents.end(), t.agent) == busyAgents.end()) busyAgents.push_back(t.agent);
    }
    if (!fresh || !waiting || running >= std::max(1, settings.maxParallel)) return false;
    return busyAgents.size() < h.agents().size() && h.agentSlot(false);
}

bool Orchestrator::sendReport(OrchestratorHost& h, bool partial) {
    // La rotation éventuelle du cerveau (trop chargé, froid) est gérée par sendBrain.
    // Fichiers des tâches encore en cours : pour signaler ce qu'elles modifient sous les comptes rendus terminés.
    for (auto& t : tasks)
        if (t.sent && !t.done) refreshFiles(h, t);
    for (auto& t : tasks)
        if (t.done && !t.reported && !t.forParent && t.reportFile.empty()) saveFullReport(h, t);
    std::string report = buildReport(partial, h.now());
    if (std::string cf = contextFilesNote(h); !cf.empty()) {
        size_t cut = report.find("\n---\n");
        report.insert(cut == std::string::npos ? report.size() : cut, "\n" + cf + "\n");
    }
    ++reportsThisCycle_;
    std::string done;
    for (auto& t : tasks)
        if (t.done && !t.reported && !t.forParent) done += (done.empty() ? "" : ", ") + t.agent;
    markReported();
    if (partial)
        addLog(&h, "Compte rendu intermédiaire (" + done + ") envoyé à l'orchestrateur ; " +
                       std::to_string(tasksInFlight()) + " agent(s) toujours au travail.");
    else
        addLog(&h, "Comptes rendus de l'étape " + std::to_string(cycle) + " envoyés à l'orchestrateur.");
    return sendBrain(h, report);
}

void Orchestrator::tickWorking(OrchestratorHost& h) {
    if (state != OrchState::Working) return;
    if (h.status(brainConvId).busy) return;  // l'utilisateur discute avec l'orchestrateur
    if (brainChatReply(h)) return;
    if (lead_ == Lead::Asking) {
        pollLead(h);
        return;
    }
    if (lead_ == Lead::Questions) {
        pollQuestions(h);
        return;
    }
    // Demandes d'accès tranchées par l'utilisateur : la réponse part sans attendre les agents. Une réponse d'office
    // (chemin introuvable, déjà lisible…) part avec le prochain compte rendu tant qu'il en reste un à venir.
    if (!access.replies.empty() && !access.hasPending() && !exhausted() &&
        (settings.maxCycles <= 0 || cycle < settings.maxCycles)) {
        const bool reportDue = tasksInFlight() > 0 || jobsRunning() > 0 || jobNews() || pubJob_ ||
                               std::any_of(tasks.begin(), tasks.end(), [](const OrchTask& t) {
                                   return t.done && !t.reported && !t.forParent;
                               });
        if ((accessDecided_ || !reportDue) && usageOk(h)) {
            sendBrain(h, "");
            return;
        }
    }
    if (tasksInFlight() > 0) {
        // Au fil de l'eau : un agent a fini, d'autres travaillent encore — le cerveau peut relancer les agents libres.
        const bool wake = publishWake_ && !exhausted() && (settings.maxCycles <= 0 || cycle < settings.maxCycles);
        if ((wake || partialReportUseful(h)) && usageOk(h)) sendReport(h, true);
        return;
    }
    if (pubJob_) return;                // son résultat part avec ce compte rendu
    if (assembleParts(h) || concludeSolo(h)) return;
    if (access.hasPending() && jobsRunning() == 0 && !jobNews() && teamNotes_.empty() &&
        std::none_of(tasks.begin(), tasks.end(), [](const OrchTask& t) { return t.done && !t.reported && !t.forParent; }))
        return;  // rien à raconter : la suite attend la réponse de l'humain
    if (publishHold_ && publish_.state == PublishState::Pending) return;  // rien à dire avant la réponse de l'humain
    // Il a répondu qu'il attendait la publication : aucun appel tant que rien ne change.
    if (publishAwaited_ && !finalRequested_ && *publishStage() && !publishNews() && jobsRunning() == 0 && teamNotes_.empty() &&
        std::none_of(tasks.begin(), tasks.end(), [](const OrchTask& t) { return t.done && !t.reported && !t.forParent; }))
        return;
    // Il sait que les tests en ligne tournent et n'a rien confié d'autre : leur résultat le réveillera.
    if (publish_.ci.state == CiState::Watching && ciAnnounced_ && !publishWake_ && jobsRunning() == 0 && teamNotes_.empty() &&
        std::none_of(tasks.begin(), tasks.end(), [](const OrchTask& t) { return t.done && !t.reported && !t.forParent; }))
        return;
    // Plus aucun agent au travail, mais une tâche de fond tourne : le compte rendu attend sa fin, sauf s'il y a du neuf
    // (tâche d'agent terminée, tâche de fond finie) — le cerveau peut alors relancer l'équipe pendant qu'elle tourne.
    if (jobsRunning() > 0) {
        bool fresh = jobNews() || !teamNotes_.empty() || publishWake_;
        for (auto& t : tasks)
            if (t.done && !t.reported && !t.forParent) fresh = true;
        if (!fresh) return;
        if (!finalRequested_ && !usageOk(h)) return;
        sendReport(h, true);
        return;
    }
    // Le plafond du compte passe avant le budget : il suspend (reprise à la prochaine session) sans faire conclure.
    if (!finalRequested_ && !usageOk(h)) return;
    if (exhausted()) {
        if (settings.strictBudget && !finalRequested_) {
            finalRequested_ = true;
            addLog(&h, "Budget épuisé : l'orchestrateur doit conclure avec un bilan.", true);
        } else {
            budgetPause(h);
            return;
        }
    } else if (settings.maxCycles > 0 && cycle >= settings.maxCycles) {
        pauseFrom(OrchState::Working,
                  "nombre maximal de cycles atteint (" + std::to_string(settings.maxCycles) + ") — augmentez-le puis reprenez", &h);
        cyclePause_ = true;
        return;
    }
    if (!finalRequested_ && !usageOk(h)) return;
    sendReport(h, false);
}

std::string Orchestrator::rotationReasonFor(const ParticipantStatus& st, const std::string& convId, int64_t now,
                                            const std::string& nextModel, const std::string& nextEffort) const {
    if (convId.empty()) return {};
    bool brain = convId == brainConvId;
    auto it = convTasks_.find(convId);
    int n = it == convTasks_.end() ? 0 : it->second;
    return rotationReason(settings, st, n, brain, now, cacheTtlSeconds(brain), nextModel, nextEffort);
}

std::string Orchestrator::holdChatForRotation(OrchestratorHost& h) {
    if (brainConvId.empty() || !chatRotateFrom_.empty()) return {};
    if (!h.ensureOpen(brainConvId)) return {};
    ParticipantStatus st = h.status(brainConvId);
    if (!st.exists || st.busy) return {};  // occupé : le message attend son tour, le cache est chaud
    // Le message part avec les réglages de la conversation : ni modèle ni effort ne changent.
    std::string why = brainRotating_ ? std::string("récap déjà en cours")
                                     : rotationReasonFor(st, brainConvId, h.now(), {}, {});
    if (why.empty()) return {};
    chatRotateFrom_ = brainConvId;
    changed = true;
    if (!brainRotating_ && overloaded(settings, st)) friction(h, "contexte", "cerveau", "", "contexte trop chargé", why);
    addLog(&h, "↻ Orchestrateur : résumé avant votre message, qui partira ensuite — " + why + ".", true);
    if (!brainRotating_)
        if (std::string nid = h.rotate("", brainConvId); !nid.empty()) conversationReplaced(brainConvId, nid);
    return why;
}

bool Orchestrator::chatRotationReady(OrchestratorHost& h) {
    if (chatRotateFrom_.empty()) return false;
    if (brainConvId == chatRotateFrom_) {
        if (brainRotating_) return false;  // le compte rendu en attente fait la même rotation
        std::string nid = h.rotate("", brainConvId);
        if (nid.empty()) return false;  // récap en cours
        addLog(&h, "↻ Orchestrateur : contexte allégé (résumé + nouvelle conversation) avant votre message.", true);
        conversationReplaced(brainConvId, nid);
    }
    // Un compte rendu passe d'abord ; le message suit quand le cerveau a répondu.
    if (!pendingBrain_.empty() || state == OrchState::Thinking) return false;
    if (!h.ensureOpen(brainConvId)) return false;
    ParticipantStatus st = h.status(brainConvId);
    if (!st.exists || st.busy) return false;
    // Conversation neuve : sa réponse à votre message doit être lue (directives éventuelles), pas ignorée.
    brainSeenTurns_ = brainTurnsAtSend_ = st.turns;
    brainCostAtSend_ = st.costUsd;
    chatRotateFrom_.clear();
    changed = true;
    return true;
}

void Orchestrator::conversationReplaced(const std::string& oldId, const std::string& newId) {
    if (oldId.empty() || newId.empty() || oldId == newId) return;
    if (brainConvId == oldId) {
        brainConvId = newId;
        brainSeenTurns_ = -1;
        brainRefresh_ = true;
        brainRotating_ = false;
    }
    for (auto& [agent, id] : agentConv)
        if (id == oldId) id = newId;
    convTasks_.erase(oldId);
    changed = true;
}

std::string Orchestrator::brainRefresher(bool withObjective) const {
    std::string r = "_(Contexte allégé : ta conversation précédente a été résumée ; son récap figure dans ton contexte, avec "
                    "les notes du projet. Le protocole @@DELEGUER / @@HUMAIN / @@TERMINE est inchangé.)_\n\n";
    if (withObjective)
        r += "# Rappel de l'objectif\n" + util::trim(settings.runObjective()) + "\n\nCycle " + std::to_string(cycle) +
             " ; utilise les noms d'agents exacts (liste dans ton contexte).\n\n";
    // État tenu par ClaudeDesk : il fait foi sur le récap rédigé (qui peut dater ou se tromper).
    std::string open, queued;
    for (auto& t : tasks) {
        if (t.done || t.forParent) continue;
        std::string line = "- " + t.agent + " · " + taskName(t) + "\n";
        (t.sent ? open : queued) += line;
    }
    if (doneLog_.empty() && open.empty() && queued.empty()) return r;
    r += "## État des tâches relevé par ClaudeDesk (fait foi sur le récap)\n";
    if (!doneLog_.empty()) {
        r += "Terminées (les plus récentes en dernier) :\n";
        size_t from = doneLog_.size() > 20 ? doneLog_.size() - 20 : 0;
        for (size_t i = from; i < doneLog_.size(); ++i) r += "- " + doneLog_[i] + "\n";
    }
    if (!open.empty()) r += "En cours :\n" + open;
    if (!queued.empty()) r += "En file :\n" + queued;
    return r + "\nAvant de relancer un « reste à faire » du récap, vérifie qu'il n'est pas déjà dans les terminées.\n\n";
}

// ---------------------------------------------------------------------------
// Persistance
// ---------------------------------------------------------------------------

json Orchestrator::toJson() const {
    json samples = json::array();
    for (auto& r : ratioSamples) samples.push_back({r.window, r.cost});
    json jt = json::array();
    for (auto& t : tasks) {
        jt.push_back({{"agent", t.agent},   {"task", t.task},     {"convId", t.convId},       {"model", t.model}, {"modelChosen", t.modelChosen},
                      {"effort", t.effort}, {"cycle", t.cycle},   {"turnsAtSend", t.turnsAtSend},
                      {"costAtSend", t.costAtSend}, {"sent", t.sent}, {"done", t.done}, {"failed", t.failed},
                      {"report", t.report}, {"reported", t.reported}, {"sentAt", t.sentAt}, {"doneAt", t.doneAt},
                      {"callsAtSend", t.callsAtSend}, {"toolsAtSend", t.toolsAtSend}, {"readAtSend", t.readAtSend}, {"writeAtSend", t.writeAtSend},
                      {"outAtSend", t.outAtSend}, {"calls", t.calls}, {"tools", t.tools}, {"cacheRead", t.cacheRead},
                      {"cacheWrite", t.cacheWrite}, {"output", t.output}, {"contextEnd", t.contextEnd}, {"cost", t.cost},
                      {"guardNote", t.guardNote}, {"followedUp", t.followedUp}, {"warned", t.warned},
                      {"stopNote", t.stopNote}, {"stopBy", t.stopBy}, {"stopAt", t.stopAt}, {"forced", t.forced},
                      {"localId", t.localId}, {"localType", t.localType},
                      {"localDeps", t.localDeps}, {"localSpec", t.localSpec}, {"viaLocal", t.viaLocal},
                      {"localTried", t.localTried}, {"localAttempts", t.localAttempts}, {"localRouting", t.localRouting},
                      {"escStep", t.escStep}, {"escAttempt", t.escAttempt}, {"extraLocalRounds", t.extraLocalRounds},
                      {"claudeAttempts", t.claudeAttempts}, {"frozenAtSend", t.frozenAtSend}, {"usageAtSend", t.usageAtSend},
                      {"lastFailure", t.lastFailure}, {"integrating", t.integrating}, {"fixRounds", t.fixRounds}, {"isolated", t.isolated},
                      {"tests", t.tests}, {"integNote", t.integNote}, {"commit", t.commit}, {"priorReport", t.priorReport},
                      {"branch", t.branch}, {"lane", t.lane}, {"account", t.account}, {"freeAccount", t.freeAccount},
                      {"reserve", t.reserve}, {"reportFile", t.reportFile}, {"id", t.id}});
        if (!t.title.empty()) jt.back()["title"] = t.title;
        if (!t.committed.empty()) jt.back()["committed"] = t.committed;
        if (!t.resources.empty()) jt.back()["resources"] = t.resources;
        if (t.afterId) jt.back().update({{"after", t.after}, {"afterId", t.afterId}});
        if (!t.rulesTold.empty()) jt.back()["rulesTold"] = t.rulesTold;
        if (t.quietTold) jt.back()["quietTold"] = t.quietTold;
        if (t.contextAtSend) jt.back()["contextAtSend"] = t.contextAtSend;
        if (t.retries) jt.back()["retries"] = t.retries;
        if (t.traceFix) jt.back()["traceFix"] = true;
        if (t.retouching) jt.back()["retouching"] = true;
        if (!t.traces.empty()) jt.back()["traces"] = t.traces;
        if (t.mission)
            jt.back().update({{"mission", true}, {"awaiting", t.awaiting}, {"rounds", t.rounds},
                              {"superNudges", t.superNudges}, {"closing", t.closing}, {"subTasks", t.subTasks},
                              {"superMsg", t.superMsg}, {"superNote", t.superNote},
                              {"outbox", t.outbox}});
        if (t.billed > 0) jt.back()["billed"] = t.billed;
        if (t.solo) jt.back()["solo"] = true;
        if (t.review) jt.back()["review"] = true;
        if (t.handback) jt.back()["handback"] = true;
        if (t.priorOutput > 0) jt.back()["priorOutput"] = t.priorOutput;
        if (t.part) jt.back()["part"] = true;
        if (!t.parent.empty()) jt.back().update({{"parent", t.parent}, {"forParent", t.forParent}});
        if (t.traced) jt.back()["traced"] = true;
        json jf = json::array();
        for (auto& f : t.files) jf.push_back({f.path, f.time});
        if (!jf.empty()) jt.back()["files"] = jf;
    }
    json jj = json::array();
    for (auto& j : jobs)
        jj.push_back({{"id", j.id}, {"agent", j.agent}, {"command", j.command}, {"dir", j.dir}, {"output", j.output},
                      {"timeoutMinutes", j.timeoutMinutes}, {"startedAt", j.startedAt}, {"endedAt", j.endedAt},
                      {"exitCode", j.exitCode}, {"error", j.error}, {"tail", j.tail}, {"reported", j.reported}});
    json jl = json::array();
    for (auto& l : log) jl.push_back({{"t", l.time}, {"text", l.text}, {"important", l.important}});
    json jq = json::array();
    for (auto& q : questions)
        jq.push_back({{"title", q.title}, {"text", q.text}, {"options", q.options}, {"suggestions", q.suggestions}});
    json ja = json::array();
    for (auto& a : pendingAgents) {
        ja.push_back({{"name", a.name}, {"notes", a.notes}});
        if (a.super) ja.back().update({{"super", true}, {"team", a.team}});
    }
    json jsa = json::array();
    for (auto& s : settings.superAgents) jsa.push_back({{"name", s.name}, {"team", s.team}});
    json jh = json::array();
    for (auto& q : qaHistory) jh.push_back({{"t", q.time}, {"q", q.question}, {"a", q.answer}});
    const auto& s = settings;
    json out = {{"version", 5},
            {"settings",
             {{"objective", s.objective},
              {"maxCycles", s.maxCycles},
              {"maxParallel", s.maxParallel},
              {"soloAgent", s.soloAgent},
              {"autoLead", s.autoLead},
              {"soloReviewTokens", s.soloReviewTokens},
              {"rollingReports", s.rollingReports},
              {"allowNewAgents", s.allowNewAgents},
              {"superAgents", jsa},
              {"allowSuperAgents", s.allowSuperAgents},
              {"maxSuperAgents", s.maxSuperAgents},
              {"superMaxRounds", s.superMaxRounds},
              {"superModel", s.superModel},
              {"superEffort", s.superEffort},
              {"brainInterrupts", s.brainInterrupts},
              {"backgroundJobs", s.backgroundJobs},
              {"jobTimeoutHours", s.jobTimeoutHours},
              {"maxAgents", s.maxAgents},
              {"visualChecks", s.visualChecks}, {"projectKind", s.projectKind},
              {"browserAgents", s.browserAgents},
              {"agentGit", s.agentGit},
              {"publish", s.publish},
              {"createRemote", s.createRemote},
              {"remoteName", s.remoteName},
              {"repoDir", s.repoDir},
              {"standingRules", s.standingRules},
              {"quietUntil", s.quietUntil},
              {"pace", s.pace},
              {"workerMode", s.workerMode},
              {"agentApprovals", s.agentApprovals},
              {"brainMode", s.brainMode},
              {"budgetMode", s.budgetMode},
              {"maxCostUsd", s.maxCostUsd},
              {"sessionShare", s.sessionShare},
              {"usagePause", s.usagePause},
              {"weeklyPause", s.weeklyPause},
              {"strictBudget", s.strictBudget},
              {"budgetTolerance", s.budgetTolerance},
              {"budgetEnd", s.budgetEnd},
              {"toleranceEnd", s.toleranceEnd},
              {"contextRotation", s.contextRotation},
              {"recapOnPhaseEnd", s.recapOnPhaseEnd},
              {"rotateAtTokens", s.rotateAtTokens},
              {"rotateAfterTasks", s.rotateAfterTasks},
              {"rotateWhenCold", s.rotateWhenCold},
              {"coldRotateTokens", s.coldRotateTokens},
              {"cacheTtlMinutes", s.cacheTtlMinutes},
              {"brainLongCache", s.brainLongCache},
              {"rotateOnSwitch", s.rotateOnSwitch},
              {"switchRotateTokens", s.switchRotateTokens},
              {"brainReadOnly", s.brainReadOnly},
              {"brainEditDocs", s.brainEditDocs},
              {"leanAgents", s.leanAgents},
              {"reportMaxChars", s.reportMaxChars},
              {"maxCallsPerTask", s.maxCallsPerTask},
              {"taskContextLimit", s.taskContextLimit},
              {"quality", s.quality},
              {"allowedModels", s.allowedModels},
              {"maxEffort", s.maxEffort},
              {"defaultWorkerModel", s.defaultWorkerModel},
              {"defaultWorkerEffort", s.defaultWorkerEffort},
              {"brainModel", s.brainModel},
              {"brainEffort", s.brainEffort},
              {"brainSelfModel", s.brainSelfModel},
              {"brainExtraDirs", s.brainExtraDirs},
              {"cleanProduct", s.cleanProduct},
              {"steeringAllowed", s.steeringAllowed},
              {"noAttribution", s.noAttribution},
              {"contextFileWarnKb", s.contextFileWarnKb},
              {"retryEmptyReports", s.retryEmptyReports},
              {"localModes", s.localModes.toJson()},
              {"isolation", isolationToJson(s.isolation)}}},
            {"integrator", integ.toJson()},
            {"state", stateKey(state)},
            {"resumeState", stateKey(resumeState_)},
            {"pauseReason", pauseReason},
            {"pauseDeadline", pauseDeadline},
            {"cycle", cycle},
            {"runStartedAt", runStartedAt},
            {"toDeliver", [this] {
                 nlohmann::json a = nlohmann::json::array();
                 for (auto& d : toDeliver_) a.push_back({d.agent, d.name, d.doneAt, d.why});
                 return a;
             }()},
            {"pacer", pacer.toJson()},
            {"spentUsd", spentUsd},
            {"brainSpentUsd", brainSpentUsd},
            {"usageSpent", usageSpent},
            {"ratioSamples", samples},
            {"ratioAnchor", {ratioAnchorUsage_, ratioAnchorCost_}},
            {"costHistory", costHistory},
            {"windowBase", windowBase},
            {"windowSpent", windowSpent},
            {"lastFiveHour", lastFiveHour_},
            {"windowResetsAt", windowResetsAt_},
            {"allowanceOverride", allowanceOverride_},
            {"overrideShare", overrideShare_},
            {"costBaseline", costBaseline_},
            {"convTasks", convTasks_},
            {"subscription", subscription},
            {"brainConvId", brainConvId},
            {"brainRefresh", brainRefresh_},
            {"soloBrainIdle", soloBrainIdle_},
            {"soloReport", soloReport_},
            {"openObjective", openObjective_},
            {"openNotes", openNotes_},
            {"leadAgent", leadAgent_},
            {"lead", (int)lead_},
            {"rulesTold", rulesTold_},
            {"quietTold", quietTold_},
            {"rulesDue", rulesDue_},
            {"rulesSeen", rulesSeen_},
            {"quietSpent", quietSpent_},
            {"quietNudged", quietNudged_},
            {"agentConv", agentConv},
            {"tasks", jt},
            {"jobs", jj},
            {"jobSeq", jobSeq},
            {"taskSeq", taskSeq_},
            {"doneLog", doneLog_},
            {"noShellAccounts", noShellAccounts_},
            {"log", jl},
            {"finalSummary", finalSummary},
            {"humanQuestion", humanQuestion},
            {"questions", jq},
            {"questionSeq", questionSeq},
            {"qaHistory", jh},
            {"pendingAgents", ja},
            {"access", access.toJson()},
            {"teamNotes", teamNotes_},
            {"preparedNote", preparedNote_},
            {"publishRequest", publishToJson(publish_)},
            {"brainGh", {{"dir", brainGh_.first}, {"repo", brainGh_.second}}},
            {"publishChecking", pubJob_ && !pubJob_->send},
            {"publishNote", publishNote_},
            {"publishHold", publishHold_},
            {"publishWake", publishWake_},
            {"publishAwaited", publishAwaited_},
            {"publishCiAnnounced", ciAnnounced_},
            {"qualityTold", qualityTold_},
            {"paceTold", paceTold_},
            {"excellenceBrainModel", excellenceBrainModel},
            {"excellenceBrainEffort", excellenceBrainEffort},
            {"localTaskTypes", localTaskTypes},
            {"localTaskDone", localTaskDone},
            {"brainTurnsAtSend", brainTurnsAtSend_},
            {"draining", draining_},
            {"cyclePause", cyclePause_},
            {"pausedDirectivesTurn", pausedDirectivesTurn_},
            {"pausedDirectives", pausedDirectives_},
            {"brainResend", brainResend_},
            {"resumeOnLaunch", resumeOnLaunch},
            {"brainSeenTurns", brainSeenTurns_},
            {"brainCostAtSend", brainCostAtSend_},
            {"lastBrainMessage", lastBrainMessage_},
            {"nudges", nudges_},
            {"finalRequested", finalRequested_},
            {"usageWindow", usageWindow_},
            {"pauseNote", pauseNote},
            {"pauseUntil", pauseUntil}};
    // Écrits seulement s'ils servent : un fichier sans demande de propositions reste comme avant.
    json& set = out["settings"];
    if (s.suggest) set["suggest"] = true;
    if (!s.suggestFocus.empty()) set["suggestFocus"] = s.suggestFocus;
    if (s.nextSuggest) set["nextSuggest"] = *s.nextSuggest;
    if (s.nextObjective) set["nextObjective"] = *s.nextObjective;
    if (s.nextFocus) set["nextFocus"] = *s.nextFocus;
    if (accessDecided_) out["accessDecided"] = true;  // la réponse part sans attendre, même après relecture
    return out;
}

void Orchestrator::fromJson(const json& j) {
    json s = j.value("settings", json::object());
    auto& st = settings;
    st.objective = s.value("objective", std::string());
    st.suggest = s.value("suggest", false);
    st.suggestFocus = s.value("suggestFocus", std::string());
    st.nextSuggest.reset();
    st.nextObjective.reset();
    st.nextFocus.reset();
    if (s.contains("nextSuggest")) st.nextSuggest = s.value("nextSuggest", false);
    if (s.contains("nextObjective")) st.nextObjective = s.value("nextObjective", std::string());
    if (s.contains("nextFocus")) st.nextFocus = s.value("nextFocus", std::string());
    st.maxCycles = s.value("maxCycles", st.maxCycles);
    st.maxParallel = s.value("maxParallel", st.maxParallel);
    st.soloAgent = s.value("soloAgent", st.soloAgent);
    st.autoLead = s.value("autoLead", st.autoLead);
    st.soloReviewTokens = std::max(0, s.value("soloReviewTokens", st.soloReviewTokens));
    st.rollingReports = s.value("rollingReports", st.rollingReports);
    st.allowNewAgents = s.value("allowNewAgents", st.allowNewAgents);
    st.superAgents.clear();
    for (auto& js : s.value("superAgents", json::array())) {
        if (!js.is_object()) continue;
        SuperAgentDef d;
        d.name = js.value("name", std::string());
        for (auto& m : js.value("team", json::array()))
            if (m.is_string()) d.team.push_back(m.get<std::string>());
        if (!d.name.empty()) st.superAgents.push_back(std::move(d));
    }
    st.allowSuperAgents = s.value("allowSuperAgents", st.allowSuperAgents);
    st.maxSuperAgents = std::max(0, s.value("maxSuperAgents", st.maxSuperAgents));
    st.superMaxRounds = std::max(1, s.value("superMaxRounds", st.superMaxRounds));
    st.superModel = s.value("superModel", st.superModel);
    st.superEffort = s.value("superEffort", st.superEffort);
    st.brainInterrupts = s.value("brainInterrupts", st.brainInterrupts);
    st.backgroundJobs = s.value("backgroundJobs", st.backgroundJobs);
    st.jobTimeoutHours = std::max(1, s.value("jobTimeoutHours", st.jobTimeoutHours));
    st.maxAgents = std::max(0, s.value("maxAgents", st.maxAgents));
    st.visualChecks = s.value("visualChecks", st.visualChecks);
    st.projectKind = s.value("projectKind", st.projectKind);
    st.browserAgents.clear();
    if (s.contains("browserAgents") && s["browserAgents"].is_array())
        for (auto& a : s["browserAgents"])
            if (a.is_string()) st.browserAgents.push_back(a.get<std::string>());
    st.agentGit = s.value("agentGit", st.agentGit);
    st.createRemote = s.value("createRemote", st.createRemote);
    st.remoteName = s.value("remoteName", st.remoteName);
    st.repoDir = repoDirSetting(s.value("repoDir", st.repoDir));
    st.standingRules = s.value("standingRules", st.standingRules);
    st.quietUntil = s.value("quietUntil", st.quietUntil);
    st.pace = s.contains("pace") && (s["pace"] == kPaceSave || s["pace"] == kPaceFast) ? s["pace"].get<std::string>() : kPaceBalanced;
    st.workerMode = s.value("workerMode", st.workerMode);
    st.agentApprovals = s.value("agentApprovals", st.agentApprovals);
    // Version 5 : « tout accepter » par défaut. L'ancien défaut (« edits », ou rien) suit ; « ask », choix explicite,
    // est gardé. L'état réenregistré porte la version 5 : un « edits » choisi ensuite est respecté.
    if (j.value("version", 0) < 5 && s.value("agentApprovals", std::string("edits")) == "edits") st.agentApprovals = "all";
    st.brainMode = s.value("brainMode", st.brainMode);
    st.budgetMode = s.value("budgetMode", st.budgetMode);
    st.maxCostUsd = s.value("maxCostUsd", st.maxCostUsd);
    st.sessionShare = s.value("sessionShare", st.sessionShare);
    st.usagePause = s.value("usagePause", st.usagePause);
    st.weeklyPause = s.value("weeklyPause", st.weeklyPause);
    st.strictBudget = s.value("strictBudget", st.strictBudget);
    st.budgetTolerance = s.value("budgetTolerance", st.budgetTolerance);
    st.budgetEnd = s.value("budgetEnd", st.budgetEnd);
    st.toleranceEnd = s.value("toleranceEnd", st.toleranceEnd);
    st.contextRotation = s.value("contextRotation", st.contextRotation);
    st.recapOnPhaseEnd = s.value("recapOnPhaseEnd", st.recapOnPhaseEnd);
    // Ancien réglage « rotateAtContext » (part d'une fenêtre de 1 M, soit ~450 k) : ignoré, on passe au seuil en jetons.
    st.rotateAtTokens = s.value("rotateAtTokens", st.rotateAtTokens);
    st.rotateAfterTasks = s.value("rotateAfterTasks", st.rotateAfterTasks);
    st.rotateWhenCold = s.value("rotateWhenCold", st.rotateWhenCold);
    st.coldRotateTokens = s.value("coldRotateTokens", st.coldRotateTokens);
    // Version 3 : seuil du cache froid abaissé (80 k → 50 k) ; une valeur réglée à la main est gardée.
    if (j.value("version", 0) < 3 && st.coldRotateTokens == 80000) st.coldRotateTokens = OrchestratorSettings{}.coldRotateTokens;
    if (j.value("version", 0) < 4 && st.rotateAtTokens == 120000) st.rotateAtTokens = OrchestratorSettings{}.rotateAtTokens;
    st.cacheTtlMinutes = s.value("cacheTtlMinutes", st.cacheTtlMinutes);
    st.brainLongCache = s.value("brainLongCache", st.brainLongCache);
    st.rotateOnSwitch = s.value("rotateOnSwitch", st.rotateOnSwitch);
    st.switchRotateTokens = s.value("switchRotateTokens", st.switchRotateTokens);
    st.brainReadOnly = s.value("brainReadOnly", st.brainReadOnly);
    st.brainEditDocs = s.value("brainEditDocs", st.brainEditDocs);
    st.leanAgents = s.value("leanAgents", st.leanAgents);
    st.reportMaxChars = s.value("reportMaxChars", st.reportMaxChars);
    st.maxCallsPerTask = s.value("maxCallsPerTask", st.maxCallsPerTask);
    st.taskContextLimit = s.value("taskContextLimit", st.taskContextLimit);
    if (s.contains("allowedModels") && s["allowedModels"].is_array()) {
        st.allowedModels.clear();
        for (auto& m : s["allowedModels"])
            if (m.is_string()) st.allowedModels.push_back(m.get<std::string>());
    }
    // Valeur absente, inconnue ou d'un autre type : équilibré.
    st.quality = s.contains("quality") && s["quality"] == kQualityExcellence ? kQualityExcellence : kQualityBalanced;
    st.maxEffort = s.value("maxEffort", st.maxEffort);
    st.defaultWorkerModel = s.value("defaultWorkerModel", st.defaultWorkerModel);
    st.defaultWorkerEffort = s.value("defaultWorkerEffort", st.defaultWorkerEffort);
    st.brainModel = s.value("brainModel", st.brainModel);
    st.brainEffort = s.value("brainEffort", st.brainEffort);
    st.brainSelfModel = s.value("brainSelfModel", st.brainSelfModel);
    auto strings = [&](const char* key, std::vector<std::string>& out) {
        if (!s.contains(key) || !s[key].is_array()) return;
        out.clear();
        for (auto& v : s[key])
            if (v.is_string()) out.push_back(v.get<std::string>());
    };
    strings("brainExtraDirs", st.brainExtraDirs);
    st.cleanProduct = s.value("cleanProduct", st.cleanProduct);
    strings("steeringAllowed", st.steeringAllowed);
    st.noAttribution = s.value("noAttribution", st.noAttribution);
    st.contextFileWarnKb = s.value("contextFileWarnKb", st.contextFileWarnKb);
    st.retryEmptyReports = s.value("retryEmptyReports", st.retryEmptyReports);
    if (s.contains("localModes")) st.localModes.fromJson(s["localModes"]);
    st.setQuality(st.quality);  // Excellence et mode d'économie ne coexistent pas
    upgradeLowBudget(st);
    if (s.contains("isolation")) st.isolation = isolationFromJson(s["isolation"]);
    // Publication. Projets d'avant le réglage : case « pousser » décochée → jamais ; cochée → sans demander, comme
    // jusque-là, sauf avec isolation où rien n'était poussé → demander.
    if (s.contains("publish"))
        st.publish = s.value("publish", st.publish);
    else if (s.contains("brainPush"))
        st.publish = !s.value("brainPush", true) ? kPublishNever : st.isolation.enabled ? kPublishAsk : kPublishAuto;
    if (st.publish != kPublishAuto && st.publish != kPublishNever) st.publish = kPublishAsk;

    state = stateFromKey(j.value("state", std::string("idle")));
    resumeState_ = stateFromKey(j.value("resumeState", std::string("idle")));
    pauseReason = j.value("pauseReason", std::string());
    pauseDeadline = j.value("pauseDeadline", (int64_t)0);
    cycle = j.value("cycle", 0);
    spentUsd = j.value("spentUsd", 0.0);
    brainSpentUsd = j.value("brainSpentUsd", 0.0);
    usageSpent = j.value("usageSpent", 0.0);
    ratioSamples.clear();
    for (auto& r : j.value("ratioSamples", json::array()))
        if (r.is_array() && r.size() == 2 && r[0].is_number() && r[1].is_number() && r[1].get<double>() > 0)
            ratioSamples.push_back({r[0].get<double>(), r[1].get<double>()});
    costHistory = j.value("costHistory", std::map<std::string, std::vector<double>>{});
    // Ancien enregistrement : la mesure part de maintenant, le passé (mal daté) n'en est pas une.
    const json anchor = j.value("ratioAnchor", json::array());
    ratioAnchorUsage_ = anchor.size() == 2 ? anchor[0].get<double>() : usageSpent;
    ratioAnchorCost_ = ratioSeenCost_ = anchor.size() == 2 ? anchor[1].get<double>() : spentUsd;
    runStartedAt = j.value("runStartedAt", (int64_t)0);
    toDeliver_.clear();
    for (auto& d : j.value("toDeliver", nlohmann::json::array()))
        if (d.is_array() && d.size() == 4 && d[0].is_string() && d[1].is_string() && d[2].is_number_integer() && d[3].is_string())
            toDeliver_.push_back({d[0].get<std::string>(), d[1].get<std::string>(), d[2].get<int64_t>(), d[3].get<std::string>()});
    pacer = QuotaPacer{};
    if (j.contains("pacer")) pacer.fromJson(j["pacer"]);
    windowBase = j.value("windowBase", -1.0);
    windowSpent = j.value("windowSpent", 0.0);
    sessionGrant_ = loggedGrant_ = -1;
    subscription = j.value("subscription", false);
    brainConvId = j.value("brainConvId", std::string());
    brainRefresh_ = j.value("brainRefresh", false);
    soloBrainIdle_ = j.value("soloBrainIdle", false);
    soloReport_ = j.value("soloReport", std::string());
    openObjective_ = j.value("openObjective", false);
    openNotes_ = j.value("openNotes", std::string());
    leadAgent_ = j.value("leadAgent", std::string());
    leadAskedAt_ = 0;
    lead_ = (Lead)std::clamp(j.value("lead", 0), 0, 4);
    rulesTold_ = j.value("rulesTold", std::string());
    quietTold_ = j.value("quietTold", (int64_t)0);
    rulesDue_ = j.value("rulesDue", false);
    rulesSeen_ = j.value("rulesSeen", std::string());
    quietSpent_ = j.value("quietSpent", false);
    quietNudged_ = j.value("quietNudged", std::set<std::string>{});
    agentConv.clear();
    if (j.contains("integrator")) integ.fromJson(j["integrator"]);
    if (j.contains("agentConv") && j["agentConv"].is_object())
        for (auto& [k, v] : j["agentConv"].items())
            if (v.is_string()) agentConv[k] = v.get<std::string>();
    tasks.clear();
    for (auto& jt : j.value("tasks", json::array())) {
        OrchTask t;
        t.agent = jt.value("agent", std::string());
        t.task = jt.value("task", std::string());
        t.convId = jt.value("convId", std::string());
        t.model = jt.value("model", std::string());
        t.modelChosen = jt.value("modelChosen", false);
        t.effort = jt.value("effort", std::string());
        t.cycle = jt.value("cycle", 0);
        t.turnsAtSend = jt.value("turnsAtSend", 0);
        t.costAtSend = jt.value("costAtSend", 0.0);
        t.sent = jt.value("sent", false);
        t.done = jt.value("done", false);
        t.failed = jt.value("failed", false);
        t.report = jt.value("report", std::string());
        // Ancien format (cycles barrières) : hors phase « agents au travail », les tâches terminées étaient rapportées.
        t.reported = jt.value("reported", t.done && j.value("state", std::string()) != "working");
        t.sentAt = jt.value("sentAt", (int64_t)0);
        t.doneAt = jt.value("doneAt", (int64_t)0);
        t.callsAtSend = jt.value("callsAtSend", 0);
        t.toolsAtSend = jt.value("toolsAtSend", -1);  // absent d'un ancien fichier : inconnu
        t.readAtSend = jt.value("readAtSend", (int64_t)0);
        t.writeAtSend = jt.value("writeAtSend", (int64_t)0);
        t.outAtSend = jt.value("outAtSend", (int64_t)0);
        t.calls = jt.value("calls", 0);
        t.tools = jt.value("tools", -1);
        t.cacheRead = jt.value("cacheRead", (int64_t)0);
        t.cacheWrite = jt.value("cacheWrite", (int64_t)0);
        t.output = jt.value("output", (int64_t)0);
        t.contextEnd = jt.value("contextEnd", (int64_t)0);
        t.cost = jt.value("cost", 0.0);
        t.guardNote = jt.value("guardNote", std::string());
        t.stopNote = jt.value("stopNote", std::string());
        t.stopBy = jt.value("stopBy", std::string());
        t.stopAt = jt.value("stopAt", (int64_t)0);
        t.forced = jt.value("forced", false);
        t.localId = jt.value("localId", std::string());
        t.localType = jt.value("localType", std::string());
        for (auto& dep : jt.value("localDeps", json::array()))
            if (dep.is_string()) t.localDeps.push_back(dep.get<std::string>());
        if (jt.contains("localSpec") && jt["localSpec"].is_object()) t.localSpec = jt["localSpec"];
        t.viaLocal = jt.value("viaLocal", false);
        t.localTried = jt.value("localTried", false);
        t.localAttempts = jt.value("localAttempts", 0);
        t.localRouting = jt.value("localRouting", std::string());
        t.escStep = jt.value("escStep", 0);
        t.escAttempt = jt.value("escAttempt", 0);
        t.extraLocalRounds = jt.value("extraLocalRounds", 0);
        t.claudeAttempts = jt.value("claudeAttempts", 0);
        if (jt.contains("frozenAtSend") && jt["frozenAtSend"].is_object()) t.frozenAtSend = jt["frozenAtSend"];
        t.usageAtSend = jt.value("usageAtSend", -1.0);
        t.lastFailure = jt.value("lastFailure", std::string());
        t.followedUp = jt.value("followedUp", false);
        t.warned = jt.value("warned", 0);
        t.integrating = jt.value("integrating", false);
        t.isolated = jt.value("isolated", false);
        t.fixRounds = jt.value("fixRounds", 0);
        t.tests = jt.value("tests", "");
        t.branch = jt.value("branch", "");
        t.lane = jt.value("lane", "");
        t.account = jt.value("account", "");
        t.freeAccount = jt.value("freeAccount", false);
        t.integNote = jt.value("integNote", "");
        t.priorReport = jt.value("priorReport", "");
        t.commit = jt.value("commit", "");
        for (auto& f : jt.value("files", json::array()))
            if (f.is_array() && f.size() == 2 && f[0].is_string() && f[1].is_number_integer())
                t.files.push_back({f[0].get<std::string>(), f[1].get<int64_t>()});
        for (auto& f : jt.value("reserve", json::array()))
            if (f.is_string()) t.reserve.push_back(f.get<std::string>());
        t.reportFile = jt.value("reportFile", "");
        t.id = jt.value("id", 0);
        for (auto& r : jt.value("resources", json::array()))
            if (r.is_string()) t.resources.push_back(r.get<std::string>());
        t.after = jt.value("after", "");
        t.title = jt.value("title", "");
        t.committed = jt.value("committed", std::vector<std::string>{});
        t.afterId = jt.value("afterId", 0);
        t.rulesTold = jt.value("rulesTold", std::string());
        t.quietTold = jt.value("quietTold", (int64_t)0);
        t.contextAtSend = jt.value("contextAtSend", (int64_t)0);
        t.retries = jt.value("retries", 0);
        t.traceFix = jt.value("traceFix", false);
        t.retouching = jt.value("retouching", false);
        for (auto& r : jt.value("traces", json::array()))
            if (r.is_string()) t.traces.push_back(r.get<std::string>());
        t.mission = jt.value("mission", false);
        t.awaiting = jt.value("awaiting", false);
        t.rounds = jt.value("rounds", 0);
        t.superNudges = jt.value("superNudges", 0);
        t.closing = jt.value("closing", false);
        t.subTasks = jt.value("subTasks", 0);
        t.billed = jt.value("billed", 0.0);
        t.solo = jt.value("solo", false);
        t.review = jt.value("review", false);
        t.handback = jt.value("handback", false);
        t.priorOutput = jt.value("priorOutput", (int64_t)0);
        t.part = jt.value("part", false);
        t.superMsg = jt.value("superMsg", "");
        t.superNote = jt.value("superNote", "");
        t.outbox = jt.value("outbox", "");
        t.parent = jt.value("parent", "");
        t.forParent = jt.value("forParent", false);
        t.traced = jt.value("traced", false);
        taskSeq_ = std::max(taskSeq_, t.id);
        tasks.push_back(std::move(t));
    }
    taskSeq_ = std::max(taskSeq_, j.value("taskSeq", 0));
    doneLog_.clear();
    for (auto& l : j.value("doneLog", json::array()))
        if (l.is_string()) doneLog_.push_back(l.get<std::string>());
    noShellAccounts_.clear();
    for (auto& a : j.value("noShellAccounts", json::array()))
        if (a.is_string()) noShellAccounts_.push_back(a.get<std::string>());
    jobs.clear();
    jobSeq = j.value("jobSeq", 0);
    for (auto& jj : j.value("jobs", json::array())) {
        if (!jj.is_object()) continue;
        BackgroundJob b;
        b.id = jj.value("id", 0);
        b.agent = jj.value("agent", "");
        b.command = jj.value("command", "");
        b.dir = jj.value("dir", "");
        b.output = jj.value("output", "");
        b.timeoutMinutes = jj.value("timeoutMinutes", 0);
        b.startedAt = jj.value("startedAt", (int64_t)0);
        b.endedAt = jj.value("endedAt", (int64_t)0);
        b.exitCode = jj.value("exitCode", -1);
        b.error = jj.value("error", "");
        b.tail = jj.value("tail", "");
        b.reported = jj.value("reported", false);
        b.op = -1;  // une commande en cours n'est plus suivie : tickJobs le signale
        jobSeq = std::max(jobSeq, b.id);
        jobs.push_back(std::move(b));
    }
    log.clear();
    for (auto& jl : j.value("log", json::array()))
        log.push_back({jl.value("t", (int64_t)0), jl.value("text", std::string()), jl.value("important", false)});
    finalSummary = j.value("finalSummary", std::string());
    humanQuestion = j.value("humanQuestion", std::string());
    questions.clear();
    for (auto& jq : j.value("questions", json::array())) {
        HumanQuestion q;
        q.title = jq.value("title", std::string());
        q.text = jq.value("text", std::string());
        for (auto& o : jq.value("options", json::array()))
            if (o.is_string()) q.options.push_back(o.get<std::string>());
        for (auto& o : jq.value("suggestions", json::array()))
            if (o.is_string()) q.suggestions.push_back(o.get<std::string>());
        if (q.title.empty()) q.title = util::firstLine(q.text, 160);
        questions.push_back(std::move(q));
    }
    questionSeq = j.value("questionSeq", 0);
    access.fromJson(j.value("access", json::object()));
    pendingAgents.clear();
    for (auto& ja : j.value("pendingAgents", json::array()))
        if (ja.is_object()) {
            NewAgent a{ja.value("name", std::string()), ja.value("notes", std::string())};
            a.super = ja.value("super", false);
            for (auto& m : ja.value("team", json::array()))
                if (m.is_string()) a.team.push_back(m.get<std::string>());
            pendingAgents.push_back(std::move(a));
        }
    teamNotes_.clear();
    for (auto& n : j.value("teamNotes", json::array()))
        if (n.is_string()) teamNotes_.push_back(n.get<std::string>());
    localTaskTypes.clear();
    localTaskDone.clear();
    if (j.contains("localTaskTypes") && j["localTaskTypes"].is_object())
        for (auto& [k, v] : j["localTaskTypes"].items())
            if (v.is_string()) localTaskTypes[k] = v.get<std::string>();
    if (j.contains("localTaskDone") && j["localTaskDone"].is_object())
        for (auto& [k, v] : j["localTaskDone"].items())
            if (v.is_boolean()) localTaskDone[k] = v.get<bool>();
    qaHistory.clear();
    for (auto& jh : j.value("qaHistory", json::array()))
        qaHistory.push_back({jh.value("t", (int64_t)0), jh.value("q", std::string()), jh.value("a", std::string())});
    brainTurnsAtSend_ = j.value("brainTurnsAtSend", 0);
    draining_ = j.value("draining", false);
    // Sauvegardes d'avant le drapeau : la raison de la pause dit s'il s'agit du plafond de cycles.
    cyclePause_ = j.value("cyclePause", util::startsWith(j.value("pauseReason", std::string()), "nombre maximal de cycles"));
    pausedDirectivesTurn_ = j.value("pausedDirectivesTurn", -1);
    pausedDirectives_ = j.value("pausedDirectives", std::string());
    if (pausedDirectives_.empty()) pausedDirectivesTurn_ = -1;
    brainResend_ = j.value("brainResend", false);
    resumeOnLaunch = j.value("resumeOnLaunch", false);
    brainSeenTurns_ = j.value("brainSeenTurns", -1);
    brainCostAtSend_ = j.value("brainCostAtSend", 0.0);
    lastBrainMessage_ = j.value("lastBrainMessage", std::string());
    preparedNote_ = j.value("preparedNote", std::string());
    publish_ = publishFromJson(j.value("publishRequest", json::object()));
    const json gh = j.value("brainGh", json::object());
    brainGh_ = {gh.value("dir", std::string()), gh.value("repo", std::string())};
    publishNote_ = j.value("publishNote", std::string());
    publishHold_ = j.value("publishHold", false);
    publishWake_ = j.value("publishWake", false);
    publishAwaited_ = j.value("publishAwaited", false);
    ciAnnounced_ = j.value("publishCiAnnounced", false);
    ciNext_ = 0;
    pubJob_.reset();
    if (publish_.state == PublishState::Sending) {  // fermé pendant l'envoi : on ne sait pas s'il a abouti
        publish_.state = PublishState::Failed;
        publish_.failure = PublishFailure::Other;
        publish_.message = "L'envoi a été interrompu par la fermeture : réessayez.";
        publish_.told = false;
        publishWake_ = true;
    } else if (publish_.state == PublishState::Checking || j.value("publishChecking", false)) {
        publishStart(false);  // préparation interrompue : refaite au prochain tick
    }
    qualityTold_ = j.value("qualityTold", std::string());
    paceTold_ = j.value("paceTold", std::string());
    excellenceBrainModel = j.value("excellenceBrainModel", std::string());
    excellenceBrainEffort = j.value("excellenceBrainEffort", std::string());
    nudges_ = j.value("nudges", 0);
    accessDecided_ = j.value("accessDecided", false);
    finalRequested_ = j.value("finalRequested", false);
    usageWindow_ = j.value("usageWindow", std::string());
    pauseNote = j.value("pauseNote", std::string());
    pauseUntil = j.value("pauseUntil", (int64_t)0);
    lastFiveHour_ = j.value("lastFiveHour", -1.0);
    windowResetsAt_ = j.value("windowResetsAt", (int64_t)0);
    allowanceOverride_ = j.value("allowanceOverride", -1.0);
    overrideShare_ = j.value("overrideShare", -1.0);
    costBaseline_ = j.value("costBaseline", 0.0);
    convTasks_.clear();
    if (j.contains("convTasks") && j["convTasks"].is_object())
        for (auto& [k, v] : j["convTasks"].items())
            if (v.is_number_integer()) convTasks_[k] = v.get<int>();  // gardé : une session réinitialisée entre-temps sera détectée
    // Questions en attente : réanalysées avec le découpage actuel (questions multiples, options…).
    if (state == OrchState::WaitingHuman && !humanQuestion.empty()) {
        Directives d = parseDirectives("@@HUMAIN\n" + humanQuestion + "\n@@FIN");
        questions = d.questions;
        if (d.pause && !d.needHuman) {
            // Annonce de pause enregistrée comme une question (versions précédentes) : c'est une pause de
            // l'orchestrateur, reprise à la fin de la session de 5 h où elle a été décidée.
            pauseNote = d.pauseNote;
            pauseUntil = windowResetsAt_;
            humanQuestion.clear();
            questions.clear();
            resumeState_ = OrchState::Thinking;
            state = OrchState::UsagePause;
            usageWindow_ = "brain";
            pauseReason = "l'orchestrateur s'est mis en pause : reprise automatique à la réinitialisation de la limite de 5 h (ou "
                          "cliquez sur Reprendre)";
        }
    }
    // Propositions d'agents en attente : leurs questions sont reconstruites (après celles du cerveau).
    if (state == OrchState::WaitingHuman && !pendingAgents.empty()) {
        if (humanQuestion.empty()) questions.clear();
        for (auto& a : pendingAgents) questions.push_back(agentQuestion(a));
    }
    // Rechargée en cours de route (ClaudeDesk fermé) : les processus ont disparu,
    // on attend une reprise explicite. Une question en attente reste une question.
    reviveOnTick_ = false;
    if (state == OrchState::WaitingHuman)
        for (auto& t : tasks)
            if (t.sent && !t.done) reviveOnTick_ = true;  // processus disparus : rouvrir / renvoyer au prochain passage
    if (state == OrchState::Thinking || state == OrchState::Working) {
        resumeState_ = state;
        state = OrchState::Paused;
        pauseReason = "ClaudeDesk a été fermé pendant l'orchestration — cliquez sur Reprendre";
    } else if (state == OrchState::UsagePause && usageWindow_ != "brain") {  // pause de l'orchestrateur : reste automatique
        state = OrchState::Paused;
        pauseReason = "pause d'usage en cours à la fermeture — cliquez sur Reprendre";
    }
    changed = false;
}

}  // namespace claude
