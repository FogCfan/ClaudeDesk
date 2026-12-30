#pragma once
// Orchestrateur : une conversation « cerveau », à la racine d'un projet cowork,
// pilote les conversations des agents du projet (un thème = un agent) jusqu'à ce
// que l'objectif soit atteint.
//
//   cerveau ──@@DELEGUER agent | modele=… effort=…──▶ agents (en parallèle, limité)
//      ▲                                                  │
//      └──────────────── comptes rendus ◀─────────────────┘   … jusqu'à @@TERMINE
//
// Budget : en dollars (API à la carte) ou en part du quota de l'abonnement
// (fenêtre de 5 h, mesurée par les rate_limit_event). En mode « strict », le
// cerveau est prévenu à l'approche de la limite puis doit conclure.
//
// Logique pure (sans SDL ni ImGui) : l'application fournit un OrchestratorHost.
#include <cmath>
#include <cstdint>
#include <functional>
#include <deque>
#include <filesystem>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "claude/AccessRequests.h"
#include "claude/ProjectKind.h"
#include "claude/LocalModes.h"
#include "claude/LocalTask.h"
#include "claude/QuotaPacer.h"
#include "claude/Verifier.h"
#include "claude/Worktrees.h"
#include "claude/Transcript.h"

#include "claude/Friction.h"

namespace claude {

class LocalLane;

// --- Directives émises par le cerveau à la fin de chaque réponse ---------------
// Nom de branche accepté pour `branche=` : lettres, chiffres, « . _ - / », pas de « .. », ni orch/…, ni la cible.
bool validTaskBranch(const std::string& name);

struct Delegation {
    std::string agent;
    std::string task;
    std::string title;   // `titre="…"` : nom court donné à la tâche, vide = résumé automatique
    std::string tests;   // isolation : tests à lancer après la fusion (motif ctest), vide = toute la suite
    std::string branch;  // isolation : branche nommée (`branche=exp/x`) où la tâche travaille, sans fusion
    std::string model;   // demandé par le cerveau (« opus »…), vide = défaut
    std::string effort;  // low … max, vide = défaut
    // Compte d'IA (`voie=` ou `compte=`) : "" / auto = routage de ClaudeDesk, "claude", "gratuit", "local", ou le nom
    // d'un compte (src/providers).
    std::string lane;
    // Fichiers réservés (`fichiers=a,b/**`) : motifs de chemins relatifs. Une tâche qui en réclame un déjà réservé par
    // une tâche en cours attend sa fin (file d'attente) ; l'agent sait qu'il est seul à les modifier.
    std::vector<std::string> reserve;
    // Ressources réservées pour TOUTE la durée de la tâche (`ressource=carte,gpu`) : matériel ou service partagé qu'une
    // seule tâche à la fois peut utiliser (carte de développement, GPU d'entraînement…). Noms libres, casse ignorée.
    std::vector<std::string> resources;
    // Suite conditionnelle (`apres=<agent>`) : la tâche part quand la tâche en cours (ou en file) de cet agent a réussi ;
    // si elle échoue, celle-ci est annulée et le cerveau en est averti. Pas de tour du cerveau entre les deux.
    std::string after;
    // Tâche typée (@@TACHE_LOCALE) : son id et son type ; `rejected` = refusée par la validation (motif).
    std::string localId, localType, rejected;
    std::vector<std::string> localDeps;  // tâches typées préalables (depends_on)
    nlohmann::json localSpec;            // la tâche typée complète (voie locale)
    bool solo = false;                   // objectif entier confié à un seul agent (OrchestratorSettings::soloAgent)
    bool part = false;                   // un des lots d'un objectif partagé sans orchestrateur (LeadMode::Split)
    bool review = false;                 // relecture de ce qu'un agent seul vient de finir (toujours `solo`)
    int64_t priorOutput = 0;             // assemblage : jetons déjà écrits par les lots
    bool handback = false;               // `jusquaubout=oui` : le cerveau, réveillé par une difficulté, se rendort (toujours `solo`)
};

struct HumanQuestion {
    std::string title;                     // intitulé court (première ligne, sans Markdown)
    std::string text;                      // la question complète, sans les options (Markdown)
    std::vector<std::string> options;      // choix cliquables, éventuellement vide
    std::vector<std::string> suggestions;  // réponses suggérées dans le texte (« réponds « … » »)
};

// @@NOUVEL_AGENT <nom> … @@FIN : le cerveau agrandit l'équipe (un nouveau thème du projet, la fiche de rôle en notes).
// @@NOUVEAU_SUPER_AGENT <nom> | equipe=a, b … @@FIN : même chose pour un super agent, qui dirigera ces agents.
struct NewAgent {
    std::string name;
    std::string notes;  // fiche de rôle : mission, fichiers possédés, frontières avec les autres agents
    bool super = false;              // super agent proposé
    std::vector<std::string> team;   // sa sous-équipe (noms tels qu'écrits par le cerveau, résolus à la validation)
};

// Super agent : un agent de l'équipe (un thème du projet) qui ne réalise rien lui-même — il reçoit une MISSION du
// cerveau, la découpe et la délègue à SA sous-équipe, relit leurs comptes rendus, relance, puis rend UN compte rendu
// de mission. Le cerveau garde un contexte léger (il ne voit pas les allers-retours de la sous-équipe) et le super
// agent, sur un modèle moyen, mène les boucles « fait → vérifié → corrigé » à sa place. Un seul niveau : un super
// agent ne dirige que des agents ordinaires, et un agent n'a qu'un super agent.
struct SuperAgentDef {
    std::string name;
    std::vector<std::string> team;
};
// En-tête « Nom | equipe=a, b, c » (ou « dirige= ») : nom et sous-équipe. Sans « | » : nom seul.
void parseSuperHeader(const std::string& header, std::string& name, std::vector<std::string>& team);

// @@INTERROMPRE <agent> … @@FIN : le cerveau arrête la tâche en cours (ou en file) d'un agent ; le corps donne la raison.
struct AgentInterrupt {
    std::string agent;
    std::string reason;
};

// @@TACHE_DE_FOND [<agent>] [| delai=<durée>] … @@FIN : une longue commande (entraînement, évaluation) lancée et suivie
// par ClaudeDesk, sortie dans `_fond/`, sans immobiliser d'agent ; son résultat part au compte rendu suivant.
struct JobRequest {
    std::string agent;    // dossier de travail de cet agent ("" = dossier du projet)
    std::string command;  // corps du bloc
    int timeoutMinutes = 0;  // 0 = défaut (OrchestratorSettings::jobTimeoutHours)
};

struct Directives {
    std::vector<Delegation> delegations;
    std::vector<AccessAsk> access;           // @@ACCES : lecture hors du projet
    std::vector<JobRequest> jobs;            // @@TACHE_DE_FOND
    std::vector<AgentInterrupt> interrupts;  // @@INTERROMPRE
    std::vector<NewAgent> newAgents;
    bool finished = false;
    std::string summary;                   // @@TERMINE
    bool wait = false;                     // @@ATTENDRE : attendre les comptes rendus des agents encore au travail
    bool pause = false;                    // @@PAUSE : suspendre jusqu'à la prochaine session de 5 h
    bool push = false;                     // @@POUSSER : ClaudeDesk pousse la branche (si l'humain l'autorise)
    std::string pushNote;                  //   raison donnée par l'orchestrateur
    std::string pauseNote;                 //   état + plan de reprise (aussi : un @@HUMAIN qui n'est qu'une annonce de pause)
    std::vector<std::string> standing;       // @@CONSIGNE : demandes durables de l'humain (ne fait rien avancer)
    bool needHuman = false;
    std::string question;                  // @@HUMAIN : texte brut complet
    std::vector<HumanQuestion> questions;  // @@HUMAIN : une entrée par bloc, options détectées
    std::vector<LocalTask> localTasks;     // @@TACHE_LOCALE (modes d'économie)
    std::vector<std::string> localTaskErrors;  // blocs @@TACHE_LOCALE illisibles
    // @@CERVEAU modele=… effort=… : l'orchestrateur change son propre modèle pour la phase qui commence (sonnet pour
    // synchroniser, committer, relayer ; opus pour concevoir ou diagnostiquer).
    bool brainSwitch = false;
    std::string brainModel, brainEffort, brainSwitchNote;
    bool empty() const {
        return delegations.empty() && newAgents.empty() && localTasks.empty() && localTaskErrors.empty() && !finished &&
               !needHuman && !pause && !push && interrupts.empty() && jobs.empty() && !brainSwitch && access.empty();
    }
};

// Un bloc @@HUMAIN qui n'est en réalité qu'une annonce de pause (« Orchestration en pause : quota presque épuisé…
// Relance-moi après la réinitialisation ») : aucune question, aucun choix, et un vocabulaire de pause.
bool looksLikePauseNotice(const std::string& body);

// Analyse les blocs « @@DELEGUER <agent> [| modele=… effort=…] / @@NOUVEL_AGENT <nom> / @@HUMAIN / @@TERMINE /
// @@ATTENDRE … @@FIN ».
Directives parseDirectives(const std::string& text);
// Sépare une question de ses options. Sont des options : les cases « - [ ] … » où qu'elles soient,
// sinon une liste finale d'au moins deux puces / numéros de premier niveau (les sous-puces
// indentées et les listes suivies de texte restent du contexte).
HumanQuestion splitQuestion(const std::string& body);
// Un bloc @@HUMAIN peut contenir plusieurs questions numérotées (« 1. **Licences…** … 2. … ») :
// elles sont séparées ; le texte qui précède la première sert de contexte.
std::vector<HumanQuestion> splitQuestions(const std::string& body);
// Retrouve un agent par son nom exact, son numéro (« 02 ») ou un fragment unique ; -1 sinon.
int matchAgent(const std::string& name, const std::vector<std::string>& agents);
// Texte produit par Claude depuis le dernier message utilisateur (réponse du tour).
std::string lastTurnText(const std::vector<Entry>& entries);
// Compte rendu d'un agent : son message final seulement, sans les commentaires écrits entre deux appels d'outils
// (« Je lance les tests… »). À partir du dernier message qui contient « Fait » (le format demandé), sinon le texte
// écrit après le dernier appel d'outil ; à défaut, tout le texte du tour (lastTurnText).
std::string finalTurnText(const std::vector<Entry>& entries);
// Le dernier tour a lancé une commande en arrière-plan puis s'est arrêté sans compte rendu (« je rendrai le résultat
// une fois le run terminé ») : sous `claude -p`, ce résultat n'arrive jamais, l'agent attend un message.
bool turnDeferredResult(const std::vector<Entry>& entries);

// Fichier modifié par un agent (Edit, Write, MultiEdit, NotebookEdit — pas les modifications faites par commande).
struct FileEdit {
    std::string path;  // relatif au dossier de la conversation quand il en fait partie, séparateurs « / »
    int64_t time = 0;  // secondes Unix
};
// Modifications de fichiers faites depuis `since` (secondes Unix), dans l'ordre.
std::vector<FileEdit> fileEditsSince(const std::vector<Entry>& entries, int64_t since, const std::string& cwd);
// Fichiers lus (outil Read) depuis `since`, même format.
std::vector<FileEdit> fileReadsSince(const std::vector<Entry>& entries, int64_t since, const std::string& cwd);
// Texte ajouté par un agent depuis `since` : contenu des Write, nouveaux textes des Edit / MultiEdit, messages des
// `git commit` lancés par commande. Sert à repérer les traces de pilotage laissées dans le produit.
struct AddedText {
    std::string path;  // relatif au dossier de la conversation ; « (commit) » pour un message de commit
    std::string text;
};
std::vector<AddedText> addedTextsSince(const std::vector<Entry>& entries, int64_t since, const std::string& cwd);
// Traces de pilotage dans un texte (« agent 07 », « cycle 123 », « ClaudeDesk », « orch/… », noms d'agents de
// l'équipe) : jusqu'à `max` extraits courts, vides s'il n'y en a pas.
std::vector<std::string> steeringTraces(const std::string& text, const std::vector<std::string>& agentNames, size_t max = 3);
// Compte rendu d'agent sans substance : vide, une ligne de politesse, ou une erreur de passerelle seule.
bool reportIsEmpty(const std::string& report);
// Le compte rendu donne-t-il une preuve vérifiable (rubrique « Vérifié » / « Preuve » non vide) ?
bool reportHasProof(const std::string& report);
// La tâche demande-t-elle de lancer des commandes (build, tests, scripts, carte…) ? Heuristique sur son texte.
bool taskNeedsShell(const std::string& task);
// Fichiers de consignes chargés automatiquement par Claude Code dans chaque conversation du dossier (CLAUDE.md,
// CLAUDE.local.md, .claude/CLAUDE.md et les fichiers qu'ils importent par « @chemin ») : chemin relatif et taille.
struct ContextFile {
    std::string path;
    uint64_t bytes = 0;
};
std::vector<ContextFile> autoLoadedFiles(const std::string& projectDir);
// Motif de chemin (`*` = un niveau, `**` = plusieurs, `?`, « dossier/ » = tout le dossier ; casse et « \ » ignorés).
bool pathMatchesPattern(const std::string& pattern, const std::string& path);
// Deux motifs de réservation peuvent-ils désigner un même fichier ? (prudent : dans le doute, oui)
bool pathPatternsOverlap(const std::string& a, const std::string& b);

// Découpe une réponse du cerveau pour l'affichage : texte libre et blocs de directives.
struct TextSegment {
    enum Kind { Text, Delegate, Human, Done, Wait, Pause, NewAgent, LocalTask, Job, Standing, Access } kind = Text;
    std::string header;  // après le mot-clé (« 02 Build | modele=… »)
    std::string body;
};
std::vector<TextSegment> splitDirectiveSegments(const std::string& text);

// « Nous sommes le samedi 26 décembre 2026, 14 h 05. » : heure locale, en français quelle que soit la langue du système.
std::string clockLine(int64_t unixSeconds);
// « 08 h 00 » (heure locale).
std::string hourLabel(int64_t unixSeconds);
// Prochaine occurrence de cette heure locale, strictement après `now`.
int64_t nextTimeOfDay(int64_t now, int hour, int minute);

// Vrai si la commande en enchaîne plusieurs par « ; » ou un retour à la ligne : son code de sortie n'est alors que
// celui de la dernière. Guillemets, commentaires, « \ » en fin de ligne, « && », boucles et conditions ne comptent
// pas. Détection simple : les documents « << » et « set -e » arrêtent ou ignorent l'analyse.
bool chainsCommands(const std::string& command);
// Ce que la carte « → Tâche de fond » montre : agent (vide : racine du projet) et commande sans clôtures Markdown.
JobRequest parseJobBlock(const std::string& header, const std::string& body);

// Message envoyé au cerveau par ClaudeDesk (mission, comptes rendus, relances…) : son
// intitulé court (« Comptes rendus du cycle 3 »), ou "" pour un message écrit par l'humain.
std::string orchestratorMessageTitle(const std::string& userText);

// Gamme de modèles : 1 haiku, 2 sonnet, 3 opus, 4 fable, 0 inconnu.
int modelTier(const std::string& model);
// Ramène un modèle demandé dans la liste autorisée (vide = tous). Si la liste est
// restreinte, un modèle vide ou inconnu devient le plus capable des modèles autorisés.
std::string clampModel(const std::string& requested, const std::vector<std::string>& allowed);
// Modèles autorisés moins ceux que le compte ne peut pas utiliser (familles : « fable »…). Jamais vide : si rien ne
// reste, la liste autorisée telle quelle.
std::vector<std::string> usableModels(const std::vector<std::string>& allowed, const std::vector<std::string>& blocked);
// Qualité d'une orchestration : « balanced » (défaut) ou « excellence » (Opus au minimum pour tous les participants).
inline constexpr const char* kQualityBalanced = "balanced";
inline constexpr const char* kQualityExcellence = "excellence";
// Modèle effectif d'un participant, seul endroit où il se décide. Équilibré : clampModel sur les modèles utilisables.
// Rythme d'une orchestration : ne change que le ton des messages au cerveau, jamais les plafonds (budget, pauses,
// modèles permis, effort maximal). « balanced » (défaut), « save » (économiser), « fast » (au plus vite).
inline constexpr const char* kPaceSave = "save";
inline constexpr const char* kPaceBalanced = "balanced";
inline constexpr const char* kPaceFast = "fast";

// Excellence : opus au minimum, même hors de la liste permise ; fable seulement s'il y figure et n'est pas bloqué.
// "" = aucun modèle de ce niveau n'est utilisable : ne rien envoyer.
std::string qualityModel(const std::string& requested, const std::string& quality, const std::vector<std::string>& allowed,
                         const std::vector<std::string>& blocked);
// Plafonne l'effort (low < medium < high < xhigh < max) ; inconnu -> "".
std::string clampEffort(const std::string& requested, const std::string& maxEffort);

// --- Interface avec l'application ---------------------------------------------
struct ParticipantStatus {
    bool exists = false;      // conversation ouverte
    bool busy = false;        // tour en cours (ou démarrage)
    bool needsHuman = false;  // permission / question en attente
    bool stopped = false;     // aucun processus (arrêté ou planté)
    int turns = 0;            // tours terminés (stats)
    double costUsd = 0;       // coût cumulé de la conversation
    double context = 0;       // occupation de la fenêtre de contexte (0..1), 0 si inconnue
    std::string lastText;     // réponse du dernier tour
    std::string reportText;   // son message final (finalTurnText) : ce qui est transmis comme compte rendu d'agent
    bool deferredResult = false;  // tour fini sur un résultat promis pour plus tard (turnDeferredResult)
    // Économie : ce qui détermine le coût du prochain envoi (cache de prompt, taille relue à chaque appel)
    int64_t contextTokens = 0;  // jetons du contexte au dernier appel API (0 = inconnu)
    bool toolRunning = false;   // un outil du tour tourne : un message envoyé maintenant sera lu dans ce tour
    int64_t lastTurnAt = 0;     // fin du dernier tour (secondes Unix ; 0 = jamais) : au-delà du TTL, le cache est perdu
    std::string model;          // modèle actuel de la conversation (alias ou identifiant ; "" = inconnu)
    std::string account;        // compte d'IA qui sert la conversation ("" = Claude par défaut)
    std::string accountId;      // son identifiant (src/providers), "" = Claude par défaut
    bool freeAccount = false;   // compte gratuit ou local : son coût est fictif (équivalent Claude), hors budget
    // Interruptions demandées dans cette conversation depuis son ouverture (Échap, bouton Arrêter, ClaudeDesk) : une
    // hausse pendant une tâche sans garde-fou ni @@INTERROMPRE = l'humain l'a coupée depuis la conversation.
    int interrupts = 0;
    std::string pendingTool;  // outil de la première demande d'autorisation en attente, et son résumé
    std::string effort;         // effort actuel ("" = défaut)
    int apiCalls = 0;           // appels API cumulés (un tour d'agent = souvent des dizaines d'appels)
    int toolCalls = 0;          // outils lancés par le fil principal (plusieurs par appel API possible)
    int64_t cacheReadTokens = 0, cacheWriteTokens = 0, outputTokens = 0;  // cumulés
};

// Réponse automatique à une demande d'autorisation d'un agent (OrchestratorSettings::agentApprovals).
enum class AgentApproval { Ask, Allow, AnswerAlone };
AgentApproval agentApprovalFor(const std::string& policy, const std::string& toolName);
bool isFileEditTool(const std::string& toolName);  // Edit, Write, MultiEdit, NotebookEdit
extern const char* const kAgentAloneAnswer;        // réponse renvoyée à une question d'agent (AnswerAlone)

struct AgentInfo {
    std::string name;   // nom du thème
    std::string brief;  // résumé de son rôle (notes du dossier)
};

struct SendOptions {
    std::string permissionMode;
    std::string model;   // vide = inchangé
    std::string effort;  // vide = inchangé
    // Conversation allégée (sans liste de skills, sans sous-agents, sans serveurs MCP) : appliqué seulement à une
    // conversation qui n'a pas encore démarré, pour ne pas invalider le cache d'une conversation en cours.
    bool lean = false;
    // Agent équipé du navigateur (--chrome : outils Claude in Chrome) pour vérifier visuellement des pages web.
    bool chrome = false;
    std::string lane;    // compte d'IA demandé (Delegation::lane)
    // Routage automatique seulement : comptes à écarter pour cet envoi (comptes constatés incapables de lancer des
    // commandes, pour une tâche qui en demande) ; la tâche part alors sur Claude.
    std::vector<std::string> avoidAccounts;
    bool brain = false;  // message au cerveau (le routage le garde sur Claude selon la politique)
    // Réglages Claude Code de la conversation (--settings) : ex. pas de ligne Co-Authored-By dans les commits.
    bool noAttribution = false;
    // Super agent : conversation de coordination, outils restreints comme le cerveau (lecture seule). Appliqués à la
    // conversation si elle diffère (relance --resume).
    bool coordinator = false;
    std::vector<std::string> tools;       // outils autorisés (vide = tous) ; agent : leanWorkerTools, conversation neuve
    std::vector<std::string> allowRules;  // règles toujours permises (--allowedTools)
    // Qualité « Excellence » : modèle Claude Opus ou Fable imposé (aucun autre fournisseur), sous-agents compris.
    bool claudeOnly = false;
};

// Outils chargés par un agent allégé (--tools). La description de chaque outil est réécrite dans le cache à chaque
// conversation neuve : mesuré le 2026-12-26 (CLI Windows), départ de 35,2 k jetons avec tous les outils, 9,6 k avec
// les six premiers. Relevé sur 118 conversations d'agents : aucune n'a utilisé autre chose que cette liste, sauf
// ToolSearch, sans objet quand la liste est fixe. `browser` : outils de Chrome, chargés par ToolSearch ;
// `questions` : l'agent peut interroger l'humain ; `notebooks` : projet de données.
std::vector<std::string> leanWorkerTools(bool browser, bool questions, bool notebooks);

// --- Conduite choisie par ClaudeDesk (OrchestratorSettings::autoLead) ---
// Mesuré (docs/journal.md, 2026-12-26) : un agent seul coûte 2 à 4 fois moins qu'une équipe dirigée par
// l'orchestrateur, pour le même résultat ; des lots gros et indépendants vont plus vite à plusieurs, sans orchestrateur.
enum class LeadMode { Solo, Split, Open };  // un agent ; lots en parallèle ; un agent qui se relit (objectif ouvert)
struct LeadPart {
    std::string agent, title, task;
    int lines = 0;  // lignes à écrire, estimées
};
struct LeadPlan {
    LeadMode mode = LeadMode::Solo;
    std::string agent, why;
    std::vector<LeadPart> parts;
};
inline constexpr int kLeadPartLines = 800;  // lots de 500 à 1 200 lignes, mesuré : 40 % plus cher pour 25 % de temps
inline constexpr int kLeadWaitSeconds = 60;
// Relecture par l'auteur, dans sa conversation (OrchestratorSettings::soloReviewTokens) : à partir de tant de jetons
// écrits, ou toujours sur un objectif ouvert (LeadMode::Open).
inline constexpr int kSoloReviewTokens = 80000;
std::string reviewMission();
// Objectif ouvert : trois questions au plus à la personne avant de commencer ; sans réponse, l'agent choisit lui-même.
inline constexpr int kOpenWaitSeconds = 600;
std::string openQuestionsPrompt(const std::string& objective);
std::vector<std::string> parseOpenQuestions(const std::string& answer);  // vide : aucune question à poser
std::string leadPrompt(const std::string& objective, const std::vector<AgentInfo>& agents, int maxParallel);
// Réponse illisible, agent inconnu, lots trop petits ou trop nombreux : un seul agent, la conduite la moins chère.
LeadPlan parseLead(const std::string& answer, const std::vector<AgentInfo>& agents, int maxParallel);

// Question posée hors conversation à un petit modèle, sans outil (OrchestratorHost::askQuick).
struct QuickAnswer {
    enum class State { None, Pending, Done, Failed } state = State::None;
    std::string text;
    double costUsd = 0;
};

// --- Dossier du dépôt git -----------------------------------------------------------------------------------------
// Réglage normalisé (espaces, antislashs, barre finale).
std::string repoDirSetting(const std::string& raw);
// Chemin tel qu'on l'écrit dans une commande : entre guillemets au besoin.
std::string shellArg(const std::string& s);
// Seul endroit qui résout le dossier où parler à git : le projet si le réglage est vide, sinon le chemin réglé.
// Introuvable : "" et `error` dit pourquoi (jamais de repli sur le projet).
std::string resolveRepoDir(const std::string& projectDir, const std::string& setting, std::string& error);
// Le dossier, ou l'un de ses parents, contient un `.git`.
bool insideGitRepo(const std::string& dir);
// Sous-dossiers directs qui contiennent un `.git` (noms triés), à proposer quand le projet n'est pas versionné.
std::vector<std::string> repoSubfolders(const std::string& projectDir);

class OrchestratorHost {
public:
    virtual ~OrchestratorHost() = default;
    virtual std::vector<AgentInfo> agents() = 0;
    // Une question à la fois ; false = impossible. La réponse se lit ensuite avec quickAnswer.
    virtual bool askQuick(const std::string& /*prompt*/) { return false; }
    virtual QuickAnswer quickAnswer() { return {}; }
    // Ouvre (ou crée) la conversation du cerveau / d'un agent ; renvoie son id ("" = échec).
    // `tools` : outils autorisés au cerveau (vide = tous) ; `allowRules` : règles toujours permises (--allowedTools,
    // ex. « Bash(git status:*) ») — avec le mode dontAsk, toute autre commande est refusée.
    // `addDirs` : dossiers lisibles en plus du projet (--add-dir), ex. les worktrees des agents.
    virtual std::string openBrain(const std::string& convHint, const std::string& systemPrompt,
                                  const std::vector<std::string>& tools, const std::vector<std::string>& allowRules,
                                  const std::vector<std::string>& addDirs) = 0;
    // `cwd` non vide : dossier de travail exigé (worktree de l'agent) — une conversation existante qui travaille
    // ailleurs est remplacée par une neuve dans ce dossier (Claude Code range les sessions par dossier).
    virtual std::string openAgent(const std::string& agent, const std::string& convHint, const std::string& cwd = {}) = 0;
    virtual bool ensureOpen(const std::string& convId) = 0;
    // Envoie un message (après avoir appliqué mode, modèle, effort) ; false = échec.
    virtual bool send(const std::string& convId, const std::string& text, const SendOptions& opt) = 0;
    virtual ParticipantStatus status(const std::string& convId) = 0;
    // Abonnement : fenêtres de limite (« five_hour », « seven_day »).
    virtual double utilization(const std::string& window) = 0;  // 0..1 ; < 0 = inconnu
    virtual int64_t resetsAt(const std::string& window) = 0;    // secondes Unix ; 0 = inconnu
    virtual bool isSubscription() = 0;                          // compte avec abonnement détecté
    // Facturation par clé API CONFIRMÉE (claude auth status) : les quotas de l'abonnement ne s'appliquent plus.
    virtual bool apiKeyBilling() { return false; }
    virtual std::string planName() { return {}; }               // « Claude Max »…
    virtual int64_t now() = 0;                                  // secondes Unix
    // Une notification à l'utilisateur (fin de « ne pas déranger ») et ses demandes d'autorisation en attente.
    virtual void notifyUser(const std::string& /*text*/) {}
    virtual int pendingPermissions() { return 0; }
    virtual void onEvent(const std::string& /*text*/, bool /*important*/) {}
    // Rotation de contexte : récap de la conversation puis nouvelle conversation dans le même dossier (la mémoire
    // cowork — notes, synthèse, récaps — y est injectée). Renvoie "" tant que le récap est en cours, puis l'id de la
    // nouvelle conversation. `agent` vide = la conversation de l'orchestrateur.
    virtual std::string rotate(const std::string& /*agent*/, const std::string& /*convId*/) { return {}; }
    // Interrompt le tour en cours (garde-fou d'une tâche qui s'emballe).
    virtual void interrupt(const std::string& /*convId*/) {}
    // Arrêt du processus de la conversation (une interruption restée sans effet) ; il repart au prochain message.
    virtual void forceStop(const std::string& /*convId*/) {}
    // Fichiers modifiés dans cette conversation depuis `since` (fileEditsSince) : ClaudeDesk signale au cerveau les
    // modifications faites par d'autres agents pendant une tâche (tests passés sur du code qui changeait, conflits).
    virtual std::vector<FileEdit> editsSince(const std::string& /*convId*/, int64_t /*since*/) { return {}; }
    // Fichiers lus dans cette conversation depuis `since` (fileReadsSince) : l'alerte ne porte que sur ce que la tâche
    // a lu, modifié ou réservé.
    virtual std::vector<FileEdit> readsSince(const std::string& /*convId*/, int64_t /*since*/) { return {}; }
    // Textes ajoutés dans cette conversation depuis `since` (addedTextsSince) : contrôle « produit propre ».
    virtual std::vector<AddedText> addedSince(const std::string& /*convId*/, int64_t /*since*/) { return {}; }
    // Fin de phase : récaps de ces conversations, SANS les fermer (mémoire cowork à jour ; une rotation ultérieure
    // repartira d'un récap déjà prêt). L'hôte ignore celles dont le récap est à jour.
    virtual void recapConversations(const std::vector<std::string>& /*convIds*/) {}
    // Nouvel agent : crée le thème `name` dans le projet, avec `notes` comme notes du dossier (fiche de rôle).
    // Renvoie le nom réellement donné au thème ("" = échec, `error` dit pourquoi).
    virtual std::string createAgent(const std::string& /*name*/, const std::string& /*notes*/, std::string& error) {
        error = "création d'agents non prise en charge";
        return {};
    }
    // Message glissé dans le tour en cours, sans en ouvrir un autre. false = impossible à cet instant, rien n'est parti.
    virtual bool steer(const std::string& /*convId*/, const std::string& /*text*/) { return false; }
    // Dossier racine du projet (dépôt) : tests figés, voie locale. "" = inconnu.
    virtual std::string projectDir() { return {}; }
    // Voie locale (modèle local + vérification + relecture), nullptr si indisponible : les modes d'économie routent
    // alors tout vers Claude.
    virtual LocalLane* localLane() { return nullptr; }
    // Date de la dernière mesure d'usage (secondes Unix ; 0 = aucune). Par défaut : « maintenant » si une valeur existe.
    virtual int64_t usageMeasuredAt() { return utilization("five_hour") >= 0 ? now() : 0; }
    // Demande une mesure fraîche (commande locale gratuite /usage) ; le résultat arrive plus tard.
    virtual void refreshUsage() {}
    // Commandes git et de vérification de l'isolation des agents (worktrees) ; nullptr = isolation indisponible.
    virtual CommandRunner* gitRunner() { return nullptr; }
    // Comptes d'IA disponibles pour les agents (src/providers) : texte joint aux notes de budget du cerveau, pour qu'il
    // puisse choisir `voie=`. "" = seul Claude.
    virtual std::string lanesNote() { return {}; }
    // Partage entre orchestrations (claude/OrchArbiter.h). Défauts neutres : un moteur seul n'attend personne.
    virtual bool agentSlot(bool /*wanted*/) { return true; }  // une place est-elle libre ? wanted : tâche prête
    virtual std::string slotReason() { return {}; }          // pourquoi non (carte de l'agent)
    virtual bool verifySlot() { return true; }               // une vérification (build, tests) à la fois
    virtual std::string verifyReason() { return {}; }
    virtual std::string launchRefusal() { return {}; }       // lancement ou reprise refusés, "" = permis
    virtual double usageShare() { return 1.0; }              // ma part de la hausse d'usage mesurée (0..1)
    virtual double sessionGrant() { return -1; }             // budget de session accordé (part de fenêtre), -1 : normal
    virtual double commonCeiling(const std::string& /*window*/) { return 0; }  // plafond commun, 0 : aucun
};

// Nom d'agent proposé par le cerveau, nettoyé (décorations Markdown, caractères interdits dans un nom de dossier,
// longueur) ; "" s'il n'en reste rien.
std::string cleanAgentName(const std::string& name);

// --- Moteur -------------------------------------------------------------------
// --- Publication validée : ClaudeDesk envoie lui-même sur le dépôt distant, après accord ----------------------------

// Réglage « Publication ».
inline constexpr const char* kPublishAsk = "ask";      // me demander avant de publier (défaut)
inline constexpr const char* kPublishAuto = "auto";    // publier sans me demander
inline constexpr const char* kPublishNever = "never";  // ne jamais publier

enum class PublishState { None, Checking, Pending, Sending, Published, Failed, Refused };
enum class PublishFailure { None, NoRemote, Auth, RemoteAhead, Network, Other };

// Contenu sensible repéré dans ce qui partirait. Jamais la valeur elle-même.
struct PublishWarning {
    std::string file;    // "" : tout l'envoi ; « (message du commit) » : le texte d'un commit
    std::string commit;  // sha court
    std::string kind;    // « clé Anthropic », « fichier .env »…
    bool operator==(const PublishWarning&) const = default;
};

// Tests en ligne (CI) du dernier envoi sur un dépôt GitHub, suivis avec `gh run list`.
enum class CiState { None, Watching, Success, Failure, NoRuns, Unavailable, Timeout };
struct PublishCi {
    CiState state = CiState::None;
    std::string sha;     // version envoyée
    std::string repo;    // « compte/dépôt »
    std::string detail;  // exécutions en échec (nom et adresse), ou pourquoi le suivi s'est arrêté
    int64_t since = 0;   // envoi : point de départ des délais
    bool told = false;   // résultat déjà transmis à l'orchestrateur
};
inline constexpr int64_t kCiPollSeconds = 60;
inline constexpr int64_t kCiNoRunSeconds = 5 * 60;   // aucune exécution : pas de tests en ligne
inline constexpr int64_t kCiSettleSeconds = 2 * 60;  // pas de succès avant : d'autres exécutions peuvent s'inscrire
inline constexpr int64_t kCiTimeoutSeconds = 60 * 60;
inline constexpr int kCiErrorTries = 3;              // `gh` refuse (option inconnue, 404…) : relevés de suite
inline constexpr int kCiNetworkTries = 15;           // coupure réseau : relevés de suite
inline constexpr int64_t kConfirmSeconds = 60;       // envoi non confirmé : relecture de la branche en ligne
inline constexpr int kConfirmTries = 5;

// La demande de publication d'une orchestration (une seule à la fois : la nouvelle remplace la précédente).
struct PublishRequest {
    PublishState state = PublishState::None;
    std::string summary;               // résumé en mots simples (celui de @@POUSSER)
    std::string sha;                   // sha complet : c'est lui, et lui seul, qui part
    std::string branch;                // branche locale
    std::string remoteBranch;          // branche visée sur le dépôt distant
    std::string remote;                // nom du dépôt distant (« origin »)
    std::string remoteUrl;             // son adresse, sans identifiants
    bool createRepo = false;           // pas de dépôt distant : l'envoi crée d'abord un dépôt GitHub privé
    std::string repoName;              // ... de ce nom
    int commitCount = 0;
    std::vector<std::string> commits;  // titres, du plus récent au plus ancien (30 au plus)
    bool verified = false;             // vérifié par ClaudeDesk (isolation avec build ou commande de vérification)
    std::string verification;          // état de la vérification, en clair
    std::string blocked;               // non vide : ne peut pas partir (votre branche attend…)
    int uncommittedCount = 0;          // fichiers non enregistrés : ils ne partent pas
    std::vector<std::string> uncommitted;  // les premiers
    std::vector<PublishWarning> warnings;
    bool approved = false;             // l'humain (ou le mode auto) a donné son accord pour ce sha
    bool overridden = false;           // ... malgré les avertissements
    PublishFailure failure = PublishFailure::None;
    std::string message;               // phrase simple : échec, rien à publier…
    std::string detail;                // sortie de la commande en échec (secrets masqués)
    int64_t at = 0;                    // dernier changement d'état
    bool told = false;                 // conclusion déjà transmise à l'orchestrateur
    PublishCi ci;                      // survit à la demande suivante, jusqu'au prochain envoi
    bool unconfirmed = false;          // envoyée, mais la branche en ligne n'a pas pu être relue
    int rechecks = 0;                  // relectures restantes
    bool sendable() const { return state == PublishState::Pending && blocked.empty(); }
};

// Contrôle des secrets (fonctions pures).
std::string secretSearchRegex();                            // motif pour `git log -G`
std::string secretKindIn(const std::string& line);          // "" = rien
std::string maskSecrets(std::string text);                  // remplace les valeurs trouvées par « *** »
std::string sensitiveFileKind(const std::string& path);     // "" = fichier ordinaire
PublishFailure classifyPublishFailure(const std::string& output);
const char* publishFailureText(PublishFailure f);           // phrase simple
// Consignes permanentes : `edited` (saisie partie de `base`) complétée des lignes apparues entre-temps dans `current`.
std::string mergeStandingRules(const std::string& base, const std::string& edited, const std::string& current);
std::string ghExe();                                        // GitHub CLI, même absent du PATH
std::vector<EnvOverride> quietGitEnv(bool sshBatch);        // jamais de question dans un terminal invisible

// Objectif composé pour « Me proposer des améliorations » : examen en lecture seule, propositions soumises une à une,
// rien n'est modifié avant la réponse. `focus` : sur quoi, facultatif (saisie de l'utilisateur, telle quelle).
std::string suggestionObjective(ProjectKind kind, const std::string& focus);

struct OrchestratorSettings {
    // Lancement en cours (ou dernier) : objectif écrit, ou demande de propositions et sa précision. Ne change qu'au
    // lancement (setRunObjective), pour que l'objectif précédent reste disponible jusque-là.
    std::string objective;
    bool suggest = false;
    std::string suggestFocus;
    // Saisie préparée pour le prochain lancement depuis la page ; absent : rien n'a été touché.
    std::optional<bool> nextSuggest;
    std::optional<std::string> nextObjective, nextFocus;
    void setRunObjective(bool proposals, const std::string& text);  // `text` : objectif, ou précision
    std::string runObjective() const;                               // ce que reçoit l'orchestrateur
    bool hasRunObjective() const;
    // Type de projet (claude/ProjectKind : software, concept, data, document, hybrid, auto) : méthode de travail,
    // vérifications et vocabulaire du cerveau et des agents. Défaut « software » (orchestrations d'avant les types).
    std::string projectKind = "software";
    int maxCycles = 25;
    int maxParallel = 3;
    // Un seul agent (son nom ; "" = équipe complète) : l'objectif lui est confié tel quel, sans tour d'orchestrateur.
    // L'orchestrateur n'intervient que si l'agent échoue, se dit bloqué ou est interrompu. Pour un travail qui
    // s'enchaîne : 25 % du coût relevé du 22 au 26/12/2026 était celui de l'orchestrateur.
    std::string soloAgent;
    // ClaudeDesk choisit la conduite à chaque départ (LeadMode). Faux ici, vrai pour les projets de l'application.
    bool autoLead = false;
    // Conduite automatique : un gros objectif fini par un agent seul est relu et corrigé par un second. Taille en jetons
    // écrits, 0 = jamais.
    int soloReviewTokens = kSoloReviewTokens;
    // Comptes rendus au fil de l'eau : dès qu'un agent termine alors que d'autres travaillent encore (et qu'une place
    // se libère), le cerveau reçoit un compte rendu intermédiaire et peut relancer aussitôt les agents libres.
    bool rollingReports = true;
    // Équipe évolutive : le cerveau peut créer un agent (@@NOUVEL_AGENT) quand un besoin durable n'est couvert par
    // personne — un nouveau thème du projet, sa fiche de rôle en notes. Plafonné par maxAgents (0 = sans plafond).
    bool allowNewAgents = true;
    // Super agents (SuperAgentDef) : définis par le Designer ou par l'humain, ou proposés par le cerveau
    // (@@NOUVEAU_SUPER_AGENT, toujours soumis à l'accord de l'humain, comme un nouvel agent).
    std::vector<SuperAgentDef> superAgents;
    bool allowSuperAgents = true;   // le cerveau peut en proposer
    int maxSuperAgents = 3;
    // Comptes rendus de sous-équipe qu'un super agent reçoit par mission avant de devoir conclure (garde-fou contre
    // une boucle sans fin entre lui et sa sous-équipe).
    int superMaxRounds = 8;
    // Modèle / effort d'un super agent quand le cerveau n'en précise pas : il coordonne, il n'a pas besoin d'opus.
    std::string superModel = "sonnet";
    std::string superEffort = "medium";
    // Le cerveau peut interrompre la tâche d'un agent (@@INTERROMPRE) : devenue inutile, partie dans une mauvaise
    // direction, ou qui s'emballe. Son travail partiel n'est pas intégré.
    bool brainInterrupts = true;
    // Tâches de fond (@@TACHE_DE_FOND) : le cerveau confie une longue commande à ClaudeDesk, qui la lance dans le
    // dossier d'un agent (sortie dans `_fond/`), la suit et lui rend le résultat ; aucun agent n'attend des heures.
    bool backgroundJobs = true;
    int jobTimeoutHours = 12;
    int maxAgents = 12;
    // Vérification visuelle : un changement visible (interface, page, graphique) est livré avec une capture PNG
    // (dossier _captures/ du dépôt, ignoré par git), que l'agent contrôle et que le cerveau peut ouvrir avec Read
    // — même en lecture seule. Une image coûte ~1,5 k jetons : seulement pour les livrables visuels.
    bool visualChecks = true;
    // Agents équipés du navigateur (Claude in Chrome, --chrome) : ils ouvrent et inspectent les pages web (rendu,
    // console, clics). Compatible avec les conversations allégées.
    std::vector<std::string> browserAgents;
    // Git des agents, décidé par l'humain pour ce projet : "" = ni commit ni push, "commit" = chaque agent committe
    // son propre travail (défaut : un travail testé mais non committé n'existe pas pour les autres), "push" = commit
    // et push par les agents. Les consignes du cerveau ET des agents suivent ce réglage :
    // une tâche qui autorise le commit alors que la consigne de fin l'interdit laissait les agents bloqués (Harvest,
    // 06/12 : trois relances juste pour committer, deux livrables testés mais jamais committés).
    std::string agentGit = "commit";
    // Publication (@@POUSSER) : "ask" = l'humain valide chaque envoi, "auto" = ClaudeDesk envoie sans demander,
    // "never" = rien n'est publié. Toujours par ClaudeDesk, jamais forcé, jamais par les agents.
    std::string publish = kPublishAsk;
    // ... et, si le projet n'a aucun dépôt distant, ClaudeDesk en crée un au premier @@POUSSER : dépôt GitHub PRIVÉ
    // (gh repo create --private), relié sous « origin ». Non par défaut : c'est une action sur le compte de l'humain.
    bool createRemote = false;
    std::string remoteName;  // nom du dépôt à créer ("" = nom du dossier de travail)
    // Dépôt git du projet quand ce n'est pas son dossier de travail (projet ouvert sur un dossier parent) : chemin
    // relatif à ce dossier, ou absolu. "" = le dossier de travail.
    std::string repoDir;
    // Consignes durables de l'utilisateur (texte libre, une par ligne) : jointes aux messages au cerveau, jamais à ses
    // consignes système (cache).
    std::string standingRules;
    // « Ne pas déranger jusqu'à… » : instant de fin (secondes Unix), 0 = inactif. S'éteint seul passé cet instant.
    int64_t quietUntil = 0;
    // « Rythme » (kPace…) : le quota non utilisé est perdu à la réinitialisation, l'utilisateur peut vouloir l'employer.
    std::string pace = kPaceBalanced;
    // Isolation des agents : un worktree git par agent, fusion vérifiée dans orch/integration, avance de la branche
    // de l'humain quand son arbre est propre (docs/worktrees/00-spec.md). Prime sur agentGit pour les agents.
    IsolationSettings isolation;
    std::string workerMode = "auto";   // mode de permission des agents
    // Demandes d'autorisation des agents (ce que leur mode n'a pas tranché seul) : "ask" = l'humain décide,
    // "edits" = modifications de fichiers acceptées d'office, "all" = tout accepté d'office. Hors "ask", une question
    // d'agent (AskUserQuestion) lui est renvoyée : décider seul, ou la mettre dans **Reste / bloquant**. Les hooks
    // (PreToolUse, ex. garde de la carte) et les refus du classifieur du mode auto s'appliquent toujours.
    std::string agentApprovals = "all";  // « ask » | « edits » | « all »
    std::string brainMode = "auto";    // mode de permission du cerveau

    // Budget
    std::string budgetMode = "auto";   // auto (détecté), subscription, api
    double maxCostUsd = 25.0;          // API : dollars (0 = illimité)
    double sessionShare = 0.5;         // abonnement : part de ce qui RESTE dans la session de 5 h en cours (avant le
                                       // plafond), renouvelée à chaque nouvelle session ; 0 = sans limite
    double usagePause = 0.90;          // plafond fenêtre 5 h : pause puis reprise à la réinitialisation (0 = jamais)
    double weeklyPause = 0.95;         // plafond hebdomadaire (0 = jamais)
    bool strictBudget = true;          // « résultat dans le budget » : phase finale puis conclusion obligatoire
    double budgetTolerance = 0.15;     // dépassement toléré au-delà de la cible (part du budget) : finir sans bâcler
    // Repères posés à la main sur la barre de session (carte Budget) : fin du budget et fin de la tolérance, en part
    // ABSOLUE de la fenêtre de 5 h (-1 : calcul proportionnel, sessionShare × ce qui reste). Ancrés, ils ne bougent
    // plus quand l'usage hors orchestration grandit : c'est le budget restant qui diminue d'autant (demande de
    // l'utilisateur, 07/12 : les zones « grandissaient » avec l'usage global). Un niveau de budget, la part ou la
    // tolérance réglées dans les réglages les effacent.
    double budgetEnd = -1;
    double toleranceEnd = -1;

    // Modèles
    // Qualité : indépendante du niveau de budget et des modèles permis (voir qualityModel). Incompatible avec les modes
    // d'économie locaux : passer par setQuality / setEconomyMode.
    std::string quality = kQualityBalanced;
    std::vector<std::string> allowedModels = {"haiku", "sonnet", "opus", "fable"};
    std::string maxEffort;             // plafond d'effort ("" = aucun)
    std::string defaultWorkerModel;    // si le cerveau n'en précise pas ("" = celui de la conversation)
    std::string defaultWorkerEffort;
    std::string brainModel;            // modèle / effort de l'orchestrateur ("" = inchangés)
    std::string brainEffort;
    // L'orchestrateur peut changer son propre modèle par phase (@@CERVEAU modele=… effort=…), dans les modèles autorisés.
    // Audit d'AIDGE (176 cycles) : l'orchestrateur, sur opus même pour synchroniser et committer, pesait ~25 % du coût.
    bool brainSelfModel = true;
    // Dossiers lisibles par l'orchestrateur en plus du projet (--add-dir), le temps de l'objectif : un second dépôt à
    // contrôler, des données de référence… (sinon Read / Grep y sont refusés).
    std::vector<std::string> brainExtraDirs;

    // « Produit propre » : le produit ne doit garder aucune trace du pilotage (noms d'agents, numéros de cycle,
    // ClaudeDesk, branches orch/). Consignes aux agents et au cerveau (dater par date ou version, messages de commit
    // neutres au format conventionnel), et contrôle des textes ajoutés par chaque tâche : traces signalées au cerveau.
    // Audit d'AIDGE : 757 occurrences à retirer à la fin, 7 tâches de nettoyage.
    bool cleanProduct = true;
    // Chemins où ces mentions sont normales (fiches d'agents, documents de pilotage) : non contrôlés.
    std::vector<std::string> steeringAllowed = {".claudedesk/**", "docs/agents/**", "docs/autopilote/**", "_captures/**",
                                                "_fond/**"};
    // Commits des agents sans ligne Co-Authored-By ni mention de Claude (réglage Claude Code passé à chaque agent).
    bool noAttribution = true;
    // Fichiers de consignes chargés automatiquement (CLAUDE.md, fichiers importés…) : au-delà de ce poids, ClaudeDesk
    // prévient (ils sont relus par chaque agent à chaque appel). 0 = jamais.
    int contextFileWarnKb = 24;
    // Compte rendu vide : relancé une fois (sur Claude s'il venait d'un compte gratuit) avant d'être compté en échec.
    bool retryEmptyReports = true;

    // Contexte : comme le reste de l'application, on allège régulièrement (récap + nouvelle conversation).
    // Chaque appel API relit tout le contexte : une conversation de 300 k jetons coûte ~4× une de 80 k, à
    // chaque appel, et une tâche d'agent en fait des dizaines. Les seuils sont en JETONS, pas en part de la
    // fenêtre : avec une fenêtre de 1 M, « 45 % » laissait monter jusqu'à 450 k.
    bool contextRotation = true;
    // Fin de phase (@@TERMINE, pause de l'orchestrateur ou du budget jusqu'à la session suivante) : récaps des
    // conversations de l'équipe, pour que la mémoire cowork suive le travail et que les rotations à la reprise
    // (cache alors expiré) partent d'un récap prêt. Pas lors d'une pause sur le plafond du compte (quota à préserver).
    bool recapOnPhaseEnd = true;
    // Contexte au-delà duquel la prochaine tâche part dans une conversation neuve. Mesuré le 05/12 (E7 Twin) : une
    // tâche de 44 appels a fini à 181 k, avec 6,7 M jetons relus en cache, soit ~150 k par appel (1,57 $, 30 % de la
    // série). Porter 100 k de trop sur ~30 appels coûte plus que le récap et la relecture des fichiers utiles.
    int64_t rotateAtTokens = 100000;
    int rotateAfterTasks = 6;          // ou après ce nombre de tâches dans la même conversation (0 = jamais)
    // Cache de prompt : il expire (1 h sous abonnement, 5 min en API). Reprendre une grosse conversation froide
    // réécrit TOUT son contexte au prix fort ; repartir du récap est alors bien moins cher.
    bool rotateWhenCold = true;
    // Taille à partir de laquelle une conversation froide repart du récap. Une conversation neuve allégée coûte ~26 k
    // jetons écrits (+ le récap) : au-delà de ~40 k, tout réécrire coûte plus cher que repartir. Mesuré le 29/11 : un
    // agent repris à 78 k (sous l'ancien seuil de 80 k) a réécrit 80 k d'un coup.
    int64_t coldRotateTokens = 50000;
    int cacheTtlMinutes = 0;           // 0 = automatique (55 min abonnement, 4 min API ; cerveau : voir brainLongCache)
    // Clé API : le cerveau garde son cache 1 h (CLAUDE_CODE_PROMPT_CACHE_TTL=1h, posé par l'hôte) au lieu de 5 min.
    // Il attend ses agents 5 à 15 min entre deux comptes rendus : avec 5 min, chaque compte rendu trouvait un cache
    // froid et déclenchait un récap + une conversation neuve (4 rotations en 35 min sur AIDGE, le 19/12). L'écriture
    // 1 h coûte 2× le prix d'entrée (contre 1,25×), mais la relecture reste à 0,1× : bien moins cher qu'une rotation.
    bool brainLongCache = true;
    // Le cache est propre au modèle (et aux réglages de réflexion) : changer le modèle ou l'effort d'une grosse
    // conversation la relit entièrement sans cache. Au-delà de ce seuil, la tâche part d'une conversation neuve.
    bool rotateOnSwitch = true;
    int64_t switchRotateTokens = 60000;

    // Orchestrateur en lecture seule (Read, Glob, Grep + quelques commandes git/gh de consultation, mode dontAsk) : il
    // ne lance ni tests ni build lui-même — c'est le modèle le plus cher, et chaque sortie de commande resterait dans
    // son contexte. Il délègue les vérifications, mais voit lui-même l'état du dépôt et de la CI (brainReadCommands).
    bool brainReadOnly = true;
    // ... sauf les documents de coordination : Edit/Write limités à docs/ (plan, fiches, contrats, références). Une
    // ligne de plan ou de contrat ne mérite pas une tâche d'agent (qui relit CLAUDE.md, sa fiche et les contrats).
    // Vérifié (CLI 2.1.347, dontAsk) : « Edit(docs/**) » laisse docs/ modifiable, src/ et la racine sont refusés.
    // Sans effet avec l'isolation : ses modifications non commitées bloqueraient l'avance de la branche de l'humain.
    bool brainEditDocs = true;
    // Conversations allégées : --disable-slash-commands, --disallowedTools Agent Task, --strict-mcp-config.
    // Mesuré sur E7 Twin : contexte fixe d'un agent 29,7 k -> 17,6 k jetons, payé à chaque appel et à chaque
    // nouvelle conversation (rotation). Les agents n'ont besoin ni des skills, ni de sous-agents, ni des MCP.
    bool leanAgents = true;
    // Comptes rendus : longueur maximale transmise au cerveau par tâche (caractères). Le texte complet est enregistré
    // dans `.claudedesk/comptes-rendus/` du projet, que le cerveau lit au besoin : chaque caractère transmis reste dans
    // son contexte et se relit à chacun de ses tours.
    int reportMaxChars = 2000;
    // Garde-fous par tâche (0 = désactivé) : au-delà, ClaudeDesk interrompt l'agent et demande de redécouper
    int maxCallsPerTask = 150;         // appels API pendant une seule tâche
    int64_t taskContextLimit = 250000; // contexte atteint pendant une tâche

    // Modes d'économie (standard, slow, ultra_low) : voie locale, vérification, escalade, pilotage du quota.
    // « standard » (défaut) = comportement historique, rien ne change (docs/local-modes/01-plan.md).
    LocalModesSettings localModes;
    bool excellence() const { return quality == kQualityExcellence; }
    void setQuality(const std::string& q) {
        quality = q == kQualityExcellence ? kQualityExcellence : kQualityBalanced;
        if (excellence()) localModes.mode = EconomyMode::Standard;
    }
    void setEconomyMode(EconomyMode m) {
        localModes.mode = m;
        if (m != EconomyMode::Standard) quality = kQualityBalanced;
    }
};

// Raison de repartir d'une conversation neuve avant d'envoyer un message ("" = inutile).
// `ttlSeconds` : durée de vie du cache ; `nextModel` / `nextEffort` : réglages du prochain envoi ("" = inchangés).
std::string rotationReason(const OrchestratorSettings& s, const ParticipantStatus& st, int tasksInConv, bool isBrain,
                           int64_t now, int64_t ttlSeconds, const std::string& nextModel, const std::string& nextEffort);
// « 120 k », « 1,2 M »
std::string kTokens(int64_t n);
// Compte rendu d'agent ramené à `cap` octets : la section structurée (à partir du dernier « **Fait** ») est gardée
// entière si elle tient, avec le DÉBUT du texte dans la place restante ; sinon début + fin. Le milieu saute : le
// début dit souvent l'essentiel (commit fait ou non), la fin porte le compte rendu demandé.
// Sépare, dans un compte rendu, le premier texte de celui rendu après un retrait de mentions.
extern const char* const kRetouchTitle;
std::string clipReport(const std::string& report, size_t cap);
// Titre du commit d'intégration d'une tâche (ligne **Fait** du compte rendu, sinon la tâche sans son « Contexte : »).
std::string commitTitle(const std::string& report, const std::string& task);
// Ligne de la liste des tâches redonnée à l'orchestrateur (140 caractères au plus, coupée entre deux mots) : ce qu'une
// tâche réussie a livré (`ref` : commit intégré, "" = inconnu), sinon le sujet lu dans la consigne.
std::string deliveredSummary(const std::string& report, const std::string& task, const std::string& ref);
std::string taskSummary(const std::string& task);
// Nom de fichier dérivé d'un libellé (« 04 Écran principal » → « 04-ecran-principal ») : sert à écrire, jamais à relire.
std::string fileSlug(const std::string& s);
// Commandes de consultation permises au cerveau en lecture seule (règles --allowedTools).
const std::vector<std::string>& brainReadCommands();
// Écriture du cerveau en lecture seule : documents de coordination seulement (brainEditDocs).
const std::vector<std::string>& brainDocRules();
// Règle posée par ClaudeDesk pour la consultation du cerveau : forme sans dossier, `git -C <dossier> …` ou `gh … -R <dépôt>`.
bool isBrainReadRule(const std::string& rule);
// Règles sans celles que ClaudeDesk a posées (reconnues par leur forme, ou mémorisées dans `issued`), même ordre.
std::vector<std::string> withoutBrainRules(const std::vector<std::string>& rules, const std::vector<std::string>& issued);

enum class OrchState {
    Idle,          // jamais lancé
    Thinking,      // le cerveau réfléchit
    Working,       // les agents travaillent
    WaitingHuman,  // le cerveau a posé une question (@@HUMAIN)
    Paused,        // pause (utilisateur, budget, cycles, incident)
    UsagePause,    // pause automatique : plafond d'usage de l'abonnement
    Finished,      // @@TERMINE
};
const char* orchStateLabel(OrchState s);

// --- Niveaux de budget (réglages simples) --------------------------------------
// Chaque niveau fixe d'un coup le budget, les modèles autorisés, l'effort, le
// parallélisme et les cycles ; les réglages avancés restent modifiables ensuite
// (l'orchestration est alors « personnalisée »).
enum class BudgetPreset { Low, Medium, High, Max };
constexpr BudgetPreset kBudgetPresets[] = {BudgetPreset::Low, BudgetPreset::Medium, BudgetPreset::High, BudgetPreset::Max};
const char* budgetPresetLabel(BudgetPreset p, bool subscription);   // « Bas budget »… « Max abonnement »
// Ce que le niveau implique, en deux lignes. `remaining` : part de la session encore utilisable (0..1), -1 si inconnue.
std::string budgetPresetSummary(BudgetPreset p, bool subscription, double remaining = -1);
void applyBudgetPreset(OrchestratorSettings& s, BudgetPreset p);     // ne touche ni à l'objectif ni aux modes
bool budgetPresetMatches(const OrchestratorSettings& s, BudgetPreset p);  // faux dès qu'un repère est posé à la main

// --- Budget « personnalisé » ----------------------------------------------------
// Ce qu'un niveau remplace (budget, repères, plafonds, modèles, effort, agents, cycles), et rien d'autre.
void copyBudget(const OrchestratorSettings& from, OrchestratorSettings& to);
bool sameBudget(const OrchestratorSettings& a, const OrchestratorSettings& b);
void upgradeLowBudget(OrchestratorSettings& s);  // « Bas budget » enregistré avant le 29/12/2026 : ses valeurs actuelles
// Gardé en mémoire par projet : « Personnalisé » choisi, et les derniers réglages personnalisés.
struct BudgetChoice {
    bool custom = false;
    std::optional<OrchestratorSettings> kept;
};
bool isCustomBudget(const OrchestratorSettings& s, const BudgetChoice& c);
void chooseBudgetPreset(OrchestratorSettings& s, BudgetChoice& c, BudgetPreset p);
void chooseCustomBudget(OrchestratorSettings& s, BudgetChoice& c);  // rend les derniers réglages personnalisés

// Barre de session : repères demandés (part de la fenêtre de 5 h, -1 : inchangé).
struct BudgetMarkers {
    double budgetEnd = -1, tolEnd = -1, ceiling = -1;
};
enum class BudgetMarker { Budget, Tolerance, Ceiling };
// Repère `which` amené en `v` sans chevauchement : consommé ≤ budget < tolérance < plafond. `others` : usage hors
// orchestration ; `zoneEnd`, `tolEnd` : fins actuelles ; `hasTol` : le budget a une allocation (et donc une tolérance).
BudgetMarkers moveBudgetMarker(BudgetMarker which, double v, double used, double others, double zoneEnd, double tolEnd,
                               double ceiling, bool hasTol);
// Écrit les repères dans les réglages. `others` : celui de la barre ; `roomBase` : celui du moteur.
void applyBudgetMarkers(OrchestratorSettings& s, const BudgetMarkers& m, double others, double roomBase, double allowance,
                        double tolerance);
// Une ligne sous la liste. `used` : usage de la fenêtre de 5 h, -1 inconnu.
std::string budgetCustomSummary(const OrchestratorSettings& s, bool subscription, double used = -1);

// Ligne de coût : « 18 appels API · 35 outils » (tools < 0 : inconnu, omis).
std::string callsSummary(int apiCalls, int tools);

struct OrchTask {
    std::string agent, task, convId;
    std::string model, effort;  // demandés puis réellement appliqués
    bool modelChosen = false;   // le cerveau a choisi le modèle (sinon : défaut des agents)
    int cycle = 0;
    int turnsAtSend = 0;
    double costAtSend = 0;
    // Mesures de la tâche (deltas de la conversation entre l'envoi et la fin)
    int callsAtSend = 0;
    int toolsAtSend = -1;       // outils du fil principal à l'envoi ; -1 = inconnu (ancien fichier)
    int64_t readAtSend = 0, writeAtSend = 0, outAtSend = 0;
    int calls = 0;
    int tools = -1;             // outils lancés par l'agent pendant la tâche ; -1 = inconnu (ancien fichier)
    int64_t cacheRead = 0, cacheWrite = 0, output = 0, contextEnd = 0;
    double cost = 0;            // coût de la tâche, en équivalent API ($), pour que le cerveau compare ses choix
    std::string guardNote;      // garde-fou déclenché (tâche interrompue) : pourquoi
    // Interrompue à la demande de l'humain (carte de l'agent, conversation) ou du cerveau (@@INTERROMPRE) : raison,
    // auteur ("humain" | "orchestrateur"), date ; `forced` : processus arrêté, l'interruption n'ayant pas suffi.
    std::string stopNote, stopBy;
    int64_t stopAt = 0;
    bool forced = false;
    int interruptsAtSend = 0;   // ParticipantStatus::interrupts à l'envoi (non sauvegardé)
    std::string localId, localType;  // tâche typée (@@TACHE_LOCALE), vide sinon
    std::vector<std::string> localDeps;  // envoyée seulement quand ces tâches typées ont réussi
    nlohmann::json localSpec;            // tâche typée complète (LocalTask::toJson)
    bool viaLocal = false;               // en cours dans la voie locale (modèle local)
    bool localTried = false;             // routage local déjà décidé (une seule fois par tâche)
    int localAttempts = 0;               // tentatives locales faites
    std::string localRouting;            // décision de routage et son motif (journal, bilan)
    // Ultra low : position dans la chaîne d'escalade, vérification d'une tentative Claude, attente du quota.
    int escStep = 0, escAttempt = 0, extraLocalRounds = 0;
    int claudeAttempts = 0;              // tentatives confiées à Claude (escalade)
    bool extraRound = false;             // la tentative locale en cours est un tour de plus (quota refusé)
    bool verifying = false;              // tentative Claude terminée, vérification en cours
    bool waitingQuota = false;           // Claude refusé par le pilote : attend (journal une seule fois)
    nlohmann::json frozenAtSend;         // empreintes des tests figés à l'envoi à Claude
    double usageAtSend = -1;             // fenêtre de 5 h à l'envoi (coût appris)
    std::string lastFailure;             // résumé du dernier échec (étape suivante)
    std::vector<FileEdit> files;  // fichiers modifiés pendant la tâche (relevés par ClaudeDesk)
    std::vector<FileEdit> reads;  // fichiers lus pendant la tâche (non sauvegardé : sert à l'alerte de concurrence)
    std::vector<std::string> reserve;  // fichiers réservés (`fichiers=`)
    std::vector<std::string> resources;  // ressources réservées pour toute la tâche (`ressource=`)
    int id = 0;                 // numéro unique dans l'orchestration (suites conditionnelles)
    std::string after;          // `apres=<agent>` tel qu'écrit par le cerveau
    int afterId = 0;            // tâche dont elle dépend (0 = aucune, ou déjà résolue)
    std::string rulesTold;      // mission : consignes permanentes telles que le chef d'équipe les a reçues
    int64_t quietTold = 0;      // mission : fin de « ne pas déranger » annoncée au chef d'équipe (0 = rien)
    int64_t contextAtSend = 0;  // contexte déjà présent au départ : « trop grosse » juge ce que la tâche ajoute
    int retries = 0;            // relances automatiques pour compte rendu vide
    bool traceFix = false;      // renvoyée une fois à l'agent pour retirer des traces de pilotage
    std::vector<std::string> traces;  // traces de pilotage trouvées dans ce qu'elle a ajouté (produit propre)
    // Super agents. Mission : tâche confiée à un super agent ; elle ne finit pas à la fin de son tour mais à son
    // @@TERMINE (ou à une question remontée). Sous-tâche : déléguée par un super agent à sa sous-équipe.
    bool mission = false;
    bool awaiting = false;      // mission : son dernier tour est lu, il attend les comptes rendus de sa sous-équipe
    int rounds = 0;             // mission : comptes rendus de sous-équipe déjà reçus
    int superNudges = 0;        // mission : relances pour réponse sans directive
    bool closing = false;       // mission : plafond de comptes rendus atteint, conclusion demandée
    int subTasks = 0;           // mission : sous-tâches lancées
    double billed = 0;          // coût déjà ajouté à spentUsd (mission de plusieurs tours, correction après fusion)
    bool solo = false;          // objectif entier, mené sans orchestrateur (OrchestratorSettings::soloAgent)
    bool part = false;          // un lot de l'objectif, mené sans orchestrateur (LeadMode::Split)
    bool unled() const { return solo || part; }
    bool review = false;        // relecture de son propre travail (toujours `solo`)
    bool handback = false;      // reste de l'objectif rendu à cet agent par le cerveau (toujours `solo`)
    int64_t priorOutput = 0;    // assemblage : jetons déjà écrits par les lots
    std::string superMsg;       // mission : dernier message envoyé au super agent (renvoyé après une interruption)
    std::string superNote;      // mission : remarque à joindre à son prochain message (directive refusée…)
    std::string outbox;         // mission : message à lui envoyer dès que possible (relance), "" = rien
    std::string parent;         // sous-tâche : super agent qui l'a lancée
    bool forParent = false;     // sous-tâche : son compte rendu revient au super agent (et non au cerveau)
    std::string reportFile;    // compte rendu complet enregistré (chemin relatif au projet), "" = aucun
    // Isolation : tour de l'agent fini, intégration en cours (commit, file, fusion, vérification) ; la tâche n'est
    // « done » qu'après. `fixRounds` : renvois à l'agent (conflit, tests rouges) ; `integNote` : ligne du compte rendu.
    bool isolated = false;      // envoyée dans le worktree de l'agent (sinon : arbre partagé, pas d'intégration)
    bool integrating = false;
    int fixRounds = 0;
    std::string tests, integNote;
    std::string commit;         // commit intégré (sha court), "" = aucun
    std::string branch;         // branche nommée de la tâche (expérience) : committée là, pas fusionnée
    std::string lane;           // compte d'IA demandé (`voie=`)
    std::string account;        // compte qui a servi (affichage, compte rendu)
    bool freeAccount = false;   // servi par un compte gratuit / local : coût hors budget
    std::string priorReport;    // compte rendu d'avant le renvoi pour correction (gardé en tête du compte rendu final)
    bool retouching = false;    // le dernier renvoi demandait un retrait de mentions, pas une correction
    // Compte rendu dont vient le message de commit : celui de la tâche, pas celui d'un renvoi.
    const std::string& titleReport() const { return priorReport.empty() ? report : priorReport; }
    std::string waitReason;     // pourquoi la tâche n'est pas encore partie (affichage, non sauvegardé)
    std::string title;          // `titre=` : remplace le résumé automatique (voir taskName)
    std::vector<std::string> committed;  // isolation : fichiers du commit de l'agent (ajouts faits hors outils compris)
    std::string heldBy;         // terminée : ce qui a retardé sa remise au cerveau (non sauvegardé)
    bool held = false;          // en file et incapable de partir, même avec une place libre (non sauvegardé)
    bool followedUp = false;    // relancée une fois : elle avait fini sur un résultat « en arrière-plan »
    int warned = 0;             // seuils de contexte déjà signalés à l'agent
    bool sent = false, done = false, failed = false, notifiedHuman = false;
    bool reported = false;      // compte rendu transmis au cerveau
    std::string report;
    int64_t sentAt = 0, doneAt = 0;
    bool traced = false;        // sa ligne est écrite dans l'historique des tâches
};

// Nom d'une tâche partout où elle est citée : son titre (`titre=`), sinon le résumé automatique de sa consigne.
inline std::string taskName(const OrchTask& t) { return t.title.empty() ? taskSummary(t.task) : t.title; }

// Tâche de fond lancée par ClaudeDesk à la demande du cerveau (@@TACHE_DE_FOND).
struct BackgroundJob {
    int id = 0;                 // numéro dans l'orchestration (nom du fichier de sortie)
    std::string agent;          // "" = dossier du projet
    std::string command, dir;   // commande, dossier où elle tourne
    std::string output;         // fichier de sortie, relatif au projet (« _fond/3-eval.log »)
    int timeoutMinutes = 0;
    int64_t startedAt = 0, endedAt = 0;
    int exitCode = -1;
    std::string error;          // délai dépassé, lancement impossible, ClaudeDesk fermé pendant la commande
    std::string tail;           // dernières lignes de la sortie, à la fin
    bool reported = false;      // résultat transmis au cerveau
    int op = -1;                // commande en cours (CommandRunner), non sauvegardé
    bool running() const { return endedAt == 0; }
};

struct OrchLogEntry {
    int64_t time = 0;
    std::string text;
    bool important = false;
};

struct QaEntry {
    int64_t time = 0;
    std::string question, answer;
};

class Orchestrator {
public:
    OrchestratorSettings settings;
    // Outils refusés dans une de ses conversations (cerveau ou agent) : notés au journal des frictions.
    void noteRefusals(const std::string& convId, const std::vector<ToolRefusal>& list, int64_t now);
    // Journal des frictions (claude/Friction.h) du projet ; vide : rien n'est noté. Non enregistré avec l'état.
    std::filesystem::path frictionFile;
    // Historique des tâches terminées (TaskHistory) ; vide : rien n'est écrit.
    std::filesystem::path taskHistoryFile;
    OrchState state = OrchState::Idle;
    // Motif de la pause. kRemaining y marque le temps restant jusqu'à pauseDeadline : l'afficher par pauseReasonAt,
    // qui le recalcule à chaque image (sinon la durée resterait figée à celle du début de la pause).
    std::string pauseReason;
    int64_t pauseDeadline = 0;
    static constexpr const char* kRemaining = "{reste}";
    std::string pauseReasonAt(int64_t now) const;
    int cycle = 0;
    int64_t runStartedAt = 0;      // départ de l'orchestration (bilan des modes d'économie)
    QuotaPacer pacer;              // ultra low : pilotage du forfait (activé au départ)
    Integrator integ;              // isolation des agents (worktrees), si settings.isolation.enabled
    bool isolationOn(OrchestratorHost& h) const { return settings.isolation.enabled && h.gitRunner() != nullptr; }
    PacerDecision lastPacer;       // dernière décision (affichage)
    double spentUsd = 0;           // coût cumulé rapporté par Claude Code (équivalent API sous abonnement)
    double brainSpentUsd = 0;      // dont l'orchestrateur lui-même (son modèle relit toute sa discussion à chaque tour)
    // Part de fenêtre de 5 h par dollar d'équivalent API, observée sur cette orchestration (-1 : pas assez de mesures).
    double windowPerUsd() const;
    // Mesures du rapport fenêtre / dollars, apprises au fil des fenêtres (les plus récentes, enregistrées).
    struct RatioSample {
        double window = 0, cost = 0;  // part de fenêtre de 5 h, équivalent API
    };
    std::vector<RatioSample> ratioSamples;
    // Coûts des tâches sorties de la liste, par « modèle/effort » : la prévision porte sur toute l'orchestration.
    std::map<std::string, std::vector<double>> costHistory;
    void learnRatio();  // à chaque passage : ajoute une mesure quand elle est assez grande pour compter
    double usageSpent = 0;         // part de fenêtre de 5 h consommée depuis le départ, toutes sessions confondues
    // Abonnement : budget de la session de 5 h en cours
    // windowBase : usage de la fenêtre qui ne revient pas à l'orchestration (au départ, puis consommation faite
    // ailleurs pendant qu'elle ne travaille pas) ; -1 : inconnu. Ce qui reste = plafond − windowBase − windowSpent.
    double windowBase = -1;
    double windowSpent = 0;        // part de fenêtre consommée PAR l'orchestration dans cette session
    // Part allouée pour cette session : sessionShare × (plafond − windowBase). Toujours à jour (niveau, plafond, usage).
    // Quand la session est partagée entre orchestrations, c'est l'accord de l'arbitre.
    double sessionAllowance() const;
    double normalAllowance() const;  // la même, sans partage
    // Partage de la session de 5 h (claude/OrchArbiter.h).
    bool reservesSession() const;    // a droit à une réserve : ni arrêtée, ni finie, ni en pause demandée
    uint64_t windowSerial() const { return windowSerial_; }  // change à chaque départ de compteur
    // Poids dans la hausse d'usage : coût par défaut des modèles des participants occupés, comptes gratuits exclus ;
    // -1 : l'équipe ne travaille pas.
    double usageWeight(const std::function<ParticipantStatus(const std::string&)>& status, int64_t now) const;
    // windowBase / windowSpent datent-ils d'une session de 5 h déjà finie ? Une orchestration terminée ou arrêtée ne
    // suit plus l'usage : sans ce test, sa consommation passée s'afficherait comme dépensée dans la session en cours.
    bool windowStale(int64_t currentResetsAt, int64_t now) const;
    // Budget et tolérance si l'usage hors orchestration vaut base (repères ancrés ou part proportionnelle).
    double allowanceFor(double base) const;
    double toleranceFor(double base) const;
    double tolerance() const;  // tolérance en vigueur (part du budget)
    // « Relancer le budget » : compteur à 0, même limite qu'avant — plafonnée par ce qui reste réellement dans la
    // session (abonnement) ; en API, compteur en dollars remis à 0 avec la même limite.
    // Si rien n'a été consommé depuis une relance précédente, la limite figée est abandonnée : la part redevient
    // celle du niveau choisi, calculée sur ce qui reste maintenant.
    void resetBudget(OrchestratorHost& h);
    // Limite figée par une relance (sinon : part normale du niveau).
    bool budgetOverridden() const { return allowanceOverride_ >= 0 && std::abs(overrideShare_ - settings.sessionShare) < 1e-9; }
    // Orchestration terminée ou reprise : l'usage de la session consommé entre-temps (ailleurs) est ajouté à
    // windowBase, pour que le reste et la zone de budget partent de l'usage réel.
    void absorbUntracked(OrchestratorHost& h);
    double budgetSpentUsd() const { return spentUsd - costBaseline_; }  // API : dépense comptée dans le budget
    double ceiling() const { return settings.usagePause > 0 ? settings.usagePause : 1.0; }
    bool subscription = false;     // budget effectif : abonnement (sinon dollars)
    // Familles de modèles que le compte ne peut pas utiliser (ex. « fable » avec Pro), tenues à jour par l'hôte :
    // jamais confiées à un agent ni au cerveau (voir usableModels).
    std::vector<std::string> blockedModels;
    // Modèle effectif selon les réglages (qualité, modèles permis, modèles bloqués) ; "" = rien d'utilisable.
    std::string effectiveModel(const std::string& requested) const {
        return qualityModel(requested, settings.quality, settings.allowedModels, blockedModels);
    }
    // Choix de l'orchestrateur sur lui-même (@@CERVEAU) en Excellence : gardés à part des réglages, pour que revenir en
    // Équilibré les rende tels quels.
    std::string excellenceBrainModel, excellenceBrainEffort;
    std::string brainModelNow() const;   // modèle effectif du prochain message au cerveau
    std::string brainEffortNow() const;
    std::string brainConvId;
    std::map<std::string, std::string> agentConv;  // agent -> conversation utilisée
    std::vector<OrchTask> tasks;                   // tâches en cours, en file, ou terminées pas encore traitées par le cerveau
    std::vector<BackgroundJob> jobs;               // tâches de fond en cours, et terminées pas encore rapportées
    int jobSeq = 0;
    int jobsRunning() const;
    bool jobNews() const;                          // tâche de fond terminée, résultat pas encore transmis
    // Tâches typées déjà émises (id → type) et leur issue (id → réussie) : validation des dépendances (B4).
    std::map<std::string, std::string> localTaskTypes;
    std::map<std::string, bool> localTaskDone;
    std::deque<OrchLogEntry> log;                  // plus récent en dernier
    std::string finalSummary;
    std::string humanQuestion;                     // texte brut de la dernière question
    std::vector<HumanQuestion> questions;          // questions en attente (structurées)
    int questionSeq = 0;                           // change à chaque nouvelle question
    std::deque<QaEntry> qaHistory;                 // questions posées et vos réponses
    // Nouveaux agents proposés par le cerveau, en attente de l'accord de l'humain (une question chacun, après celles
    // du cerveau). Rien n'est créé sans réponse « Créer ».
    std::vector<NewAgent> pendingAgents;
    // Lectures hors du projet demandées par le cerveau (@@ACCES) : en attente, accordées ou refusées.
    AccessBook access;
    // Choix de l'humain sur une demande en attente ; false : elle n'attend plus, ou la cible a changé.
    bool decideAccess(OrchestratorHost& h, int id, AccessState choice);
    // Plus rien ne tourne : seule la réponse à une demande de lecture fera avancer.
    bool awaitsAccess() const;
    // Ce que l'orchestration, au repos, attend d'une publication (texte d'état) ; vide sinon.
    const char* publishWaitLabel() const;
    static std::string agentAcceptLabel(const std::string& name);  // « Créer l'agent « X » »
    static std::string agentRefuseLabel(const std::string& name);  // « Ne pas créer « X » »
    static HumanQuestion agentQuestion(const NewAgent& a);
    // Pause décidée par l'orchestrateur (@@PAUSE) : son message, et la réinitialisation de la fenêtre de 5 h
    // attendue pour reprendre seul (0 = inconnue : reprise manuelle, ou dès qu'elle est connue).
    std::string pauseNote;
    int64_t pauseUntil = 0;
    bool brainPaused() const { return !pauseNote.empty() && (state == OrchState::UsagePause || state == OrchState::Paused); }
    bool changed = false;                          // à sauvegarder

    // Nouveau départ avec settings.objective (réinitialise cycles, dépense, journal).
    bool start(OrchestratorHost& h);
    void pause(const std::string& reason);
    void resume(OrchestratorHost& h);
    // Un participant a été refusé : limite d'usage du compte atteinte (win = "five_hour" / "seven_day"). Pause
    // automatique jusqu'à la réinitialisation (ou 10 min si elle est inconnue) ; les tours refusés repartent ensuite.
    void limitReached(OrchestratorHost& h, const std::string& win);
    void stop();  // arrêt définitif (les tours en cours continuent dans leurs conversations)
    void tick(OrchestratorHost& h);
    // Réponse de l'utilisateur à une question @@HUMAIN (envoyée au cerveau).
    bool quiet(int64_t now) const { return settings.quietUntil > now; }  // « ne pas déranger » en cours
    bool answerHuman(OrchestratorHost& h, const std::string& answer);
    // Questions du départ (objectif ouvert) : heure où l'agent commence sans réponse, 0 = autre question.
    int64_t openQuestionsUntil() const {
        return state == OrchState::WaitingHuman && lead_ == Lead::Answers ? leadAskedAt_ + kOpenWaitSeconds : 0;
    }
    void holdOpenQuestions(int64_t now) {  // réponse en cours de saisie : le délai repart
        if (lead_ == Lead::Answers) leadAskedAt_ = now;
    }
    // Une conversation a été remplacée par une neuve (« Repartir du récap », rotation de contexte) : le cerveau
    // ou l'agent concerné suit la nouvelle ; un cerveau neuf recevra le rappel de l'objectif à son prochain message.
    void conversationReplaced(const std::string& oldId, const std::string& newId);
    // Message direct de l'humain au cerveau : si sa conversation est froide (cache expiré) ou trop chargée, elle
    // repart d'abord du récap, comme avant un compte rendu (sinon tout son contexte serait réécrit dans le cache).
    // Renvoie la raison et lance le récap ; vide = envoyer tout de suite.
    std::string holdChatForRotation(OrchestratorHost& h);
    // Après holdChatForRotation : vrai (une seule fois) quand le cerveau neuf peut recevoir le message.
    bool chatRotationReady(OrchestratorHost& h);
    bool chatRotationPending() const { return !chatRotateFrom_.empty(); }
    bool brainRotating() const { return brainRotating_; }  // récap du cerveau en cours avant un compte rendu
    void cancelChatRotation() { chatRotateFrom_.clear(); }

    bool running() const;  // Thinking / Working / WaitingHuman / UsagePause
    OrchState resumeState() const { return resumeState_; }
    bool finalPhase() const { return finalRequested_; }
    int tasksInFlight() const;  // tâches envoyées non terminées + tâches en file
    int tasksWorking() const;   // tâches envoyées non terminées (agent au travail ou intégration en cours)

    // Arrêt propre des agents (fermeture de ClaudeDesk, menu « Agents ») :
    //  - interruptAll : tours en cours interrompus (agents, orchestrateur), tâches marquées interrompues, arrêt ;
    //  - finishThenPause : pause tout de suite, mais les agents finissent leur tâche en cours ; leurs comptes rendus
    //    sont relevés (et intégrés) pendant la pause, envoyés à l'orchestrateur à la reprise ; rien de nouveau ne part ;
    //  - suspend : tours interrompus, pause ; à la reprise, chaque tâche interrompue repart (« Reprise après
    //    interruption ») et le dernier message de l'orchestrateur est renvoyé. forLaunch : reprise automatique au
    //    prochain lancement de ClaudeDesk (resumeOnLaunch).
    void interruptAll(OrchestratorHost& h);
    // Journal de l'orchestration, depuis l'application (ex. autorisation accordée d'office à un agent).
    void logEvent(OrchestratorHost& h, const std::string& text, bool important = false) { addLog(&h, text, important); }
    // Interrompt la tâche en cours d'un agent (tour coupé, travail partiel non intégré) et annule celles en file ;
    // le compte rendu part au cerveau avec la raison. `byBrain` : @@INTERROMPRE (sinon : l'humain).
    // Renvoie "" si quelque chose a été interrompu, sinon pourquoi rien ne l'a été.
    std::string interruptAgent(OrchestratorHost& h, const std::string& agent, const std::string& reason, bool byBrain);
    // Une tâche de cet agent peut-elle être interrompue (en cours ou en file, hors intégration et voie locale) ?
    bool canInterrupt(const std::string& agent) const;
    void finishThenPause(OrchestratorHost& h);
    void suspend(OrchestratorHost& h, bool forLaunch);
    bool draining() const { return draining_; }  // « laisser finir » : agents encore au travail pendant la pause
    // En pause, le cerveau a donné des directives (en discutant avec vous) : elles partiront à la reprise.
    bool directivesWaiting() const { return state == OrchState::Paused && pausedDirectivesTurn_ >= 0; }
    const std::string& waitingDirectives() const { return pausedDirectives_; }  // réponse du cerveau concernée
    // En pause parce que le plafond de cycles est atteint : il faut l'augmenter pour que quoi que ce soit reparte.
    bool cyclesExhausted() const { return state == OrchState::Paused && cyclePause_; }
    // Plafond augmenté de `extra` cycles (0 = sans limite) puis reprise.
    void addCyclesAndResume(OrchestratorHost& h, int extra);
    bool resumeOnLaunch = false;

    // Part du budget consommée (0..1+), -1 si illimité.
    double budgetFraction() const;
    std::string budgetLabel() const;  // « 12 % / 40 % de la fenêtre 5 h » ou « 3,20 $ / 25,00 $ »
    static bool resolveSubscription(const OrchestratorSettings& s, bool hostSubscription);

    static std::string systemPrompt(bool brainReadOnly = true, bool canCreateAgents = false, bool visualChecks = false,
                                    const std::string& projectKind = "software", const std::string& agentGit = "",
                                    bool isolation = false, int maxFixRounds = 2, bool publication = false,
                                    const std::string& repoArg = {}, const std::string& ghRepo = {});
    // `projectDir` non vide : les interdits de ses réglages (permissions.deny) sont joints.
    std::string brainPrompt(const std::string& projectDir) const;  // systemPrompt(…) + agents équipés du navigateur
    // Bilan des modes d'économie depuis le départ (tableau Markdown + décisions de routage), vide en mode standard.
    std::string economyReport(OrchestratorHost& h) const;
    bool isBrowserAgent(const std::string& agent) const;
    // Super agents : définition (nullptr = agent ordinaire), super agent qui dirige `agent` ("" = aucun).
    const SuperAgentDef* superAgent(const std::string& name) const;
    // La conversation porte une tâche engagée (envoyée, en intégration ou renvoyée en correction) : ses demandes
    // d'autorisation suivent OrchestratorSettings::agentApprovals.
    bool agentAtWork(const std::string& convId) const;
    bool isSuperAgent(const std::string& name) const { return superAgent(name) != nullptr; }
    std::string leaderOf(const std::string& agent) const;
    // Mission en cours (envoyée ou en file) de ce super agent, nullptr sinon.
    const OrchTask* activeMission(const std::string& superName) const;
    // Retire les super agents dont le thème n'existe plus et les membres disparus (équipe renommée, thème supprimé).
    // Renvoie vrai si quelque chose a changé.
    bool pruneSuperAgents(const std::vector<AgentInfo>& agents);
    // Outils du cerveau selon les réglages (vide = tous), règles de commandes permises et mode de permission
    // (lecture seule : dontAsk, tout ce qui n'est pas dans brainAllowRules est refusé sans question).
    std::vector<std::string> brainTools() const;
    // Publication proposée par l'orchestrateur (@@POUSSER) : agents en « commit » ou isolation. Avec « commit + push »
    // sans isolation, ce sont les agents qui poussent.
    bool brainPushes() const {
        return settings.publish != kPublishNever && (settings.isolation.enabled || settings.agentGit == "commit");
    }
    // Publication, pour l'interface. La demande et son état ; les actions renvoient faux si elles ne s'appliquent pas.
    const PublishRequest& publishRequest() const { return publish_; }
    const char* publishStage() const;  // étape d'une publication qui peut encore avancer ; vide sinon
    bool publishNews() const;          // du nouveau sur la publication que le cerveau n'a pas reçu
    bool publishBusy() const { return pubJob_ != nullptr; }  // une commande (contrôle ou envoi) est en cours
    bool publishAccept(OrchestratorHost& h);                 // refusé s'il reste un avertissement ou un blocage
    bool publishAcceptDespiteWarnings(OrchestratorHost& h);
    bool publishRefuse(OrchestratorHost& h);
    bool publishRetry(OrchestratorHost& h);                  // après un échec, ou pour revoir une demande bloquée
    bool brainWritesDocs() const {
        return settings.brainReadOnly && settings.brainEditDocs && !settings.isolation.enabled;
    }
    std::vector<std::string> brainAllowRules(const std::string& projectDir) const;
    // Dossiers lisibles par le cerveau en plus du projet : les worktrees des agents (isolation), pour voir ce qu'ils
    // produisent hors de git (captures, PDF, journaux).
    std::vector<std::string> brainDirs(const std::string& projectDir) const;
    // Dossiers de la session du cerveau : ceux de l'utilisateur, puis `brain`. Stable d'un appel à l'autre (sinon la
    // session repart et tout le contexte est réécrit en cache).
    static std::vector<std::string> mergeBrainDirs(const std::vector<std::string>& current, const std::vector<std::string>& brain);
    std::string brainPermissionMode() const;
    int64_t cacheTtlSeconds(bool brain = false) const;
    std::string firstMessage(const std::vector<AgentInfo>& agents, const std::string& planName = {}) const;

    nlohmann::json toJson() const;
    // Fichier « _orchestrateur.suite.json » préparé pour la prochaine session : {"settings": {…réglages à changer},
    // "note": "consigne pour l'orchestrateur"}. Les réglages sont fusionnés, la note part avec son prochain message.
    // Renvoie un résumé pour le journal ("" si rien d'utile).
    std::string applyPrepared(const nlohmann::json& prepared);
    const std::string& preparedNote() const { return preparedNote_; }
    // Une orchestration rechargée en cours de route est mise en pause (reprise manuelle).
    void fromJson(const nlohmann::json& j);

private:
    bool sendBrain(OrchestratorHost& h, const std::string& text);
    // Fin de tout message automatique (cerveau, chef d'équipe) : consignes permanentes, heure, « ne pas déranger ».
    std::string liveNotes(int64_t now, const std::string& told, bool due, int64_t quietTold) const;
    void linkAfter(OrchTask& t, const std::string& after, const std::vector<std::string>& names, const std::string& who,
                   const std::function<bool(const OrchTask&)>& eligible,
                   const std::function<void(const char*, const std::string&)>& refuse) const;  // `apres=`
    void handleBrainAnswer(OrchestratorHost& h, const std::string& text);
    void absorbAccess(OrchestratorHost& h, const Directives& d);      // @@ACCES
    void tickQuiet(OrchestratorHost& h);                              // fin de « ne pas déranger »
    bool nudgeQuiet(OrchestratorHost& h);                             // question sans équipe au travail : renvoyée une fois
    void noteStandingRules(OrchestratorHost& h);                      // @@CONSIGNE de la dernière réponse du cerveau
    void syncAccess(OrchestratorHost& h);  // fin d'objectif, et réglages du cerveau tenus à jour
    void applyBrainSwitch(OrchestratorHost& h, const Directives& d);  // @@CERVEAU (brainSelfModel)
    std::string soloAgentName(OrchestratorHost& h, const std::vector<AgentInfo>& agents);  // "" = équipe complète
    bool startSolo(OrchestratorHost& h, const std::string& agent);
    bool concludeSolo(OrchestratorHost& h);  // objectif mené à bien sans le cerveau : terminé
    bool startReview(OrchestratorHost& h, OrchTask& done);  // gros objectif fini par un agent seul : un second le relit
    bool startTeam(OrchestratorHost& h);     // premier message à l'orchestrateur
    bool autoLeadApplies() const;
    bool startAuto(OrchestratorHost& h);
    void pollLead(OrchestratorHost& h);      // réponse sur la conduite, ou délai passé
    bool assembleParts(OrchestratorHost& h);  // lots finis : un agent assemble et vérifie
    std::string unledModel() const;          // modèle des tâches sans orchestrateur, "" = réglage habituel
    void tickThinking(OrchestratorHost& h);
    void tickWorking(OrchestratorHost& h);
    void tickFinished(OrchestratorHost& h);   // discussion après la fin : une question ou une délégation la relance
    // Discussion pendant une pause : directives appliquées si la pause n'est que le plafond de cycles (c'est vous qui
    // menez), sinon gardées pour la reprise et signalées.
    void tickPaused(OrchestratorHost& h);
    // Réponse du cerveau à un message direct de l'humain (équipe au travail) : appliquée si elle contient des directives.
    bool brainChatReply(OrchestratorHost& h);
    void collectTasks(OrchestratorHost& h);   // relève les tâches terminées (quel que soit l'état du cerveau)
    void traceDoneTasks();                      // écrit les tâches finies qui ne le sont pas encore
    void traceTask(OrchTask& t, const char* state = nullptr);
    void collectStopped(OrchestratorHost& h);  // tâches interrompues (humain, @@INTERROMPRE) : relevées dès l'arrêt
    // `announce` : interruption pas encore annoncée au journal (coupée depuis la conversation de l'agent).
    void finishStopped(OrchestratorHost& h, OrchTask& t, const ParticipantStatus& st, bool announce = false);
    void applyInterrupts(OrchestratorHost& h, const Directives& d);  // @@INTERROMPRE du cerveau
    void tickIsolation(OrchestratorHost& h);  // intégrateur + résultats des intégrations (renvois, comptes rendus)
    bool isolationPaused_ = false;
    void refreshFiles(OrchestratorHost& h, OrchTask& t);  // fichiers modifiés par la tâche jusqu'ici
    // Fichiers modifiés par d'autres agents pendant la tâche `t` ("" = aucun) : ses tests ont pu porter sur du code
    // qui changeait, ou deux agents ont touché les mêmes fichiers.
    std::string concurrentEditsNote(const OrchTask& t) const;
    std::string outsideReserveNote(const OrchTask& t) const;  // « Hors des fichiers réservés : … »
    // Remises au cerveau notées au journal : marquées à la composition du message, écrites à son envoi.
    struct Delivery { std::string agent, name; int64_t doneAt = 0; std::string why; };
    std::vector<Delivery> toDeliver_;
    void noteDeliveryWait(OrchestratorHost& h);
    void logDeliveries(OrchestratorHost& h);
    std::string projectRoot_;  // dossier de travail (relevé avec les fichiers des tâches)
    void reviveTasks(OrchestratorHost& h);    // rouvre les conversations des tâches en vol ; renvoie celles interrompues
    bool sendReport(OrchestratorHost& h, bool partial);
    bool partialReportUseful(OrchestratorHost& h) const;
    bool canDispatch() const {
        return state == OrchState::Thinking || state == OrchState::Working || state == OrchState::WaitingHuman;
    }
    void trackUsage(OrchestratorHost& h);
    void refreshGrant(OrchestratorHost& h);  // accord de l'arbitre, noté au journal quand il change de plus d'un point
    double busyWeight(const std::function<ParticipantStatus(const std::string&)>& status) const;  // -1 : personne
    void dispatch(OrchestratorHost& h);
    // Arrêt ferme : cible + tolérance. Entre les deux, on termine proprement ce qui est en cours.
    bool exhausted() const { double f = budgetFraction(); return f >= 1.0 + tolerance(); }
    bool usageOk(OrchestratorHost& h);
    const char* saturatedWindow(OrchestratorHost& h);  // fenêtre à la limite (ou nullptr), sans changer d'état
    // Plafond qui met l'orchestration en pause (et qu'il faut repasser pour reprendre) : fenêtre de 5 h = plafond
    // visé moins la marge en ultra low, sinon usagePause ; semaine = weeklyPause. 0 = aucun.
    double pauseLimit(const std::string& window) const;
    // `brief` : sous un compte rendu, sans les rappels déjà donnés au départ (chaque caractère reste dans son contexte).
    std::string budgetNotes(bool brief = false) const;
    // Tâches de fond : lancement, suivi, et ce qui en est dit au cerveau (en cours, terminées).
    void startJob(OrchestratorHost& h, const JobRequest& req);
    void tickJobs(OrchestratorHost& h);
    // `running` : tâches de fond en cours (reprise après une pause) ; sinon celles terminées pas encore rapportées.
    std::string jobsSection(int64_t now, bool running) const;
    // Compte rendu complet d'une tâche enregistré dans le projet (le cerveau ne reçoit qu'un extrait).
    void saveFullReport(OrchestratorHost& h, OrchTask& t);
    // Fichiers réservés par une autre tâche en cours qui recoupent ceux de `t` : « `x` (02 Build) », "" = libre.
    std::string reservationConflict(const OrchTask& t) const;
    // Consigne préparée par l'humain (fichier _orchestrateur.suite.json) : jointe une fois au prochain message au cerveau.
    std::string preparedNote_;
    // @@POUSSER : contrôle puis envoi, commande par commande. Chaque image rejoue la suite avec les résultats déjà
    // obtenus (PublishRun) jusqu'à la première commande qui manque.
    struct PublishJob {
        bool send = false;  // envoi (sinon : préparation de la demande)
        int op = -1;
        std::vector<CommandResult> results;
    };
    struct PublishRun;
    std::unique_ptr<PublishJob> pubJob_;
    PublishRequest publish_;
    std::string publishNote_;   // détail à dire au cerveau avec son prochain message
    bool publishAwaited_ = false;  // @@ATTENDRE admis pour la publication, jusqu'au prochain message au cerveau
    bool publishWake_ = false;  // échec d'envoi, refus ou fin des tests en ligne : le réveiller s'il attend
    int ciOp_ = -1;             // `gh run list` en cours
    std::string ciOpSha_;
    int64_t ciNext_ = 0;        // pas de nouveau relevé avant cette heure
    bool ciAnnounced_ = false;  // il sait que les tests tournent
    int ciErrors_ = 0;          // relevés en erreur de suite
    bool ciNoCommit_ = false;   // `gh` sans `--commit` : tri sur `headSha`
    std::string ciSeen_;        // exécutions du relevé précédent
    void tickConfirm(OrchestratorHost& h);
    enum class ConfirmStep { Read, Fetch, Ancestor };
    int confirmOp_ = -1;        // commande git en cours pour un envoi non confirmé
    ConfirmStep confirmStep_ = ConfirmStep::Read;
    std::string confirmOnline_;  // version lue en ligne, différente de celle envoyée
    std::string confirmSha_;
    int64_t confirmNext_ = 0;
    // Dépôt GitHub cité dans les consignes et les règles : figé pour l'orchestration (cache), {dossier, « compte/dépôt »}.
    mutable std::pair<std::string, std::string> brainGh_;
    std::string brainGhRepo(const std::string& projectDir) const;
    void tickCi(OrchestratorHost& h);
    std::string publicationSection();  // lignes jointes au prochain message ; marque ce qui est transmis
    bool publishHold_ = false;  // il a redemandé la même publication sans rien d'autre : on attend l'humain
    bool publishAsked_ = false; // la préparation en cours vient d'un @@POUSSER (et non d'un réexamen)
    std::string remoteRepoName(const std::string& dir) const;
    // Dossier git de l'état en cours (celui de l'intégrateur : un changement de réglage attend la fin des agents).
    std::string gitDir(const std::string& projectDir, std::string& error) const;
    void syncRepoDir(OrchestratorHost& h);
    void beginIntegrator(OrchestratorHost& h);
    bool repoSwitchNoted_ = false;
    void startPush(OrchestratorHost& h, const std::string& reason);
    void tickPush(OrchestratorHost& h);
    void publishStart(bool send);
    void publishCancel(OrchestratorHost& h);
    void publishInspect(OrchestratorHost& h, PublishRun& run);
    void publishSend(OrchestratorHost& h, PublishRun& run);
    void publishFail(OrchestratorHost& h, PublishFailure f, const std::string& detail, const std::string& message = {});
    void publishReady(OrchestratorHost& h, PublishRequest r);  // demande prête : attend l'accord, ou part (auto)
    std::string observedCostsNote() const;  // coûts observés par modèle et effort (pour doser les délégations)
    void addBrainCost(double d) {
        d = d > 0 ? d : 0;
        spentUsd += d;
        brainSpentUsd += d;
    }
    // Comptes rendus non encore transmis + agents toujours au travail ; `partial` : d'autres agents travaillent encore.
    std::string buildReport(bool partial, int64_t now) const;
    std::string progressSection(int64_t now) const;
    void markReported();
    // @@NOUVEL_AGENT : les propositions valables deviennent des questions pour l'humain (pendingAgents) ; les autres
    // (création désactivée, plafond, nom déjà pris, fiche vide) sont refusées d'office, motif dans teamNotes_.
    std::vector<HumanQuestion> proposeAgents(OrchestratorHost& h, const std::vector<NewAgent>& list);
    // Réponse de l'humain : crée les agents acceptés ; renvoie la décision pour chaque proposition (pour le cerveau).
    std::string resolveAgentProposals(OrchestratorHost& h, const std::string& answer);
    void askHuman(OrchestratorHost& h, const std::string& rawQuestion, const std::vector<HumanQuestion>& qs,
                  const std::string& logExtra);
    // Crée les tâches d'un nouveau cycle et les envoie ; `reportFailures` : si aucune n'est valable et que personne ne
    // travaille, le compte rendu des échecs part aussitôt (sinon au prochain message au cerveau).
    bool delegate(OrchestratorHost& h, const std::vector<Delegation>& dels);  // faux : aucune tâche recevable
    // Super agents : lecture du tour d'un super agent (directives à sa sous-équipe, fin de mission), envoi des comptes
    // rendus de sous-équipe, fin de mission (sous-tâches restantes rendues au cerveau).
    void collectMission(OrchestratorHost& h, OrchTask& m, const ParticipantStatus& st);
    void pumpMissions(OrchestratorHost& h);
    void endMission(OrchestratorHost& h, OrchTask& m, const std::string& report, bool failed);
    void releaseEndedMissions(OrchestratorHost& h);
    // Envoi au super agent (rotation de contexte, outils de coordination) ; false = pas encore (récap en cours…).
    bool sendToSuper(OrchestratorHost& h, OrchTask& m, const std::string& text);
    std::string missionMessage(OrchestratorHost& h, const OrchTask& m) const;
    std::string superProtocol(OrchestratorHost& h, const SuperAgentDef& def) const;
    std::string superReport(OrchestratorHost& h, OrchTask& m, bool partial);
    SendOptions superSendOptions(const OrchTask& m, const std::string& projectDir) const;
    // Seul point d'envoi à une conversation : applique la qualité demandée (modèle, compte Claude).
    bool sendTo(OrchestratorHost& h, const std::string& convId, const std::string& text, SendOptions opt);
    // Excellence sans modèle utilisable : pause avec la raison. Vrai = rien ne doit partir.
    bool pauseIfNoQualityModel(OrchestratorHost& h);
    // Tâche tirée d'une délégation (champs communs au cerveau et aux super agents).
    static OrchTask taskFrom(const Delegation& del, int cycle);
    std::vector<OrchTask> spawned_;  // sous-tâches créées pendant un parcours de `tasks`, ajoutées après lui
    // Tâches typées (@@TACHE_LOCALE) : validées puis converties en délégations (refusées : motif au cerveau).
    void absorbLocalTasks(OrchestratorHost& h, Directives& d);
    // Mode slow : la tâche typée part-elle dans la voie locale ? (true = soumise)
    bool routeLocal(OrchestratorHost& h, OrchTask& t);
    // Ultra low : étape suivante de l'escalade. true = la tâche est prise en charge (voie locale, attente, échec) ;
    // false = elle part chez son agent Claude avec le modèle de l'étape.
    bool routeUltra(OrchestratorHost& h, OrchTask& t);
    bool submitLocalStep(OrchestratorHost& h, OrchTask& t, int attempts, bool extra);
    void escalationExhausted(OrchestratorHost& h, OrchTask& t);
    void tickPacer(OrchestratorHost& h);
    bool ultraVerifies(const OrchTask& t) const;
    int64_t lastUsageRefresh_ = 0;
    void collectLocal(OrchestratorHost& h, OrchTask& t);
    double cloudSecondsFor(const std::string& type) const;
    void recordClaudeAttempt(OrchestratorHost& h, const OrchTask& t, bool success);
    void recapTeam(OrchestratorHost& h, const std::string& why);  // fin de phase (voir recapOnPhaseEnd)
    std::map<std::string, std::pair<double, int>> cloudDurations_;  // type → (somme des durées, nombre) des tâches d'agents
    std::vector<std::string> teamNotes_;  // propositions refusées d'office, pas encore transmises au cerveau
    int taskSeq_ = 0;                     // dernier OrchTask::id attribué
    // Tâches terminées et rapportées (les plus récentes en dernier, 40 au plus) : « cycle · agent · issue · tâche ».
    // Jointes au rappel d'un cerveau neuf : un récap rédigé listait parfois en « reste à faire » ce qui était fait.
    std::deque<std::string> doneLog_;
    // Comptes d'IA constatés incapables de lancer des commandes (compte rendu vide ou sans aucun outil sur une tâche
    // qui en demandait) : écartés du routage automatique des tâches à commandes.
    std::vector<std::string> noShellAccounts_;
    std::map<std::string, uint64_t> contextWarned_;  // fichier de consignes → poids déjà signalé
    // Fichiers de consignes trop lourds (nouveaux ou nettement plus lourds depuis le dernier signalement) : note pour
    // le cerveau, "" sinon. Au départ et à chaque compte rendu.
    std::string contextFilesNote(OrchestratorHost& h);
    void scanTraces(OrchestratorHost& h, OrchTask& t);  // produit propre : traces de pilotage ajoutées par la tâche
    // Compte rendu vide : relance (sur Claude si un compte gratuit l'a rendu). Vrai si la tâche est relancée.
    bool retryEmptyReport(OrchestratorHost& h, OrchTask& t, const ParticipantStatus& st);
    // Suites conditionnelles : la tâche dont dépend `t` (nullptr = aucune ou résolue).
    const OrchTask* dependency(const OrchTask& t) const;
    void warnContext(OrchestratorHost& h, OrchTask& t, const ParticipantStatus& st);
    bool chainedFollowUp(const OrchTask& done) const;  // une suite conditionnelle part grâce à cette tâche
    void addLog(OrchestratorHost* h, const std::string& text, bool important = false);
    // Point d'écriture des frictions du moteur (les refus d'outils passent par noteRefusals).
    void friction(OrchestratorHost& h, const char* type, const std::string& actor, const std::string& target,
                  const std::string& reason, const std::string& excerpt);
    // Directive refusée, ignorée ou sans effet : dit au cerveau au prochain compte rendu, et notée.
    void refuseDirective(OrchestratorHost& h, const char* directive, const char* reason, const std::string& note);
    void pauseFrom(OrchState from, const std::string& reason, OrchestratorHost* h);
    void budgetPause(OrchestratorHost& h);
    void brainPause(OrchestratorHost& h, const std::string& note);
    std::string resumeAfterPauseMessage() const;

    OrchState resumeState_ = OrchState::Idle;
    int brainTurnsAtSend_ = 0;
    int reportsThisCycle_ = 0;  // comptes rendus déjà envoyés dans ce cycle (numérotés : « cycle 11, n° 2 »)
    // Dernier tour du cerveau déjà lu (directives appliquées ou simple discussion). -1 : à resynchroniser sans relire
    // (fichier d'une version précédente, conversation remplacée).
    int brainSeenTurns_ = -1;
    double brainCostAtSend_ = 0;
    std::string lastBrainMessage_;
    int nudges_ = 0;
    bool accessDecided_ = false;  // l'utilisateur a tranché une demande : sa réponse part sans attendre
    bool brainHumanNotified_ = false;
    bool finalRequested_ = false;
    double lastFiveHour_ = -1;
    double lastActiveAt_ = -1e18;  // dernier instant où l'orchestrateur ou un agent travaillait
    int64_t windowResetsAt_ = 0;
    // Partage entre orchestrations : recalculés, jamais enregistrés.
    double sessionGrant_ = -1, loggedGrant_ = -1, commonCeiling_ = 0, teamWeight_ = 0;
    uint64_t windowSerial_ = 0;
    std::map<std::string, int> convTasks_;  // tâches confiées par conversation (rotation)
    std::string rotationReasonFor(const ParticipantStatus& st, const std::string& convId, int64_t now,
                                  const std::string& nextModel, const std::string& nextEffort) const;
    bool brainRotating_ = false;             // récap du cerveau en cours : le message attend dans pendingBrain_
    std::string pendingBrain_;
    std::string chatRotateFrom_;             // message direct de l'humain retenu : conversation du cerveau à remplacer
    std::string brainRefresher(bool withObjective) const;      // rappel de l'objectif et de l'équipe pour un cerveau tout neuf
    std::string rulesTold_;                  // consignes permanentes telles que le cerveau les a reçues
    int64_t quietTold_ = 0;                  // fin de « ne pas déranger » annoncée au cerveau (0 = rien)
    bool rulesDue_ = false;                  // démarrage ou reprise : à joindre au prochain message
    bool quietSpent_ = false;                // relance faite, aucune tâche finie depuis
    std::set<std::string> quietNudged_;      // questions déjà renvoyées : jamais deux fois la même
    std::string rulesSeen_;                  // réponse dont les @@CONSIGNE sont déjà notées (conversation:tour)
    bool brainRefresh_ = false;              // cerveau neuf : son prochain message commence par brainRefresher()
    bool soloBrainIdle_ = false;             // un seul agent : le cerveau n'a encore rien reçu de cet objectif
    std::string soloReport_;                 // relecture en cours : compte rendu de l'agent qui a mené l'objectif
    bool openObjective_ = false;             // objectif ouvert (LeadMode::Open) : relecture quelle que soit la taille
    // Conduite automatique : choix demandé, lots en cours, questions en préparation, réponses attendues (objectif ouvert).
    enum class Lead { None, Asking, Parts, Questions, Answers } lead_ = Lead::None;
    std::string leadAgent_;   // agent choisi, pendant les questions
    std::string openNotes_;   // questions du départ et réponses de l'utilisateur, jointes à l'objectif
    std::string ledObjective() const;  // l'objectif, avec ces précisions
    void pollQuestions(OrchestratorHost& h);
    bool startAnswered(OrchestratorHost& h, const std::string& answer);  // vide : sans réponse
    int64_t leadAskedAt_ = 0;
    bool reviveOnTick_ = false;              // rechargée avec une question en attente et des tâches en vol
    bool draining_ = false;          // finishThenPause : tâches en cours relevées pendant la pause
    bool brainResend_ = false;       // suspend : le message en cours de l'orchestrateur sera renvoyé à la reprise
    bool cyclePause_ = false;        // pause due au plafond de cycles (garde-fou contre une boucle autonome)
    int pausedDirectivesTurn_ = -1;  // tour du cerveau dont les directives attendent la reprise (-1 = aucun)
    std::string pausedDirectives_;   // sa réponse, appliquée par resume()
    double allowanceOverride_ = -1;  // limite figée par « Relancer le budget » (-1 : calcul normal)
    double overrideShare_ = -1;      // niveau en vigueur lors de la relance (un autre niveau annule la limite figée)
    double costBaseline_ = 0;        // API : dépense déjà comptée avant la dernière relance
    bool teamActive(OrchestratorHost& h);
    std::string usageWindow_;  // fenêtre responsable de la pause d'usage
    int64_t limitUntil_ = 0;   // limite d'usage atteinte (refus reçu) : pas de reprise avant cette date
    // Dernier état connu du quota (pour informer le cerveau)
    double quota5h_ = -1, quota7d_ = -1;
    std::string qualityTold_;  // dernière qualité annoncée au cerveau
    double ratioAnchorUsage_ = 0, ratioAnchorCost_ = 0, ratioSeenCost_ = 0;  // début de la mesure en cours
    void archiveCost(const OrchTask& t);
    std::string paceTold_;     // dernier rythme annoncé au cerveau ("" = équilibré)
    std::string lanesNote_;  // comptes d'IA disponibles (OrchestratorHost::lanesNote), relevé avec le quota
    int64_t reset5h_ = 0, snapNow_ = 0;
    void snapshotQuota(OrchestratorHost& h);
    void beginWindow(double usage);  // nouvelle session de 5 h : budget recalculé sur ce qui reste
};

}  // namespace claude
