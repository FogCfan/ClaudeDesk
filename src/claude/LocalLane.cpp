#include "claude/LocalLane.h"

#include <algorithm>
#include <cstdio>

#include "util/Paths.h"
#include "util/Strings.h"

namespace claude {

namespace {

std::string fmt0(double v) {
    char b[32];
    std::snprintf(b, sizeof b, "%.0f", v);
    return b;
}

bool wantsCheck(const VerificationSettings& v, const char* name) {
    return std::find(v.checks.begin(), v.checks.end(), name) != v.checks.end();
}

}  // namespace

LocalLane::LocalLane(LaneDeps deps, LocalLlmSettings llm, VerificationSettings verification)
    : d_(std::move(deps)), llm_(std::move(llm)), verification_(std::move(verification)) {}

LocalLane::~LocalLane() {
    for (auto& [id, j] : jobs_) {
        if (j.worker) j.worker->cancel();
        if (j.verifier) j.verifier->cancel();
        if (j.reviewCall && d_.reviewer) d_.reviewer->cancel(j.reviewCall);
    }
}

void LocalLane::submit(const std::string& id, LaneTask task, int64_t now) {
    if (jobs_.count(id)) return;
    Job& j = jobs_[id];
    j.task = std::move(task);
    if (j.task.spec.frozen.empty()) j.task.spec.frozen = verification_.frozenPaths;
    j.start = now;
    j.frozenBefore = j.task.frozenBefore.empty() ? hashFrozen(j.task.projectDir, j.task.spec.frozen) : j.task.frozenBefore;
    for (auto& w : j.task.spec.write) {
        std::string c;
        util::readFile(util::pathFromUtf8(j.task.projectDir) / util::pathFromUtf8(w), c);
        j.originals.push_back({w, c});
    }
    j.out.report.taskId = j.task.spec.id;
    j.out.report.model = llm_.model;
    j.usageBefore = d_.usage ? d_.usage() : -1;
    d_.scheduler->enqueue(id, j.task.spec.type, now);
    d_.server->ensureUp(now);
}

void LocalLane::submitVerify(const std::string& id, LaneTask task, int64_t now) {
    if (jobs_.count(id)) return;
    Job& j = jobs_[id];
    j.task = std::move(task);
    j.verifyOnly = true;
    if (j.task.spec.frozen.empty()) j.task.spec.frozen = verification_.frozenPaths;
    j.start = j.attemptStart = now;
    j.attempt = 1;
    j.task.maxAttempts = 1;
    j.task.reviewer.clear();
    j.frozenBefore = j.task.frozenBefore.empty() ? hashFrozen(j.task.projectDir, j.task.spec.frozen) : j.task.frozenBefore;
    j.out.report.taskId = j.task.spec.id;  // fichiers modifiés : relevés par l'orchestrateur dans la conversation
    startVerification(j);
}

void LocalLane::startVerification(Job& j) {
    VerifyRequest req = verifyTemplate;
    req.projectDir = j.task.projectDir;
    req.frozenPaths = j.task.spec.frozen;
    req.frozenBefore = j.frozenBefore;
    req.hiddenTestsDir = verification_.hiddenTestsDir;
    req.runHidden = true;
    req.unitFilter = req.hiddenFilter = j.task.spec.tests;
    req.strictWarnings = wantsCheck(verification_, "build_werror");
    req.unitTests = wantsCheck(verification_, "unit_tests");
    req.sanitizers = wantsCheck(verification_, "sanitizers_if_available");
    j.verifier = std::make_unique<Verifier>(*d_.runner, req);
    j.phase = Phase::Hidden;
}

std::vector<FileChange> LocalLane::currentChanges(const Job& j) const {
    std::vector<FileChange> out;
    for (auto& [path, before] : j.originals) {
        std::string after;
        util::readFile(util::pathFromUtf8(j.task.projectDir) / util::pathFromUtf8(path), after);
        if (after != before) out.push_back({path, before, after});
    }
    return out;
}

void LocalLane::startAttempt(Job& j, const std::string& id, int64_t now) {
    (void)id;
    ++j.attempt;
    j.attemptStart = now;
    j.phase = Phase::Working;
    LocalTaskSpec spec;
    spec.id = j.task.spec.id;
    spec.type = j.task.spec.type;
    spec.goal = j.task.spec.goal + (j.task.spec.criterion.empty() ? "" : "\n\nCritère de fin : " + j.task.spec.criterion);
    spec.interfaceText = j.task.spec.interfaceText;
    spec.projectDir = j.task.projectDir;
    spec.writable = j.task.spec.write;
    spec.readable = j.task.spec.read;
    spec.frozen = j.task.spec.frozen;
    spec.hiddenDir = verification_.hiddenTestsDir;
    spec.testFilter = j.task.spec.tests;
    spec.previousFailure = j.out.failure.empty() ? j.task.previousFailure : j.out.failure;
    LocalWorkerConfig cfg;
    cfg.baseUrl = llm_.baseUrl;
    cfg.model = llm_.model;
    cfg.contextTokens = contextTokens;
    cfg.maxTaskContextTokens = llm_.maxTaskContextTokens;
    cfg.thinkingBudget = llm_.thinkingBudget;
    cfg.maxTurns = workerMaxTurns;
    cfg.verify = verifyTemplate;
    cfg.verify.strictWarnings = wantsCheck(verification_, "build_werror");
    cfg.verify.unitTests = wantsCheck(verification_, "unit_tests");
    j.worker = std::make_unique<LocalWorker>(*d_.http, *d_.runner, cfg, spec);
    j.worker->start(now);
}

void LocalLane::record(const Job& j, bool success, int64_t now, const std::string& failure) {
    if (!d_.stats || j.verifyOnly) return;
    AttemptRecord r;
    r.time = now;
    r.mode = j.task.mode;
    r.taskId = j.task.spec.id;
    r.taskType = j.task.spec.type;
    r.executor = "local";
    r.attempt = j.task.attemptOffset + j.attempt;
    r.success = success;
    r.seconds = (double)(now - j.attemptStart);
    r.inTokens = j.last.promptTokens;
    r.outTokens = j.last.completionTokens;
    r.costUsd = 0;  // la relecture est comptée à part (outcome.reviewCostUsd)
    r.usageBefore = j.usageBefore;
    r.usageAfter = d_.usage ? d_.usage() : -1;
    r.failure = failure.size() > 300 ? failure.substr(0, 300) : failure;
    d_.stats->append(r);
}

void LocalLane::attemptFailed(Job& j, const std::string& id, const std::string& summary, int64_t now) {
    j.out.failure = summary;
    record(j, false, now, summary);
    j.worker.reset();
    j.verifier.reset();
    if (j.attempt < j.task.maxAttempts) {
        // Nouvelle tentative : retour dans la file du GPU (les autres tâches passent avant si elles attendaient).
        j.phase = Phase::Queued;
        d_.scheduler->enqueue(id, j.task.spec.type, now);
        return;
    }
    finish(j, false, now);
}

void LocalLane::attemptSucceeded(Job& j, int64_t now) {
    record(j, true, now, "");
    finish(j, true, now);
}

void LocalLane::finish(Job& j, bool success, int64_t now) {
    j.phase = Phase::Done;
    j.out.success = success;
    j.out.attempts = j.attempt;
    j.out.seconds = (double)(now - j.start);
    j.out.changes = currentChanges(j);
    TaskReport& r = j.out.report;
    r.status = success ? "success" : "failed";
    r.attempts = std::max(1, j.attempt);
    r.filesChanged.clear();
    int add = 0, rem = 0;
    for (auto& c : j.out.changes) {
        r.filesChanged.push_back(c.path);
        int a = 0, d = 0;
        lineDiff(c.before, c.after, a, d);
        add += a;
        rem += d;
    }
    r.diffStat = "+" + std::to_string(add) + " -" + std::to_string(rem);
    r.failingChecks = success ? std::vector<std::string>{} : j.last.lastCheck.failingChecks();
    if (!success && r.failingChecks.empty() && !j.out.failure.empty()) r.failingChecks.push_back(util::firstLine(j.out.failure, 200));
    std::string summary = success ? j.last.modelSummary : j.out.failure;
    if (!j.out.reviewNote.empty()) summary += (summary.empty() ? "" : " ") + j.out.reviewNote;
    r.summary = limitWords(summary, 150);
    j.worker.reset();
    j.verifier.reset();
}

void LocalLane::tick(int64_t now) {
    d_.server->tick(now);
    for (auto& [id, j] : jobs_) {
        switch (j.phase) {
            case Phase::Queued: {
                if (d_.server->down()) {
                    d_.scheduler->remove(id);
                    j.out.serverDown = true;
                    j.out.failure = "serveur local indisponible : " + d_.server->message();
                    finish(j, false, now);
                    break;
                }
                if (!d_.server->ready()) break;
                if (!d_.scheduler->tryStart(id, now)) break;
                startAttempt(j, id, now);
                break;
            }
            case Phase::Working: {
                j.worker->tick(now);
                if (!j.worker->done()) break;
                j.last = j.worker->result();
                d_.scheduler->finish(id, now, !j.last.serverError);
                if (j.last.serverError && ++j.serverErrors >= 3) {
                    j.out.serverDown = true;
                    j.out.failure = "serveur local en échec à répétition : " + j.last.failure;
                    finish(j, false, now);
                    break;
                }
                if (j.last.serverError) {
                    // Le serveur a fait défaut en pleine tentative : elle ne compte pas, on revérifie le serveur.
                    d_.server->reportFailure(now);
                    --j.attempt;
                    j.worker.reset();
                    j.phase = Phase::Queued;
                    d_.scheduler->enqueue(id, j.task.spec.type, now);
                    break;
                }
                if (!j.last.success) {
                    std::string s = "Tentative " + std::to_string(j.attempt) + " (modèle local) : " + j.last.failure;
                    if (j.last.checked) s += "\n" + j.last.lastCheck.summary;
                    attemptFailed(j, id, s, now);
                    break;
                }
                // Vérification complète : chemins figés depuis l'entrée dans la voie, build, tests, tests cachés.
                startVerification(j);
                j.worker.reset();
                break;
            }
            case Phase::Hidden: {
                j.verifier->tick();
                if (!j.verifier->done()) break;
                VerifyResult v = j.verifier->result();
                j.last.lastCheck = v;
                j.verifier.reset();
                if (!v.success()) {
                    attemptFailed(j, id,
                                  (j.verifyOnly ? std::string("Vérification de la tentative en échec.\n")
                                                : "Tentative " + std::to_string(j.attempt) + " : vérification finale en échec.\n") +
                                      v.summary,
                                  now);
                    break;
                }
                std::string why;
                if (j.task.reviewer.empty() || !d_.reviewer) {
                    attemptSucceeded(j, now);
                    break;
                }
                if (!reviewerAllowed(j.task.reviewer, why)) {  // jamais le local en relecteur : on n'appelle rien
                    j.out.reviewNote = "(Relecture non faite : " + why + ".)";
                    attemptSucceeded(j, now);
                    break;
                }
                std::string diff = changesDiff(currentChanges(j));
                j.reviewCall = d_.reviewer->start(normalizeModelAlias(j.task.reviewer),
                                                  reviewPrompt(j.task.spec.goal, j.task.spec.interfaceText, diff),
                                                  j.task.projectDir);
                j.phase = Phase::Review;
                break;
            }
            case Phase::Review: {
                ClaudeCallResult r;
                if (!d_.reviewer->poll(j.reviewCall, r)) break;
                j.reviewCall = 0;
                j.out.reviewCostUsd += r.costUsd;
                if (!r.ok) {
                    // Relecteur indisponible (limite d'usage, réseau) : les vérifications machine sont passées, on
                    // accepte et on le signale au cerveau.
                    j.out.reviewNote = "(Relecture non faite : " + util::firstLine(r.error, 200) + ".)";
                    attemptSucceeded(j, now);
                    break;
                }
                ReviewVerdict v = parseReview(r.text);
                if (!v.valid) {
                    j.out.reviewNote = "(Relecture sans verdict exploitable : " + v.error + ".)";
                    attemptSucceeded(j, now);
                    break;
                }
                if (!v.approve) {
                    attemptFailed(j, id, "Tentative " + std::to_string(j.attempt) + " : " + reviewFailureText(v), now);
                    break;
                }
                attemptSucceeded(j, now);
                break;
            }
            case Phase::Done: break;
        }
    }
}

bool LocalLane::poll(const std::string& id, LaneOutcome& out) {
    auto it = jobs_.find(id);
    if (it == jobs_.end() || it->second.phase != Phase::Done) return false;
    out = std::move(it->second.out);
    jobs_.erase(it);
    return true;
}

void LocalLane::cancel(const std::string& id) {
    auto it = jobs_.find(id);
    if (it == jobs_.end()) return;
    Job& j = it->second;
    if (j.worker) j.worker->cancel();
    if (j.verifier) j.verifier->cancel();
    if (j.reviewCall && d_.reviewer) d_.reviewer->cancel(j.reviewCall);
    d_.scheduler->remove(id);
    if (d_.scheduler->isRunning(id)) d_.scheduler->finish(id, 0, false);
    jobs_.erase(it);
}

std::string LocalLane::status(const std::string& id) const {
    auto it = jobs_.find(id);
    if (it == jobs_.end()) return {};
    const Job& j = it->second;
    std::string att = "tentative " + std::to_string(std::max(1, j.attempt)) + "/" + std::to_string(j.task.maxAttempts);
    switch (j.phase) {
        case Phase::Queued: {
            if (!d_.server->ready()) return "attend le serveur local (" + d_.server->message() + ")";
            int pos = d_.scheduler->positionOf(id);
            return pos <= 0 ? "prochaine sur le GPU" : "en file (" + std::to_string(pos + 1) + "e)";
        }
        case Phase::Working: return att + " : " + (j.worker ? j.worker->activity() : std::string());
        case Phase::Hidden: return att + " : vérification finale (tests cachés)";
        case Phase::Review: return att + " : relecture par " + j.task.reviewer;
        case Phase::Done: return j.out.success ? "réussie" : "échouée";
    }
    return {};
}

// --- Mode slow -----------------------------------------------------------------------------------------------------
SlowDecision slowEligibility(const LocalTask& t, const SlowSettings& s, const LocalLlmSettings& llm, const SlowInputs& in) {
    SlowDecision d;
    auto no = [&](std::string why) {
        d.local = false;
        d.reason = std::move(why);
        return d;
    };
    if (t.isTestWriting()) return no("les tests sont toujours écrits par Claude");
    if (in.serverDown) return no("serveur local indisponible");
    if (!s.eligibleAuto && std::find(s.eligibleTypes.begin(), s.eligibleTypes.end(), t.type) == s.eligibleTypes.end())
        return no("type « " + t.type + " » non retenu pour le local");
    if (t.criterion.empty()) return no("pas de critère objectif");
    if (in.localRate < 0) return no("taux de réussite local inconnu pour « " + t.type + " »");
    if (in.localRate < s.minLocalSuccessRate)
        return no("taux de réussite local " + fmt0(in.localRate * 100) + " % < " + fmt0(s.minLocalSuccessRate * 100) + " %");
    if (in.packetTokens > llm.maxTaskContextTokens)
        return no("contexte de la tâche trop grand (" + std::to_string(in.packetTokens) + " > " +
                  std::to_string(llm.maxTaskContextTokens) + " jetons)");
    if (in.criticalPath) return no("sur le chemin critique (d'autres tâches l'attendent)");
    if (in.localSeconds < 0 || in.cloudSeconds <= 0) return no("durées inconnues : impossible de borner le ralentissement");
    double local = in.localSeconds + in.queueWaitSeconds;
    if (local > s.maxSlowdown * in.cloudSeconds)
        return no("trop lent : " + fmt0(local) + " s en local (file comprise) > " + fmt0(s.maxSlowdown * 100) + " % de " +
                  fmt0(in.cloudSeconds) + " s");
    d.local = true;
    d.reason = "local : réussite " + fmt0(in.localRate * 100) + " %, ~" + fmt0(local) + " s (cloud ~" + fmt0(in.cloudSeconds) + " s)";
    return d;
}

}  // namespace claude
