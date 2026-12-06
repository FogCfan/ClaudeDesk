#pragma once
// Faux transport HTTP pour les tests des modes locaux : réponses scriptées, requêtes enregistrées, aucune socket.
#include <deque>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "claude/LocalHttp.h"
#include "claude/Verifier.h"

struct FakeRequest {
    std::string method, url, body;
};

class FakeHttp : public claude::HttpTransport {
public:
    // Répondeur : reçoit la requête, renvoie la réponse. Par défaut : les réponses de `queue` dans l'ordre, sinon une
    // erreur « connexion refusée ».
    std::function<claude::HttpResponse(const FakeRequest&)> responder;
    std::deque<claude::HttpResponse> queue;
    std::vector<FakeRequest> requests;
    int pollsBeforeDone = 0;  // nombre de poll() « pas encore » avant la réponse (requête en cours)

    int start(const std::string& method, const std::string& url, const std::string& body, int) override {
        int id = next_++;
        requests.push_back({method, url, body});
        pending_[id] = {requests.back(), pollsBeforeDone};
        return id;
    }
    bool poll(int id, claude::HttpResponse& out) override {
        auto it = pending_.find(id);
        if (it == pending_.end()) return false;
        if (it->second.wait-- > 0) return false;
        out = respond(it->second.req);
        pending_.erase(it);
        return true;
    }
    void cancel(int id) override { pending_.erase(id); }
    int pending() const { return (int)pending_.size(); }

    static claude::HttpResponse ok(const std::string& body, int status = 200) {
        claude::HttpResponse r;
        r.status = status;
        r.body = body;
        return r;
    }
    static claude::HttpResponse refused() {
        claude::HttpResponse r;
        r.error = "connexion refusée (127.0.0.1:8080)";
        return r;
    }

private:
    struct Pending {
        FakeRequest req;
        int wait = 0;
    };
    claude::HttpResponse respond(const FakeRequest& r) {
        if (responder) return responder(r);
        if (!queue.empty()) {
            claude::HttpResponse x = queue.front();
            queue.pop_front();
            return x;
        }
        return refused();
    }
    std::map<int, Pending> pending_;
    int next_ = 1;
};

// Faux exécutant de commandes (vérification) : `answer` reçoit la commande complète (« ctest --test-dir … »).
class FakeCommands : public claude::CommandRunner {
public:
    std::function<claude::CommandResult(const std::string&)> answer;
    std::vector<std::string> commands;
    int start(const std::string& exe, const std::vector<std::string>& args, const std::string&, int) override {
        std::string c = exe;
        for (auto& a : args) c += " " + a;
        commands.push_back(c);
        pending_[next_] = c;
        return next_++;
    }
    bool poll(int id, claude::CommandResult& out) override {
        auto it = pending_.find(id);
        if (it == pending_.end()) return false;
        out = answer ? answer(it->second) : claude::CommandResult{0, "", "", 0};
        pending_.erase(it);
        return true;
    }
    void cancel(int) override {}

private:
    std::map<int, std::string> pending_;
    int next_ = 1;
};
