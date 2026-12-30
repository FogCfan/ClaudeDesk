#pragma once
// Une conversation pilotée : processus `claude -p` en stream-json bidirectionnel.
// Gère le protocole (messages, streaming, permissions, commandes de contrôle),
// le transcript affiché et les statistiques d'usage.
#include <set>
#include <utility>
#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "claude/Models.h"
#include "claude/Process.h"
#include "claude/SessionConfig.h"
#include "claude/Transcript.h"
#include "claude/UsageTracker.h"

#include "claude/Friction.h"

namespace claude {

enum class SessionState {
    Stopped,   // pas de processus (démarré au premier envoi)
    Starting,  // processus lancé, en attente d'initialisation
    Idle,      // prêt
    Busy,      // un tour est en cours
};

struct PermissionRequest {
    std::string requestId;
    std::string toolName;
    std::string toolUseId;
    std::string description;
    nlohmann::json input;
    nlohmann::json suggestions;  // permission_suggestions (règles « toujours autoriser »)
    bool isQuestion = false;     // AskUserQuestion : l'utilisateur doit choisir des réponses
};

struct SlashCommand {
    std::string name, description, argumentHint;
};

struct ModelInfo {
    std::string value, displayName, description;
    std::vector<std::string> effortLevels;
};

struct ImageAttachment {
    std::string mediaType;  // image/png…
    std::string base64;
    std::string name;
};

// Retour en arrière jusqu'avant un message : d'abord un aperçu (rien n'est touché), puis l'action.
struct Rewind {
    enum class Phase { None, Preview, Ready, Files, Conversation };
    Phase phase = Phase::None;
    size_t entry = 0;                // message visé, dans `entries`
    std::string uuid;                // son identifiant ; vide : conversation d'avant cette fonction
    bool canFiles = false;           // Claude Code sait remettre les fichiers dans leur état d'avant
    std::vector<std::string> files;  // fichiers qui changeraient
    int insertions = 0, deletions = 0;
    std::string error;               // pourquoi les fichiers ne peuvent pas être remis
    bool working() const { return phase == Phase::Files || phase == Phase::Conversation; }
};

class ClaudeSession {
public:
    ClaudeSession();
    ~ClaudeSession();

    // --- Identité / configuration (renseignées par l'application) ---
    std::string localId;          // id de la conversation dans l'espace de travail
    std::string title = "Nouvelle conversation";
    std::string claudeSessionId;  // id de session Claude Code (pour --resume)
    std::string cwd;
    SessionConfig config;
    std::string extraContext;     // contexte « cowork » injecté dans le prompt système
    std::string claudeExe;
    std::string promptDir;        // où écrire le fichier de prompt système
    std::string mediaDir;         // où garder les images échangées (aperçus dans le fil) ; vide = ne pas les garder

    // --- État observable ---
    std::vector<Entry> entries;
    SessionStats stats;
    double lastTurnCostUsd = 0;  // coût du dernier tour, même refusé ou en erreur (suivi des dépenses API)
    SessionState state = SessionState::Stopped;
    std::string statusText;       // « requête… », « réflexion… », nom de l'outil en cours
    int64_t thinkingTokens = 0;
    double turnStartTime = 0;     // secondes (horloge de l'application)
    std::deque<PermissionRequest> permissions;
    std::vector<std::string> stderrLog;
    int queuedMessages = 0;       // messages envoyés pendant un tour en cours

    // Infos remontées par le CLI
    std::vector<std::string> tools;
    std::vector<SlashCommand> commands;
    std::vector<ModelInfo> models;
    std::vector<std::string> outputStyles;
    std::vector<std::pair<std::string, std::string>> mcpServers;  // nom, statut
    std::string activeModel, activePermissionMode, cliVersion, accountPlan;

    bool dirty = false;           // modifié depuis la dernière sauvegarde
    bool restartPending = false;  // config modifiée : redémarrage au prochain tour
    // Le dernier message n'a pas été traité faute de connexion valide (cf. claude/Auth.h) ; effacé au prochain tour réussi.
    bool authFailed = false;
    // Le dernier tour a été refusé à cause du modèle (hors abonnement, inexistant) : carte « changer de modèle ».
    // Effacé au prochain tour réussi.
    ModelAccess modelRefused = ModelAccess::Unknown;
    std::string modelRefusedName;  // modèle demandé
    // Le dernier tour a été refusé : limite d'usage du compte atteinte ("five_hour" / "seven_day" ; vide sinon).
    // Le tour ne compte pas (l'orchestrateur le renverra après la réinitialisation). Effacé au prochain tour réussi.
    std::string usageLimited;
    // Le dernier tour a été refusé par la passerelle des comptes d'IA (« [ClaudeDesk] Aucun compte disponible… ») :
    // ne compte pas ; l'application bascule la conversation sur Claude et renvoie le message.
    bool providerUnavailable = false;
    std::string providerError;
    // Environnement propre au processus (compte d'IA : passerelle, jeton d'un autre abonnement…), demandé à chaque
    // démarrage du processus. Vide = environnement commun (facturation Claude par défaut).
    std::function<std::vector<EnvOverride>(ClaudeSession&)> envProvider;
    std::string accountLabel;  // compte qui sert la conversation (affichage), renseigné par l'application

    // Callbacks (optionnels)
    std::function<void(const nlohmann::json&)> onRateLimit;
    std::function<void(ClaudeSession&)> onTurnFinished;
    std::function<void(ClaudeSession&)> onAuthError;  // tour refusé : pas (ou plus) connecté
    std::function<void(ClaudeSession&)> onModelRefused;  // tour refusé à cause du modèle (voir modelRefused)
    std::function<void(ClaudeSession&)> onProviderUnavailable;  // voir providerUnavailable
    std::function<void(ClaudeSession&)> onUsageLimit;    // tour refusé : limite d'usage atteinte (voir usageLimited)
    // Un vrai modèle a répondu (identifiant résolu, ex. claude-opus-5-5) : l'accès est confirmé.
    std::function<void(ClaudeSession&, const std::string&)> onModelAnswered;

    // --- Actions ---
    void send(const std::string& text, const std::vector<ImageAttachment>& images = {});
    // Message automatique lu DANS le tour en cours (au retour de l'outil qui tourne). false = rien n'est parti.
    bool steer(const std::string& text);
    bool toolRunning() const;
    std::vector<std::string> pendingMessages() const;  // identifiants des messages pas encore lus
    void interrupt();
    // Interruptions envoyées depuis l'ouverture de la session (l'orchestrateur y reconnaît une tâche coupée à la main).
    int interruptCount = 0;
    void setModel(const std::string& model);
    void setPermissionMode(const std::string& mode);
    // Applique une nouvelle configuration ; redémarre le processus (avec --resume) si besoin.
    void applyConfig(const SessionConfig& cfg);
    void respondPermission(const std::string& requestId, bool allow, const std::string& denyMessage = {},
                           const nlohmann::json& updatedInput = nullptr, bool alwaysAllow = false);
    // Arrêt du processus. wait=false : l'arrêt (jusqu'à quelques secondes si le CLI traîne) se fait dans un fil
    // d'arrière-plan — l'interface n'attend pas ; joinBackgroundStops() les attend tous (fermeture de l'appli).
    void stop(bool wait = true);
    static void joinBackgroundStops();
    void restart();               // arrêt + reprise (--resume) au prochain envoi
    // Renvoie le dernier message (après une reconnexion) dans un processus neuf, sans le répéter dans le fil.
    bool resendLast(const std::string& note = "Message renvoyé après la reconnexion.");
    void addSystemNote(const std::string& text, bool error = false);
    // Retour en arrière avant le message `entry` (de l'utilisateur). previewRewind demande ce qui changerait, sans rien
    // toucher ; applyRewind remet les fichiers (si demandé et possible), puis retire ce message et la suite du fil.
    // Les fichiers modifiés par une commande ne sont pas suivis par Claude Code. Session au repos seulement.
    bool previewRewind(size_t entry);
    bool applyRewind(bool files);
    void cancelRewind();  // sans effet une fois l'action lancée
    const Rewind& rewind() const { return rewind_; }
    // Fin de l'action : texte du message retiré. En cas d'échec, `error` est renseigné et le fil n'a pas changé.
    std::function<void(ClaudeSession&, const std::string& text, const std::string& error)> onRewound;

    // À appeler à chaque image : lit les sorties du processus et met à jour l'état.
    void update(double now);
    bool processRunning() const;

    // Traite une ligne JSON du CLI (public pour les tests).
    void handleLine(const std::string& line, double now = 0);
    // Outils et commandes refusés depuis le dernier appel.
    std::vector<ToolRefusal> takeRefusals() { return std::exchange(refusals_, {}); }

    // --- Persistance (format ClaudeDesk) ---
    nlohmann::json toJson() const;
    void fromJson(const nlohmann::json& j);

private:
    // Un refus par appel d'outil (le flux puis le message final le signalent) ; questions et sortie du plan exclues.
    const std::string& permissionModeNow() const {
        return activePermissionMode.empty() ? config.permissionMode : activePermissionMode;
    }
    void noteRefusal(const std::string& toolUseId, const std::string& tool, const std::string& reason,
                     const nlohmann::json& input);
    std::vector<ToolRefusal> refusals_;
    std::set<std::string> refusedIds_;
    bool startProcess();
    void forgetProcessTurn();
    void writeJson(const nlohmann::json& j);
    // Message écrit pendant un tour : gardé jusqu'à ce que la CLI le dise lu (command_lifecycle).
    void writeMidTurn(nlohmann::json msg, bool automatic);
    void messageTaken(const std::string& uuid);
    std::string sendControl(const std::string& subtype, nlohmann::json extra = nlohmann::json::object());
    void rewindRequest(const std::string& subtype, nlohmann::json extra);  // attend l'initialisation si besoin
    void rewindAnswer(bool ok, const nlohmann::json& resp, const std::string& error);
    void rewindFinish(const std::string& error, bool keepSession);
    Rewind rewind_;
    std::string rewindId_;                                    // commande de contrôle en cours
    std::pair<std::string, nlohmann::json> rewindQueued_;     // à envoyer dès que Claude Code est prêt
    double rewindSince_ = 0;
    void flushPendingSends();
    static nlohmann::json userMessage(const std::string& text, const std::vector<ImageAttachment>& images);

    void handleAssistant(const nlohmann::json& msg, const std::string& parent);
    void handleUser(const nlohmann::json& msg, const std::string& parent);
    void handleStreamEvent(const nlohmann::json& ev, const std::string& parent);
    void handleControlRequest(const nlohmann::json& j);
    void handleControlResponse(const nlohmann::json& j);
    void handleResult(const nlohmann::json& j, double now);
    void handleInit(const nlohmann::json& j);
    Entry* findTool(const std::string& toolUseId);

    std::unique_ptr<Process> process_;
    std::vector<nlohmann::json> pendingSends_;  // messages en attente du démarrage
    int controlCounter_ = 0;
    std::string initRequestId_;
    double lastProcessCost_ = 0;   // total_cost_usd est cumulatif par processus
    std::string lastUsageMsgId_;   // un message assistant arrive en plusieurs événements (un par bloc)
    std::set<std::string> toolUseIdsCounted_;  // outils du fil principal déjà comptés (stats.toolCalls)
    bool sawInit_ = false;
    bool triedResume_ = false;
    std::string lastUserText_;     // pour relancer sans --resume si la session est introuvable
    struct MidTurn {
        std::string uuid;
        bool automatic;  // rappel de steer : annulé par une interruption
    };
    std::vector<MidTurn> midTurn_;
    bool lifecycleSeen_ = false;  // la CLI suit les messages : sans cela, pas de steer
    std::vector<ImageAttachment> lastUserImages_;
    int streamingEntry_ = -1;      // index de l'entrée en cours de streaming
    double lastNow_ = 0;
    bool freshPrompt_ = false;     // prompt système modifié : ne pas réutiliser l'instantané
    ModelAccess modelErrorPending_ = ModelAccess::Unknown;  // message assistant « modèle refusé », résultat à venir
    bool authErrorPending_ = false;  // message assistant « authentication_failed » reçu, résultat à venir
    std::string limitPending_;       // message assistant « limite d'usage atteinte » reçu (fenêtre), résultat à venir
    std::string limitText_;          // son texte (« resets 8:30am… »)
};

const char* stateLabel(SessionState s);

}  // namespace claude
