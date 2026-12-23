#include "app/VersionSwitch.h"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <thread>

#ifdef _WIN32
#include <windows.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "claude/Process.h"
#include "util/Paths.h"
#include "util/Strings.h"

namespace app::version {

namespace fs = std::filesystem;

namespace {
constexpr double kAttenteAnnonce = 30.0;          // --preparer lancé : délai pour voir bascule.txt changer
constexpr auto kPreparationMax = std::chrono::hours(1);  // au-delà : coupure, on repropose

// Date de modification en secondes Unix ; 0 : illisible.
long long dateModification(const fs::path& p) {
#ifdef _WIN32
    WIN32_FILE_ATTRIBUTE_DATA d{};
    if (!GetFileAttributesExW(p.wstring().c_str(), GetFileExInfoStandard, &d)) return 0;
    const unsigned long long t =
        ((unsigned long long)d.ftLastWriteTime.dwHighDateTime << 32) | d.ftLastWriteTime.dwLowDateTime;
    return (long long)(t / 10000000ULL) - 11644473600LL;
#else
    struct stat s{};
    return ::stat(p.c_str(), &s) == 0 ? (long long)s.st_mtime : 0;
#endif
}

std::string programmeGit() {
#ifdef _WIN32
    // Une application ouverte par double-clic n'a pas toujours git dans son PATH.
    for (const char* p : {"C:\\Program Files\\Git\\cmd\\git.exe", "C:\\msys64\\usr\\bin\\git.exe"}) {
        std::error_code ec;
        if (fs::exists(p, ec)) return p;
    }
#endif
    return "git";
}
}  // namespace

std::optional<Bascule> lireBascule(const std::string& texte) {
    std::optional<std::string> etat, commit, message, date;
    size_t debut = 0;
    while (debut < texte.size()) {
        size_t fin = texte.find('\n', debut);
        if (fin == std::string::npos) fin = texte.size();
        std::string ligne = texte.substr(debut, fin - debut);
        debut = fin + 1;
        if (!ligne.empty() && ligne.back() == '\r') ligne.pop_back();
        const size_t eq = ligne.find('=');
        if (eq == std::string::npos) continue;
        const std::string cle = ligne.substr(0, eq), valeur = ligne.substr(eq + 1);
        if (cle == "etat") etat = valeur;
        else if (cle == "commit") commit = valeur;
        else if (cle == "message") message = valeur;
        else if (cle == "date") date = valeur;
    }
    if (!etat || !commit || !message || !date) return std::nullopt;
    Bascule b{Etat::Rien, *commit, *message, *date};
    if (*etat == "preparation") b.etat = Etat::Preparation;
    else if (*etat == "prete") b.etat = Etat::Prete;
    else if (*etat == "echec") b.etat = Etat::Echec;
    else if (*etat != "rien") return std::nullopt;
    return b;
}

Affichage decider(const std::optional<Bascule>& b, const std::string& monCommit, const std::string& cible, bool perimee,
                  bool lancee) {
    if (lancee) return Affichage::Preparation;
    if (b) {
        const bool laMienne = !b->commit.empty() && b->commit == monCommit;
        switch (b->etat) {
            case Etat::Prete: return laMienne ? Affichage::Rien : Affichage::Prete;
            case Etat::Preparation: return perimee ? Affichage::Disponible : Affichage::Preparation;
            case Etat::Echec:
                if (!laMienne) return Affichage::Echec;
                break;
            case Etat::Rien:  // le lanceur a déjà répondu pour cette version : ne pas la reproposer
                if (!cible.empty() && b->commit == cible) return Affichage::Rien;
                break;
        }
    }
    return !cible.empty() && cible != monCommit ? Affichage::Disponible : Affichage::Rien;
}

bool Attente::suivre(double maintenant, bool occupe, bool prete) {
    if (!active) return false;
    if (occupe || !prete) {
        calmeDepuis = -1;
        return false;
    }
    if (calmeDepuis < 0) calmeDepuis = maintenant;
    if (maintenant - calmeDepuis < kDelai) return false;
    active = false;
    return true;
}

namespace {
Commande commandeLanceur(const fs::path& depot, std::vector<std::string> args) {
    Commande c;
#ifdef _WIN32
    c.exe = "C:\\msys64\\usr\\bin\\bash.exe";  // comme ClaudeDesk.bat
#else
    c.exe = "/bin/bash";
#endif
    c.args = {"outils/lanceur.sh"};
    c.args.insert(c.args.end(), args.begin(), args.end());
    c.cwd = util::pathToUtf8(depot);
    return c;
}
}  // namespace

Commande commandePreparer(const fs::path& depot) { return commandeLanceur(depot, {"--preparer"}); }

Commande commandeBasculer(const fs::path& depot, long pid) {
    return commandeLanceur(depot, {"--basculer", std::to_string(pid)});
}

long pidCourant() {
#ifdef _WIN32
    return (long)GetCurrentProcessId();
#else
    return (long)::getpid();
#endif
}

bool lancer(const Commande& c, std::string* erreur) {
    std::error_code ec;
    if (c.args.empty() || !fs::exists(util::pathFromUtf8(c.cwd) / util::pathFromUtf8(c.args.front()), ec)) {
        if (erreur) *erreur = "le lanceur (outils/lanceur.sh) est introuvable";
        return false;
    }
    return claude::launchDetached(c.exe, c.args, c.cwd, erreur, /*horsDuJob=*/true);
}

fs::path trouverDepot(const fs::path& dossierExe) {
    std::error_code ec;
    for (fs::path d = dossierExe; !d.empty(); d = d.parent_path()) {
        if (fs::exists(d / "outils" / "lanceur.sh", ec) && fs::exists(d / ".git", ec)) return d;
        if (d == d.parent_path()) break;
    }
    return {};
}

std::string commitDeLExecutable(const fs::path& dossierExe) {
    std::string s;
    if (!util::readFile(dossierExe / "commit", s)) return {};
    s = util::trim(s);
    const bool sha = s.size() >= 40 && s.find_first_not_of("0123456789abcdef") == std::string::npos;
    return sha ? s : std::string();  // « inconnu » : version reprise d'une compilation faite à la main
}

std::string versionPlusRecente(const Git& git, const std::string& monCommit, long long dateExe) {
    auto commit = [&](const char* ref) {
        const SortieGit s = git({"rev-parse", "--quiet", "--verify", std::string(ref) + "^{commit}"});
        return s.code == 0 ? util::trim(s.texte) : std::string();
    };
    auto ancetre = [&](const std::string& a, const std::string& b) {
        return git({"merge-base", "--is-ancestor", a, b}).code == 0;
    };
    const std::string local = commit("refs/heads/main"), distant = commit("refs/remotes/origin/main");
    std::string visee;
    if (distant.empty()) visee = local;
    else if (local.empty() || ancetre(local, distant)) visee = distant;
    else if (ancetre(distant, local)) visee = local;
    // sinon : branches divergentes, le lanceur ne prépare rien
    if (visee.empty()) return {};
    if (!monCommit.empty()) return visee == monCommit || ancetre(visee, monCommit) ? std::string() : visee;
    const SortieGit s = git({"log", "-1", "--format=%ct", visee});
    if (s.code != 0 || dateExe <= 0) return {};
    return std::atoll(s.texte.c_str()) > dateExe ? visee : std::string();
}

struct Suivi::Detection {
    std::thread fil;
    std::atomic<bool> finie{false}, abandon{false};
    std::string cible, monCommit;
};

Suivi::Suivi(fs::path depot, fs::path exe, bool detecter)
    : depot_(std::move(depot)), exe_(std::move(exe)), detecter_(detecter) {
    monCommit_ = commitDeLExecutable(exe_.parent_path());
}

Suivi::~Suivi() {
    if (!detection_) return;
    detection_->abandon = true;
    if (detection_->fil.joinable()) detection_->fil.join();
}

std::unique_ptr<Suivi> Suivi::invente(Bascule bascule, std::string nouveautes, std::string cible) {
    std::unique_ptr<Suivi> s(new Suivi());
    s->inventee_ = true;
    s->bascule_ = std::move(bascule);
    s->nouveautes_ = std::move(nouveautes);
    s->cible_ = std::move(cible);
    return s;
}

void Suivi::relire() {
    const fs::path dossier = depot_ / "build" / "lanceur";
    std::string brut;
    if (!util::readFile(dossier / "bascule.txt", brut)) brut.clear();
    if (brut != brut_) lancee_ = -1;  // le lanceur a parlé
    brut_ = brut;
    bascule_ = lireBascule(brut_);
    perimee_ = false;
    if (bascule_ && bascule_->etat == Etat::Preparation) {
        std::error_code ec;
        const auto t = fs::last_write_time(dossier / "bascule.txt", ec);
        perimee_ = !ec && fs::file_time_type::clock::now() - t > kPreparationMax;
    }
    if (!util::readFile(dossier / "nouveautes.txt", nouveautes_)) nouveautes_.clear();
    nouveautes_ = util::trim(nouveautes_);
}

void Suivi::finirDetection() {
    if (!detection_ || !detection_->finie) return;
    detection_->fil.join();
    cible_ = detection_->cible;
    detection_.reset();
}

void Suivi::suivre(double maintenant, bool preparerSeul) {
    if (inventee_) return;
    if (maintenant - relu_ >= kRelecture) {
        relu_ = maintenant;
        relire();
    }
    if (lancee_ >= 0 && maintenant - lancee_ > kAttenteAnnonce) lancee_ = -1;
    finirDetection();
    if (detecter_ && !detection_ && maintenant - detecte_ >= kDetection) {
        detecte_ = maintenant;
        detection_ = std::make_unique<Detection>();
        Detection* d = detection_.get();
        d->fil = std::thread([d, depot = util::pathToUtf8(depot_), exe = exe_, mon = monCommit_] {
            const std::string programme = programmeGit();
            const Git git = [&](const std::vector<std::string>& args) {
                SortieGit sortie;
                claude::Process p;
                if (d->abandon || !p.start(programme, args, depot)) return sortie;
                p.closeStdin();
                for (int i = 0; i < 1000 && p.running() && !d->abandon; ++i)  // 10 s au plus
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                const bool fini = !p.running();
                p.shutdown(0);
                for (auto& l : p.poll())
                    if (!l.isStderr) sortie.texte += l.text + "\n";
                sortie.code = fini ? p.exitCode() : -1;
                return sortie;
            };
            d->cible = versionPlusRecente(git, mon, dateModification(exe));
            d->finie = true;
        });
    }
    // Préparation d'office : une seule fois par version ; un échec attend le clic sur « Réessayer ».
    if (preparerSeul && lancee_ < 0 && !cible_.empty() && cible_ != visee_) {
        const Affichage a = affichage();
        const bool autre = a == Affichage::Prete && bascule_ && bascule_->commit != cible_;
        const bool dejaEchoue = a == Affichage::Echec && bascule_ && bascule_->commit == cible_;
        if (a == Affichage::Disponible || autre || (a == Affichage::Echec && !dejaEchoue)) {
            visee_ = cible_;
            preparer(maintenant, nullptr);
        }
    }
}

Affichage Suivi::affichage() const { return decider(bascule_, monCommit_, cible_, perimee_, lancee_ >= 0); }

std::string Suivi::message() const { return bascule_ ? bascule_->message : std::string(); }

bool Suivi::preparer(double maintenant, std::string* erreur) {
    if (!inventee_ && !lancer(commandePreparer(depot_), erreur)) return false;
    lancee_ = maintenant;
    return true;
}

bool Suivi::basculer(std::string* erreur) {
    if (inventee_) {
        if (erreur) *erreur = "état inventé, rien à lancer";
        return false;
    }
    relire();
    if (affichage() != Affichage::Prete) {
        if (erreur) *erreur = "la nouvelle version n'est plus prête";
        return false;
    }
    return lancer(commandeBasculer(depot_, pidCourant()), erreur);
}

}  // namespace app::version
