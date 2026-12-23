#include "claude/Friction.h"

#include <algorithm>
#include <cctype>
#include <fstream>

#include <nlohmann/json.hpp>

#include "claude/Orchestrator.h"  // maskSecrets
#include "util/Paths.h"
#include "util/Strings.h"

namespace claude {

using nlohmann::json;

const char* const kFrictionFile = "_frictions.jsonl";

namespace {

// Une seule ligne, coupée entre deux caractères UTF-8.
std::string oneLine(const std::string& s) {
    std::string out;
    size_t chars = 0;
    bool space = false;
    for (size_t i = 0; i < s.size(); ++i) {
        const unsigned char c = (unsigned char)s[i];
        if (c <= ' ') {
            space = !out.empty();
            continue;
        }
        if ((c & 0xC0) != 0x80) {  // début d'un caractère
            if (chars + (space ? 2 : 1) > kFrictionTextChars) break;
            if (space) out += ' ', ++chars;
            space = false;
            ++chars;
        }
        out += (char)c;
    }
    return out;
}

}  // namespace

std::string refusalReason(std::string_view text, std::string_view permissionMode) {
    // La formule doit OUVRIR le message : la sortie d'une commande peut citer « Permission denied » sans être un refus.
    while (!text.empty() && std::isspace((unsigned char)text.front())) text.remove_prefix(1);
    constexpr std::string_view kWrap = "<tool_use_error>";
    if (text.substr(0, kWrap.size()) == kWrap) text.remove_prefix(kWrap.size());
    auto starts = [&](std::string_view p) { return text.substr(0, p.size()) == p; };
    const std::string_view first = text.substr(0, text.find('\n'));
    auto says = [&](std::string_view p) { return first.find(p) != std::string_view::npos; };

    if ((starts("Permission for this action was") || starts("Permission for this action has been")) && says("auto mode"))
        return "mode automatique";
    if (starts("Permission to use ") && says("don't ask mode"))
        return permissionMode == "dontAsk" || permissionMode == "plan" ? "lecture seule" : "autorisation non accordée";
    // La commande citée peut tenir sur plusieurs lignes : « has been denied » n'est alors pas sur la première.
    if ((starts("Permission to use ") && text.find("has been denied") != std::string_view::npos) ||
        (says("denied by your permission settings") && (starts("File ") || starts("Permission "))))
        return "règle du projet";
    if (starts("Permission for this action has been denied") || starts("Permission for this tool use was denied") ||
        starts("Claude requested permissions to "))
        return "autorisation non accordée";
    return {};
}

namespace {

std::string lower(std::string s) {
    for (char& c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}

bool sensitiveName(const std::string& name) {
    const std::string n = lower(name);
    for (const char* k : {"token", "secret", "passw", "pwd", "key", "auth", "cred", "cookie", "bearer"})
        if (n.find(k) != std::string::npos) return true;
    return false;
}

// Chaîne opaque longue (majuscules, minuscules et chiffres mêlés, ou longue suite hexadécimale).
bool looksOpaque(const std::string& part) {
    if (part.size() < 24) return false;
    bool up = false, low = false, digit = false, hex = true;
    for (unsigned char c : part) {
        if (!std::isalnum(c) && c != '_' && c != '-' && c != '+' && c != '=') return false;
        up = up || std::isupper(c);
        low = low || std::islower(c);
        digit = digit || std::isdigit(c);
        hex = hex && std::isxdigit(c);
    }
    return (up && low && digit) || (hex && digit && part.size() >= 32);
}

// Mots séparés par des blancs ; un passage entre guillemets reste dans son mot.
std::vector<std::string> shellWords(const std::string& s) {
    std::vector<std::string> words;
    std::string w;
    char quote = 0;
    for (char c : s) {
        if (quote) {
            if (c == quote) quote = 0;
        } else if (c == '"' || c == '\'') {
            quote = c;
        } else if (std::isspace((unsigned char)c)) {
            if (!w.empty()) words.push_back(std::move(w)), w.clear();
            continue;
        }
        w += c;
    }
    if (!w.empty()) words.push_back(std::move(w));
    return words;
}

// Secret contenu dans le mot lui-même : adresse avec identifiants, « nom=valeur », « nom:valeur », chaîne opaque.
std::string maskWord(std::string w) {
    if (const size_t scheme = w.find("://"); scheme != std::string::npos) {
        const size_t at = w.find('@', scheme + 3), slash = w.find('/', scheme + 3);
        if (at != std::string::npos && (slash == std::string::npos || at < slash)) w.replace(scheme + 3, at - scheme - 3, "***");
    }
    // Phrase entre guillemets (en-tête, corps JSON) qui nomme un secret : rien n'en est gardé.
    if (w.find_first_of(" \t\n{") != std::string::npos && sensitiveName(w)) return "***";
    for (size_t eq = w.find('='); eq != std::string::npos; eq = w.find('=', eq + 1)) {
        const size_t sep = w.find_last_of("?&;", eq);
        const size_t begin = sep == std::string::npos ? 0 : sep + 1;
        if (!sensitiveName(w.substr(begin, eq - begin))) continue;
        size_t end = w.find('&', eq);
        if (end == std::string::npos) end = w.size();
        if (end > eq + 1) w.replace(eq + 1, end - eq - 1, "***");
    }
    if (const size_t colon = w.find(':'); colon != std::string::npos && colon + 1 < w.size() &&
                                          w.compare(colon + 1, 2, "//") != 0 && sensitiveName(w.substr(0, colon)))
        w.replace(colon + 1, std::string::npos, "***");
    size_t from = 0;
    std::string out;
    while (from <= w.size()) {
        size_t slash = w.find('/', from);
        if (slash == std::string::npos) slash = w.size();
        const std::string part = w.substr(from, slash - from);
        out += looksOpaque(part) ? "***" : part;
        if (slash < w.size()) out += '/';
        from = slash + 1;
    }
    return out;
}

}  // namespace

std::string commandExcerpt(const std::string& command) {
    constexpr size_t kWords = 8, kChars = 100;
    const std::vector<std::string> words = shellWords(maskSecrets(command));
    std::string out;
    int hide = 0;           // mots suivants à masquer
    bool password = false;  // commande dont « -p » donne un mot de passe
    bool mysql = false;
    for (size_t i = 0; i < words.size() && i < kWords; ++i) {
        const std::string& w = words[i];
        const std::string l = lower(w);
        std::string shown;
        if (hide > 0) {
            shown = "***";
            --hide;
        } else if (mysql && w.size() > 2 && w.compare(0, 2, "-p") == 0) {
            shown = "-p***";
        } else if ((l == "-u" || l == "--user") && i + 1 < words.size() && words[i + 1].find(':') != std::string::npos) {
            shown = w;
            hide = 1;
        } else {
            shown = maskWord(w);
            if (password && l == "-p") hide = 1;
            else if (l == "bearer" || l == "basic") hide = 1;
            else if (w.back() == ':' && sensitiveName(w)) hide = 2;  // « Authorization: Bearer xxx »
            else if (w[0] == '-' && w.find('=') == std::string::npos && sensitiveName(w)) hide = 1;
        }
        password = password || l == "sshpass" || l == "login";
        mysql = mysql || l == "mysql" || l == "mysqldump" || l == "mariadb";
        out += (out.empty() ? "" : " ") + shown;
    }
    if (words.size() > kWords) out += " …";
    return util::truncateUtf8(out, kChars);
}

std::string frictionLine(const Friction& f) {
    nlohmann::ordered_json j = {{"date", f.time},          {"type", f.type},
                                {"acteur", f.actor},       {"cible", f.target},
                                {"raison", oneLine(f.reason)}, {"extrait", oneLine(f.excerpt)}};
    return j.dump(-1, ' ', false, nlohmann::ordered_json::error_handler_t::replace);
}

bool appendFriction(const std::filesystem::path& file, const Friction& f, size_t maxBytes) {
    try {
        std::error_code ec;
        if (!file.is_absolute() || !std::filesystem::is_directory(file.parent_path(), ec)) return false;
        const std::string line = frictionLine(f) + "\n";
        const auto size = std::filesystem::file_size(file, ec);
        const size_t have = ec ? 0 : (size_t)size;
        std::string old;
        if (have > 0 && have + line.size() > maxBytes) {
            if (!util::readFile(file, old)) return false;
            // On redescend aux trois quarts : pas une réécriture complète à chaque événement suivant.
            const size_t keep = maxBytes / 4 * 3;
            const size_t room = keep > line.size() ? keep - line.size() : 0;
            size_t from = old.size() > room ? old.size() - room : 0;
            if (from > 0) {
                const size_t nl = old.find('\n', from - 1);
                from = nl == std::string::npos ? old.size() : nl + 1;
            }
            old.erase(0, from);
            if (!old.empty() && old.back() != '\n') old += '\n';
            return util::writeFileAtomic(file, old + line);
        }
        bool cut = false;  // dernière ligne interrompue (arrêt brutal) : la nouvelle ne doit pas s'y coller
        if (have > 0) {
            std::ifstream in(file, std::ios::binary);
            in.seekg(-1, std::ios::end);
            char last = '\n';
            cut = in.get(last) && last != '\n';
        }
        std::ofstream out(file, std::ios::binary | std::ios::app);
        if (!out) return false;
        out << (cut ? "\n" : "") << line;
        out.flush();
        return (bool)out;
    } catch (const std::exception&) {
        return false;
    }
}

std::vector<Friction> parseFrictions(std::string_view text) {
    std::vector<Friction> out;
    size_t pos = 0;
    while (pos < text.size()) {
        size_t nl = text.find('\n', pos);
        if (nl == std::string_view::npos) nl = text.size();
        const std::string_view line = text.substr(pos, nl - pos);
        pos = nl + 1;
        const json j = json::parse(line.begin(), line.end(), nullptr, false);
        if (!j.is_object() || !j.contains("date") || !j["date"].is_number_integer()) continue;
        auto str = [&](const char* k) {
            auto it = j.find(k);
            return it != j.end() && it->is_string() ? it->get<std::string>() : std::string();
        };
        Friction f{j["date"].get<int64_t>(), str("type"), str("acteur"), str("cible"), str("raison"), str("extrait")};
        if (!f.type.empty()) out.push_back(std::move(f));
    }
    return out;
}

std::vector<Friction> readFrictions(const std::filesystem::path& file) {
    std::string text;
    if (!util::readFile(file, text)) return {};
    return parseFrictions(text);
}

FrictionSummary summarizeFrictions(const std::vector<Friction>& list, int64_t from, int64_t to) {
    FrictionSummary s;
    for (auto& f : list) {
        if ((from && f.time < from) || (to && f.time > to)) continue;
        ++s.total;
        ++s.byType[f.type];
        ++s.byActor[f.actor];
    }
    return s;
}

}  // namespace claude
