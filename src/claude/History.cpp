#include "claude/History.h"

#include <algorithm>
#include <chrono>
#include <fstream>

#include <nlohmann/json.hpp>

#include "util/Paths.h"
#include "util/Strings.h"

namespace claude {

using json = nlohmann::json;

std::string encodeProjectDir(const std::string& path) {
    std::wstring w = util::widen(path);
    std::string out;
    for (wchar_t c : w) {
        if ((c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') || (c >= L'0' && c <= L'9')) out += (char)c;
        else if (c >= 0xDC00 && c <= 0xDFFF) continue;  // seconde moitié d'une paire UTF-16
        else out += '-';
    }
    return out;
}

static fs::path projectsRoot() { return util::claudeConfigDir() / "projects"; }

std::string duplicateSession(const std::string& id, const fs::path& configDir) {
    if (id.empty() || id.find_first_not_of("0123456789abcdefABCDEF-") != std::string::npos) return {};
    const fs::path base = configDir.empty() ? util::claudeConfigDir() : configDir;
    std::error_code ec;
    for (auto it = fs::directory_iterator(base / "projects", ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
        const fs::path file = it->path() / (id + ".jsonl");
        std::error_code none;
        std::string text;
        if (!fs::is_regular_file(file, none) || !util::readFile(file, text)) continue;
        const std::string copy = util::newUuid();
        // Le champ seulement : ailleurs, l'identifiant est dans le chemin de fichiers qui restent à l'originale.
        util::replaceAll(text, "\"sessionId\":\"" + id + "\"", "\"sessionId\":\"" + copy + "\"");
        if (!util::writeFileAtomic(it->path() / (copy + ".jsonl"), text)) return {};
        // Sans ces fichiers, la copie marche aussi ; elle ne peut seulement pas les remettre en état.
        if (const fs::path kept = base / "file-history" / id; fs::is_directory(kept, none))
            fs::copy(kept, base / "file-history" / copy, fs::copy_options::recursive, none);
        return copy;
    }
    return {};
}

static int64_t fileTimeUnix(const fs::path& p) {
    std::error_code ec;
    auto ft = fs::last_write_time(p, ec);
    if (ec) return 0;
    // clock_cast n'existe pas encore dans la libc++ d'Apple : conversion par décalage.
    auto sys = std::chrono::system_clock::now() +
               std::chrono::duration_cast<std::chrono::system_clock::duration>(ft - fs::file_time_type::clock::now());
    return std::chrono::duration_cast<std::chrono::seconds>(sys.time_since_epoch()).count();
}

// Contenu des éléments <message … from="human" …> d'un message d'un projet de l'application Claude (« wake »).
static std::string wakeText(const std::string& x) {
    std::string out;
    for (size_t p = x.find("<message "); p != std::string::npos; p = x.find("<message ", p + 1)) {
        size_t gt = x.find('>', p), end = x.find("</message>", p);
        if (gt == std::string::npos || end == std::string::npos || gt > end) break;
        const std::string head = x.substr(p, gt - p);
        if (head.find("from=\"human\"") == std::string::npos || head.find("trigger=\"true\"") == std::string::npos) continue;
        if (!out.empty()) out += "\n\n";
        out += util::trim(x.substr(gt + 1, end - gt - 1));
    }
    util::replaceAll(out, "&lt;", "<");
    util::replaceAll(out, "&gt;", ">");
    util::replaceAll(out, "&quot;", "\"");
    util::replaceAll(out, "&amp;", "&");
    return out;
}

std::string humanPrompt(const json& line) {
    if (!line.is_object() || line.value("isMeta", false) || line.value("isSidechain", false) ||
        line.value("isCompactSummary", false) || !line.contains("message") || !line["message"].is_object())
        return {};
    // « origin » : posé par l'application Claude (human, task-notification, peer…) ; absent ailleurs.
    if (line.contains("origin") && line["origin"].is_object() && line["origin"].value("kind", "human") != "human") return {};
    const json& msg = line["message"];
    if (!msg.contains("content")) return {};
    const json& c = msg["content"];
    std::string text;
    if (c.is_string()) text = c.get<std::string>();
    else if (c.is_array())
        for (auto& b : c) {
            if (!b.is_object()) continue;
            if (b.value("type", "") == "tool_result") return {};
            if (b.value("type", "") == "text") text += b.value("text", "");
        }
    text = util::trim(text);
    // Rappels ajoutés par l'application devant le message de l'utilisateur
    while (util::startsWith(text, "<system-reminder")) {
        size_t e = text.find("</system-reminder>");
        if (e == std::string::npos) return {};
        text = util::trim(text.substr(e + 18));
    }
    if (util::startsWith(text, "<wake")) return wakeText(text);
    // Texte collé : on garde le contenu, sans les balises.
    if (util::startsWith(text, "<pasted_content")) {
        for (const char* tag : {"<pasted_content", "</pasted_content"})
            for (size_t p; (p = text.find(tag)) != std::string::npos;) {
                size_t gt = text.find('>', p);
                if (gt == std::string::npos) break;
                text.erase(p, gt - p + 1);
            }
        return util::trim(text);
    }
    if (!text.empty() && text[0] == '<') return {};  // <command-name>, <local-command-stdout>, <relay>…
    return text;
}

// Note d'un message « <relay> » (session coordinatrice d'un projet de l'application Claude) ; vide sinon.
static std::string relayNote(const json& line) {
    if (line.value("isMeta", false) || !line["message"].contains("content") || !line["message"]["content"].is_string()) return {};
    const std::string x = line["message"]["content"].get<std::string>();
    if (!util::startsWith(x, "<relay") && !util::startsWith(x, "<project_claude_message")) return {};
    size_t a = x.find("<note>"), b = x.find("</note>");
    return a == std::string::npos || b == std::string::npos || b < a ? std::string() : util::trim(x.substr(a + 6, b - a - 6));
}

HistorySession scanHistorySession(const fs::path& file) {
    HistorySession s;
    s.file = util::pathToUtf8(file);
    s.sessionId = util::pathToUtf8(file.stem());
    std::error_code ec;
    s.sizeBytes = (int64_t)fs::file_size(file, ec);
    std::ifstream in(file, std::ios::binary);
    std::string line;
    while (std::getline(in, line)) {
        // Filtre rapide avant de parser : les lignes « blob » font parfois des centaines de Ko.
        bool isUser = line.find("\"type\":\"user\"") != std::string::npos;
        // Résultat d'outil : jamais un message de l'utilisateur, et souvent énorme (seul son horodatage sert ici).
        if (isUser && std::string_view(line).substr(0, 4000).find("\"type\":\"tool_result\"") != std::string_view::npos) isUser = false;
        bool isTitle = line.find("\"type\":\"ai-title\"") != std::string::npos;
        bool isAssistant = !isUser && line.find("\"type\":\"assistant\"") != std::string::npos;
        if (!isUser && !isTitle && !(isAssistant && s.start == 0)) {
            if (isAssistant || line.find("\"timestamp\"") != std::string::npos) {
                auto p = line.find("\"timestamp\":\"");
                if (p != std::string::npos) {
                    int64_t t = util::unixFromIso(line.substr(p + 13, 24));
                    if (t > s.end) s.end = t;
                }
            }
            continue;
        }
        json j = json::parse(line, nullptr, false);
        if (!j.is_object()) continue;
        if (isTitle) {
            s.title = j.value("aiTitle", s.title);
            continue;
        }
        int64_t t = util::unixFromIso(j.value("timestamp", ""));
        if (t) {
            if (!s.start) s.start = t;
            s.end = std::max(s.end, t);
        }
        if (s.cwd.empty()) s.cwd = j.value("cwd", "");
        if (!isUser) continue;
        if (std::string text = humanPrompt(j); !text.empty()) {
            s.userMessages++;
            if (s.firstPrompt.empty()) s.firstPrompt = util::firstLine(text, 100);
        }
    }
    if (s.title.empty()) s.title = s.firstPrompt.empty() ? s.sessionId.substr(0, 8) : s.firstPrompt;
    if (!s.end) s.end = fileTimeUnix(file);
    return s;
}

std::vector<HistoryProject> listHistoryProjects() {
    std::vector<HistoryProject> out;
    std::error_code ec;
    for (auto& d : fs::directory_iterator(projectsRoot(), ec)) {
        if (!d.is_directory()) continue;
        HistoryProject p;
        p.dirName = util::pathToUtf8(d.path().filename());
        for (auto& f : fs::directory_iterator(d.path(), ec)) {
            if (f.path().extension() != ".jsonl") continue;
            p.sessions++;
            p.lastModified = std::max(p.lastModified, fileTimeUnix(f.path()));
            if (p.cwd.empty()) {
                std::ifstream in(f.path(), std::ios::binary);
                std::string line;
                for (int i = 0; i < 40 && std::getline(in, line); ++i) {
                    auto pos = line.find("\"cwd\":\"");
                    if (pos == std::string::npos) continue;
                    json j = json::parse(line, nullptr, false);
                    if (j.is_object()) p.cwd = j.value("cwd", "");
                    if (!p.cwd.empty()) break;
                }
            }
        }
        if (p.sessions > 0) out.push_back(p);
    }
    std::sort(out.begin(), out.end(), [](auto& a, auto& b) { return a.lastModified > b.lastModified; });
    return out;
}

std::vector<HistorySession> listHistorySessions(const std::string& projectDirName) {
    std::vector<HistorySession> out;
    std::error_code ec;
    for (auto& f : fs::directory_iterator(projectsRoot() / util::pathFromUtf8(projectDirName), ec)) {
        if (f.path().extension() != ".jsonl") continue;
        auto s = scanHistorySession(f.path());
        if (s.userMessages > 0) out.push_back(std::move(s));
    }
    std::sort(out.begin(), out.end(), [](auto& a, auto& b) { return a.end > b.end; });
    return out;
}

std::vector<HistorySession> listHistorySessionsForCwd(const std::string& cwd) {
    std::string enc = util::toLower(encodeProjectDir(cwd));
    std::vector<HistorySession> out;
    std::error_code ec;
    for (auto& d : fs::directory_iterator(projectsRoot(), ec)) {
        if (!d.is_directory() || util::toLower(util::pathToUtf8(d.path().filename())) != enc) continue;
        auto v = listHistorySessions(util::pathToUtf8(d.path().filename()));
        out.insert(out.end(), v.begin(), v.end());
    }
    std::sort(out.begin(), out.end(), [](auto& a, auto& b) { return a.end > b.end; });
    return out;
}

std::vector<Entry> loadHistoryTranscript(const std::string& file) {
    std::vector<Entry> out;
    std::ifstream in(util::pathFromUtf8(file), std::ios::binary);
    std::string line;
    while (std::getline(in, line)) {
        bool isUser = line.find("\"type\":\"user\"") != std::string::npos;
        bool isAssistant = line.find("\"type\":\"assistant\"") != std::string::npos;
        if (!isUser && !isAssistant) continue;
        json j = json::parse(line, nullptr, false);
        if (!j.is_object() || j.value("isSidechain", false) || !j.contains("message")) continue;
        std::string type = j.value("type", "");
        const json& msg = j["message"];
        int64_t t = util::unixFromIso(j.value("timestamp", ""));
        if (type == "user") {
            if (j.value("isMeta", false)) continue;
            const json& c = msg.contains("content") ? msg["content"] : json();
            if (c.is_array()) {
                for (auto& b : c) {
                    if (b.value("type", "") != "tool_result") continue;
                    std::string id = b.value("tool_use_id", "");
                    for (auto it = out.rbegin(); it != out.rend(); ++it)
                        if (it->kind == EntryKind::ToolUse && it->toolUseId == id) {
                            const json& rc = b.contains("content") ? b["content"] : json();
                            if (rc.is_string()) it->toolResult = rc.get<std::string>();
                            else if (rc.is_array())
                                for (auto& x : rc)
                                    if (x.value("type", "") == "text") it->toolResult += x.value("text", "");
                            it->toolError = b.value("is_error", false);
                            break;
                        }
                }
            }
            if (std::string text = humanPrompt(j); !text.empty()) {
                Entry e;
                e.kind = EntryKind::User;
                e.text = std::move(text);
                e.time = t;
                out.push_back(e);
            } else if (std::string note = relayNote(j); !note.empty()) {
                Entry e;  // consigne venue d'une autre session de Claude : gardée, sans la faire passer pour l'utilisateur
                e.kind = EntryKind::System;
                e.text = "Consigne d'une autre session Claude : " + note;
                e.time = t;
                out.push_back(e);
            }
        } else {
            for (auto& b : msg.value("content", json::array())) {
                std::string bt = b.value("type", "");
                Entry e;
                e.time = t;
                e.messageId = msg.value("id", "");
                if (bt == "text") {
                    e.kind = EntryKind::Assistant;
                    e.text = b.value("text", "");
                } else if (bt == "tool_use") {
                    e.kind = EntryKind::ToolUse;
                    e.toolName = b.value("name", "");
                    e.toolUseId = b.value("id", "");
                    json input = b.value("input", json::object());
                    e.toolInput = input.dump(2, ' ', false, json::error_handler_t::replace);
                    e.text = toolSummary(e.toolName, input);
                    e.toolDone = true;
                } else {
                    continue;
                }
                out.push_back(e);
            }
        }
    }
    return out;
}

}  // namespace claude
