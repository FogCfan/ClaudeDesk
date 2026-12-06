#include "claude/Reviewer.h"

#include <algorithm>
#include <map>
#include <sstream>

#include <nlohmann/json.hpp>

#include "claude/LocalModes.h"
#include "claude/Models.h"
#include "claude/OneShot.h"
#include "util/Strings.h"

namespace claude {

namespace {

std::vector<std::string> lines(const std::string& s) {
    std::vector<std::string> out;
    std::stringstream ss(s);
    std::string l;
    while (std::getline(ss, l)) {
        if (!l.empty() && l.back() == '\r') l.pop_back();
        out.push_back(l);
    }
    return out;
}

std::string lower(std::string s) {
    for (char& c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}

}  // namespace

std::string unifiedDiff(const std::string& path, const std::string& before, const std::string& after, int context) {
    std::vector<std::string> a = lines(before), b = lines(after);
    if (a == b) return {};
    // Opérations par plus longue sous-suite commune (les fichiers d'une tâche restent petits ; au-delà, tout est remplacé).
    struct Op {
        char kind;  // ' ', '-', '+'
        int ia, ib;
    };
    std::vector<Op> ops;
    size_t n = a.size(), m = b.size();
    if (n * m <= 4000000) {
        std::vector<std::vector<int>> dp(n + 1, std::vector<int>(m + 1, 0));
        for (size_t i = n; i-- > 0;)
            for (size_t j = m; j-- > 0;) dp[i][j] = a[i] == b[j] ? dp[i + 1][j + 1] + 1 : std::max(dp[i + 1][j], dp[i][j + 1]);
        size_t i = 0, j = 0;
        while (i < n || j < m) {
            if (i < n && j < m && a[i] == b[j]) ops.push_back({' ', (int)i++, (int)j++});
            else if (i < n && (j == m || dp[i + 1][j] >= dp[i][j + 1])) ops.push_back({'-', (int)i++, (int)j});
            else ops.push_back({'+', (int)i, (int)j++});
        }
    } else {
        for (size_t i = 0; i < n; ++i) ops.push_back({'-', (int)i, 0});
        for (size_t j = 0; j < m; ++j) ops.push_back({'+', (int)n, (int)j});
    }
    std::string out = "--- " + (before.empty() ? std::string("/dev/null") : "a/" + path) + "\n+++ b/" + path + "\n";
    size_t k = 0;
    while (k < ops.size()) {
        while (k < ops.size() && ops[k].kind == ' ') ++k;
        if (k == ops.size()) break;
        size_t start = k >= (size_t)context ? k - context : 0;
        // Étend le bloc tant que deux changements sont séparés par moins de 2×context lignes identiques.
        size_t end = k;
        while (end < ops.size()) {
            if (ops[end].kind != ' ') {
                ++end;
                continue;
            }
            size_t run = end;
            while (run < ops.size() && ops[run].kind == ' ') ++run;
            if (run == ops.size() || run - end > (size_t)(2 * context)) {
                end = std::min(run, end + context);
                break;
            }
            end = run;
        }
        int aStart = ops[start].ia, bStart = ops[start].ib, aCount = 0, bCount = 0;
        std::string body;
        for (size_t x = start; x < end; ++x) {
            const Op& o = ops[x];
            if (o.kind != '+') ++aCount;
            if (o.kind != '-') ++bCount;
            body += o.kind;
            body += (o.kind == '+' ? b[o.ib] : a[o.ia]);
            body += '\n';
        }
        out += "@@ -" + std::to_string(aCount ? aStart + 1 : aStart) + "," + std::to_string(aCount) + " +" +
               std::to_string(bCount ? bStart + 1 : bStart) + "," + std::to_string(bCount) + " @@\n" + body;
        k = end;
    }
    return out;
}

std::string changesDiff(const std::vector<FileChange>& changes, size_t maxChars) {
    std::string out;
    int skipped = 0;
    for (auto& c : changes) {
        std::string d = unifiedDiff(c.path, c.before, c.after);
        if (d.empty()) continue;
        if (out.size() + d.size() > maxChars) {
            if (out.empty()) out = util::truncateUtf8(d, maxChars) + "\n";
            else ++skipped;
            continue;
        }
        out += d;
    }
    if (skipped) out += "[… " + std::to_string(skipped) + " fichier(s) de plus, non montrés faute de place]\n";
    return out;
}

bool reviewerAllowed(const std::string& reviewer, std::string& why) {
    std::string r = lower(reviewer);
    if (r.empty()) return why = "aucun relecteur configuré", false;
    if (r == "local" || r.rfind("local:", 0) == 0 || r.find("qwen") != std::string::npos ||
        r.find("llama") != std::string::npos || r.find("gguf") != std::string::npos)
        return why = "le modèle local ne relit jamais son propre travail : choisir un modèle Claude", false;
    std::string alias = r.rfind("claude:", 0) == 0 ? r.substr(7) : r;
    if (!findModelFamily(normalizeModelAlias(alias)))
        return why = "relecteur inconnu : « " + reviewer + " » (haiku, sonnet, opus…)", false;
    return true;
}

std::string reviewPrompt(const std::string& goal, const std::string& interfaceText, const std::string& diff) {
    std::string p =
        "Tu relis le travail d'un développeur sur UNE tâche précise. Le code compile sans avertissement et passe déjà "
        "tous les tests (unitaires et d'acceptation) : ne vérifie pas ce que les tests vérifient déjà. Cherche ce que "
        "les tests ne voient pas : écart avec la spécification ou l'interface, cas limites oubliés, comportement "
        "indéfini, fuite de ressource, code manifestement fragile ou faux. Ignore le style et les préférences.\n"
        "Demande des changements seulement pour un défaut réel et précis ; sinon approuve.\n\n"
        "Réponds UNIQUEMENT avec un objet JSON, sans texte autour :\n"
        "{\"verdict\": \"approve\" | \"request_changes\", \"issues\": [\"fichier:ligne — défaut et correction attendue\", …]}\n"
        "(issues vide si approve ; au plus 5, les plus graves.)\n\n"
        "## Spécification de la tâche\n" + goal + "\n";
    if (!interfaceText.empty()) p += "\n## Interface et contrat\n" + interfaceText + "\n";
    p += "\n## Modifications (diff unifié)\n```diff\n" + diff + "```\n";
    return p;
}

ReviewVerdict parseReview(const std::string& text) {
    ReviewVerdict v;
    // Le premier objet JSON qui contient « verdict » : nu, dans un bloc ```json, ou au milieu d'un texte.
    nlohmann::json j;
    for (size_t pos = text.find('{'); pos != std::string::npos; pos = text.find('{', pos + 1)) {
        int depth = 0;
        bool inStr = false, esc = false;
        size_t end = std::string::npos;
        for (size_t i = pos; i < text.size(); ++i) {
            char c = text[i];
            if (inStr) {
                if (esc) esc = false;
                else if (c == '\\') esc = true;
                else if (c == '"') inStr = false;
            } else if (c == '"') {
                inStr = true;
            } else if (c == '{') {
                ++depth;
            } else if (c == '}' && --depth == 0) {
                end = i;
                break;
            }
        }
        if (end == std::string::npos) break;
        auto cand = nlohmann::json::parse(text.substr(pos, end - pos + 1), nullptr, false);
        if (cand.is_object() && cand.contains("verdict")) {
            j = cand;
            break;
        }
    }
    if (!j.is_object()) return v.error = "réponse du relecteur sans JSON de verdict", v;
    if (!j["verdict"].is_string()) return v.error = "« verdict » n'est pas une chaîne", v;
    std::string verdict = lower(util::trim(j["verdict"].get<std::string>()));
    if (verdict != "approve" && verdict != "request_changes") return v.error = "verdict inconnu : " + verdict, v;
    if (j.contains("issues") && j["issues"].is_array())
        for (auto& i : j["issues"]) {
            if (i.is_string() && !util::trim(i.get<std::string>()).empty()) v.issues.push_back(i.get<std::string>());
            else if (i.is_object()) v.issues.push_back(i.dump());
        }
    v.valid = true;
    v.approve = verdict == "approve";
    if (!v.approve && v.issues.empty()) v.issues.push_back("changements demandés sans détail");
    return v;
}

std::string reviewFailureText(const ReviewVerdict& v) {
    if (!v.valid) return "Relecture impossible : " + v.error;
    std::string s = "La relecture demande des changements :\n";
    for (auto& i : v.issues) s += "- " + i + "\n";
    return s;
}

// --- OneShotCaller ------------------------------------------------------------------------------------------------
struct OneShotCaller::Impl {
    std::string exe;
    std::map<int, std::unique_ptr<OneShot>> calls;
    int next = 1;
};

OneShotCaller::OneShotCaller(std::string claudeExe) : impl_(std::make_unique<Impl>()) { impl_->exe = std::move(claudeExe); }
OneShotCaller::~OneShotCaller() {
    for (auto& [id, c] : impl_->calls) c->cancel();
}

int OneShotCaller::start(const std::string& model, const std::string& prompt, const std::string& cwd) {
    int id = impl_->next++;
    auto c = std::make_unique<OneShot>();
    c->label = "Relecture";
    c->start(impl_->exe, model, prompt, cwd);
    impl_->calls[id] = std::move(c);
    return id;
}

bool OneShotCaller::poll(int id, ClaudeCallResult& out) {
    auto it = impl_->calls.find(id);
    if (it == impl_->calls.end()) return false;
    OneShot& c = *it->second;
    c.update();
    if (!c.finished()) return false;
    out.ok = c.ok();
    out.text = c.result();
    out.error = c.error();
    out.costUsd = c.costUsd();
    impl_->calls.erase(it);
    return true;
}

void OneShotCaller::cancel(int id) {
    auto it = impl_->calls.find(id);
    if (it == impl_->calls.end()) return;
    it->second->cancel();
    impl_->calls.erase(it);
}

}  // namespace claude
