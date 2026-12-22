#include "claude/CliUpdate.h"

#include <cctype>
#include <cstdlib>
#include <thread>

#include "providers/Upstream.h"
#include "util/Paths.h"
#include "util/Strings.h"

namespace claude {

using json = nlohmann::json;

namespace {
constexpr const char* kReleaseUrl = "https://downloads.claude.ai/claude-code-releases/";
constexpr const char* kWingetId = "Anthropic.ClaudeCode";
constexpr int kCommandTimeoutS = 60;
constexpr int kInstallTimeoutS = 20 * 60;  // téléchargement d'environ 300 Mo

std::string normalized(const std::string& path) {
    std::string p = util::toLower(path);
    util::replaceAll(p, "\\", "/");
    return p;
}

std::string wingetExe() {
#ifdef _WIN32
    if (const wchar_t* d = _wgetenv(L"LOCALAPPDATA")) {
        fs::path p = fs::path(d) / "Microsoft" / "WindowsApps" / "winget.exe";
        // Alias d'exécution d'application : fs::exists échoue dessus, symlink_status répond.
        std::error_code ec;
        if (fs::symlink_status(p, ec).type() != fs::file_type::not_found) return util::pathToUtf8(p);
    }
#endif
    return "winget.exe";
}

bool truthy(const std::string& v) {
    std::string s = util::toLower(util::trim(v));
    return !s.empty() && s != "0" && s != "false" && s != "no" && s != "off";
}
}  // namespace

CliInstall detectCliInstall(const std::string& exePath) {
    std::string p = normalized(exePath);
    if (p.find("/winget/") != std::string::npos) return CliInstall::Winget;
    if (p.find("/caskroom/") != std::string::npos || p.find("/cellar/") != std::string::npos) return CliInstall::Homebrew;
    if (p.find("/node_modules/") != std::string::npos) return CliInstall::Npm;
    return CliInstall::Native;
}

const char* cliInstallName(CliInstall k) {
    switch (k) {
        case CliInstall::Winget: return "WinGet";
        case CliInstall::Homebrew: return "Homebrew";
        case CliInstall::Npm: return "npm";
        case CliInstall::Native: break;
    }
    return "installateur officiel";
}

CliCommand cliUpdateCommand(CliInstall k, const std::string& exePath) {
    switch (k) {
        case CliInstall::Winget:
            return {wingetExe(),
                    {"upgrade", "--id", kWingetId, "--exact", "--source", "winget", "--silent", "--disable-interactivity",
                     "--accept-source-agreements", "--accept-package-agreements"},
                    std::string("winget upgrade ") + kWingetId};
        case CliInstall::Homebrew: {
            std::string p = normalized(exePath);
            // Deux paquets : « claude-code » (canal stable) et « claude-code@latest ».
            std::string cask = p.find("claude-code@latest") != std::string::npos ? "claude-code@latest" : "claude-code";
            std::string brew = p.rfind("/usr/local/", 0) == 0 ? "/usr/local/bin/brew" : "/opt/homebrew/bin/brew";
            return {brew, {"upgrade", cask}, "brew upgrade " + cask};
        }
        case CliInstall::Npm:
        case CliInstall::Native: break;
    }
    return {exePath, {"update"}, "claude update"};
}

std::string findVersion(const std::string& t) {
    auto digit = [&](size_t i) { return i < t.size() && std::isdigit((unsigned char)t[i]); };
    for (size_t i = 0; i < t.size(); ++i) {
        if (!digit(i) || (i > 0 && (digit(i - 1) || t[i - 1] == '.'))) continue;
        size_t j = i;
        int parts = 0;
        while (digit(j)) {
            while (digit(j)) ++j;
            ++parts;
            if (parts == 3 || j >= t.size() || t[j] != '.') break;
            ++j;
        }
        if (parts == 3) return t.substr(i, j - i);
    }
    return {};
}

std::string parseWingetVersion(const std::string& output) {
    for (auto& line : util::splitLines(output)) {
        size_t colon = line.find(':');
        size_t skip = 1;
        if (colon == std::string::npos) colon = line.find("\xEF\xBC\x9A"), skip = 3;  // « ： » (chinois, japonais)
        if (colon == std::string::npos) continue;
        std::string v = util::trim(line.substr(colon + skip));
        if (!v.empty() && findVersion(v) == v) return v;
    }
    return {};
}

std::string lastMeaningfulLine(const std::string& output) {
    std::string text = output, best;
    util::replaceAll(text, "\r", "\n");
    for (auto& raw : util::splitLines(text)) {
        std::string l = util::trim(raw);
        int letters = 0;
        for (unsigned char c : l) letters += std::isalpha(c) ? 1 : 0;
        if (letters >= 6) best = l;
    }
    return best;
}

CliUpdateRules parseCliUpdateRules(const std::string& settingsJson) {
    CliUpdateRules r;
    json j = json::parse(settingsJson, nullptr, false);
    json env = json::object();
    if (j.is_object()) {
        if (j.contains("autoUpdatesChannel") && j["autoUpdatesChannel"] == "stable") r.channel = "stable";
        if (j.contains("env") && j["env"].is_object()) env = j["env"];
    }
    auto get = [&](const std::string& name) -> std::string {
        if (env.contains(name)) return env[name].is_string() ? env[name].get<std::string>() : env[name].dump();
        const char* v = std::getenv(name.c_str());
        return v ? v : "";
    };
    r.noAuto = truthy(get("DISABLE_AUTOUPDATER"));
    r.noUpdates = truthy(get("DISABLE_UPDATES"));
    bool otherProvider = truthy(get("CLAUDE_CODE_USE_BEDROCK")) || truthy(get("CLAUDE_CODE_USE_VERTEX")) ||
                         truthy(get("CLAUDE_CODE_USE_FOUNDRY"));
    for (auto& f : modelFamilies()) {
        std::string name = f.name;  // ANTHROPIC_DEFAULT_OPUS_MODEL…
        for (char& c : name) c = (char)std::toupper((unsigned char)c);
        if (otherProvider || !get("ANTHROPIC_DEFAULT_" + name + "_MODEL").empty()) r.pinnedFamilies.push_back(f.alias);
    }
    return r;
}

CliUpdateRules readCliUpdateRules() {
    fs::path dir = util::homeDir() / ".claude";
    if (const char* d = std::getenv("CLAUDE_CONFIG_DIR"); d && *d) dir = util::pathFromUtf8(d);
    std::string txt;
    util::readFile(dir / "settings.json", txt);
    return parseCliUpdateRules(txt);
}

bool CliVersions::updateAvailable() const {
    return !installed.empty() && !offered.empty() && compareVersions(offered, installed) > 0;
}

bool CliVersions::waiting() const {
    return !installed.empty() && !latest.empty() && compareVersions(latest, installed) > 0 && !updateAvailable();
}

// ---------------------------------------------------------------------------

bool CliUpdater::Task::start(const std::string& exe, const std::vector<std::string>& args) {
    out.clear();
    started = std::chrono::steady_clock::now();
    process = std::make_unique<Process>();
    if (process->start(exe, args, util::pathToUtf8(util::homeDir()))) return true;
    out = process->error();
    process.reset();
    return false;
}

bool CliUpdater::Task::poll(int timeoutSec) {
    if (!process) return true;
    auto take = [&] {
        for (auto& l : process->poll()) out += l.text + "\n";
    };
    take();
    if (process->running()) {
        if (std::chrono::steady_clock::now() - started < std::chrono::seconds(timeoutSec)) return false;
        out += "Délai dépassé.\n";
    }
    process->shutdown(0);
    take();
    process.reset();
    return true;
}

CliUpdater::~CliUpdater() {
    if (fetch_) fetch_->cancel = true;
}

void CliUpdater::detach() {
    if (install_.process) (void)install_.process.release();  // volontairement jamais détruit : voir CliUpdate.h
}

void CliUpdater::begin(const std::string& exe) {
    exe_ = exe;
    // Homebrew, npm : `claude` est souvent un lien vers le vrai fichier. Sous WinGet, c'est aussi possible (Links\).
    std::error_code ec;
    fs::path real = fs::canonical(util::pathFromUtf8(exe), ec);
    if (!ec) exe_ = util::pathToUtf8(real);
    kind_ = detectCliInstall(exe_);
    if (kind_ == CliInstall::Native) exe_ = exe;  // l'installateur officiel remplace la cible du lien : garder le lien
    rules_ = readCliUpdateRules();
}

bool CliUpdater::check(const std::string& exe, bool online) {
    if (step_ != Step::Idle || exe.empty()) return false;
    begin(exe);
    error_.clear();
    afterInstall_ = false;
    if (!version_.start(exe_, {"--version"})) {
        error_ = version_.out;
        return false;
    }
    step_ = Step::Checking;
    if (online && !rules_.noUpdates) {
        fetch_ = std::make_shared<Fetch>();
        std::thread([f = fetch_, url = kReleaseUrl + rules_.channel] {
            prov::UpstreamRequest req;
            req.method = "GET";
            req.url = url;
            req.idleTimeoutMs = 15000;
            req.cancel = &f->cancel;
            prov::UpstreamResult res = prov::upstreamFetch(req);
            std::lock_guard lock(f->m);
            std::string body = util::trim(res.body);
            // Le corps doit être un numéro de version et rien d'autre (portail captif, page d'erreur…).
            if (res.status == 200 && findVersion(body) == body) f->version = body;
            f->done = true;
        }).detach();
        if (kind_ == CliInstall::Winget)
            winget_.start(wingetExe(), {"show", "--id", kWingetId, "--exact", "--source", "winget",
                                        "--accept-source-agreements", "--disable-interactivity"});
    }
    return true;
}

bool CliUpdater::install(const std::string& exe) {
    if (step_ != Step::Idle || exe.empty()) return false;
    begin(exe);
    error_.clear();
    previous_ = versions_.installed;
    CliCommand c = command();
    if (!install_.start(c.exe, c.args)) {
        error_ = install_.out;
        return false;
    }
    step_ = Step::Updating;
    return true;
}

// `initialize` : liste des modèles, sans aucun appel au modèle (rien n'est facturé ni compté).
void CliUpdater::startProbe() {
    if (!probe_.start(exe_, {"-p", "--input-format", "stream-json", "--output-format", "stream-json", "--verbose",
                             "--no-session-persistence", "--strict-mcp-config"}))
        return;
    probe_.process->write("{\"type\":\"control_request\",\"request_id\":\"modeles\",\"request\":{\"subtype\":\"initialize\"}}\n");
    probe_.process->closeStdin();
}

void CliUpdater::finishProbe() {
    for (auto& line : util::splitLines(probe_.out)) {
        json j = json::parse(line, nullptr, false);
        if (!j.is_object() || j.value("type", "") != "control_response" || !j["response"].is_object()) continue;
        json r = j["response"].value("response", json::object());
        CliCatalog c;
        c.models = parseCliModels(r);
        if (c.models.empty()) return;  // réponse inattendue : on garde ce qu'on savait
        c.version = versions_.installed;
        c.pinned = rules_.pinnedFamilies;
        std::string plan;
        if (r.contains("account") && r["account"].is_object()) plan = r["account"].value("subscriptionType", "");
        if (util::containsInsensitive(plan, "enterprise"))
            for (auto& f : modelFamilies()) c.pinned.push_back(f.alias);
        setCliCatalog(std::move(c));
        catalogChanged = true;
        return;
    }
}

CliUpdater::Event CliUpdater::update() {
    if (step_ == Step::Idle) return Event::None;
    if (install_.active()) {
        if (!install_.poll(kInstallTimeoutS)) return Event::None;
        afterInstall_ = true;
        if (!version_.start(exe_, {"--version"})) {
            error_ = version_.out;
            step_ = Step::Idle;
            return Event::UpdateFailed;
        }
        return Event::None;
    }
    if (version_.active()) {
        if (!version_.poll(kCommandTimeoutS)) return Event::None;
        std::string v = findVersion(version_.out);
        if (!v.empty()) versions_.installed = v;
        startProbe();
        return Event::None;
    }
    if (probe_.active()) {
        if (!probe_.poll(kCommandTimeoutS)) return Event::None;
        finishProbe();
    }
    if (winget_.active() && !winget_.poll(kCommandTimeoutS)) return Event::None;
    if (fetch_) {
        std::lock_guard lock(fetch_->m);
        if (!fetch_->done) return Event::None;
        if (!fetch_->version.empty()) versions_.latest = fetch_->version;
        else error_ = "Impossible de lire la dernière version publiée (connexion ?).";
        if (kind_ == CliInstall::Winget) versions_.offered = parseWingetVersion(winget_.out);
        else if (!fetch_->version.empty()) versions_.offered = fetch_->version;
    }
    fetch_.reset();
    step_ = Step::Idle;
    if (!afterInstall_) return Event::Checked;
    afterInstall_ = false;
    if (compareVersions(versions_.installed, previous_) > 0) return Event::Updated;
    error_ = lastMeaningfulLine(install_.out);
    if (error_.empty()) error_ = "La commande s'est terminée sans changer la version.";
    return Event::UpdateFailed;
}

}  // namespace claude
