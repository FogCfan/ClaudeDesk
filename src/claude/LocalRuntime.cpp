#include "claude/LocalRuntime.h"

#include <cstdlib>
#include <filesystem>

#include "claude/Process.h"
#include "util/Paths.h"
#include "util/Strings.h"

namespace claude {

namespace fs = std::filesystem;

namespace {
std::string currentPath() {
#ifdef _WIN32
    const wchar_t* p = _wgetenv(L"PATH");
    return p ? util::narrow(p) : std::string();
#else
    const char* p = std::getenv("PATH");
    return p ? p : std::string();
#endif
}
}  // namespace

std::string findBuildToolsDir() {
#ifdef _WIN32
    const char* exe = ".exe";
    const char sep = ';';
#else
    const char* exe = "";
    const char sep = ':';
#endif
    std::vector<fs::path> dirs;
    for (auto& d : util::split(currentPath(), sep))
        if (!d.empty()) dirs.push_back(util::pathFromUtf8(d));
#ifdef _WIN32
    dirs.push_back("C:/msys64/ucrt64/bin");
#else
    dirs.push_back("/opt/homebrew/bin");
    dirs.push_back("/usr/local/bin");
    dirs.push_back("/usr/bin");
#endif
    std::error_code ec;
    for (auto& d : dirs)
        if (fs::exists(d / (std::string("cmake") + exe), ec) && fs::exists(d / (std::string("ninja") + exe), ec))
            return util::pathToUtf8(d);
    return {};
}

LocalRuntime::LocalRuntime(const LocalLlmSettings& llmIn, const VerificationSettings& verificationIn,
                           const std::string& claudeExe, const std::string& dataDir)
    : llm(llmIn), verification(verificationIn) {
    toolsDir = findBuildToolsDir();
    http = std::make_unique<ThreadHttpTransport>();
    runner = std::make_unique<ProcessRunner>();
    if (!toolsDir.empty()) {
#ifdef _WIN32
        const char sep = ';';
#else
        const char sep = ':';
#endif
        runner->env.push_back({"PATH", toolsDir + sep + currentPath()});
    }
    reviewer = std::make_unique<OneShotCaller>(claudeExe);
    scheduler = std::make_unique<LocalScheduler>(llm.maxConcurrency);
    server = std::make_unique<LocalServer>(*http, [](const std::string& script, std::string& error) {
        // Script de démarrage lancé détaché : il survit à ClaudeDesk, n'hérite d'aucun tube (sinon blocage, vu en A).
        std::string ext = util::toLower(util::pathToUtf8(util::pathFromUtf8(script).extension()));
#ifdef _WIN32
        if (ext == ".ps1")
            return launchDetached("powershell", {"-NoProfile", "-ExecutionPolicy", "Bypass", "-File", script}, {}, &error);
#endif
        if (ext == ".sh") return launchDetached("sh", {script}, {}, &error);
        return launchDetached(script, {}, {}, &error);
    });
    server->settings = llm;
    stats = std::make_unique<RoutingStats>(dataDir.empty() ? std::string()
                                                           : util::pathToUtf8(util::pathFromUtf8(dataDir) / "local-modes" / "attempts.jsonl"));
    stats->load();
    calibrated = stats->calibrateFromBench(llm.benchResults);
    for (auto& type : localTaskTypes())
        if (double s = stats->typicalSeconds("local", type); s > 0) scheduler->setPrior(type, s);
    LaneDeps d;
    d.http = http.get();
    d.runner = runner.get();
    d.reviewer = reviewer.get();
    d.scheduler = scheduler.get();
    d.server = server.get();
    d.stats = stats.get();
    lane = std::make_unique<LocalLane>(d, llm, verification);
    if (!toolsDir.empty()) {
        lane->verifyTemplate.cmake = util::pathToUtf8(util::pathFromUtf8(toolsDir) / "cmake");
        lane->verifyTemplate.ctest = util::pathToUtf8(util::pathFromUtf8(toolsDir) / "ctest");
        fs::path clang = util::pathFromUtf8(toolsDir) / "clang++";
        std::error_code ec;
#ifdef _WIN32
        if (fs::exists(fs::path(clang).replace_extension(".exe"), ec)) lane->verifyTemplate.clang = util::pathToUtf8(clang);
#else
        if (fs::exists(clang, ec)) lane->verifyTemplate.clang = util::pathToUtf8(clang);
#endif
    }
}

LocalRuntime::~LocalRuntime() {
    lane.reset();  // annule tentatives, vérifications et relectures en cours avant leurs dépendances
}

}  // namespace claude
