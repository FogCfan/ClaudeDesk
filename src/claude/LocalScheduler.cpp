#include "claude/LocalScheduler.h"

#include <algorithm>

#include <nlohmann/json.hpp>

namespace claude {

// --- File du GPU --------------------------------------------------------------------------------------------------
void LocalScheduler::enqueue(const std::string& id, const std::string& taskType, int64_t now) {
    if (running_.count(id) || isQueued(id)) return;
    queue_.push_back({id, taskType, now, 0});
}

bool LocalScheduler::isQueued(const std::string& id) const {
    return std::any_of(queue_.begin(), queue_.end(), [&](const Job& j) { return j.id == id; });
}

int LocalScheduler::positionOf(const std::string& id) const {
    for (size_t i = 0; i < queue_.size(); ++i)
        if (queue_[i].id == id) return (int)i;
    return -1;
}

bool LocalScheduler::tryStart(const std::string& id, int64_t now) {
    if (running_.count(id)) return true;
    if ((int)running_.size() >= maxConcurrency_) return false;
    if (queue_.empty() || queue_.front().id != id) return false;
    Job j = queue_.front();
    queue_.pop_front();
    j.startedAt = now;
    running_[id] = j;
    return true;
}

void LocalScheduler::finish(const std::string& id, int64_t now, bool measure) {
    auto it = running_.find(id);
    if (it == running_.end()) {
        remove(id);
        return;
    }
    if (measure) {
        double d = std::max<double>(1.0, (double)(now - it->second.startedAt));
        const std::string& t = it->second.type;
        int n = ++samples_[t];
        // Moyenne simple sur les premières mesures, puis glissante (poids 0,3 pour la plus récente).
        avg_[t] = n == 1 ? d : (n <= 3 ? avg_[t] + (d - avg_[t]) / n : 0.7 * avg_[t] + 0.3 * d);
    }
    running_.erase(it);
}

void LocalScheduler::remove(const std::string& id) {
    queue_.erase(std::remove_if(queue_.begin(), queue_.end(), [&](const Job& j) { return j.id == id; }), queue_.end());
}

double LocalScheduler::estimatedDuration(const std::string& taskType) const {
    if (auto it = avg_.find(taskType); it != avg_.end()) return it->second;
    if (auto it = prior_.find(taskType); it != prior_.end()) return it->second;
    return 300.0;
}

double LocalScheduler::estimatedWait(int64_t now) const {
    // Travail restant total, réparti sur les places : approximation suffisante pour une ou deux places.
    double work = 0;
    for (auto& [id, j] : running_) work += std::max(0.0, estimatedDuration(j.type) - (double)(now - j.startedAt));
    for (auto& j : queue_) work += estimatedDuration(j.type);
    int freeSlots = maxConcurrency_ - (int)running_.size();
    if (freeSlots > 0 && queue_.empty()) return 0.0;
    return work / maxConcurrency_;
}

// --- Serveur local ------------------------------------------------------------------------------------------------
const char* localServerStateLabel(LocalServerState s) {
    switch (s) {
        case LocalServerState::Checking: return "vérification";
        case LocalServerState::Starting: return "démarrage";
        case LocalServerState::Ready: return "prêt";
        case LocalServerState::Down: return "indisponible";
        default: return "inconnu";
    }
}

void LocalServer::startCheck(int64_t now) {
    lastCheck_ = now;
    request_ = http_.start("GET", settings.healthUrl, "", 5000);
    if (state_ != LocalServerState::Starting) state_ = LocalServerState::Checking;
}

void LocalServer::ensureUp(int64_t now) {
    wanted_ = true;
    if (request_ != 0 || state_ == LocalServerState::Starting || state_ == LocalServerState::Ready) return;
    launched_ = false;
    message_ = "vérification du serveur local…";
    startCheck(now);
}

void LocalServer::reportFailure(int64_t now) {
    if (state_ == LocalServerState::Ready) {
        state_ = LocalServerState::Checking;
        message_ = "le serveur local ne répond plus : nouvelle vérification…";
        launched_ = false;
        if (request_ == 0) startCheck(now);
    }
}

void LocalServer::tick(int64_t now) {
    if (request_ != 0) {
        HttpResponse r;
        if (!http_.poll(request_, r)) return;
        request_ = 0;
        // llama-server : 200 {"status":"ok"} une fois prêt ; 503 pendant le chargement du modèle.
        bool ok = r.ok();
        if (ok) {
            auto j = nlohmann::json::parse(r.body, nullptr, false);
            if (j.is_object() && j.contains("status") && j["status"] != "ok") ok = false;
        }
        if (ok) {
            state_ = LocalServerState::Ready;
            message_ = "serveur local prêt (" + settings.model + ")";
            return;
        }
        const bool alive = r.error.empty();  // il répond, mais n'est pas prêt (chargement)
        if (state_ == LocalServerState::Starting) {
            if (now - startedAt_ > startTimeoutSeconds) {
                state_ = LocalServerState::Down;
                message_ = "serveur local toujours indisponible " + std::to_string(startTimeoutSeconds) +
                           " s après son lancement" + (r.error.empty() ? "" : " (" + r.error + ")");
            } else {
                message_ = alive ? "modèle en chargement…" : "démarrage du serveur local…";
            }
            return;
        }
        if (alive) {  // chargement en cours (lancé ailleurs) : on attend comme pour un démarrage
            state_ = LocalServerState::Starting;
            startedAt_ = now;
            message_ = "modèle en chargement…";
            return;
        }
        if (!launched_ && wanted_ && !settings.startScript.empty()) {
            std::string err;
            launched_ = true;
            if (launch_ && launch_(settings.startScript, err)) {
                state_ = LocalServerState::Starting;
                startedAt_ = now;
                message_ = "démarrage du serveur local (" + settings.startScript + ")…";
            } else {
                state_ = LocalServerState::Down;
                message_ = "lancement du serveur local impossible" + (err.empty() ? std::string() : " : " + err);
            }
            return;
        }
        state_ = LocalServerState::Down;
        message_ = settings.startScript.empty()
                       ? "serveur local injoignable (" + r.error + ") et aucun script de démarrage configuré"
                       : "serveur local injoignable (" + r.error + ")";
        return;
    }
    if (state_ == LocalServerState::Starting && now - lastCheck_ >= pollSeconds) startCheck(now);
    else if (state_ == LocalServerState::Ready && now - lastCheck_ >= recheckSeconds) startCheck(now);
}

LocalFallback localDownFallback(const LocalModesSettings& s, const std::string& reason) {
    LocalFallback f;
    std::string target;
    if (s.mode == EconomyMode::UltraLow) {
        const std::string& fb = s.ultraLow.fallbackIfLocalDown;
        if (fb.empty() || fb == "default_routing") f.defaultRouting = true;
        else f.model = fb;
    } else {
        const std::string& fb = s.slow.fallbackIfLocalDown;
        if (fb.empty() || fb == "default_routing") f.defaultRouting = true;
        else f.model = fb;
    }
    target = f.defaultRouting ? "routage habituel" : "modèle « " + f.model + " »";
    f.warning = "⚠ Serveur local indisponible" + (reason.empty() ? std::string() : " (" + reason + ")") +
                " : les tâches locales passent au " + target + ".";
    return f;
}

}  // namespace claude
