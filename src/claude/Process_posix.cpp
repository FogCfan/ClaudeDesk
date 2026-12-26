// Implémentation POSIX (macOS, Linux) de claude::Process : fork + execvp, trois tubes,
// l'enfant devient chef de son propre groupe pour pouvoir arrêter tout l'arbre (bash, MCP…).
#include "claude/Process.h"

#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstring>

#include <fcntl.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include "claude/ChildEnv.h"

extern char** environ;

namespace claude {

namespace {

// Environnement de l'enfant : celui de ClaudeDesk + childEnvironment() (facturation…), préparé AVANT fork.
// `store` vide = aucune modification (l'enfant hérite tel quel).
struct ChildEnvp {
    std::vector<std::string> store;
    std::vector<char*> ptrs;
    bool active() const { return !ptrs.empty(); }
};
void prepareChildEnv(ChildEnvp& out, const std::vector<EnvOverride>& extra = {}) {
    std::vector<EnvOverride> ov = childEnvironment();
    ov.insert(ov.end(), extra.begin(), extra.end());
    if (ov.empty()) return;
    std::vector<std::string> env;
    for (char** e = environ; e && *e; ++e) env.emplace_back(*e);
    out.store = applyEnvOverrides(env, ov, false);
    for (auto& s : out.store) out.ptrs.push_back(s.data());
    out.ptrs.push_back(nullptr);
}

void closeFd(int& fd) {
    if (fd >= 0) {
        ::close(fd);
        fd = -1;
    }
}

void setCloexec(int fd) { ::fcntl(fd, F_SETFD, ::fcntl(fd, F_GETFD) | FD_CLOEXEC); }

bool makePipe(int fds[2]) {
    if (::pipe(fds) != 0) return false;
    setCloexec(fds[0]);
    setCloexec(fds[1]);
    return true;
}

// Écrire dans un tube dont le lecteur est mort ne doit pas tuer l'application.
void ignoreSigpipeOnce() {
    static bool done = [] {
        std::signal(SIGPIPE, SIG_IGN);
        return true;
    }();
    (void)done;
}

}  // namespace

Process::~Process() { shutdown(500); }

bool Process::start(const std::string& exe, const std::vector<std::string>& args, const std::string& cwd) {
    if (pid_ > 0) shutdown(500);
    ignoreSigpipeOnce();
    error_.clear();
    exitCode_ = -1;
    reaped_ = false;
    if (refused(exe, args)) return false;

    int in[2] = {-1, -1}, out[2] = {-1, -1}, err[2] = {-1, -1}, status[2] = {-1, -1};
    if (!makePipe(in) || !makePipe(out) || !makePipe(err) || !makePipe(status)) {
        error_ = std::string("pipe a échoué : ") + std::strerror(errno);
        for (int* p : {in, out, err, status}) closeFd(p[0]), closeFd(p[1]);
        return false;
    }

    // Tout ce dont l'enfant a besoin est préparé avant fork (seuls des appels sûrs ensuite).
    std::vector<std::string> argvStore;
    argvStore.reserve(args.size() + 1);
    argvStore.push_back(exe);
    argvStore.insert(argvStore.end(), args.begin(), args.end());
    std::vector<char*> argv;
    for (auto& a : argvStore) argv.push_back(a.data());
    argv.push_back(nullptr);
    const char* dir = cwd.empty() ? nullptr : cwd.c_str();
    ChildEnvp envp;
    prepareChildEnv(envp, extraEnv);

    pid_t pid = ::fork();
    if (pid < 0) {
        error_ = std::string("fork a échoué : ") + std::strerror(errno);
        for (int* p : {in, out, err, status}) closeFd(p[0]), closeFd(p[1]);
        return false;
    }
    if (pid == 0) {
        // Enfant. En cas d'échec, errno est renvoyé au parent par le tube `status`.
        ::setpgid(0, 0);
        ::signal(SIGPIPE, SIG_DFL);
        int stage = 0;
        if (::dup2(in[0], 0) < 0 || ::dup2(out[1], 1) < 0 || ::dup2(err[1], 2) < 0) stage = 1;
        else if (dir && ::chdir(dir) != 0) stage = 2;
        else {
            if (envp.active()) environ = envp.ptrs.data();  // simple affectation : sûr après fork ; lu par execvp
            ::execvp(argv[0], argv.data());
            stage = 3;
        }
        int payload[2] = {stage, errno};
        ssize_t w = ::write(status[1], payload, sizeof payload);
        (void)w;
        ::_exit(127);
    }

    ::setpgid(pid, pid);  // évite la course avec le setpgid de l'enfant
    closeFd(in[0]);
    closeFd(out[1]);
    closeFd(err[1]);
    closeFd(status[1]);

    int payload[2] = {0, 0};
    ssize_t n;
    do n = ::read(status[0], payload, sizeof payload);
    while (n < 0 && errno == EINTR);
    closeFd(status[0]);
    if (n == (ssize_t)sizeof payload) {  // exec n'a pas eu lieu
        int st = 0;
        ::waitpid(pid, &st, 0);
        if (payload[0] == 2) error_ = "Dossier de travail invalide : " + cwd + " (" + std::strerror(payload[1]) + ")";
        else error_ = "Impossible de lancer « " + exe + " » (" + std::strerror(payload[1]) + ")";
        closeFd(in[1]);
        closeFd(out[0]);
        closeFd(err[0]);
        return false;
    }

    pid_ = pid;
    stdinFd_ = in[1];
    stdoutFd_ = out[0];
    stderrFd_ = err[0];
    outThread_ = std::thread(&Process::readerLoop, this, (std::intptr_t)stdoutFd_, false);
    errThread_ = std::thread(&Process::readerLoop, this, (std::intptr_t)stderrFd_, true);
    return true;
}

void Process::readerLoop(std::intptr_t handle, bool isStderr) {
    int fd = (int)handle;
    std::string pending;
    char buf[8192];
    for (;;) {
        ssize_t n = ::read(fd, buf, sizeof buf);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        pending.append(buf, (size_t)n);
        size_t pos;
        while ((pos = pending.find('\n')) != std::string::npos) {
            std::string line = pending.substr(0, pos);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            pending.erase(0, pos + 1);
            std::lock_guard lock(mutex_);
            lines_.push_back({isStderr, std::move(line)});
        }
    }
    if (!pending.empty()) {
        std::lock_guard lock(mutex_);
        lines_.push_back({isStderr, std::move(pending)});
    }
}

bool Process::write(const std::string& data) {
    if (stdinFd_ < 0) return false;
    size_t off = 0;
    while (off < data.size()) {
        ssize_t w = ::write(stdinFd_, data.data() + off, data.size() - off);
        if (w < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        off += (size_t)w;
    }
    return true;
}

void Process::closeStdin() { closeFd(stdinFd_); }

bool Process::running() const {
    if (pid_ <= 0 || reaped_) return false;
    int st = 0;
    pid_t r = ::waitpid(pid_, &st, WNOHANG);
    if (r == 0) return true;
    reaped_ = true;
    if (r == pid_) exitCode_ = WIFEXITED(st) ? WEXITSTATUS(st) : WIFSIGNALED(st) ? 128 + WTERMSIG(st) : -1;
    return false;
}

void Process::kill() {
    if (running()) ::killpg(pid_, SIGKILL);
}

void Process::shutdown(int ms) {
    if (pid_ <= 0) return;
    closeStdin();
    auto waitFor = [&](int timeoutMs) {
        auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
        while (running()) {
            if (std::chrono::steady_clock::now() >= end) return false;
            ::usleep(10 * 1000);
        }
        return true;
    };
    if (!waitFor(ms)) {
        // Le CLI lance des sous-processus (bash, MCP…) : on termine tout le groupe.
        ::killpg(pid_, SIGTERM);
        if (!waitFor(1500)) {
            ::killpg(pid_, SIGKILL);
            waitFor(2000);
        }
    } else {
        ::killpg(pid_, SIGTERM);  // sous-processus orphelins éventuels (le groupe peut être vide)
    }
    running();  // met à jour exitCode_
    cleanupHandles();
}

void Process::cleanupHandles() {
    // Les lectures se terminent quand le processus (et ses enfants) ferment leurs sorties.
    if (outThread_.joinable()) outThread_.join();
    if (errThread_.joinable()) errThread_.join();
    closeFd(stdinFd_);
    closeFd(stdoutFd_);
    closeFd(stderrFd_);
    pid_ = -1;
}

std::vector<ProcessLine> Process::poll() {
    std::lock_guard lock(mutex_);
    std::vector<ProcessLine> out(std::make_move_iterator(lines_.begin()), std::make_move_iterator(lines_.end()));
    lines_.clear();
    return out;
}

// --- TerminalProcess -------------------------------------------------------------------------------------------

namespace {
std::string shellQuote(const std::string& s) {
    std::string r = "'";
    for (char c : s) r += c == '\'' ? std::string("'\''") : std::string(1, c);
    return r + "'";
}
std::string appleScriptString(const std::string& s) {
    std::string r = "\"";
    for (char c : s) {
        if (c == '"' || c == '\\') r += '\\';
        r += c;
    }
    return r + "\"";
}
}  // namespace

TerminalProcess::~TerminalProcess() = default;

bool TerminalProcess::start(const std::string& exe, const std::vector<std::string>& args, const std::string& /*title*/) {
    error_.clear();
    exitCode_ = -1;
    std::string cmd = shellQuote(exe);
    for (auto& a : args) cmd += " " + shellQuote(a);
    std::vector<std::string> argv;
#ifdef __APPLE__
    argv = {"osascript", "-e", "tell application \"Terminal\" to do script " + appleScriptString(cmd),
            "-e", "tell application \"Terminal\" to activate"};
#else
    argv = {"x-terminal-emulator", "-e", "sh", "-c", cmd + " || { echo; echo 'Échec : lisez le message ci-dessus.'; read r; }"};
#endif
    // macOS : Terminal.app ne transmet pas cet environnement à la commande ; Linux : le terminal en hérite.
    ChildEnvp envp;
    prepareChildEnv(envp);
    std::vector<char*> cargv;
    for (auto& a : argv) cargv.push_back(a.data());
    cargv.push_back(nullptr);
    pid_t pid = ::fork();
    if (pid < 0) {
        error_ = std::string("fork a échoué : ") + std::strerror(errno);
        return false;
    }
    if (pid == 0) {
        ::setsid();
        if (envp.active()) environ = envp.ptrs.data();
        ::execvp(cargv[0], cargv.data());
        ::_exit(127);
    }
    // osascript rend la main tout de suite : la commande elle-même n'est pas suivie. On récupère juste le lanceur.
    int status = 0;
    for (int i = 0; i < 50 && ::waitpid(pid, &status, WNOHANG) == 0; ++i) ::usleep(20000);
    if (WIFEXITED(status) && WEXITSTATUS(status) == 127) {
        error_ = "Impossible d'ouvrir une fenêtre de terminal (" + argv[0] + " introuvable)";
        return false;
    }
    pid_ = -1;
    return true;
}

bool TerminalProcess::running() const { return false; }

bool TerminalProcess::tracked() const { return false; }

bool launchDetached(const std::string& exe, const std::vector<std::string>& args, const std::string& cwd,
                    std::string* error, bool /*horsDuJob*/) {
    std::vector<std::string> argvStore;
    argvStore.push_back(exe);
    for (auto& a : args) argvStore.push_back(a);
    std::vector<char*> argv;
    for (auto& a : argvStore) argv.push_back(a.data());
    argv.push_back(nullptr);
    // Double fork : le petit-enfant est rattaché à init (pas de zombie), dans sa propre session, sans nos descripteurs.
    // Tube fermé par un exec réussi ; en cas d'échec, l'enfant y écrit un octet.
    int report[2];
    if (!makePipe(report)) {
        if (error) *error = std::string("tube impossible : ") + std::strerror(errno);
        return false;
    }
    setCloexec(report[0]);
    setCloexec(report[1]);
    pid_t pid = ::fork();
    if (pid < 0) {
        if (error) *error = std::string("fork a échoué : ") + std::strerror(errno);
        closeFd(report[0]);
        closeFd(report[1]);
        return false;
    }
    if (pid == 0) {
        ::setsid();
        pid_t grand = ::fork();
        if (grand != 0) ::_exit(grand < 0 ? 127 : 0);
        int devnull = ::open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            ::dup2(devnull, 0);
            ::dup2(devnull, 1);
            ::dup2(devnull, 2);
        }
        long maxFd = ::sysconf(_SC_OPEN_MAX);
        if (maxFd <= 0 || maxFd > 65536) maxFd = 65536;  // macOS peut annoncer une limite énorme
        for (long fd = 3; fd < maxFd; ++fd)
            if (fd != report[1]) ::close((int)fd);
        ::signal(SIGPIPE, SIG_DFL);  // ignoré par l'application, ce serait hérité
        if (cwd.empty() || ::chdir(cwd.c_str()) == 0) ::execvp(argv[0], argv.data());
        const char failed = 1;
        (void)!::write(report[1], &failed, 1);
        ::_exit(127);
    }
    closeFd(report[1]);
    int status = 0;
    ::waitpid(pid, &status, 0);
    char failed = 0;
    ssize_t n;
    do n = ::read(report[0], &failed, 1);
    while (n < 0 && errno == EINTR);
    closeFd(report[0]);
    if (n > 0 || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        if (error) *error = "lancement impossible : " + exe;
        return false;
    }
    return true;
}

}  // namespace claude
