// Essai sans souris : « --scenario <fichier.json> » joue une liste d'étapes, l'une après l'autre, par les mêmes
// fonctions que les boutons (orchLaunch, orchAnswer). Chaque résultat est écrit dans <fichier>.journal (une ligne
// JSON par étape). Réservé à une instance isolée (--data-dir et --workspace obligatoires).
//   {"attendre":"<projet>", "jusqua":"question"|"termine"|"travail"|"actif"|"pause"|"usage"|"autorisation"|"integre"}
//                                      (« integre » : terminée ET toutes ses tâches relevées, fusions comprises)
//   {"pause":<secondes>}
//   {"lancer":"<projet>", "objectif":"…", "budget":{"part":0.35,"plafond":0.8,"cycles":7,"parallele":2}}
//   {"repondre":"<projet>", "texte":"…"}
//   {"reprendre":"<projet>"}           sans effet si elle travaille déjà
//   {"pauser":"<projet>"}
//   {"demandes":true}                  autorisations en attente, projet par projet
//   {"autoriser":"<projet>"}           accepte celles de ce projet seulement
// « lancer » accepte aussi "reglages": {"isolation":true, "verification":"…", "autorisations":"ask"}.
//   {"fin":true}                       quitte l'application
// Vrais clics (build Debug, voir ClickProbe.h) ; « delai » (secondes, 5 par défaut) borne chaque attente :
//   {"cliquer":"<libellé>", "dans":"<fenêtre>", "rang":2}      « echec":"grisé" : l'étape réussit si le clic échoue ainsi
//   {"saisir":"texte"}   {"touche":"Escape"|"Ctrl+K"}   {"capture":"<chemin.bmp>"}
//   {"voir":"<libellé>"}   {"absent":"<libellé>"}
#include <algorithm>
#include <fstream>

#include <imgui.h>
#include <nlohmann/json.hpp>

#include "app/App.h"
#include "app/ClickProbe.h"
#include "app/DashModel.h"
#include "util/Paths.h"
#include "util/Strings.h"
#include "workspace/Workspace.h"

namespace app {

using nlohmann::json;

void App::tickScenario() {
    if (optScenario_.empty()) return;
    const std::string journal = optScenario_ + ".journal";
    auto note = [&](json line) {
        line["etape"] = scenarioStep_;
        std::ofstream(util::pathFromUtf8(journal), std::ios::app) << line.dump() << "\n";
    };
    auto stop = [&](const std::string& why) {
        note({{"erreur", why}});
        optScenario_.clear();
        running_ = false;
    };
    if (optDataDir_.empty() || optWorkspace_.empty()) return stop("--data-dir et --workspace obligatoires");
    ImGui::SetCurrentContext(mainCtx_);
    probe::enable();

    std::string txt;
    if (!util::readFile(util::pathFromUtf8(optScenario_), txt)) return stop("scénario illisible");
    const json steps = json::parse(txt, nullptr, false);
    if (!steps.is_array()) return stop("scénario : un tableau d'étapes est attendu");
    if (scenarioStep_ >= (int)steps.size()) return;
    const json& s = steps[scenarioStep_];
    if (!s.is_object()) return stop("étape illisible");
    if (scenarioSince_ < 0) scenarioSince_ = now_;

    auto idOf = [&](const std::string& name) {
        for (auto& p : workspace_.projects())
            if (p->name == name) return util::pathToUtf8(p->path);
        return std::string();
    };
    auto summaries = [&] {
        json all = json::array();
        for (const OrchSummary& o : orchList())
            all.push_back({{"projet", o.name}, {"etat", (int)o.state}, {"actif", o.active}, {"affiche", o.shown},
                           {"travail", o.working}, {"questions", o.questions}, {"cycle", o.cycle}, {"pause", o.pauseReason}});
        return all;
    };
    auto next = [&] { ++scenarioStep_, scenarioSince_ = -1, probe::reset(); };
    // Demandes d'autorisation des conversations d'un projet : {qui, outil, commande}.
    auto requestsOf = [&](const std::string& id) {
        json reqs = json::array();
        if (const claude::OrchRun* run = orchRuns_.find(id))
            for (auto& [oc, who] : orchestrationConversations(*run))
                for (auto& p : oc->session->permissions)
                    reqs.push_back({{"qui", who}, {"outil", p.toolName}, {"commande", p.input.value("command", std::string())}});
        return reqs;
    };
    auto allRequests = [&] {
        json all = json::object();
        for (const OrchSummary& o : orchList()) all[o.name] = requestsOf(o.id);
        return all;
    };

    if (s.contains("pause")) {
        if (now_ - scenarioSince_ >= s.value("pause", 0.0)) next();
        return;
    }
    if (s.contains("fin")) {
        note({{"fin", true}, {"orchestrations", summaries()}});
        next();
        running_ = false;
        return;
    }
    if (s.contains("attendre")) {
        const std::string name = s.value("attendre", std::string()), until = s.value("jusqua", std::string("termine"));
        const std::string id = idOf(name);
        for (const OrchSummary& o : orchList()) {
            if (o.id != id) continue;
            const claude::Orchestrator* engine = orchEngine(id);
            const bool integrated = engine && o.state == claude::OrchState::Finished &&
                                    std::all_of(engine->tasks.begin(), engine->tasks.end(),
                                                [](const claude::OrchTask& t) { return t.done; });
            const bool met = until == "integre"   ? integrated
                             : until == "question"  ? o.questions > 0
                             : until == "travail" ? o.working > 0
                             : until == "actif"   ? o.active
                             : until == "pause"   ? o.state == claude::OrchState::Paused
                             : until == "usage"   ? o.state == claude::OrchState::UsagePause
                             : until == "autorisation" ? o.approvals > 0
                                                  : o.state == claude::OrchState::Finished;
            if (met) {
                note({{"attendre", name}, {"jusqua", until}, {"ok", true}, {"orchestrations", summaries()}});
                return next();
            }
        }
        if (now_ - scenarioSince_ > 90) stop("attente dépassée : " + name + " " + until + " " + summaries().dump());
        return;
    }
    if (s.contains("lancer")) {
        const std::string name = s.value("lancer", std::string()), id = idOf(name);
        DelegateDraft draft;
        const DelegateDraft* budget = nullptr;
        if (s.contains("budget") && orchLoad(id)) {
            const json& b = s["budget"];
            claude::OrchestratorSettings set = orch_->settings;
            set.sessionShare = b.value("part", set.sessionShare);
            set.usagePause = b.value("plafond", set.usagePause);
            set.maxCycles = b.value("cycles", set.maxCycles);
            set.maxParallel = b.value("parallele", set.maxParallel);
            draft.custom = true;
            draft.budget = set;
            budget = &draft;
        }
        if (s.contains("reglages") && orchLoad(id)) {
            if (claude::Orchestrator* o = orchEngine(id)) {
                const json& r = s["reglages"];
                o->settings.isolation.enabled = r.value("isolation", o->settings.isolation.enabled);
                o->settings.isolation.verifyCommand = r.value("verification", o->settings.isolation.verifyCommand);
                o->settings.agentApprovals = r.value("autorisations", o->settings.agentApprovals);
                o->changed = true;
            }
        }
        const OrchVerdict v = orchLaunch(id, s.value("objectif", std::string()), budget);
        note({{"lancer", name}, {"ok", v.ok}, {"raison", v.reason}, {"orchestrations", summaries()}});
        return next();
    }
    if (s.contains("repondre")) {
        const std::string name = s.value("repondre", std::string()), id = idOf(name);
        claude::Orchestrator* o = orchEngine(id);
        const OrchVerdict v = o ? orchAnswer(id, o->questionSeq, s.value("texte", std::string()))
                                : OrchVerdict{false, "orchestration non chargée", {}};
        // Cerveau encore occupé : on retente à l'image suivante.
        if (!v.ok && o && now_ - scenarioSince_ < 30) return;
        note({{"repondre", name}, {"ok", v.ok}, {"raison", v.reason}});
        return next();
    }
    if (s.contains("reprendre")) {
        const std::string name = s.value("reprendre", std::string()), id = idOf(name);
        claude::Orchestrator* o = orchEngine(id);
        const OrchVerdict v = o && o->running() ? OrchVerdict{true, "déjà au travail", {}} : orchResume(id);
        note({{"reprendre", name}, {"ok", v.ok}, {"raison", v.reason}, {"orchestrations", summaries()}});
        return next();
    }
    if (s.contains("pauser")) {
        const std::string name = s.value("pauser", std::string());
        orchPause(idOf(name), {});
        note({{"pauser", name}, {"orchestrations", summaries()}});
        return next();
    }
    if (s.contains("demandes")) {
        note({{"demandes", allRequests()}, {"orchestrations", summaries()}});
        return next();
    }
    if (s.contains("autoriser")) {
        const std::string name = s.value("autoriser", std::string());
        int count = 0;
        if (const claude::OrchRun* run = orchRuns_.find(idOf(name)))
            for (auto& [oc, who] : orchestrationConversations(*run)) {
                const auto reqs = oc->session->permissions;  // répondre retire la demande de la liste
                for (auto& p : reqs) answerRequest(*oc, p.requestId, true), ++count;
            }
        note({{"autoriser", name}, {"acceptees", count}, {"demandes", allRequests()}});
        return next();
    }
    const bool timedOut = now_ - scenarioSince_ >= s.value("delai", 5.0);
    auto target = [&](const char* key) {
        return probe::Target{s.value(key, std::string()), s.value("dans", std::string()), s.value("rang", 1)};
    };
    auto finish = [&](const probe::Result& r) {
        if (!r.done) return;
        // « echec » : un clic qui DOIT échouer, pour la raison donnée.
        if (const std::string expected = s.value("echec", std::string()); !expected.empty()) {
            if (r.error.find(expected) == std::string::npos)
                return stop("échec attendu (" + expected + "), obtenu : " + (r.error.empty() ? "réussite" : r.error));
            note({{"echec attendu", r.error}});
            return next();
        }
        if (!r.error.empty()) return stop(s.dump() + " : " + r.error);
        note({{"ok", s}});
        next();
    };
    if (s.contains("cliquer")) return finish(probe::click(target("cliquer"), timedOut));
    if (s.contains("voir")) return finish(probe::see(target("voir"), true, timedOut));
    if (s.contains("absent")) return finish(probe::see(target("absent"), false, timedOut));
    if (s.contains("saisir")) return finish(probe::type(s.value("saisir", std::string()), timedOut));
    if (s.contains("touche")) return finish(probe::key(s.value("touche", std::string())));
    if (s.contains("capture")) {
        probe::requestCapture(s.value("capture", std::string()));
        note({{"ok", s}});
        return next();
    }
    stop("étape inconnue : " + s.dump());
}

}  // namespace app
