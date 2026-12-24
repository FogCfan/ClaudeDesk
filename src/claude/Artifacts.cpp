#include "claude/Artifacts.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <map>
#include <set>

#include "claude/Orchestrator.h"
#include "util/Paths.h"
#include "util/Strings.h"
#include "util/Zip.h"

namespace claude {

using json = nlohmann::json;

namespace {

struct ExtKind {
    const char* ext;
    ArtifactKind kind;
};
constexpr ExtKind kExts[] = {
    {"png", ArtifactKind::Image},      {"jpg", ArtifactKind::Image},      {"jpeg", ArtifactKind::Image},
    {"bmp", ArtifactKind::Image},      {"webp", ArtifactKind::Image},     {"tif", ArtifactKind::Image},
    {"tiff", ArtifactKind::Image},     {"heic", ArtifactKind::Image},     {"gif", ArtifactKind::Animation},
    {"svg", ArtifactKind::Vector},     {"html", ArtifactKind::Html},      {"htm", ArtifactKind::Html},
    {"pdf", ArtifactKind::Pdf},        {"mp4", ArtifactKind::Video},      {"mov", ArtifactKind::Video},
    {"webm", ArtifactKind::Video},     {"mkv", ArtifactKind::Video},      {"avi", ArtifactKind::Video},
    {"mp3", ArtifactKind::Audio},      {"wav", ArtifactKind::Audio},      {"ogg", ArtifactKind::Audio},
    {"flac", ArtifactKind::Audio},     {"m4a", ArtifactKind::Audio},      {"aac", ArtifactKind::Audio},
    {"opus", ArtifactKind::Audio},     {"aiff", ArtifactKind::Audio},     {"aif", ArtifactKind::Audio},
    {"m4v", ArtifactKind::Video},          {"md", ArtifactKind::Markdown},
    {"markdown", ArtifactKind::Markdown}, {"txt", ArtifactKind::Text},    {"csv", ArtifactKind::Table},
    {"tsv", ArtifactKind::Table},      {"xlsx", ArtifactKind::Sheet},     {"docx", ArtifactKind::Document},
    {"pptx", ArtifactKind::Slides},    {"ipynb", ArtifactKind::Notebook},
};

ArtifactKind kindOfExt(const std::string& ext) {
    for (auto& e : kExts)
        if (ext == e.ext) return e.kind;
    return ArtifactKind::Other;
}

bool wordChar(char c) { return std::isalnum((unsigned char)c) || c == '_' || ((unsigned char)c & 0x80); }

// Fichiers d'intendance : jamais montrés comme résultats.
bool isHousekeeping(const std::string& path) {
    std::string p = util::toLower(path);
    std::replace(p.begin(), p.end(), '\\', '/');
    for (const char* d : {"/.git/", "/node_modules/", "/.claude/", "/.claudedesk/", "/__pycache__/", "/_deps/", "/.venv/",
                          "/site-packages/", "/cmakefiles/"})
        if (p.find(d) != std::string::npos) return true;
    size_t s = p.rfind('/');
    std::string n = s == std::string::npos ? p : p.substr(s + 1);
    return n == "claude.md" || n == "agents.md" || n == "memory.md" || n == "cmakelists.txt" || n == "requirements.txt" ||
           n == "robots.txt" || (!n.empty() && n[0] == '.');
}

std::string unescapePercent(const std::string& s) {
    std::string out;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size() && std::isxdigit((unsigned char)s[i + 1]) && std::isxdigit((unsigned char)s[i + 2])) {
            out += (char)std::stoi(s.substr(i + 1, 2), nullptr, 16);
            i += 2;
        } else {
            out += s[i];
        }
    }
    return out;
}

std::string jsonStr(const json& j, const char* k) {
    return j.is_object() && j.contains(k) && j[k].is_string() ? j[k].get<std::string>() : std::string();
}

// Les chemins longs sont en général cités au début et à la fin d'une sortie : on ne relit pas des mégaoctets.
std::string clipForScan(const std::string& s) {
    constexpr size_t kPart = 32 * 1024;
    return s.size() <= 2 * kPart ? s : s.substr(0, kPart) + "\n" + s.substr(s.size() - kPart);
}

class Collector {
public:
    explicit Collector(const ArtifactContext& c) {
        if (!c.cwd.empty()) dirs_.push_back(c.cwd);
        for (auto& d : c.extraDirs) dirs_.push_back(d);
    }

    void addDir(const std::string& d) {
        std::string abs = d;
        if (!util::pathFromUtf8(d).is_absolute() && !dirs_.empty())
            abs = util::pathToUtf8(util::pathFromUtf8(dirs_[0]) / util::pathFromUtf8(d));
        if (std::find(dirs_.begin(), dirs_.end(), abs) == dirs_.end() && dirs_.size() < 24) dirs_.push_back(abs);
    }

    // `since` / `until` : fenêtre de modification exigée (0 : aucune).
    bool add(const std::string& raw, int64_t since, int64_t until, bool capture = false) {
        ArtifactKind k = artifactKind(raw);
        if (k == ArtifactKind::Other || checked_ > 600) return false;
        for (const std::string& p : resolve(raw)) {
            if (!capture && isHousekeeping(p)) continue;
            ++checked_;
            Artifact a;
            if (!fileStamp(p, a.mtime, a.size) || a.size == 0) continue;
            if ((since && a.mtime < since) || (until && a.mtime > until)) continue;
            a.path = p;
            a.kind = k;
            a.capture = capture;
            // Dernière mention en dernier : l'ordre suit le travail
            out.erase(std::remove_if(out.begin(), out.end(), [&](const Artifact& x) { return x.path == p; }), out.end());
            out.push_back(a);
            addDir(util::pathToUtf8(util::pathFromUtf8(p).parent_path()));  // « plot.png » cité ensuite sans son dossier
            return true;
        }
        return false;
    }

    std::vector<Artifact> out;

private:
    std::vector<std::string> resolve(std::string raw) const {
        if (util::startsWith(raw, "~/")) raw = util::pathToUtf8(util::homeDir()) + raw.substr(1);
        else if (util::startsWith(raw, "$HOME/")) raw = util::pathToUtf8(util::homeDir()) + raw.substr(5);
#ifdef _WIN32
        // Git Bash : /c/Users/… → C:/Users/…
        if (raw.size() > 3 && raw[0] == '/' && std::isalpha((unsigned char)raw[1]) && raw[2] == '/')
            raw = std::string(1, (char)std::toupper((unsigned char)raw[1])) + ":" + raw.substr(2);
#endif
        std::vector<std::string> v;
        fs::path p = util::pathFromUtf8(raw);
        if (p.is_absolute()) {
            v.push_back(util::pathToUtf8(p.lexically_normal()));
        } else {
            for (auto& d : dirs_) v.push_back(util::pathToUtf8((util::pathFromUtf8(d) / p).lexically_normal()));
        }
        return v;
    }
    std::vector<std::string> dirs_;
    int checked_ = 0;
};

}  // namespace

ArtifactKind artifactKind(const std::string& name) {
    size_t dot = name.rfind('.');
    if (dot == std::string::npos || name.size() - dot > 10) return ArtifactKind::Other;
    return kindOfExt(util::toLower(name.substr(dot + 1)));
}

const char* artifactKindLabel(ArtifactKind k) {
    switch (k) {
        case ArtifactKind::Image: return "Image";
        case ArtifactKind::Animation: return "Animation";
        case ArtifactKind::Vector: return "Dessin SVG";
        case ArtifactKind::Html: return "Page web";
        case ArtifactKind::Pdf: return "PDF";
        case ArtifactKind::Video: return "Vidéo";
        case ArtifactKind::Audio: return "Son";
        case ArtifactKind::Markdown: return "Document";
        case ArtifactKind::Text: return "Texte";
        case ArtifactKind::Table: return "Tableau";
        case ArtifactKind::Sheet: return "Classeur Excel";
        case ArtifactKind::Document: return "Document Word";
        case ArtifactKind::Slides: return "Présentation";
        case ArtifactKind::Notebook: return "Notebook";
        default: return "Fichier";
    }
}

bool artifactHasPicture(ArtifactKind k) {
    return k == ArtifactKind::Image || k == ArtifactKind::Animation || k == ArtifactKind::Vector || k == ArtifactKind::Html ||
           k == ArtifactKind::Pdf || k == ArtifactKind::Video || k == ArtifactKind::Slides;
}

bool fileStamp(const std::string& path, int64_t& mtime, uint64_t& size) {
    std::error_code ec;
    fs::path p = util::pathFromUtf8(path);
    if (!fs::is_regular_file(p, ec)) return false;
    size = (uint64_t)fs::file_size(p, ec);
    if (ec) return false;
    auto t = fs::last_write_time(p, ec);
    if (ec) return false;
    auto age = std::chrono::duration_cast<std::chrono::milliseconds>(fs::file_time_type::clock::now() - t).count();
    auto now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    mtime = (now - age + 500) / 1000;  // arrondi : deux lectures du même fichier donnent la même seconde (à ±1 près)
    return true;
}

std::vector<std::string> extractArtifactPaths(const std::string& text) {
    std::vector<std::string> out;
    auto push = [&](std::string s) {
        s = util::trim(s);
        if (util::startsWith(s, "file://")) s = s.substr(7);
        else if (s.find("://") != std::string::npos || util::startsWith(s, "//")) return;
        if (s.find('%') != std::string::npos) s = unescapePercent(s);
#ifdef _WIN32
        if (s.size() > 3 && s[0] == '/' && s[2] == ':') s = s.substr(1);  // file:///C:/…
#endif
        if (s.size() < 4 || s.size() > 600) return;
        if (s[0] == '.' && s.find_first_of("/\\") == std::string::npos) return;  // « .png » seul : une extension, pas un fichier
        if (std::find(out.begin(), out.end(), s) == out.end()) out.push_back(s);
    };
    for (size_t dot = text.find('.'); dot != std::string::npos; dot = text.find('.', dot + 1)) {
        size_t e = dot + 1;
        while (e < text.size() && std::isalnum((unsigned char)text[e]) && e - dot < 10) ++e;
        if (e == dot + 1 || kindOfExt(util::toLower(text.substr(dot + 1, e - dot - 1))) == ArtifactKind::Other) continue;
        if (e < text.size() && (wordChar(text[e]) || text[e] == '/' || text[e] == '\\' || text[e] == '-')) continue;
        if (e + 1 < text.size() && text[e] == '.' && wordChar(text[e + 1])) continue;  // archive.html.gz
        // 1. Entre guillemets, accents graves ou parenthèses : le chemin peut contenir des espaces.
        if (e < text.size()) {
            char close = text[e];
            char open = close == ')' ? '(' : close == '"' || close == '\'' || close == '`' ? close : 0;
            if (open && dot > 0) {
                size_t o = text.rfind(open, dot - 1);
                if (o != std::string::npos && dot - o < 400) {
                    std::string in = text.substr(o + 1, e - o - 1);
                    if (in.find('\n') == std::string::npos && in.find(' ') != std::string::npos) push(in);
                }
            }
        }
        // 2. Jusqu'au séparateur précédent.
        size_t b = dot;
        bool url = false;
        while (b > 0) {
            char c = text[b - 1];
            if (std::isspace((unsigned char)c) || std::string_view("\"'`()[]<>|*=,;{}").find(c) != std::string_view::npos) break;
            if (c == ':') {
                bool slash = b < text.size() && (text[b] == '/' || text[b] == '\\');
                bool drive = slash && b >= 2 && std::isalpha((unsigned char)text[b - 2]) && (b == 2 || !wordChar(text[b - 3]));
                if (slash && !drive && b + 1 < text.size() && text[b + 1] == '/') {  // schéma « xxx:// »
                    if (b >= 5 && text.compare(b - 5, 5, "file:") == 0) b += 2;
                    else url = true;
                    break;
                }
                if (!drive) break;
                b -= 2;
                break;
            }
            --b;
        }
        if (!url && b < dot) push(text.substr(b, e - b));
        dot = e - 1;
    }
    return out;
}

std::vector<Artifact> collectArtifacts(const std::vector<Entry>& entries, int first, int last, const ArtifactContext& ctx) {
    first = std::max(first, 0);
    last = std::min(last, (int)entries.size() - 1);
    Collector c(ctx);
    if (first > last) return {};
    // Liste figée à la fin du tour : elle fait foi.
    bool frozen = false;
    for (int i = first; i <= last; ++i)
        for (auto& p : entries[i].artifacts) {
            frozen = true;
            c.add(p, 0, 0);
        }
    // Les horloges des systèmes de fichiers sont à la seconde (ou deux) près.
    const int64_t since = entries[first].time ? entries[first].time - 2 : 0;
    int64_t until = 0;
    if (last + 1 < (int)entries.size() && entries[last + 1].time) until = entries[last + 1].time + 2;
    for (int i = first; i <= last; ++i) {
        const Entry& e = entries[i];
        if (e.kind == EntryKind::User) {
            if (!frozen && ctx.reports) {
                // Compte rendu d'agent : le travail a précédé le message, seule son existence est vérifiée pour ce qui se
                // regarde ; un document cité (spécification…) doit être récent.
                for (auto& p : extractArtifactPaths(clipForScan(e.text)))
                    c.add(p, artifactHasPicture(artifactKind(p)) || !entries[0].time ? 0 : entries[0].time - 3600, until);
            }
            continue;
        }
        if (e.kind == EntryKind::ToolUse) {
            for (auto& m : e.media) c.add(m, 0, 0, true);
            if (frozen || e.toolError) continue;
            const std::string& t = e.toolName;
            if (t == "Read" || t == "Grep" || t == "Glob" || t == "LS" || t == "WebFetch" || t == "WebSearch") continue;
            json in = json::parse(e.toolInput, nullptr, false);
            if (t == "Write" || t == "Edit" || t == "MultiEdit" || t == "NotebookEdit") {
                std::string p = jsonStr(in, "file_path");
                if (p.empty()) p = jsonStr(in, "notebook_path");
                if (!p.empty() && e.toolDone) c.add(p, 0, 0);
                continue;
            }
            std::string cmd = jsonStr(in, "command");
            if (util::startsWith(util::trim(cmd), "git ")) continue;  // « git status » cite les fichiers des autres
            if (size_t cd = cmd.find("cd "); cd != std::string::npos && (cd == 0 || cmd[cd - 1] == ' ' || cmd[cd - 1] == ';')) {
                std::string d = cmd.substr(cd + 3);
                bool q = !d.empty() && (d[0] == '"' || d[0] == '\'');
                d = q ? d.substr(1, d.find(d[0], 1) - 1) : d.substr(0, d.find_first_of(" ;&|\n"));
                if (!d.empty()) c.addDir(d);
            }
            for (auto& p : extractArtifactPaths(clipForScan(cmd.empty() ? e.toolInput : cmd))) c.add(p, since, until);
            for (auto& p : extractArtifactPaths(clipForScan(e.toolResult))) c.add(p, since, until);
        } else if (e.kind == EntryKind::Assistant && !frozen) {
            for (auto& p : extractArtifactPaths(clipForScan(e.text))) c.add(p, since, until);
        }
    }
    return c.out;
}

std::vector<Artifact> collectAllArtifacts(const std::vector<Entry>& entries, const ArtifactContext& ctx) {
    std::vector<Artifact> all;
    std::set<std::string> seen;
    int last = (int)entries.size() - 1;
    while (last >= 0) {
        int first = last;
        while (first > 0 && !(entries[first].kind == EntryKind::User && entries[first].parentToolUseId.empty())) --first;
        std::vector<Artifact> t = collectArtifacts(entries, first, last, ctx);
        for (auto it = t.rbegin(); it != t.rend(); ++it)
            if (seen.insert(it->path).second) all.push_back(*it);
        last = first - 1;
    }
    return all;
}

std::vector<Artifact> artifactsOfFile(const std::string& convFile, bool reports) {
    std::string txt;
    if (!util::readFile(util::pathFromUtf8(convFile), txt)) return {};
    json j = json::parse(txt, nullptr, false);
    if (!j.is_object() || !j.contains("entries") || !j["entries"].is_array()) return {};
    std::vector<Entry> es;
    try {
        for (auto& e : j["entries"]) es.push_back(entryFromJson(e));
    } catch (const json::exception&) {
        return {};
    }
    ArtifactContext ctx;
    ctx.cwd = jsonStr(j, "cwd");
    ctx.reports = reports;
    return collectAllArtifacts(es, ctx);
}

bool freezeTurnArtifacts(std::vector<Entry>& entries, const ArtifactContext& ctx) {
    int last = (int)entries.size() - 1, first = last;
    if (last < 0) return false;
    while (first > 0 && !(entries[first].kind == EntryKind::User && entries[first].parentToolUseId.empty())) --first;
    for (int i = first; i <= last; ++i)
        if (!entries[i].artifacts.empty()) return false;
    std::vector<std::string> paths;
    for (auto& a : collectArtifacts(entries, first, last, ctx))
        if (!a.capture) paths.push_back(a.path);
    if (paths.empty()) return false;
    entries[last].artifacts = std::move(paths);
    return true;
}

std::string saveMediaImage(const std::string& dir, const std::string& mediaType, const std::string& base64) {
    const char* ext = mediaType == "image/png"    ? "png"
                      : mediaType == "image/jpeg" ? "jpg"
                      : mediaType == "image/gif"  ? "gif"
                      : mediaType == "image/webp" ? "webp"
                                                  : nullptr;
    if (!ext || dir.empty() || base64.empty() || base64.size() > (28u << 20)) return {};
    std::vector<uint8_t> data = util::base64Decode(base64);
    if (data.empty()) return {};
    char name[40];
    std::snprintf(name, sizeof name, "%08x-%zx.%s", util::crc32Of(data.data(), data.size()), data.size(), ext);
    fs::path p = util::pathFromUtf8(dir) / name;
    std::error_code ec;
    if (fs::exists(p, ec)) return util::pathToUtf8(p);
    if (!util::writeFileAtomic(p, std::string(data.begin(), data.end()))) return {};
    return util::pathToUtf8(p);
}

// --- Tri et historique ----------------------------------------------------------------------------------------------

namespace {

std::string slashes(std::string p) {
    std::replace(p.begin(), p.end(), '\\', '/');
    while (util::startsWith(p, "./")) p.erase(0, 2);
    return p;
}

// Les disques de Windows et de macOS ignorent la casse.
std::string fold(const std::string& p) { return util::toLower(p); }

bool under(const std::string& path, std::string dir, std::string& rest) {
    dir = slashes(dir);
    while (!dir.empty() && dir.back() == '/') dir.pop_back();
    if (dir.empty() || path.size() <= dir.size() + 1 || path[dir.size()] != '/' || fold(path.substr(0, dir.size())) != fold(dir))
        return false;
    rest = path.substr(dir.size() + 1);
    return true;
}

bool inWorkFolder(const std::string& key) {
    const std::string k = "/" + fold(key);
    const bool outside = !key.empty() && (key[0] == '/' || (key.size() > 1 && key[1] == ':'));
    if (outside)
        for (const char* t : {"/tmp/", "/private/tmp/", "/var/folders/", "/private/var/folders/"})
            if (util::startsWith(fold(key), t)) return true;
    if (outside && k.find("/appdata/local/temp/") != std::string::npos) return true;
    const std::vector<std::string> parts = util::split(k, '/');
    for (size_t i = 0; i + 1 < parts.size(); ++i) {  // les dossiers seulement, pas le nom du fichier
        const std::string& d = parts[i];
        if (d == "_captures" || d == "_fond" || d == "build" || (d.size() > 1 && d[0] == '.' && d != "..")) return true;
    }
    return false;
}

bool handOver(ArtifactKind k) {
    return k == ArtifactKind::Document || k == ArtifactKind::Sheet || k == ArtifactKind::Slides || k == ArtifactKind::Pdf ||
           k == ArtifactKind::Video || k == ArtifactKind::Audio;
}

bool oneOf(const std::string& s, std::initializer_list<const char*> list) {
    return std::any_of(list.begin(), list.end(), [&](const char* v) { return s == v; });
}

bool picture(ArtifactKind k) {
    return k == ArtifactKind::Image || k == ArtifactKind::Animation || k == ArtifactKind::Vector;
}

// Raison de montrer un fichier que personne n'a cité, hors dossiers de travail ; nullptr : il reste au travail.
const char* deliveredBecause(const std::string& key, ArtifactKind kind) {
    std::vector<std::string> dirs = util::split(fold(key), '/');
    std::string name = dirs.back();
    dirs.pop_back();
    name = name.substr(0, name.rfind('.'));
    bool delivery = false, assets = false;
    for (auto& d : dirs) {
        if (oneOf(d, {"test", "tests", "test-results", "coverage", "fixtures"})) return nullptr;
        delivery |= oneOf(d, {"livrable", "livrables", "deliverables", "export", "exports"});
        assets |= oneOf(d, {"assets", "public"});
    }
    // Les mots entiers du nom : « guide-utilisateur » oui, « guidage » non.
    std::string words = "-" + name + "-";
    for (char& c : words)
        if (c == '_' || c == ' ' || c == '.') c = '-';
    auto has = [&](std::initializer_list<const char*> list) {
        return std::any_of(list.begin(), list.end(),
                           [&](const char* w) { return words.find("-" + std::string(w) + "-") != std::string::npos; });
    };
    if (handOver(kind)) return "document à remettre";
    if (delivery) return "livré";
    if (assets && (picture(kind) || kind == ArtifactKind::Html)) return "livré";
    // Un mode d'emploi s'adresse à l'utilisateur près de la racine ; plus profond, il sert à ceux qui travaillent.
    const bool near = dirs.empty() || (dirs.size() == 1 && oneOf(dirs[0], {"doc", "docs"}));
    if (near && (kind == ArtifactKind::Markdown || kind == ArtifactKind::Text) &&
        has({"readme", "lisezmoi", "lisez-moi", "guide", "manuel", "manual", "notice", "mode-emploi", "mode-d'emploi"}))
        return "mode d'emploi";
    if (kind == ArtifactKind::Html && !has({"rapport", "report", "essai", "test", "coverage"})) return "page web";
    return nullptr;
}

bool contains(const std::vector<std::string>& list, const std::string& key) {
    for (auto& v : list)
        if (fold(slashes(v)) == fold(key)) return true;
    return false;
}

}  // namespace

void setArtifactChoice(ArtifactChoices& c, const std::string& key, ArtifactChoice choice) {
    for (auto* list : {&c.kept, &c.hidden})
        list->erase(std::remove_if(list->begin(), list->end(),
                                   [&](const std::string& v) { return fold(slashes(v)) == fold(slashes(key)); }),
                    list->end());
    if (choice == ArtifactChoice::Kept) c.kept.push_back(slashes(key));
    if (choice == ArtifactChoice::Hidden) c.hidden.push_back(slashes(key));
}

json artifactChoicesToJson(const ArtifactChoices& c) { return {{"kept", c.kept}, {"hidden", c.hidden}}; }

ArtifactChoices artifactChoicesFromJson(const json& j) {
    ArtifactChoices c;
    if (!j.is_object()) return c;
    auto read = [&](const char* name, std::vector<std::string>& out) {
        if (auto it = j.find(name); it != j.end() && it->is_array())
            for (auto& v : *it)
                if (v.is_string()) out.push_back(v.get<std::string>());
    };
    read("kept", c.kept);
    read("hidden", c.hidden);
    return c;
}

std::string artifactKey(const std::string& path, const std::string& project, const std::vector<std::string>& copies) {
    const std::string p = slashes(util::pathToUtf8(util::pathFromUtf8(slashes(path)).lexically_normal()));
    std::string rest;
    for (auto& c : copies)
        if (under(p, c, rest)) return rest;
    std::string root = slashes(project);
    while (!root.empty() && root.back() == '/') root.pop_back();
    if (!root.empty() && under(p, root + ".agents", rest))
        if (size_t cut = rest.find('/'); cut != std::string::npos) return rest.substr(cut + 1);
    if (under(p, root, rest)) return rest;
    return p;
}

std::vector<SortedArtifact> sortArtifacts(const std::vector<Artifact>& files, const ArtifactSortInput& in) {
    // Chemins cités à l'utilisateur ; le bilan l'emporte sur une question.
    std::map<std::string, bool> cited;  // clé → dans le bilan
    for (auto& reply : in.replies)
        for (auto& sg : splitDirectiveSegments(reply)) {
            const bool done = sg.kind == TextSegment::Done;
            if (!done && sg.kind != TextSegment::Human) continue;
            for (auto& p : extractArtifactPaths(sg.header + "\n" + sg.body))
                cited[fold(artifactKey(p, in.project, in.copies))] |= done;
        }

    std::vector<SortedArtifact> out;
    std::map<std::string, size_t> at;
    auto inMain = [&](const Artifact& a) {
        std::string rest;
        return under(slashes(a.path), in.project, rest);
    };
    for (auto& a : files) {
        const std::string key = artifactKey(a.path, in.project, in.copies);
        auto [it, added] = at.emplace(fold(key), out.size());
        if (added) {
            out.push_back({a, key, false, {}, a.mtime});
            continue;
        }
        SortedArtifact& s = out[it->second];
        if (a.mtime > 0 && (s.madeAt <= 0 || a.mtime < s.madeAt)) s.madeAt = a.mtime;
        const bool better = inMain(a) != inMain(s.file) ? inMain(a) : a.mtime > s.file.mtime;
        const std::string agent = !s.file.agent.empty() ? s.file.agent : a.agent;
        if (better) s.file = a;
        s.file.agent = agent;
    }

    for (auto& s : out) {
        auto set = [&](bool see, const char* why) { s.toSee = see, s.reason = why; };
        const auto quoted = cited.find(fold(s.key));
        if (contains(in.choices.hidden, s.key)) set(false, "masqué par vous");
        else if (contains(in.choices.kept, s.key)) set(true, "gardé par vous");
        else if (quoted != cited.end()) set(true, quoted->second ? "cité dans le bilan" : "cité dans une question");
        else if (s.file.capture) set(false, "capture d'un outil");
        else if (inWorkFolder(s.key)) set(false, "dossier de travail");
        else if (const char* why = deliveredBecause(s.key, s.file.kind)) set(true, why);
        else set(false, "fichier de travail");
    }
    std::stable_sort(out.begin(), out.end(),
                     [](const SortedArtifact& a, const SortedArtifact& b) { return a.file.mtime > b.file.mtime; });
    return out;
}

std::vector<ArtifactHistoryGroup> artifactHistory(const std::vector<SortedArtifact>& files,
                                                  const std::vector<ArtifactTask>& tasks, const ArtifactSortInput& in) {
    std::vector<std::set<std::string>> touched(tasks.size());
    for (size_t i = 0; i < tasks.size(); ++i)
        for (auto& f : tasks[i].files) touched[i].insert(fold(artifactKey(f, in.project, in.copies)));
    auto end = [&](size_t i) { return tasks[i].doneAt > 0 ? tasks[i].doneAt : INT64_MAX; };

    std::map<std::string, ArtifactHistoryGroup> groups;
    for (auto& s : files) {
        int best = -1;
        for (size_t i = 0; i < tasks.size(); ++i)
            if (touched[i].count(fold(s.key)) && (best < 0 || end(i) > end(best))) best = (int)i;
        if (best < 0 && !s.file.agent.empty() && s.madeAt > 0)
            for (size_t i = 0; i < tasks.size(); ++i)
                // 2 s de marge : les dates des fichiers sont arrondies.
                if (tasks[i].agent == s.file.agent && s.madeAt >= tasks[i].sentAt - 2 &&
                    (tasks[i].doneAt <= 0 || s.madeAt <= tasks[i].doneAt + 2) && (best < 0 || end(i) > end(best)))
                    best = (int)i;
        const std::string day = best < 0 && s.madeAt > 0 ? util::isoFromUnix(s.madeAt).substr(0, 10) : std::string();
        ArtifactHistoryGroup& g = groups[best < 0 ? "j" + day : "t" + std::to_string(best)];
        if (best >= 0) {
            const ArtifactTask& t = tasks[best];
            g.task = true;
            g.title = util::firstLine(t.title, 120);
            g.agent = t.agent;
            g.cycle = t.cycle;
        } else {
            g.title = day.empty() ? std::string("Date inconnue")
                                  : day.substr(8, 2) + "/" + day.substr(5, 2) + "/" + day.substr(0, 4);
        }
        g.time = std::max(g.time, best >= 0 && tasks[best].doneAt > 0 ? tasks[best].doneAt : s.madeAt);
        (s.toSee ? g.toSee : g.work).push_back(s);
    }
    std::vector<ArtifactHistoryGroup> out;
    for (auto& g : groups) out.push_back(std::move(g.second));
    std::stable_sort(out.begin(), out.end(),
                     [](const ArtifactHistoryGroup& a, const ArtifactHistoryGroup& b) { return a.time > b.time; });
    return out;
}

}  // namespace claude
