#pragma once
// Vérification déterministe d'une tâche des modes locaux (docs/local-modes/01-plan.md, lot B6) :
//   1. empreintes SHA-256 des chemins figés (tests/…) prises avant la tâche → toute modification = rejet ;
//   2. compilation avec avertissements stricts (-Wall -Wextra -Werror ou équivalent) ;
//   3. tests unitaires figés (ctest) ;
//   4. tests d'acceptation cachés (hors de portée des workers), compilés contre les sources du projet ;
//   5. sanitizers ASan/UBSan si la chaîne les prend en charge, sinon étape ignorée ET signalée.
// Projets CMake seulement (v1). Les commandes passent par un CommandRunner (processus réels dans l'appli, faux dans
// les tests) et la vérification avance pas à pas (tick) : rien ne bloque l'interface pendant un build.
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "claude/ChildEnv.h"

namespace claude {

// --- Exécution de commandes ---------------------------------------------------------------------------------------
struct CommandResult {
    int exitCode = -1;
    std::string output;   // stdout + stderr mêlés, dans l'ordre de réception (tronqué au-delà de 4 Mo)
    std::string error;    // lancement impossible, délai dépassé, annulé
    double seconds = 0;
    bool ok() const { return error.empty() && exitCode == 0; }
};

class CommandRunner {
public:
    virtual ~CommandRunner() = default;
    virtual int start(const std::string& exe, const std::vector<std::string>& args, const std::string& cwd,
                      int timeoutSeconds) = 0;
    // `extra` : variables propres à cette commande (ajoutées après `env`). Par défaut, ignorées (faux des tests).
    virtual int startWithEnv(const std::string& exe, const std::vector<std::string>& args, const std::string& cwd,
                             int timeoutSeconds, const std::vector<EnvOverride>& extra) {
        (void)extra;
        return start(exe, args, cwd, timeoutSeconds);
    }
    virtual bool poll(int id, CommandResult& out) = 0;  // vrai une seule fois, quand la commande est finie
    virtual void cancel(int id) = 0;
};

// Processus réels (claude::Process). `env` : modifications propres à ces commandes (PATH de la chaîne…).
class ProcessRunner : public CommandRunner {
public:
    ProcessRunner();
    ~ProcessRunner() override;
    std::vector<EnvOverride> env;
    int start(const std::string& exe, const std::vector<std::string>& args, const std::string& cwd,
              int timeoutSeconds) override;
    int startWithEnv(const std::string& exe, const std::vector<std::string>& args, const std::string& cwd,
                     int timeoutSeconds, const std::vector<EnvOverride>& extra) override;
    bool poll(int id, CommandResult& out) override;
    void cancel(int id) override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// --- Empreintes ---------------------------------------------------------------------------------------------------
std::string sha256Hex(const std::string& data);
// Empreintes des fichiers sous les chemins figés (fichiers ou dossiers, relatifs au projet ; « / » comme séparateur).
// Clé = chemin relatif, valeur = SHA-256. Un chemin absent ne produit aucune entrée.
std::map<std::string, std::string> hashFrozen(const std::string& projectDir, const std::vector<std::string>& frozenPaths);
// Différences entre deux relevés : fichiers modifiés, ajoutés ou supprimés (« M x », « A x », « D x »).
std::vector<std::string> frozenDiff(const std::map<std::string, std::string>& before,
                                    const std::map<std::string, std::string>& after);
// Le chemin relatif `path` est-il sous l'un des chemins figés ? (« tests/ » couvre « tests/a.cpp »)
bool isUnderFrozen(const std::string& path, const std::vector<std::string>& frozenPaths);

// --- Analyse des sorties ------------------------------------------------------------------------------------------
struct CtestSummary {
    bool parsed = false;
    int passed = 0, total = 0;
    std::vector<std::string> failed;  // noms des tests en échec
};
CtestSummary parseCtest(const std::string& output);
// Erreurs du compilateur et de l'éditeur de liens, dédupliquées, dans l'ordre (au plus `maxLines`).
std::vector<std::string> compilerErrors(const std::string& output, size_t maxLines = 15);
// Lignes utiles d'un échec de test (assertions, valeurs attendues), au plus `maxLines`.
std::vector<std::string> testFailureLines(const std::string& output, size_t maxLines = 20);

// --- Vérification -------------------------------------------------------------------------------------------------
struct VerifyRequest {
    std::string projectDir;                       // racine CMake du projet (CMakeLists.txt)
    std::vector<std::string> frozenPaths;         // relatifs au projet
    std::map<std::string, std::string> frozenBefore;  // hashFrozen(...) relevé AVANT la tâche
    std::string hiddenTestsDir;                   // relatif ; vide = pas de tests cachés
    bool strictWarnings = true;                   // build_werror
    bool unitTests = true;                        // unit_tests
    bool sanitizers = false;                      // sanitizers_if_available
    bool runHidden = true;                        // faux pendant les tentatives du worker (run_checks)
    // Tests de la tâche seulement (ctest -R <regex>) : les autres modules, implémentés en parallèle par d'autres
    // tâches, ne font pas échouer celle-ci. Vide = toute la suite.
    std::string unitFilter, hiddenFilter;
    std::string generator = "Ninja";
    std::string buildRoot;                        // vide = <projet>/.claudedesk/build
    std::string cmake = "cmake", ctest = "ctest", clang = "clang++";
    int stepTimeoutSeconds = 900;
};

enum class CheckStatus { Pending, Passed, Failed, Skipped };
const char* checkStatusId(CheckStatus s);  // pending, passed, failed, skipped

struct CheckOutcome {
    std::string name;          // frozen_paths, build_werror, unit_tests, hidden_tests, sanitizers
    CheckStatus status = CheckStatus::Pending;
    std::string detail;        // « 10/12 », « fichier figé modifié : tests/a.cpp », « ignoré : pas d'ASan »
};

struct VerifyResult {
    std::vector<CheckOutcome> checks;
    std::vector<std::string> frozenChanged;
    int unitPassed = 0, unitTotal = 0;
    int hiddenPassed = 0, hiddenTotal = 0;
    std::string summary;       // résumé pour le worker / le cerveau : erreurs et tests en échec, tronqué
    bool success() const;      // aucune vérification en échec (les ignorées ne bloquent pas)
    std::vector<std::string> failingChecks() const;  // « unit_tests: 10/12 »…
};

class Verifier {
public:
    Verifier(CommandRunner& runner, VerifyRequest req);
    void tick();                 // avance d'un pas (au plus une commande lancée par appel)
    bool done() const { return done_; }
    const VerifyResult& result() const { return result_; }
    void cancel();
    size_t maxSummaryChars = 6000;  // ~1 500 jetons

private:
    enum class Step { Frozen, Configure, Build, Unit, HiddenConfigure, HiddenBuild, HiddenRun, SanProbe, SanProbeRun,
                      SanConfigure, SanBuild, SanRun, Finish };
    void advance(Step next);
    void startStep();
    void onResult(const CommandResult& r);
    void startCommand(const std::vector<std::string>& cmd, const std::string& cwd);
    std::string shortPaths(const std::string& text) const;
    void finish();
    CheckOutcome& check(const std::string& name);
    void addSummary(const std::string& title, const std::vector<std::string>& lines);

    CommandRunner& runner_;
    VerifyRequest req_;
    Step step_ = Step::Frozen;
    int running_ = 0;
    bool done_ = false;
    VerifyResult result_;
    std::string buildMain_, buildHidden_, buildSan_, probeDir_;
};

}  // namespace claude
