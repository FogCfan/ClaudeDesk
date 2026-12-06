#pragma once
// Voie locale des modes d'économie : file d'attente unique du GPU (LocalScheduler) et cycle de vie du serveur
// llama-server (LocalServer : santé, démarrage par script, indisponibilité → bascule du mode).
// Logique pure, pas à pas (tick), sans SDL : le temps est fourni par l'appelant (secondes Unix).
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <string>

#include "claude/LocalHttp.h"
#include "claude/LocalModes.h"

namespace claude {

// --- File du GPU --------------------------------------------------------------------------------------------------
// Un seul consommateur du serveur local : aucune requête au-delà de maxConcurrency. Les durées observées par type de
// tâche (moyenne glissante) donnent l'attente estimée, utilisée par le mode slow (durée locale, file comprise).
class LocalScheduler {
public:
    explicit LocalScheduler(int maxConcurrency = 1) : maxConcurrency_(maxConcurrency < 1 ? 1 : maxConcurrency) {}
    void setMaxConcurrency(int n) { maxConcurrency_ = n < 1 ? 1 : n; }
    int maxConcurrency() const { return maxConcurrency_; }

    // Met une tâche en file (id unique ; une tâche déjà connue est ignorée).
    void enqueue(const std::string& id, const std::string& taskType, int64_t now);
    // Vrai si la tâche peut démarrer maintenant : une place est libre et elle est la première de la file.
    // Elle passe alors dans les tâches en cours.
    bool tryStart(const std::string& id, int64_t now);
    // Tâche terminée (ou abandonnée) : libère sa place ; `measure` = sa durée compte dans les estimations.
    void finish(const std::string& id, int64_t now, bool measure = true);
    void remove(const std::string& id);  // retirée de la file sans avoir tourné

    bool isRunning(const std::string& id) const { return running_.count(id) > 0; }
    bool isQueued(const std::string& id) const;
    int running() const { return (int)running_.size(); }
    int queued() const { return (int)queue_.size(); }
    int positionOf(const std::string& id) const;  // 0 = prochaine à partir ; -1 = pas en file

    // Durée estimée d'une tâche de ce type sur le serveur local (secondes) : moyenne glissante observée, sinon un a
    // priori (benchmark de la partie A), sinon 300 s.
    double estimatedDuration(const std::string& taskType) const;
    void setPrior(const std::string& taskType, double seconds) { prior_[taskType] = seconds; }
    // Attente estimée avant qu'une NOUVELLE tâche puisse démarrer (secondes) : reste des tâches en cours et file.
    double estimatedWait(int64_t now) const;

private:
    struct Job {
        std::string id, type;
        int64_t enqueuedAt = 0, startedAt = 0;
    };
    int maxConcurrency_;
    std::deque<Job> queue_;
    std::map<std::string, Job> running_;
    std::map<std::string, double> avg_;    // moyenne glissante par type
    std::map<std::string, int> samples_;
    std::map<std::string, double> prior_;
};

// --- Serveur local ------------------------------------------------------------------------------------------------
enum class LocalServerState {
    Unknown,   // jamais vérifié
    Checking,  // requête de santé en cours
    Starting,  // script de démarrage lancé : le modèle se charge
    Ready,     // /health répond « ok »
    Down,      // indisponible (pas de script, échec du lancement, délai dépassé)
};
const char* localServerStateLabel(LocalServerState s);

class LocalServer {
public:
    // `launch` : lance le script de démarrage, détaché (launchDetached dans l'appli, faux dans les tests).
    using Launcher = std::function<bool(const std::string& script, std::string& error)>;

    LocalServer(HttpTransport& http, Launcher launch) : http_(http), launch_(std::move(launch)) {}

    LocalLlmSettings settings;
    int startTimeoutSeconds = 240;  // chargement du modèle (Qwen3.8-27B : ~60 s ; marge pour un disque froid)
    int recheckSeconds = 60;        // contrôle périodique quand tout va bien
    int pollSeconds = 2;            // pendant le démarrage

    // Demande que le serveur soit disponible (au démarrage d'un run slow / ultra low) : vérifie, puis lance le script
    // si besoin. Sans effet si une vérification ou un démarrage est déjà en cours.
    void ensureUp(int64_t now);
    // Un appel au serveur vient d'échouer (connexion refusée…) : nouvelle vérification au prochain tick.
    void reportFailure(int64_t now);
    void tick(int64_t now);

    LocalServerState state() const { return state_; }
    bool ready() const { return state_ == LocalServerState::Ready; }
    bool down() const { return state_ == LocalServerState::Down; }
    const std::string& message() const { return message_; }  // dernier état lisible (« modèle en chargement… »)
    bool launched() const { return launched_; }

private:
    void startCheck(int64_t now);
    HttpTransport& http_;
    Launcher launch_;
    LocalServerState state_ = LocalServerState::Unknown;
    std::string message_;
    int request_ = 0;           // requête de santé en cours (0 = aucune)
    bool launched_ = false;     // script lancé pour ce démarrage
    bool wanted_ = false;       // ensureUp demandé
    int64_t startedAt_ = 0;     // lancement du script
    int64_t lastCheck_ = 0;
};

// Que faire quand le serveur local est indisponible : routage habituel (slow) ou un modèle Claude (ultra low).
struct LocalFallback {
    bool defaultRouting = false;  // la tâche suit le routage habituel de ClaudeDesk
    std::string model;            // sinon ce modèle Claude
    std::string warning;          // message pour l'utilisateur (journal de l'orchestrateur)
};
LocalFallback localDownFallback(const LocalModesSettings& s, const std::string& reason);

}  // namespace claude
