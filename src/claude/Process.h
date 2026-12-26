#pragma once
// Processus enfant avec stdin/stdout/stderr redirigés (Win32 : Process.cpp, POSIX : Process_posix.cpp).
// Deux threads lisent stdout et stderr ligne par ligne et empilent les lignes
// dans des files protégées : le thread UI les récupère avec poll().
#include <atomic>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "claude/ChildEnv.h"

namespace claude {

struct ProcessLine {
    bool isStderr = false;
    std::string text;
};

class Process {
public:
    Process() = default;
    ~Process();
    Process(const Process&) = delete;
    Process& operator=(const Process&) = delete;

    // Modifications d'environnement propres à CE processus, appliquées après childEnvironment() (ex. PATH de la chaîne
    // de compilation pour la vérification des modes locaux). À régler avant start().
    std::vector<EnvOverride> extraEnv;

    // Démonstrations : plus aucun lancement de `exe` (le CLI Claude) hormis « auth status », pour tout le programme.
    // `exe` vide : lève le blocage.
    static void blockCalls(const std::string& exe) { blockedExe() = exe; }

    // `exe` : chemin de l'exécutable, `args` : arguments (sans argv[0]).
    // `cwd` vide = répertoire courant. Retourne false (et remplit error()) si échec.
    bool start(const std::string& exe, const std::vector<std::string>& args, const std::string& cwd);

    bool write(const std::string& data);  // écrit sur stdin
    void closeStdin();                    // signale la fin de l'entrée (le CLI se termine proprement)
    void kill();                          // arrêt immédiat
    // Ferme stdin puis attend jusqu'à `ms` millisecondes avant de tuer.
    void shutdown(int ms = 1500);

    bool running() const;
    int exitCode() const { return exitCode_; }
    const std::string& error() const { return error_; }

    // Récupère les lignes reçues depuis le dernier appel.
    std::vector<ProcessLine> poll();

private:
    static std::string& blockedExe() {
        static std::string exe;
        return exe;
    }
    // Appelé en tête de start() par les deux versions (Windows et POSIX).
    bool refused(const std::string& exe, const std::vector<std::string>& args) {
        if (blockedExe().empty() || exe != blockedExe()) return false;
        if (args.size() >= 2 && args[0] == "auth" && args[1] == "status") return false;
        error_ = "Démonstration : aucun appel au modèle.";
        return true;
    }

private:
    void readerLoop(std::intptr_t handle, bool isStderr);
    void cleanupHandles();

#ifdef _WIN32
    void* process_ = nullptr;
    void* stdinWrite_ = nullptr;
    void* stdoutRead_ = nullptr;
    void* stderrRead_ = nullptr;
#else
    int pid_ = -1;  // chef de son propre groupe de processus (arrêt de tout l'arbre)
    mutable bool reaped_ = false;
    int stdinFd_ = -1;
    int stdoutFd_ = -1;
    int stderrFd_ = -1;
#endif
    std::thread outThread_, errThread_;
    std::mutex mutex_;
    std::deque<ProcessLine> lines_;
    mutable int exitCode_ = -1;
    std::string error_;
};

// Commande lancée dans une fenêtre de terminal VISIBLE, pour que l'utilisateur interagisse directement avec
// elle (connexion : `claude auth login` ouvre le navigateur et peut demander de coller un code).
// Windows : nouvelle console (cmd /c), qui reste ouverte en cas d'échec pour laisser lire le message.
// macOS : Terminal.app via osascript ; Linux : x-terminal-emulator. Hors Windows, la fin n'est pas suivie.
class TerminalProcess {
public:
    TerminalProcess() = default;
    ~TerminalProcess();
    TerminalProcess(const TerminalProcess&) = delete;
    TerminalProcess& operator=(const TerminalProcess&) = delete;

    bool start(const std::string& exe, const std::vector<std::string>& args, const std::string& title);
    bool running() const;       // false aussi quand la fin ne peut pas être suivie
    bool tracked() const;       // la fin de la commande est observable (running / exitCode fiables)
    int exitCode() const { return exitCode_; }
    const std::string& error() const { return error_; }

private:
#ifdef _WIN32
    void* process_ = nullptr;
#else
    int pid_ = -1;
#endif
    mutable int exitCode_ = -1;
    std::string error_;
};

// Lance un programme DÉTACHÉ : aucun handle hérité, pas de fenêtre, sorties ignorées, fin non suivie. Pour démarrer un
// serveur de longue durée (llama-server, via son script) : lancé par un Process, il garderait ouverts les tubes du
// lanceur et bloquerait ses threads de lecture tant qu'il tourne. `cwd` vide = répertoire courant.
// `horsDuJob` (Windows) : le sortir du « job » éventuel de l'application, pour qu'il survive à sa fermeture.
// false si le programme n'a pas pu être exécuté.
bool launchDetached(const std::string& exe, const std::vector<std::string>& args, const std::string& cwd,
                    std::string* error = nullptr, bool horsDuJob = false);

}  // namespace claude
