#pragma once
// Nouvelle version de l'application : ce qu'elle sait du lanceur (outils/lanceur.sh), sans interface.
// Contrat (fichiers, commandes) : docs/architecture.md, « Lanceur et bascule ».
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace app::version {

enum class Etat { Rien, Preparation, Prete, Echec };

struct Bascule {  // build/lanceur/bascule.txt
    Etat etat = Etat::Rien;
    std::string commit, message, date;
};
// Clé manquante ou état inconnu : rien.
std::optional<Bascule> lireBascule(const std::string& texte);

// Ce que la barre du haut montre.
enum class Affichage { Rien, Disponible, Preparation, Prete, Echec };
// `monCommit` : commit qui tourne (vide : inconnu). `cible` : version plus récente détectée (vide : aucune).
// `perimee` : préparation annoncée depuis trop longtemps (coupure). `lancee` : --preparer lancé, pas encore annoncé.
Affichage decider(const std::optional<Bascule>& bascule, const std::string& monCommit, const std::string& cible,
                  bool perimee, bool lancee);

// « Quand ils auront fini » : redémarrer après DELAI secondes sans aucun travail (les agents s'enchaînent).
struct Attente {
    static constexpr double kDelai = 10.0;
    bool active = false;
    double calmeDepuis = -1;
    void demarrer() { active = true, calmeDepuis = -1; }
    void annuler() { active = false; }
    // true une seule fois : c'est le moment de redémarrer.
    bool suivre(double maintenant, bool occupe, bool prete);
};

struct Commande {
    std::string exe;
    std::vector<std::string> args;
    std::string cwd;
};
Commande commandePreparer(const std::filesystem::path& depot);
Commande commandeBasculer(const std::filesystem::path& depot, long pid);
long pidCourant();  // PID du système (Windows : PID Windows, pas celui de MSYS)

// Lance la commande détachée : elle survit à l'application. false + `erreur` si elle n'a pas pu démarrer.
bool lancer(const Commande& commande, std::string* erreur);

// Dépôt contenant l'exécutable (outils/lanceur.sh et .git) ; vide : pas de mise à jour possible.
std::filesystem::path trouverDepot(const std::filesystem::path& dossierExe);
// Fichier « commit » posé par le lanceur à côté de l'exécutable adopté ; vide : inconnu.
std::string commitDeLExecutable(const std::filesystem::path& dossierExe);

struct SortieGit {
    int code = -1;
    std::string texte;
};
using Git = std::function<SortieGit(const std::vector<std::string>& args)>;
// Version de `main` local ou d'origin/main déjà connu (aucun réseau) plus récente que celle qui tourne ; "" sinon.
// Même choix que le lanceur. Commit inconnu : on compare la date du commit à celle de l'exécutable (`dateExe`, Unix).
std::string versionPlusRecente(const Git& git, const std::string& monCommit, long long dateExe);

// État gardé en mémoire : bascule.txt relu au plus toutes les 2 s, git interrogé hors du fil d'interface.
class Suivi {
public:
    static constexpr double kRelecture = 2.0, kDetection = 300.0;

    // `detecter` = false : seulement lire bascule.txt (essais).
    Suivi(std::filesystem::path depot, std::filesystem::path exe, bool detecter = true);
    ~Suivi();
    Suivi(const Suivi&) = delete;
    Suivi& operator=(const Suivi&) = delete;
    // État inventé (captures) : aucun disque, rien n'est lancé.
    static std::unique_ptr<Suivi> invente(Bascule bascule, std::string nouveautes, std::string cible);

    // `preparerSeul` : réglage « en arrière-plan » (jamais sur batterie : à l'appelant de le dire).
    void suivre(double maintenant, bool preparerSeul);
    Affichage affichage() const;
    std::string message() const;     // phrase du lanceur
    const std::string& nouveautes() const { return nouveautes_; }
    bool preparer(double maintenant, std::string* erreur);
    bool basculer(std::string* erreur);  // relit bascule.txt : exige une version prête

private:
    Suivi() = default;
    void relire();
    void finirDetection();

    struct Detection;
    std::unique_ptr<Detection> detection_;
    std::filesystem::path depot_, exe_;
    std::string monCommit_, cible_, brut_, nouveautes_, visee_;  // visee_ : dernière cible préparée d'office
    std::optional<Bascule> bascule_;
    double relu_ = -1e9, detecte_ = -1e9, lancee_ = -1;
    bool perimee_ = false, detecter_ = false, inventee_ = false;
};

}  // namespace app::version
