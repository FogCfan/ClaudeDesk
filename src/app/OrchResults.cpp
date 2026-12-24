#include "app/OrchResults.h"

#include <nlohmann/json.hpp>

#include "util/Paths.h"

namespace app {

using nlohmann::json;

void addUserReplies(const std::vector<claude::Entry>& entries, std::vector<std::string>& replies) {
    for (const claude::Entry& e : entries)
        if (e.kind == claude::EntryKind::Assistant && e.parentToolUseId.empty() &&
            (e.text.find("@@HUMAIN") != std::string::npos || e.text.find("@@TERMINE") != std::string::npos))
            replies.push_back(e.text);
}

ConversationResults readConversationResults(const std::string& convFile, bool reports, const std::vector<std::string>& extraDirs) {
    ConversationResults r;
    std::string txt;
    if (!util::readFile(util::pathFromUtf8(convFile), txt)) return r;
    const json j = json::parse(txt, nullptr, false);
    if (!j.is_object() || !j.contains("entries") || !j["entries"].is_array()) return r;
    std::vector<claude::Entry> es;
    claude::ArtifactContext ctx;
    try {
        for (auto& e : j["entries"]) es.push_back(claude::entryFromJson(e));
        ctx.cwd = j.value("cwd", std::string());
    } catch (const json::exception&) {
        return r;
    }
    ctx.reports = reports;
    ctx.extraDirs = extraDirs;
    r.files = claude::collectAllArtifacts(es, ctx);
    if (reports) addUserReplies(es, r.replies);
    return r;
}

claude::ArtifactChoices loadResultChoices(const std::filesystem::path& file) {
    std::string txt;
    if (!util::readFile(file, txt)) return {};
    return claude::artifactChoicesFromJson(json::parse(txt, nullptr, false));
}

bool saveResultChoices(const std::filesystem::path& file, const claude::ArtifactChoices& choices) {
    return util::writeFileAtomic(file, claude::artifactChoicesToJson(choices).dump(2, ' ', false, json::error_handler_t::replace) + "\n");
}

}  // namespace app
