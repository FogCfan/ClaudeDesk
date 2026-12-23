#include "claude/Verifier.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <regex>
#include <set>

#include "claude/Process.h"
#include "util/Paths.h"

namespace claude {

namespace fs = std::filesystem;

// --- SHA-256 (FIPS 180-4) -----------------------------------------------------------------------------------------
namespace {
constexpr uint32_t kSha[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01,
    0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc,
    0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
    0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08,
    0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
    0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};

inline uint32_t rotr(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

void shaBlock(uint32_t h[8], const unsigned char* p) {
    uint32_t w[64];
    for (int i = 0; i < 16; ++i)
        w[i] = (uint32_t)p[4 * i] << 24 | (uint32_t)p[4 * i + 1] << 16 | (uint32_t)p[4 * i + 2] << 8 | (uint32_t)p[4 * i + 3];
    for (int i = 16; i < 64; ++i) {
        uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
    for (int i = 0; i < 64; ++i) {
        uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
        uint32_t ch = (e & f) ^ (~e & g);
        uint32_t t1 = hh + S1 + ch + kSha[i] + w[i];
        uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
        uint32_t mj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = S0 + mj;
        hh = g;
        g = f;
        f = e;
        e = d + t1;
        d = c;
        c = b;
        b = a;
        a = t1 + t2;
    }
    h[0] += a, h[1] += b, h[2] += c, h[3] += d, h[4] += e, h[5] += f, h[6] += g, h[7] += hh;
}

std::string normPath(std::string p) {
    std::replace(p.begin(), p.end(), '\\', '/');
    while (p.rfind("./", 0) == 0) p.erase(0, 2);
    return p;
}

bool contains(const std::string& s, const char* what) { return s.find(what) != std::string::npos; }

std::string trimLine(std::string s) {
    while (!s.empty() && (s.back() == '\r' || s.back() == ' ' || s.back() == '\t')) s.pop_back();
    size_t i = 0;
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) ++i;
    return s.substr(i);
}

std::vector<std::string> splitLines(const std::string& s) {
    std::vector<std::string> out;
    size_t pos = 0;
    while (pos <= s.size()) {
        size_t e = s.find('\n', pos);
        if (e == std::string::npos) e = s.size();
        out.push_back(trimLine(s.substr(pos, e - pos)));
        pos = e + 1;
    }
    return out;
}
}  // namespace

std::string sha256Hex(const std::string& data) {
    uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    const auto* p = (const unsigned char*)data.data();
    size_t n = data.size(), i = 0;
    for (; i + 64 <= n; i += 64) shaBlock(h, p + i);
    unsigned char tail[128] = {};
    size_t rest = n - i;
    std::memcpy(tail, p + i, rest);
    tail[rest] = 0x80;
    size_t len = rest + 1 + 8 <= 64 ? 64 : 128;
    uint64_t bits = (uint64_t)n * 8;
    for (int k = 0; k < 8; ++k) tail[len - 1 - k] = (unsigned char)(bits >> (8 * k));
    shaBlock(h, tail);
    if (len == 128) shaBlock(h, tail + 64);
    static const char* hex = "0123456789abcdef";
    std::string out;
    for (uint32_t v : h)
        for (int k = 28; k >= 0; k -= 4) out += hex[(v >> k) & 0xf];
    return out;
}

// --- Chemins figés ------------------------------------------------------------------------------------------------
std::map<std::string, std::string> hashFrozen(const std::string& projectDir, const std::vector<std::string>& frozenPaths) {
    std::map<std::string, std::string> out;
    const fs::path root = util::pathFromUtf8(projectDir);
    std::error_code ec;
    auto add = [&](const fs::path& file) {
        std::string data;
        if (!util::readFile(file, data)) return;
        std::string rel = normPath(util::pathToUtf8(file.lexically_relative(root)));
        out[rel] = sha256Hex(data);
    };
    for (const std::string& f : frozenPaths) {
        std::string rel = normPath(f);
        while (!rel.empty() && rel.back() == '/') rel.pop_back();
        if (rel.empty()) continue;
        fs::path p = root / util::pathFromUtf8(rel);
        if (fs::is_regular_file(p, ec)) {
            add(p);
        } else if (fs::is_directory(p, ec)) {
            for (auto it = fs::recursive_directory_iterator(p, fs::directory_options::skip_permission_denied, ec);
                 !ec && it != fs::recursive_directory_iterator(); it.increment(ec))
                if (it->is_regular_file(ec)) add(it->path());
        }
    }
    return out;
}

std::vector<std::string> frozenDiff(const std::map<std::string, std::string>& before,
                                    const std::map<std::string, std::string>& after) {
    std::vector<std::string> out;
    for (auto& [k, v] : before) {
        auto it = after.find(k);
        if (it == after.end()) out.push_back("D " + k);
        else if (it->second != v) out.push_back("M " + k);
    }
    for (auto& [k, v] : after)
        if (!before.count(k)) out.push_back("A " + k);
    return out;
}

bool isUnderFrozen(const std::string& pathIn, const std::vector<std::string>& frozenPaths) {
    std::string path = normPath(pathIn);
    for (const std::string& f0 : frozenPaths) {
        std::string f = normPath(f0);
        if (f.empty()) continue;
        if (f.back() == '/') {
            std::string dir = f.substr(0, f.size() - 1);
            if (path == dir || path.rfind(f, 0) == 0) return true;
        } else if (path == f || path.rfind(f + "/", 0) == 0) {
            return true;
        }
    }
    return false;
}

// --- Analyse des sorties ------------------------------------------------------------------------------------------
CtestSummary parseCtest(const std::string& output) {
    CtestSummary s;
    static const std::regex total(R"((\d+)% tests passed, (\d+) tests? failed out of (\d+))");
    std::smatch m;
    if (std::regex_search(output, m, total)) {
        s.parsed = true;
        s.total = std::stoi(m[3]);
        s.passed = s.total - std::stoi(m[2]);
    } else if (contains(output, "No tests were found")) {
        s.parsed = true;
    }
    size_t at = output.find("The following tests FAILED:");
    if (at != std::string::npos) {
        static const std::regex line(R"(^\s*\d+\s*-\s*(.+?)\s+\(([^)]*)\)\s*$)");
        for (const std::string& l : splitLines(output.substr(at)))
            if (std::regex_match(l, m, line)) s.failed.push_back(m[1]);
    }
    return s;
}

std::vector<std::string> compilerErrors(const std::string& output, size_t maxLines) {
    std::vector<std::string> out;
    std::set<std::string> seen;
    for (const std::string& l : splitLines(output)) {
        bool err = contains(l, ": error:") || contains(l, ": fatal error:") || contains(l, "undefined reference to") ||
                   contains(l, "multiple definition of") || contains(l, ": error C") || contains(l, ": error LNK") ||
                   contains(l, "CMake Error");
        if (!err || seen.count(l)) continue;
        seen.insert(l);
        out.push_back(l.size() > 300 ? l.substr(0, 300) + "…" : l);
        if (out.size() >= maxLines) break;
    }
    return out;
}

std::vector<std::string> testFailureLines(const std::string& output, size_t maxLines) {
    std::vector<std::string> out;
    for (const std::string& l : splitLines(output)) {
        bool keep = contains(l, "Failure") || contains(l, "Expected") || contains(l, "Which is") || contains(l, "Value of") ||
                    contains(l, "Actual") || contains(l, "ERROR:") || contains(l, "CHECK") || contains(l, "REQUIRE") ||
                    contains(l, "[  FAILED  ]") || contains(l, "assert") || contains(l, "Assertion");
        if (!keep || l.empty()) continue;
        out.push_back(l.size() > 240 ? l.substr(0, 240) + "…" : l);
        if (out.size() >= maxLines) break;
    }
    return out;
}

// --- Commandes ----------------------------------------------------------------------------------------------------
struct ProcessRunner::Impl {
    struct Job {
        std::unique_ptr<Process> proc;
        std::string output;
        std::chrono::steady_clock::time_point t0;
        int timeout = 0;
        std::string error;
        bool cancelled = false;
    };
    std::map<int, Job> jobs;
    int next = 1;
};

ProcessRunner::ProcessRunner() : impl_(std::make_unique<Impl>()) {}
ProcessRunner::~ProcessRunner() = default;

int ProcessRunner::start(const std::string& exe, const std::vector<std::string>& args, const std::string& cwd,
                         int timeoutSeconds) {
    return startWithEnv(exe, args, cwd, timeoutSeconds, {});
}

int ProcessRunner::startWithEnv(const std::string& exe, const std::vector<std::string>& args, const std::string& cwd,
                                int timeoutSeconds, const std::vector<EnvOverride>& extra) {
    int id = impl_->next++;
    Impl::Job j;
    j.proc = std::make_unique<Process>();
    j.proc->extraEnv = env;
    j.proc->extraEnv.insert(j.proc->extraEnv.end(), extra.begin(), extra.end());
    j.t0 = std::chrono::steady_clock::now();
    j.timeout = timeoutSeconds;
    if (!j.proc->start(exe, args, cwd)) {
        j.error = j.proc->error().empty() ? "lancement impossible : " + exe : j.proc->error();
        j.proc.reset();
    } else {
        j.proc->closeStdin();
    }
    impl_->jobs[id] = std::move(j);
    return id;
}

bool ProcessRunner::poll(int id, CommandResult& out) {
    auto it = impl_->jobs.find(id);
    if (it == impl_->jobs.end()) return false;
    Impl::Job& j = it->second;
    auto drain = [&] {
        if (!j.proc) return;
        for (auto& l : j.proc->poll()) {
            if (j.output.size() < (4u << 20)) {
                j.output += l.text;
                j.output += '\n';
            }
        }
    };
    double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - j.t0).count();
    if (j.proc) {
        drain();
        if (j.proc->running()) {
            if (!j.cancelled && (j.timeout <= 0 || elapsed < j.timeout)) return false;
            j.error = j.cancelled ? "Annulé" : "délai dépassé (" + std::to_string(j.timeout) + " s)";
            j.proc->shutdown(200);
        }
        drain();
        j.proc->shutdown(0);  // relève le code de sortie et ferme les tubes
        drain();
    }
    out.exitCode = j.proc ? j.proc->exitCode() : -1;
    out.output = std::move(j.output);
    out.error = std::move(j.error);
    out.seconds = elapsed;
    impl_->jobs.erase(it);
    return true;
}

void ProcessRunner::cancel(int id) {
    if (auto it = impl_->jobs.find(id); it != impl_->jobs.end()) it->second.cancelled = true;
}

// --- Vérification -------------------------------------------------------------------------------------------------
const char* checkStatusId(CheckStatus s) {
    switch (s) {
        case CheckStatus::Passed: return "passed";
        case CheckStatus::Failed: return "failed";
        case CheckStatus::Skipped: return "skipped";
        default: return "pending";
    }
}

bool VerifyResult::success() const {
    return std::none_of(checks.begin(), checks.end(), [](const CheckOutcome& c) { return c.status == CheckStatus::Failed; });
}

std::vector<std::string> VerifyResult::failingChecks() const {
    std::vector<std::string> out;
    for (auto& c : checks)
        if (c.status == CheckStatus::Failed) out.push_back(c.detail.empty() ? c.name : c.name + ": " + c.detail);
    return out;
}

Verifier::Verifier(CommandRunner& runner, VerifyRequest req) : runner_(runner), req_(std::move(req)) {
    std::string root = req_.buildRoot.empty() ? req_.projectDir + "/.claudedesk/build" : req_.buildRoot;
    buildMain_ = root + "/main";
    buildHidden_ = root + "/hidden";
    buildSan_ = root + "/sanitizers";
    probeDir_ = root + "/probe";
}

CheckOutcome& Verifier::check(const std::string& name) {
    for (auto& c : result_.checks)
        if (c.name == name) return c;
    result_.checks.push_back({name});
    return result_.checks.back();
}

std::string Verifier::shortPaths(const std::string& text) const {
    std::string out = text;
    for (std::string prefix : {req_.projectDir + "/", req_.projectDir + "\\"}) {
        std::string alt = prefix;
        std::replace(alt.begin(), alt.end(), '\\', '/');
        for (const std::string& p : {prefix, alt}) {
            if (p.size() < 2) continue;
            for (size_t pos; (pos = out.find(p)) != std::string::npos;) out.erase(pos, p.size());
        }
    }
    return out;
}

void Verifier::addSummary(const std::string& title, const std::vector<std::string>& lines) {
    std::string& s = result_.summary;
    s += title + "\n";
    for (auto& l : lines) s += "  " + shortPaths(l) + "\n";
}

void Verifier::advance(Step next) { step_ = next; }

void Verifier::startCommand(const std::vector<std::string>& cmd, const std::string& cwd) {
    std::vector<std::string> args(cmd.begin() + 1, cmd.end());
    running_ = runner_.start(cmd.front(), args, cwd, req_.stepTimeoutSeconds);
}

void Verifier::cancel() {
    if (running_) runner_.cancel(running_);
}

void Verifier::tick() {
    if (done_) return;
    if (running_) {
        CommandResult r;
        if (!runner_.poll(running_, r)) return;
        running_ = 0;
        onResult(r);
        return;
    }
    startStep();
}

void Verifier::startStep() {
    const std::string& proj = req_.projectDir;
    switch (step_) {
        case Step::Frozen: {
            auto after = hashFrozen(proj, req_.frozenPaths);
            result_.frozenChanged = frozenDiff(req_.frozenBefore, after);
            CheckOutcome& c = check("frozen_paths");
            if (!result_.frozenChanged.empty()) {
                c.status = CheckStatus::Failed;
                c.detail = "fichier figé modifié : " + result_.frozenChanged.front().substr(2);
                addSummary("REJET : des fichiers figés ont été modifiés (interdit) :", result_.frozenChanged);
                finish();
                return;
            }
            c.status = CheckStatus::Passed;
            advance(Step::Configure);
            return;
        }
        case Step::Configure: {
            std::vector<std::string> cmd = {req_.cmake, "-S", proj, "-B", buildMain_, "-G", req_.generator,
                                            "-DCMAKE_BUILD_TYPE=Debug"};
            if (req_.strictWarnings) {
                cmd.push_back("-DCMAKE_COMPILE_WARNING_AS_ERROR=ON");
                cmd.push_back("-DCMAKE_CXX_FLAGS=-Wall -Wextra");
                cmd.push_back("-DCMAKE_C_FLAGS=-Wall -Wextra");
            }
            startCommand(cmd, proj);
            return;
        }
        case Step::Build: startCommand({req_.cmake, "--build", buildMain_}, proj); return;
        case Step::Unit: {
            std::vector<std::string> cmd = {req_.ctest, "--test-dir", buildMain_, "--output-on-failure", "--timeout", "120"};
            if (!req_.unitFilter.empty()) cmd.insert(cmd.end(), {"-R", req_.unitFilter});
            startCommand(cmd, proj);
            return;
        }
        case Step::HiddenConfigure: {
            std::error_code ec;
            fs::path dir = util::pathFromUtf8(proj) / util::pathFromUtf8(req_.hiddenTestsDir);
            if (req_.hiddenTestsDir.empty() || !fs::is_regular_file(dir / "CMakeLists.txt", ec)) {
                check("hidden_tests") = {"hidden_tests", CheckStatus::Skipped, "aucun test caché"};
                advance(req_.sanitizers ? Step::SanProbe : Step::Finish);
                return;
            }
            startCommand({req_.cmake, "-S", util::pathToUtf8(dir), "-B", buildHidden_, "-G", req_.generator,
                          "-DCMAKE_BUILD_TYPE=Debug", "-DPROJECT_DIR=" + proj},
                         proj);
            return;
        }
        case Step::HiddenBuild: {
            std::vector<std::string> cmd = {req_.cmake, "--build", buildHidden_};
            if (req_.generator == "Ninja") cmd.insert(cmd.end(), {"--", "-k", "0"});  // un test qui ne compile pas n'empêche pas les autres
            startCommand(cmd, proj);
            return;
        }
        case Step::HiddenRun: {
            std::vector<std::string> cmd = {req_.ctest, "--test-dir", buildHidden_, "--timeout", "120"};
            if (!req_.hiddenFilter.empty()) cmd.insert(cmd.end(), {"-R", req_.hiddenFilter});
            startCommand(cmd, proj);
            return;
        }
        case Step::SanProbe: {
            std::error_code ec;
            fs::create_directories(util::pathFromUtf8(probeDir_), ec);
            util::writeFileAtomic(util::pathFromUtf8(probeDir_ + "/probe.cpp"), "int main() { int a[2] = {0, 1}; return a[0]; }\n");
            startCommand({req_.clang, "-fsanitize=address,undefined", "probe.cpp", "-o", "probe.exe"}, probeDir_);
            return;
        }
        case Step::SanProbeRun: startCommand({probeDir_ + "/probe.exe"}, probeDir_); return;
        case Step::SanConfigure:
            startCommand({req_.cmake, "-S", proj, "-B", buildSan_, "-G", req_.generator, "-DCMAKE_BUILD_TYPE=Debug",
                          "-DCMAKE_CXX_COMPILER=" + req_.clang,
                          "-DCMAKE_CXX_FLAGS=-fsanitize=address,undefined -fno-omit-frame-pointer",
                          "-DCMAKE_EXE_LINKER_FLAGS=-fsanitize=address,undefined"},
                         proj);
            return;
        case Step::SanBuild: startCommand({req_.cmake, "--build", buildSan_}, proj); return;
        case Step::SanRun:
            startCommand({req_.ctest, "--test-dir", buildSan_, "--output-on-failure", "--timeout", "300"}, proj);
            return;
        case Step::Finish: finish(); return;
    }
}

void Verifier::onResult(const CommandResult& r) {
    const std::string buildName = req_.strictWarnings ? "build_werror" : "build";
    auto afterUnit = [&] {
        if (req_.runHidden) advance(Step::HiddenConfigure);
        else advance(Step::Finish);
    };
    auto sanSkip = [&](const std::string& why) {
        check("sanitizers") = {"sanitizers", CheckStatus::Skipped, why};
        advance(Step::Finish);
    };
    switch (step_) {
        case Step::Configure:
            if (!r.ok()) {
                check(buildName) = {buildName, CheckStatus::Failed, "configuration CMake en échec"};
                std::vector<std::string> lines = compilerErrors(r.output);
                if (!r.error.empty()) lines.insert(lines.begin(), r.error);
                addSummary("Configuration CMake en échec :", lines);
                finish();
                return;
            }
            advance(Step::Build);
            return;
        case Step::Build:
            if (!r.ok()) {
                std::vector<std::string> errs = compilerErrors(r.output);
                check(buildName) = {buildName, CheckStatus::Failed,
                                    std::to_string(errs.size()) + (errs.size() > 1 ? " erreurs" : " erreur")};
                if (!r.error.empty()) errs.insert(errs.begin(), r.error);
                addSummary("Compilation en échec" + std::string(req_.strictWarnings ? " (avertissements = erreurs)" : "") + " :", errs);
                finish();
                return;
            }
            check(buildName).status = CheckStatus::Passed;
            if (req_.unitTests) advance(Step::Unit);
            else afterUnit();
            return;
        case Step::Unit: {
            CtestSummary s = parseCtest(r.output);
            result_.unitPassed = s.passed;
            result_.unitTotal = s.total;
            CheckOutcome& c = check("unit_tests");
            if (!s.parsed || s.total == 0) {
                c.status = CheckStatus::Failed;
                c.detail = s.parsed ? "aucun test trouvé" : (r.error.empty() ? "sortie de ctest illisible" : r.error);
                addSummary("Tests unitaires : " + c.detail, {});
                finish();
                return;
            }
            c.detail = std::to_string(s.passed) + "/" + std::to_string(s.total);
            if (s.passed < s.total) {
                c.status = CheckStatus::Failed;
                std::vector<std::string> lines;
                std::string names;
                for (auto& n : s.failed) names += (names.empty() ? "" : ", ") + n;
                if (!names.empty()) lines.push_back("en échec : " + names);
                for (auto& l : testFailureLines(r.output)) lines.push_back(l);
                addSummary("Tests unitaires : " + c.detail + " verts", lines);
                finish();
                return;
            }
            c.status = CheckStatus::Passed;
            afterUnit();
            return;
        }
        case Step::HiddenConfigure:
            if (!r.ok()) {
                check("hidden_tests") = {"hidden_tests", CheckStatus::Failed, "configuration des tests cachés en échec"};
                // Pas de détail : le contenu des tests cachés ne doit pas fuiter vers le worker.
                addSummary("Tests d'acceptation : configuration en échec (interface non conforme ?)", {});
                finish();
                return;
            }
            advance(Step::HiddenBuild);
            return;
        case Step::HiddenBuild: advance(Step::HiddenRun); return;  // les tests qui n'ont pas compilé échouent au lancement
        case Step::HiddenRun: {
            CtestSummary s = parseCtest(r.output);
            result_.hiddenPassed = s.passed;
            result_.hiddenTotal = s.total;
            CheckOutcome& c = check("hidden_tests");
            c.detail = std::to_string(s.passed) + "/" + std::to_string(s.total);
            if (!s.parsed || s.total == 0 || s.passed < s.total) {
                c.status = CheckStatus::Failed;
                std::string names;
                for (auto& n : s.failed) names += (names.empty() ? "" : ", ") + n;
                // Seulement les noms : les assertions des tests cachés restent cachées.
                addSummary("Tests d'acceptation : " + c.detail + " verts", names.empty() ? std::vector<std::string>{}
                                                                                          : std::vector<std::string>{"en échec : " + names});
                finish();
                return;
            }
            c.status = CheckStatus::Passed;
            advance(req_.sanitizers ? Step::SanProbe : Step::Finish);
            return;
        }
        case Step::SanProbe:
            if (!r.ok()) return sanSkip("ignoré : la chaîne ne prend pas en charge ASan/UBSan (" + req_.clang + ")");
            advance(Step::SanProbeRun);
            return;
        case Step::SanProbeRun:
            if (!r.ok()) return sanSkip("ignoré : programme instrumenté non exécutable (bibliothèques ASan absentes)");
            advance(Step::SanConfigure);
            return;
        case Step::SanConfigure:
            if (!r.ok()) return sanSkip("ignoré : configuration avec " + req_.clang + " impossible");
            advance(Step::SanBuild);
            return;
        case Step::SanBuild:
            if (!r.ok()) return sanSkip("ignoré : le projet ne compile pas avec " + req_.clang);
            advance(Step::SanRun);
            return;
        case Step::SanRun: {
            CtestSummary s = parseCtest(r.output);
            CheckOutcome& c = check("sanitizers");
            c.detail = std::to_string(s.passed) + "/" + std::to_string(s.total);
            if (!s.parsed || s.passed < s.total) {
                c.status = CheckStatus::Failed;
                addSummary("Sanitizers (ASan/UBSan) : erreurs détectées", testFailureLines(r.output));
            } else {
                c.status = CheckStatus::Passed;
            }
            advance(Step::Finish);
            return;
        }
        default: advance(Step::Finish); return;
    }
}

void Verifier::finish() {
    done_ = true;
    step_ = Step::Finish;
    std::string head = std::string("Vérification : ") + (result_.success() ? "OK" : "ÉCHEC") + "\n";
    for (auto& c : result_.checks)
        head += "- " + c.name + " : " + checkStatusId(c.status) + (c.detail.empty() ? "" : " (" + c.detail + ")") + "\n";
    std::string s = head + result_.summary;
    if (s.size() > maxSummaryChars) {
        size_t cut = maxSummaryChars;
        while (cut > 0 && ((unsigned char)s[cut] & 0xC0) == 0x80) --cut;  // pas au milieu d'un caractère UTF-8
        s = s.substr(0, cut) + "\n… (tronqué)";
    }
    result_.summary = s;
}

}  // namespace claude
