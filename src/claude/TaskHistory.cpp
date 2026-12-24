#include "claude/TaskHistory.h"

#include <algorithm>
#include <atomic>
#include <system_error>

#include <nlohmann/json.hpp>

#include "util/Paths.h"
#include "util/Strings.h"

namespace claude {

namespace fs = std::filesystem;
using nlohmann::json;

namespace {

constexpr size_t kTitleBytes = 100;
std::atomic<uint64_t> revision{0};

// Objet de la version courante, ou null.
json parseLine(const std::string& line) {
    json j = json::parse(line, nullptr, false);
    if (!j.is_object() || !j.contains("v") || j["v"] != kTaskHistoryVersion) return nullptr;
    return j;
}

std::string text(const json& j, const char* key) {
    auto it = j.find(key);
    return it != j.end() && it->is_string() ? it->get<std::string>() : std::string();
}

int64_t number(const json& j, const char* key) {
    auto it = j.find(key);
    return it != j.end() && it->is_number_integer() ? it->get<int64_t>() : 0;
}

bool sameTask(const json& j, const TaskRecord& r) {
    return !j.is_null() && number(j, "id") == r.id && number(j, "sentAt") == r.sentAt && text(j, "agent") == r.agent &&
           (r.sentAt != 0 || number(j, "doneAt") == r.doneAt);  // jamais envoyée : la fin la distingue
}

std::vector<std::string> linesOf(const std::string& content) {
    std::vector<std::string> out;
    for (auto& l : util::splitLines(content))
        if (!util::trim(l).empty()) out.push_back(l);
    return out;
}

}  // namespace

std::string taskHistoryTitle(const std::string& task) {
    std::string fallback;
    for (const std::string& raw : util::splitLines(task)) {
        std::string l = util::trim(raw);
        const size_t start = l.find_first_not_of("#*->` \t");
        if (start == std::string::npos) continue;
        l = util::trim(l.substr(start));
        while (!l.empty() && (l.back() == '*' || l.back() == '`' || l.back() == ':' || l.back() == ' ')) l.pop_back();
        if (l.empty()) continue;
        if (fallback.empty()) fallback = l;
        // Un intertitre seul ne dit rien de la tâche.
        const std::string low = util::toLower(l);
        if (low == "objectif" || low == "contexte" || low == "consigne" || low == "mission") continue;
        return util::truncateUtf8(l, kTitleBytes);
    }
    return util::truncateUtf8(fallback, kTitleBytes);
}

bool recordTask(const fs::path& file, const TaskRecord& r) {
    try {
        std::string content;
        std::error_code ec;
        // Un fichier présent mais illisible n'est pas écrasé.
        if (!util::readFile(file, content) && (fs::exists(file, ec) || ec)) return false;

        const json j = {{"v", kTaskHistoryVersion}, {"id", r.id},         {"title", r.title},
                        {"agent", r.agent},         {"sentAt", r.sentAt}, {"doneAt", r.doneAt},
                        {"cycle", r.cycle},         {"state", r.state},   {"files", r.files},
                        {"reportFile", r.reportFile}, {"commit", r.commit}};
        const std::string line = j.dump(-1, ' ', false, json::error_handler_t::replace);

        std::vector<std::string> lines = linesOf(content);
        auto it = std::find_if(lines.begin(), lines.end(),
                               [&](const std::string& l) { return sameTask(parseLine(l), r); });
        if (it != lines.end()) {
            if (*it == line) return true;
            *it = line;
        } else {
            lines.push_back(line);
        }
        const size_t first = lines.size() > kTaskHistoryMax ? lines.size() - kTaskHistoryMax : 0;
        std::string out;
        for (size_t i = first; i < lines.size(); ++i) out += lines[i] + "\n";
        if (!util::writeFileAtomic(file, out)) return false;
        ++revision;
        return true;
    } catch (const std::exception&) {
        return false;
    }
}

std::vector<ArtifactTask> readTaskHistory(const fs::path& file) {
    std::vector<ArtifactTask> out;
    std::string content;
    if (!util::readFile(file, content)) return out;
    const std::vector<std::string> lines = linesOf(content);
    for (auto l = lines.rbegin(); l != lines.rend(); ++l) {
        const json j = parseLine(*l);
        if (j.is_null()) continue;
        ArtifactTask t;
        t.title = text(j, "title");
        t.agent = text(j, "agent");
        t.sentAt = number(j, "sentAt");
        t.doneAt = number(j, "doneAt");
        t.cycle = (int)number(j, "cycle");
        if (auto f = j.find("files"); f != j.end() && f->is_array())
            for (auto& p : *f)
                if (p.is_string()) t.files.push_back(p.get<std::string>());
        out.push_back(std::move(t));
    }
    std::stable_sort(out.begin(), out.end(),
                     [](const ArtifactTask& a, const ArtifactTask& b) { return a.doneAt > b.doneAt; });
    return out;
}

uint64_t taskHistoryRevision() { return revision.load(); }

}  // namespace claude
