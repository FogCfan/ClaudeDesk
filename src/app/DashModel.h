#pragma once
// Logique du tableau de bord, sans interface : file des demandes en attente (ordre d'arrivée, sélection par
// identifiant, demande disparue) et résumé « depuis le dernier passage ».
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "claude/ClaudeSession.h"
#include "claude/OrchRuns.h"

namespace app {

// Une demande en attente : d'une conversation (autorisation, question, plan) ou question du chef de projet
// (convId vide : `orch` désigne son orchestration, `questionSeq` la question).
struct DashRequest {
    std::string key, convId, requestId, who, what;
    bool question = false;
    std::string orch;
    int questionSeq = -1;
    bool publish = false;  // publication (convId vide, `orch` désigne le projet)
    claude::PublishState publishState = claude::PublishState::Pending;
    bool publishUnconfirmed = false;  // envoyée, en ligne non relue
    int access = 0;        // lecture hors du projet à trancher : son numéro (convId vide)
};

// Nom affiché de l'agent qui pilote une orchestration (« Projet › Orchestrateur »).
inline constexpr const char* kBrainLabel = "Orchestrateur";

// --- Tâches de fond : textes et rattachement communs à la carte d'agent, à l'équipe et au tableau de bord ---

// Plus ancienne tâche de fond en cours de cet agent ; nullptr sinon.
const claude::BackgroundJob* runningJob(const std::vector<claude::BackgroundJob>& jobs, const std::string& agent);
std::string jobOwner(const claude::BackgroundJob& job);  // nom de l'agent, ou « racine du projet »
// « Tâche de fond en cours · <qui> · 12 min » (« 2 tâches de fond en cours · 12 min ») ; vide si aucune ne tourne.
std::string backgroundStatus(const std::vector<claude::BackgroundJob>& jobs, int64_t now);
// La même chose quand elle doit remplacer l'état de l'orchestration : plus aucun agent au travail, ni pause, ni
// question, ni réflexion en cours. Vide sinon.
std::string onlyJobsStatus(const claude::Orchestrator& o, int64_t now);
std::string jobResult(const claude::BackgroundJob& job);  // « réussie », « échec (code 2) », « échec : … »
// Dernière ligne non vide d'une fin de sortie, même coupée au milieu d'un caractère UTF-8.
std::string lastOutputLine(const std::string& tail);

// Dernière ligne d'un fichier de sortie : seuls ses derniers Ko sont lus, au plus une fois toutes les 2 s.
class OutputTail {
public:
    const std::string& line(const std::filesystem::path& file, double now);

private:
    double readAt_ = -1e9;
    std::string line_;
};

// Question en attente d'un chef de projet ; `who` porte le nom de son projet.
struct PendingChef {
    std::string orch, who;
    int questionSeq = 0;
};
std::vector<PendingChef> pendingChefs(const std::vector<claude::OrchSummary>& orchestrations);
int activeOrchestrations(const std::vector<claude::OrchSummary>& orchestrations);

struct PendingSource {  // les demandes d'une conversation
    struct Item {
        std::string requestId, action;  // action : « exécuter une commande »…
        bool question = false, plan = false;
    };
    std::string convId, who;
    std::vector<Item> items;
};

// La liste unique des demandes : tableau de bord, barre de titre et ligne « À vous » lisent celle-ci.
// Publication d'un projet à montrer dans la liste (`what` : publishListText).
struct PendingPublish {
    std::string orch, who, what;
    claude::PublishState state = claude::PublishState::Pending;
    bool unconfirmed = false;
};
std::vector<DashRequest> listRequests(const std::vector<PendingSource>& conversations,
                                      const std::vector<PendingChef>& chefs,
                                      const std::vector<PendingPublish>& publications = {});

// Titre court d'une demande, à droite de sa ligne (« Publication échouée », « Question »…).
std::string requestTitle(const DashRequest& r);

// La notification (texte affiché) annonce-t-elle déjà cette demande ? Elle n'est alors pas répétée dans la page.
bool announces(const std::string& text, const DashRequest& r);

// --- Actions d'une ligne du tableau de bord ---

enum class RowAction { Open, Interrupt, Pause, Resume };
const char* rowActionLabel(RowAction a);
// Boutons montrés sur la ligne sans la déplier ; vide : ligne sobre (terminée ou ancienne).
// `active` : en cours ou en attente. Dépliée, la conversation a déjà son propre « Interrompre ».
std::vector<RowAction> talkActions(bool active, bool busy, bool expanded);
// `loaded` : orchestration en mémoire (sinon on ne peut que l'ouvrir) ; `running` : Orchestrator::running().
std::vector<RowAction> workActions(bool active, bool loaded, bool running, claude::OrchState state);

// --- Carte de publication ---

enum class PublishChoice { Publish, PublishAnyway, Later, Retry, CopyLogin, CopyInstall, Close };
// Boutons offerts, l'action principale en tête ; vide : rien à faire.
std::vector<PublishChoice> publishChoices(const claude::PublishRequest& p, bool ghFound);
// Ce que la carte montre et qu'un accord engage : la version, la destination, les blocages et les alertes.
std::string publishStamp(const claude::PublishRequest& p);
// Le clic vaut-il encore ? `shown` : empreinte de la carte au moment du clic.
bool publishAllowed(const claude::PublishRequest& p, PublishChoice c, const std::string& shown);
// Compte dans « À vous » ? `followed` : l'envoi a été demandé ici et son résultat n'est pas encore fermé.
bool publishListed(const claude::PublishRequest& p, bool enabled, bool followed);
std::string publishListText(const claude::PublishRequest& p);
std::string publishCountText(int commits);    // « 1 modification », « 3 modifications »
std::string publishPendingText(int files);    // fichiers non enregistrés ; "" sans fichier
// Page web d'un dépôt GitHub d'après son adresse, "" pour toute autre adresse.
std::string repoWebUrl(const std::string& remoteUrl);
std::string repoLabel(const claude::PublishRequest& p);  // « nom/dépôt », ou l'adresse

// Accord en deux temps et protection contre un contenu qui change sous la souris.
struct PublishGate {
    static constexpr double kInert = 0.8;
    std::string stamp;
    double armedAt = 0;
    bool changed = false;  // la demande a changé depuis qu'elle a été montrée
    bool confirm = false;  // « Publier quand même » cliqué une première fois
    void see(const std::string& now_, double now);
    void askConfirm(double now) { confirm = true, armedAt = now + kInert; }
    bool inert(double now) const { return now < armedAt; }
};

// Commande qui supprime ou envoie en ligne (ce qu'elle fait), sinon nullptr : jamais de bouton orange.
const char* commandRisk(const std::string& command);

class DashQueue {
public:
    static constexpr double kInert = 0.4;  // boutons inertes après un changement de demande (double-clic)

    // `present` : clés des demandes en attente à cet instant. Les connues gardent leur rang, les nouvelles
    // s'ajoutent en bas, les disparues sortent. Renvoie vrai si la demande choisie a disparu sans réponse d'ici.
    bool sync(const std::vector<std::string>& present, double now, int64_t wall);
    void select(const std::string& key) { selected_ = key; }  // demande ou travail, choisi par l'utilisateur
    // Réponse envoyée pour `key` : la suivante est choisie, boutons inertes un instant.
    void answered(const std::string& key, double now);
    std::string next(const std::string& key) const;  // demande suivante (en boucle), "" s'il n'y en a pas d'autre
    void skip(double now);
    bool has(const std::string& key) const;
    bool inert(double now) const { return now < armedAt_; }
    int64_t since(const std::string& key) const;  // première apparition (secondes Unix)
    const std::string& selected() const { return selected_; }
    const std::vector<std::string>& keys() const { return keys_; }

private:
    void advance(size_t rank, double now);  // choisit la demande arrivée au rang `rank` (ou la première)
    std::vector<std::string> keys_;
    std::map<std::string, int64_t> since_;
    std::string selected_;
    double armedAt_ = 0;
};

// Page d'ouverture : le tableau de bord dès qu'il a quelque chose à montrer, sinon l'accueil.
bool opensOnDashboard(size_t requests, size_t orchestrations, size_t conversations);

// --- Formulaire « Déléguer » ---

// Ce qui empêche de lancer une orchestration : une phrase, "" si rien. Le bouton « Démarrer » de la page
// Orchestrateur et le formulaire « Déléguer » lisent la même règle.
struct LaunchCheck {
    bool claudeFound = true, hasProject = true, folderOk = true, ownActive = false, unreadable = false;
    size_t agents = 0;
    std::string objective;
    bool suggest = false;  // « Me proposer des améliorations » : l'objectif est facultatif
};
std::string launchBlock(const LaunchCheck& c);
// Formulaire « Déléguer » : le refus des orchestrations d'abord, puis ce qu'il ne voit pas (équipe et dossier du
// projet, enregistrement illisible, pause, objectif).
std::string delegateBlock(const LaunchCheck& c, const claude::OrchVerdict& verdict);

// --- Champ d'objectif ---

// Où en est le projet : jamais lancé, arrêté avant la fin, en cours ou en pause, terminé.
enum class LastRun { None, Stopped, Running, Finished };
LastRun lastRun(const claude::OrchestratorSettings& s, claude::OrchState state, int cycle, bool launched);

// Texte type d'un projet jamais lancé : montré en exemple grisé, jamais comme une saisie.
std::string exampleObjective(claude::ProjectKind k);
// Efface un texte type enregistré d'office par une version précédente dans un projet jamais lancé.
void dropExampleObjective(claude::OrchestratorSettings& s, LastRun last);

inline constexpr const char* kObjectiveHelp =
    "Ce qui doit rester vrai d'un lancement à l'autre se met dans les notes du projet :\n"
    "l'orchestrateur les reçoit déjà.";

struct DelegateDraft;
struct ObjectiveView {
    bool suggest = false;
    std::string text;      // contenu du champ : objectif, ou précision
    std::string previous;  // non vide : « Reprendre l'objectif précédent » le remet
    bool fromLast = false; // texte du dernier lancement resté en place : mention et « Effacer »
};
ObjectiveView objectiveView(const claude::OrchestratorSettings& s, const DelegateDraft& d, LastRun last);

// Orchestration d'un projet telle qu'elle serait chargée, lue sans rien écrire ni renommer : enregistrement (ou
// `live`, l'état en mémoire) puis consignes préparées.
struct DelegatePreview {
    claude::OrchestratorSettings settings;
    claude::OrchState state = claude::OrchState::Idle;
    bool unreadable = false;
    LastRun last = LastRun::None;
};
DelegatePreview delegatePreview(const std::filesystem::path& projectDir, const std::string& live = {});

// Saisie gardée pendant la session, par projet. Budget : un niveau (`preset` ≥ 0), des valeurs personnalisées
// (`budget`), sinon celui du projet laissé tel quel. `custom` : « Personnalisé » choisi.
struct DelegateDraft {
    std::string objective;
    bool typed = false;
    std::optional<bool> suggest;       // mode choisi
    std::optional<std::string> focus;  // précision tapée pour les propositions
    int preset = -1;
    bool custom = false;
    std::optional<claude::OrchestratorSettings> budget;
};
// Réglages tels que montrés : ceux du projet, avec le budget du brouillon.
claude::OrchestratorSettings draftSettings(const claude::OrchestratorSettings& saved, const DelegateDraft& d);
// Au lancement seulement : écrit le budget du brouillon dans les réglages du projet.
void applyDraftBudget(claude::OrchestratorSettings& s, claude::BudgetChoice& choice, const DelegateDraft& d);
// Projet proposé : le premier de `wanted` qui figure dans `projects`, sinon le premier projet ("" sans projet).
std::string delegateDefault(const std::vector<std::string>& wanted, const std::vector<std::string>& projects);

// Choix faits dans le champ « Demander » pour la prochaine discussion : ce qui n'est pas choisi garde le défaut.
struct NextChoices {
    std::optional<std::string> model, effort, mode;
    bool any() const { return model || effort || mode; }
    void applyTo(claude::SessionConfig& c) const;
};
// Puce « modèle, réflexion, mode » fermée : le modèle, puis ce qui n'est pas au réglage par défaut de Claude Code.
std::string settingsChipLabel(const claude::SessionConfig& c);

// « Plus de réglages… » : la saisie du champ passe au brouillon du formulaire, puis en revient à la fermeture.
void handToForm(DelegateDraft& d, const std::string& field);
std::string takeFromForm(const DelegateDraft& d);

// Une ligne du journal d'une orchestration : tâche finie, échec, ou autre.
enum class LogOutcome { None, Done, Failed };
LogOutcome logOutcome(const std::string& text);

// « Boutique 4 tâches finies, 1 échec » ; "" s'il n'y a rien à dire.
std::string newsText(const std::string& project, int done, int failed, bool waiting);
// « Depuis hier 18:10 », « Depuis 09:12 », « Depuis le 12/12 » (heure locale).
std::string sinceLabel(int64_t since, int64_t now);

}  // namespace app
