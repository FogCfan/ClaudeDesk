#include "claude/LocalWorker.h"

#include <algorithm>
#include <filesystem>
#include <map>
#include <regex>
#include <sstream>

#include "util/Paths.h"

namespace claude {

namespace fs = std::filesystem;
using nlohmann::json;

namespace {

constexpr size_t kMaxReadChars = 40000;   // une lecture de fichier rendue au modèle
constexpr size_t kMaxWriteChars = 400000; // un fichier écrit par le worker

std::string normRel(std::string p) {
    std::replace(p.begin(), p.end(), '\\', '/');
    while (p.rfind("./", 0) == 0) p.erase(0, 2);
    while (!p.empty() && p.back() == '/') p.pop_back();
    if (p == ".") p.clear();
    return p;
}

// Chemin relatif sûr : pas absolu, pas de « .. ».
bool safeRel(const std::string& rel) {
    if (rel.empty()) return true;
    if (rel.front() == '/' || rel.find(':') != std::string::npos) return false;
    std::stringstream ss(rel);
    std::string part;
    while (std::getline(ss, part, '/'))
        if (part == "..") return false;
    return true;
}

// `path` est-il sous `entry` (fichier exact ou dossier) ?
bool under(const std::string& path, const std::string& entryIn) {
    std::string e = normRel(entryIn);
    if (e.empty()) return true;
    return path == e || path.rfind(e + "/", 0) == 0;
}

std::vector<std::string> splitLinesKeep(const std::string& s) {
    std::vector<std::string> out;
    std::stringstream ss(s);
    std::string l;
    while (std::getline(ss, l)) {
        if (!l.empty() && l.back() == '\r') l.pop_back();
        out.push_back(l);
    }
    return out;
}

std::string fence(const std::string& path, const std::string& content) {
    std::string ext = path.substr(path.find_last_of('.') == std::string::npos ? path.size() : path.find_last_of('.') + 1);
    return "### " + path + "\n```" + ext + "\n" + content + (content.empty() || content.back() == '\n' ? "" : "\n") + "```\n";
}

}  // namespace

int estimateTokens(const std::string& text) { return (int)(text.size() / 3.5) + 1; }

std::string limitWords(const std::string& text, size_t maxWords) {
    std::stringstream ss(text);
    std::string w, out;
    size_t n = 0;
    while (ss >> w) {
        if (n == maxWords) return out + " …";
        out += (out.empty() ? "" : " ") + w;
        ++n;
    }
    return out;
}

void lineDiff(const std::string& before, const std::string& after, int& added, int& removed) {
    std::vector<std::string> a = splitLinesKeep(before), b = splitLinesKeep(after);
    size_t n = a.size(), m = b.size();
    if (n * m <= 4000000) {  // plus longue sous-suite commune
        std::vector<std::vector<int>> dp(n + 1, std::vector<int>(m + 1, 0));
        for (size_t i = n; i-- > 0;)
            for (size_t j = m; j-- > 0;) dp[i][j] = a[i] == b[j] ? dp[i + 1][j + 1] + 1 : std::max(dp[i + 1][j], dp[i][j + 1]);
        int common = dp[0][0];
        added = (int)m - common;
        removed = (int)n - common;
        return;
    }
    std::map<std::string, int> count;  // très gros fichiers : approximation par multiensemble
    for (auto& l : a) count[l]++;
    int common = 0;
    for (auto& l : b)
        if (count[l] > 0) --count[l], ++common;
    added = (int)m - common;
    removed = (int)n - common;
}

std::string localWorkerSystemPrompt() {
    return "Tu es un développeur C++ rigoureux. Tu réalises UNE tâche précise dans un dépôt, avec ces outils :\n"
           "- read_file(path) et list_dir(path) : lire ce qui est utile à la tâche ;\n"
           "- write_file(path, content) : écrire un fichier ENTIER (seuls les fichiers assignés sont acceptés) ;\n"
           "- run_checks() : compiler (avertissements = erreurs) et lancer les tests ; renvoie un résumé.\n"
           "Règles :\n"
           "1. Ne modifie jamais les tests : ils sont figés et toute modification est rejetée. Si un test semble faux, "
           "respecte-le quand même et signale-le dans ton résumé final.\n"
           "2. Respecte exactement l'interface donnée (noms, signatures, comportements).\n"
           "3. Après chaque série de modifications, lance run_checks ; corrige jusqu'à ce que tout passe.\n"
           "4. Code portable C++20, sans dépendance nouvelle, sans avertissement.\n"
           "5. Quand tout passe, réponds SANS appeler d'outil : un résumé de 3 phrases au plus (ce qui a été fait, "
           "points d'attention).";
}

json localWorkerTools() {
    auto fn = [](const char* name, const char* desc, json props, std::vector<std::string> required) {
        return json{{"type", "function"},
                    {"function",
                     {{"name", name},
                      {"description", desc},
                      {"parameters", {{"type", "object"}, {"properties", props}, {"required", required}}}}}};
    };
    json path = {{"type", "string"}, {"description", "chemin relatif à la racine du dépôt"}};
    return json::array({
        fn("read_file", "Lit un fichier du périmètre de la tâche.", {{"path", path}}, {"path"}),
        fn("list_dir", "Liste un dossier du périmètre (\"\" = racine).", {{"path", path}}, {}),
        fn("write_file", "Écrit le contenu COMPLET d'un fichier assigné (remplace l'existant).",
           {{"path", path}, {"content", {{"type", "string"}, {"description", "contenu complet du fichier"}}}},
           {"path", "content"}),
        fn("run_checks", "Compile (avertissements = erreurs) et lance les tests figés ; renvoie un résumé.", json::object(), {}),
    });
}

std::string buildTaskPacket(const LocalTaskSpec& spec, int maxTokens) {
    const fs::path root = util::pathFromUtf8(spec.projectDir);
    auto readRel = [&](const std::string& rel, std::string& out) { return util::readFile(root / util::pathFromUtf8(rel), out); };
    std::string head = "# Tâche " + spec.id + (spec.type.empty() ? "" : " (" + spec.type + ")") + "\n\n" + spec.goal + "\n";
    if (!spec.interfaceText.empty()) head += "\n## Interface et contrat (à respecter exactement)\n" + spec.interfaceText + "\n";
    if (!spec.previousFailure.empty())
        head += "\n## Échec de la tentative précédente (ne pas refaire la même erreur)\n" + spec.previousFailure + "\n";
    head += "\n## Fichiers que tu dois écrire\n";
    for (auto& w : spec.writable) {
        std::string c;
        head += "- " + normRel(w) + (readRel(normRel(w), c) ? " (existe)" : " (à créer)") + "\n";
    }

    // Fichiers dont le contenu peut être joint : à écrire, de contexte, puis figés (tests). Les dossiers sont développés.
    std::vector<std::string> files, seen;
    auto addFile = [&](const std::string& rel) {
        if (std::find(seen.begin(), seen.end(), rel) != seen.end()) return;
        if (!spec.hiddenDir.empty() && under(rel, spec.hiddenDir)) return;
        seen.push_back(rel);
        files.push_back(rel);
    };
    auto addEntry = [&](const std::string& e0) {
        std::string e = normRel(e0);
        std::error_code ec;
        fs::path p = root / util::pathFromUtf8(e);
        if (fs::is_directory(p, ec)) {
            std::vector<std::string> sub;
            for (auto it = fs::recursive_directory_iterator(p, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec))
                if (it->is_regular_file(ec)) sub.push_back(normRel(util::pathToUtf8(it->path().lexically_relative(root))));
            std::sort(sub.begin(), sub.end());
            for (size_t i = 0; i < sub.size() && i < 200; ++i) addFile(sub[i]);
        } else {
            addFile(e);
        }
    };
    for (auto& w : spec.writable) addEntry(w);
    for (auto& r : spec.readable) addEntry(r);
    for (auto& f : spec.frozen) addEntry(f);

    std::string body, listed;
    int budget = maxTokens - estimateTokens(head) - 200;
    for (auto& rel : files) {
        std::string c;
        if (!readRel(rel, c)) continue;
        if (c.size() > kMaxReadChars) c = c.substr(0, kMaxReadChars) + "\n[… tronqué : read_file pour la suite]";
        std::string block = fence(rel, c);
        int t = estimateTokens(block);
        if (t <= budget) {
            body += block;
            budget -= t;
        } else {
            listed += "- " + rel + "\n";
        }
    }
    std::string out = head;
    if (!body.empty()) out += "\n## Contenu des fichiers\n" + body;
    if (!listed.empty()) out += "\n## Aussi lisibles avec read_file (non joints, faute de place)\n" + listed;
    out += "\nCommence.";
    return out;
}

// --- Worker -------------------------------------------------------------------------------------------------------
LocalWorker::LocalWorker(HttpTransport& http, CommandRunner& runner, LocalWorkerConfig cfg, LocalTaskSpec spec)
    : http_(http), runner_(runner), cfg_(std::move(cfg)), spec_(std::move(spec)) {
    for (auto& w : spec_.writable) w = normRel(w);
}

LocalWorker::~LocalWorker() { cancel(); }

std::string LocalWorker::absPath(const std::string& rel) const {
    return util::pathToUtf8(util::pathFromUtf8(spec_.projectDir) / util::pathFromUtf8(rel));
}

bool LocalWorker::canRead(const std::string& rel, std::string& why) const {
    if (!safeRel(rel)) return why = "chemin refusé (absolu ou « .. ») : " + rel, false;
    if (under(rel, ".claudedesk") || (!spec_.hiddenDir.empty() && under(rel, spec_.hiddenDir)))
        return why = "hors du périmètre de la tâche : " + rel, false;
    for (auto& w : spec_.writable)
        if (rel == w) return true;
    for (auto& r : spec_.readable)
        if (under(rel, r)) return true;
    for (auto& f : spec_.frozen)
        if (under(rel, f)) return true;
    return why = "hors du périmètre de la tâche : " + rel, false;
}

bool LocalWorker::canWrite(const std::string& rel, std::string& why) const {
    if (!safeRel(rel) || rel.empty()) return why = "chemin refusé : " + rel, false;
    if (isUnderFrozen(rel, spec_.frozen)) return why = "REFUSÉ : " + rel + " est figé (les tests ne se modifient pas)", false;
    if (!spec_.hiddenDir.empty() && under(rel, spec_.hiddenDir)) return why = "REFUSÉ : " + rel, false;
    for (auto& w : spec_.writable)
        if (rel == w) return true;
    std::string list;
    for (auto& w : spec_.writable) list += (list.empty() ? "" : ", ") + w;
    return why = "REFUSÉ : " + rel + " n'est pas assigné à cette tâche (fichiers autorisés : " + list + ")", false;
}

std::string LocalWorker::runTool(const std::string& name, const json& args) {
    std::string why;
    std::string path = normRel(args.is_object() ? args.value("path", std::string()) : std::string());
    if (name == "read_file") {
        if (!canRead(path, why)) return why;
        std::string c;
        if (!util::readFile(util::pathFromUtf8(absPath(path)), c)) return "fichier introuvable : " + path;
        if (c.size() > kMaxReadChars) c = c.substr(0, kMaxReadChars) + "\n[… tronqué à " + std::to_string(kMaxReadChars) + " caractères]";
        activity_ = "lit " + path;
        return c;
    }
    if (name == "list_dir") {
        if (!safeRel(path)) return "chemin refusé : " + path;
        std::error_code ec;
        fs::path dir = util::pathFromUtf8(absPath(path));
        if (!fs::is_directory(dir, ec)) return "dossier introuvable : " + path;
        std::vector<std::string> scope = spec_.writable;
        scope.insert(scope.end(), spec_.readable.begin(), spec_.readable.end());
        scope.insert(scope.end(), spec_.frozen.begin(), spec_.frozen.end());
        std::vector<std::string> out;
        for (auto& e : fs::directory_iterator(dir, ec)) {
            std::string child = normRel((path.empty() ? "" : path + "/") + util::pathToUtf8(e.path().filename()));
            bool isDir = e.is_directory(ec);
            std::string w;
            bool visible = canRead(child, w);
            if (!visible && isDir && !under(child, ".claudedesk") && (spec_.hiddenDir.empty() || !under(child, spec_.hiddenDir)))
                for (auto& s : scope)
                    if (normRel(s).rfind(child + "/", 0) == 0) visible = true;  // dossier qui mène au périmètre
            if (visible) out.push_back(child + (isDir ? "/" : ""));
        }
        std::sort(out.begin(), out.end());
        activity_ = "liste " + (path.empty() ? std::string(".") : path);
        std::string s;
        for (auto& o : out) s += o + "\n";
        return s.empty() ? "(vide ou hors périmètre)" : s;
    }
    if (name == "write_file") {
        if (!args.is_object() || !args.contains("content") || !args["content"].is_string())
            return "argument « content » manquant : écris le contenu complet du fichier";
        if (!canWrite(path, why)) return why;
        const std::string& content = args["content"].get_ref<const std::string&>();
        if (content.size() > kMaxWriteChars) return "fichier trop grand (" + std::to_string(content.size()) + " caractères)";
        fs::path p = util::pathFromUtf8(absPath(path));
        bool known = std::any_of(originals_.begin(), originals_.end(), [&](auto& o) { return o.first == path; });
        if (!known) {
            std::string old;
            util::readFile(p, old);
            originals_.push_back({path, old});
        }
        std::error_code ec;
        fs::create_directories(p.parent_path(), ec);
        if (!util::writeFileAtomic(p, content)) return "écriture impossible : " + path;
        if (std::find(result_.filesChanged.begin(), result_.filesChanged.end(), path) == result_.filesChanged.end())
            result_.filesChanged.push_back(path);
        dirtySinceCheck_ = true;
        activity_ = "écrit " + path;
        return "écrit : " + path + " (" + std::to_string(std::count(content.begin(), content.end(), '\n') + 1) + " lignes)";
    }
    return "outil inconnu : " + name;
}

void LocalWorker::start(int64_t nowSeconds) {
    if (started_) return;
    started_ = true;
    t0_ = now_ = nowSeconds;
    cfg_.verify.projectDir = spec_.projectDir;
    cfg_.verify.frozenPaths = spec_.frozen;
    cfg_.verify.frozenBefore = hashFrozen(spec_.projectDir, spec_.frozen);
    cfg_.verify.hiddenTestsDir = spec_.hiddenDir;
    cfg_.verify.runHidden = false;
    cfg_.verify.unitFilter = spec_.testFilter;
    cfg_.verify.hiddenFilter = spec_.testFilter;
    cfg_.verify.sanitizers = false;
    messages_.push_back({{"role", "system"}, {"content", localWorkerSystemPrompt()}});
    messages_.push_back({{"role", "user"}, {"content", buildTaskPacket(spec_, cfg_.maxTaskContextTokens)}});
    sendRequest();
}

void LocalWorker::compactHistory() {
    // Les anciens résultats d'outils et les fichiers déjà écrits pèsent lourd : on les remplace par une mention.
    int lastTool = -1, lastAssistant = -1;
    for (int i = (int)messages_.size() - 1; i >= 0; --i) {
        if (lastTool < 0 && messages_[i]["role"] == "tool") lastTool = i;
        if (lastAssistant < 0 && messages_[i]["role"] == "assistant") lastAssistant = i;
    }
    for (int i = 2; i < (int)messages_.size(); ++i) {
        json& m = messages_[i];
        if (m["role"] == "tool" && i != lastTool && m["content"].is_string() && m["content"].get<std::string>().size() > 400) {
            std::string c = m["content"].get<std::string>();
            m["content"] = c.substr(0, 200) + "\n[… retiré pour libérer du contexte ; relis le fichier si besoin]";
        }
        if (m["role"] == "assistant" && i != lastAssistant && m.contains("tool_calls"))
            for (auto& tc : m["tool_calls"]) {
                auto& f = tc["function"];
                if (f.value("name", "") != "write_file") continue;
                json a = json::parse(f.value("arguments", "{}"), nullptr, false);
                if (!a.is_object() || !a.contains("content")) continue;
                a["content"] = "[contenu écrit dans le fichier, retiré ici pour libérer du contexte]";
                f["arguments"] = a.dump();
            }
    }
}

void LocalWorker::sendRequest() {
    if (result_.turns >= cfg_.maxTurns) {
        if (dirtySinceCheck_ || !result_.checked) {
            finalCheck_ = true;
            startChecks();
            return;
        }
        finish(result_.lastCheck.success(), "nombre maximal d'échanges atteint (" + std::to_string(cfg_.maxTurns) + ")");
        return;
    }
    int est = estimateTokens(messages_.dump()) + 1200;  // + outils et gabarit
    if (est > cfg_.contextTokens * 7 / 10) {
        compactHistory();
        est = estimateTokens(messages_.dump()) + 1200;
    }
    if (est > cfg_.contextTokens - 3000) {
        finish(false, "contexte du modèle local saturé (" + std::to_string(est) + " jetons estimés)");
        return;
    }
    int maxTokens = std::min(16000, cfg_.contextTokens - est - 128);
    json body = {{"model", cfg_.model},
                 {"messages", messages_},
                 {"tools", localWorkerTools()},
                 {"tool_choice", "auto"},
                 {"max_tokens", maxTokens},
                 {"stream", false}};
    // Sans plafond, Qwen remplit le contexte de réflexion (mesuré en partie A) : on lui laisse la place d'écrire.
    if (maxTokens >= 3500 && cfg_.thinkingBudget > 0)
        body["thinking_budget_tokens"] = std::max(512, std::min(cfg_.thinkingBudget, maxTokens - 3000));
    else
        body["chat_template_kwargs"] = {{"enable_thinking", false}};
    ++result_.turns;
    activity_ = "réfléchit (échange " + std::to_string(result_.turns) + ")";
    request_ = http_.start("POST", joinUrl(cfg_.baseUrl, "/v1/chat/completions"), body.dump(-1, ' ', false, json::error_handler_t::replace),
                           cfg_.requestTimeoutSeconds * 1000);
}

void LocalWorker::tick(int64_t nowSeconds) {
    now_ = nowSeconds;
    if (done_) return;
    if (request_) {
        HttpResponse r;
        if (!http_.poll(request_, r)) return;
        request_ = 0;
        onResponse(r);
        return;
    }
    if (verifier_) {
        verifier_->tick();
        if (verifier_->done()) finishChecks();
    }
}

void LocalWorker::onResponse(const HttpResponse& r) {
    if (!r.error.empty() || r.status == 0) {
        result_.serverError = true;
        finish(false, "serveur local : " + (r.error.empty() ? std::string("pas de réponse") : r.error));
        return;
    }
    json j = json::parse(r.body, nullptr, false);
    if (!r.ok() || !j.is_object() || !j.contains("choices") || !j["choices"].is_array() || j["choices"].empty()) {
        std::string msg = j.is_object() && j.contains("error") ? j["error"].dump() : r.body.substr(0, 300);
        bool ctx = msg.find("context") != std::string::npos || msg.find("exceed") != std::string::npos;
        result_.serverError = !ctx;
        finish(false, ctx ? "contexte du modèle local dépassé" : "réponse invalide du serveur local (HTTP " + std::to_string(r.status) + ") : " + msg);
        return;
    }
    if (j.contains("usage") && j["usage"].is_object()) {
        result_.promptTokens += j["usage"].value("prompt_tokens", 0);
        result_.completionTokens += j["usage"].value("completion_tokens", 0);
    }
    const json& choice = j["choices"][0];
    json msg = choice.value("message", json::object());
    std::string finishReason = choice.value("finish_reason", "");
    std::string content = msg.contains("content") && msg["content"].is_string() ? msg["content"].get<std::string>() : "";
    json calls = msg.contains("tool_calls") && msg["tool_calls"].is_array() ? msg["tool_calls"] : json::array();

    json assistant = {{"role", "assistant"}, {"content", content}};
    if (!calls.empty()) assistant["tool_calls"] = calls;
    messages_.push_back(assistant);

    if (calls.empty()) {
        if (finishReason == "length") {
            messages_.push_back({{"role", "user"},
                                 {"content", "Ta réponse a été coupée (limite de longueur). Écris les fichiers avec write_file, "
                                             "un par un, de façon plus concise ; pas de long texte hors des outils."}});
            sendRequest();
            return;
        }
        result_.modelSummary = limitWords(content, 150);
        if (dirtySinceCheck_ || !result_.checked) {
            finalCheck_ = true;
            startChecks();
            return;
        }
        finish(result_.lastCheck.success(), result_.lastCheck.success() ? "" : "vérification en échec");
        return;
    }

    bool wantChecks = false;
    for (auto& tc : calls) {
        std::string id = tc.value("id", "");
        const json fn = tc.value("function", json::object());
        std::string name = fn.value("name", "");
        json args = json::object();
        if (fn.contains("arguments")) {
            if (fn["arguments"].is_string()) args = json::parse(fn["arguments"].get<std::string>(), nullptr, false);
            else args = fn["arguments"];
        }
        std::string out;
        if (args.is_discarded()) {
            out = "arguments JSON invalides : réessaie avec un objet JSON valide";
        } else if (name == "run_checks") {
            if (wantChecks) out = "déjà demandé dans ce tour";
            else if (result_.checks >= cfg_.maxChecks)
                out = "limite de vérifications atteinte (" + std::to_string(cfg_.maxChecks) + ") : termine maintenant avec ton résumé.";
            else {
                wantChecks = true;
                checksCallId_ = id;
                continue;  // résultat rendu à la fin de la vérification
            }
        } else {
            out = runTool(name, args);
        }
        messages_.push_back({{"role", "tool"}, {"tool_call_id", id}, {"content", out}});
    }
    if (wantChecks) {
        finalCheck_ = false;
        startChecks();
        return;
    }
    sendRequest();
}

void LocalWorker::startChecks() {
    ++result_.checks;
    activity_ = "vérifie (compilation et tests)";
    verifier_ = std::make_unique<Verifier>(runner_, cfg_.verify);
    verifier_->tick();
}

void LocalWorker::finishChecks() {
    result_.lastCheck = verifier_->result();
    result_.checked = true;
    verifier_.reset();
    dirtySinceCheck_ = false;
    if (finalCheck_) {
        finish(result_.lastCheck.success(), result_.lastCheck.success() ? "" : "vérification en échec");
        return;
    }
    messages_.push_back({{"role", "tool"}, {"tool_call_id", checksCallId_}, {"content", result_.lastCheck.summary}});
    checksCallId_.clear();
    sendRequest();
}

void LocalWorker::finish(bool success, const std::string& failure) {
    if (done_) return;
    done_ = true;
    result_.success = success && result_.checked;
    result_.failure = result_.success ? "" : (failure.empty() ? "aucune vérification réussie" : failure);
    result_.seconds = (double)(now_ - t0_);
    int add = 0, rem = 0;
    for (auto& [path, before] : originals_) {
        std::string after;
        util::readFile(util::pathFromUtf8(absPath(path)), after);
        int a = 0, r = 0;
        lineDiff(before, after, a, r);
        add += a;
        rem += r;
    }
    result_.diffStat = "+" + std::to_string(add) + " -" + std::to_string(rem);
    activity_ = result_.success ? "terminé" : "échec : " + result_.failure;
}

void LocalWorker::cancel() {
    if (request_) http_.cancel(request_);
    request_ = 0;
    if (verifier_) verifier_->cancel();
    if (!done_ && started_) finish(false, "annulé");
}

// --- Rapport ------------------------------------------------------------------------------------------------------
json TaskReport::toJson() const {
    return {{"task_id", taskId},           {"status", status},       {"model", model},
            {"attempts", attempts},        {"files_changed", filesChanged}, {"diff_stat", diffStat},
            {"failing_checks", failingChecks}, {"summary", limitWords(summary, 150)}};
}

std::vector<std::string> validateTaskReport(const json& j) {
    std::vector<std::string> e;
    if (!j.is_object()) return {"le rapport n'est pas un objet JSON"};
    auto str = [&](const char* k, bool nonEmpty) {
        if (!j.contains(k) || !j[k].is_string()) e.push_back(std::string("« ") + k + " » manquant ou pas une chaîne");
        else if (nonEmpty && j[k].get<std::string>().empty()) e.push_back(std::string("« ") + k + " » vide");
    };
    auto strList = [&](const char* k) {
        if (!j.contains(k) || !j[k].is_array()) return e.push_back(std::string("« ") + k + " » manquant ou pas une liste");
        for (auto& v : j[k])
            if (!v.is_string()) return e.push_back(std::string("« ") + k + " » contient autre chose que des chaînes");
    };
    str("task_id", true);
    str("status", true);
    str("model", true);
    str("diff_stat", false);
    str("summary", false);
    strList("files_changed");
    strList("failing_checks");
    if (j.contains("status") && j["status"].is_string()) {
        std::string s = j["status"];
        if (s != "success" && s != "failed" && s != "escalated") e.push_back("statut inconnu : " + s);
    }
    if (!j.contains("attempts") || !j["attempts"].is_number_integer() || j["attempts"].get<int>() < 1)
        e.push_back("« attempts » doit être un entier ≥ 1");
    if (j.contains("diff_stat") && j["diff_stat"].is_string() &&
        !std::regex_match(j["diff_stat"].get<std::string>(), std::regex(R"(\+\d+ -\d+)")))
        e.push_back("« diff_stat » doit avoir la forme « +a -b »");
    if (j.contains("summary") && j["summary"].is_string()) {
        std::stringstream ss(j["summary"].get<std::string>());
        std::string w;
        size_t n = 0;
        while (ss >> w) ++n;
        if (n > 151) e.push_back("« summary » dépasse 150 mots");
    }
    return e;
}

}  // namespace claude
