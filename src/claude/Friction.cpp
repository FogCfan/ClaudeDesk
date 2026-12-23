#include "claude/Friction.h"

#include <fstream>

#include <nlohmann/json.hpp>

#include "util/Paths.h"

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
