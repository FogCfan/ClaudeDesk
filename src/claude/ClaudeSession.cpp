#include "claude/ClaudeSession.h"
#include "claude/Artifacts.h"

#include <algorithm>
#include <mutex>
#include <thread>

#include "claude/Auth.h"
#include "util/Paths.h"
#include "util/Strings.h"

namespace claude {

using json = nlohmann::json;

const char* stateLabel(SessionState s) {
    switch (s) {
        case SessionState::Stopped: return "En veille";
        case SessionState::Starting: return "Démarrage…";
        case SessionState::Idle: return "Prêt";
        case SessionState::Busy: return "En cours…";
    }
    return "?";
}

static std::string jstr(const json& j, const char* key, const std::string& def = {}) {
    if (j.is_object() && j.contains(key) && j[key].is_string()) return j[key].get<std::string>();
    return def;
}

static int64_t jint(const json& j, const char* key) {
    if (j.is_object() && j.contains(key) && j[key].is_number()) return j[key].get<int64_t>();
    return 0;
}

// Contenu d'un tool_result : chaîne ou tableau de blocs.
static std::string flattenContent(const json& c) {
    if (c.is_string()) return c.get<std::string>();
    std::string out;
    if (c.is_array()) {
        for (auto& b : c) {
            std::string t = jstr(b, "type");
            if (t == "text") out += jstr(b, "text") + "\n";
            else if (t == "image") out += "[image]\n";
            else if (t == "tool_reference") out += "[outil : " + jstr(b, "tool_name") + "]\n";
        }
    }
    if (!out.empty() && out.back() == '\n') out.pop_back();
    return out;
}

ClaudeSession::ClaudeSession() : localId(util::newUuid()) {}

ClaudeSession::~ClaudeSession() { stop(); }

bool ClaudeSession::processRunning() const { return process_ && process_->running(); }

void ClaudeSession::addSystemNote(const std::string& text, bool error) {
    Entry e;
    e.kind = error ? EntryKind::Error : EntryKind::System;
    e.text = text;
    e.time = util::nowUnix();
    entries.push_back(std::move(e));
    dirty = true;
}

bool ClaudeSession::startProcess() {
    // Un processus précédent mort sans avoir été relevé par update() ne laisse rien derrière lui, même si la relance
    // échoue.
    forgetProcessTurn();
    state = SessionState::Stopped;
    if (claudeExe.empty()) {
        addSystemNote("Exécutable Claude Code introuvable. Indiquez son chemin dans Configuration > Application.", true);
        return false;
    }
    // Prompt système effectif (texte de l'utilisateur + contexte cowork) dans un fichier.
    std::string promptFile;
    std::string prompt;
    if (config.systemPromptMode != SystemPromptMode::Default) prompt = config.systemPrompt;
    if (!util::trim(extraContext).empty()) prompt += (prompt.empty() ? "" : "\n\n") + extraContext;
    if (!util::trim(prompt).empty()) {
        fs::path dir = util::pathFromUtf8(promptDir.empty() ? util::pathToUtf8(util::appDataDir() / "prompts") : promptDir);
        fs::path f = dir / (localId + ".md");
        if (util::writeFileAtomic(f, prompt)) promptFile = util::pathToUtf8(f);
    }
    bool resume = !claudeSessionId.empty();
    auto args = config.toArgs(resume ? claudeSessionId : "", promptFile, !util::trim(extraContext).empty());
    if (resume && freshPrompt_) args.insert(args.end(), {"--system-prompt-snapshot", "off"});
    {
        json settings = json::object();
        if (!config.outputStyle.empty() && config.outputStyle != "default") settings["outputStyle"] = config.outputStyle;
        // Vérifié (CLI 2.1.3xx, commande locale /usage) : réglages acceptés. Sans eux, le prompt système de Claude Code
        // demande une ligne Co-Authored-By à chaque commit, contre les règles des projets qui l'interdisent.
        if (config.noAttribution) {
            settings["includeCoAuthoredBy"] = false;
            settings["attribution"] = {{"commit", ""}, {"pr", ""}};
        }
        if (!settings.empty()) args.insert(args.end(), {"--settings", settings.dump()});
    }

    process_ = std::make_unique<Process>();
    if (envProvider) process_->extraEnv = envProvider(*this);
    // Copie des fichiers avant chaque modification, comme dans le terminal : sans elle, pas de retour en arrière.
    process_->extraEnv.push_back({"CLAUDE_CODE_ENABLE_SDK_FILE_CHECKPOINTING", "1"});
    if (!process_->start(claudeExe, args, cwd)) {
        addSystemNote(process_->error(), true);
        process_.reset();
        return false;
    }
    triedResume_ = resume;
    sawInit_ = false;
    lastProcessCost_ = 0;
    state = SessionState::Starting;
    statusText = resume ? "Reprise de la session…" : "Démarrage de Claude Code…";
    initRequestId_ = "init-" + std::to_string(++controlCounter_);
    writeJson({{"type", "control_request"}, {"request_id", initRequestId_}, {"request", {{"subtype", "initialize"}}}});
    return true;
}

void ClaudeSession::writeJson(const json& j) {
    if (!process_) return;
    process_->write(j.dump(-1, ' ', false, json::error_handler_t::replace) + "\n");
}

std::string ClaudeSession::sendControl(const std::string& subtype, json extra) {
    if (!processRunning()) return {};
    extra["subtype"] = subtype;
    std::string id = "ctl-" + std::to_string(++controlCounter_);
    writeJson({{"type", "control_request"}, {"request_id", id}, {"request", extra}});
    return id;
}

// --- Retour en arrière -------------------------------------------------------------------------------------------

bool ClaudeSession::previewRewind(size_t entry) {
    if (rewind_.working() || state == SessionState::Busy) return false;
    if (entry >= entries.size() || entries[entry].kind != EntryKind::User) return false;
    if (restartPending) restartPending = false, stop();
    rewind_ = {};
    rewind_.entry = entry;
    rewind_.uuid = entries[entry].uuid;
    rewind_.phase = Rewind::Phase::Ready;
    if (rewind_.uuid.empty() || claudeSessionId.empty()) {
        rewind_.error = "Ce message date d'avant le suivi des fichiers.";
        return true;
    }
    if (!processRunning() && !startProcess()) {
        rewind_.error = "Claude Code n'a pas démarré.";
        return true;
    }
    rewind_.phase = Rewind::Phase::Preview;
    rewindRequest("rewind_files", {{"user_message_id", rewind_.uuid}, {"dry_run", true}});
    return true;
}

bool ClaudeSession::applyRewind(bool files) {
    if (rewind_.phase != Rewind::Phase::Ready || state == SessionState::Busy) return false;
    if (rewind_.entry >= entries.size() || entries[rewind_.entry].kind != EntryKind::User) return false;
    const bool live = !rewind_.uuid.empty() && !claudeSessionId.empty() && (processRunning() || startProcess());
    if (files && rewind_.canFiles && live) {
        rewind_.phase = Rewind::Phase::Files;
        rewindRequest("rewind_files", {{"user_message_id", rewind_.uuid}});
        return true;
    }
    rewind_.phase = Rewind::Phase::Conversation;
    if (live) rewindRequest("rewind_conversation", {{"target_message_uuid", rewind_.uuid}});
    else rewindFinish("", false);
    return true;
}

void ClaudeSession::cancelRewind() {
    if (rewind_.working()) return;
    rewind_ = {};
    rewindId_.clear();
    rewindQueued_ = {};
}

void ClaudeSession::rewindRequest(const std::string& subtype, json extra) {
    rewindSince_ = lastNow_;
    rewindId_.clear();
    if (state == SessionState::Starting) rewindQueued_ = {subtype, std::move(extra)};
    else rewindId_ = sendControl(subtype, std::move(extra));
}

void ClaudeSession::rewindAnswer(bool ok, const json& resp, const std::string& error) {
    rewindId_.clear();
    rewindQueued_ = {};
    std::string why = !error.empty() ? error : jstr(resp, "error");
    if (rewind_.phase == Rewind::Phase::Preview) {
        rewind_.phase = Rewind::Phase::Ready;
        rewind_.canFiles = ok && resp.value("canRewind", false);
        for (auto& f : resp.value("filesChanged", json::array()))
            if (f.is_string()) rewind_.files.push_back(f.get<std::string>());
        rewind_.insertions = (int)jint(resp, "insertions");
        rewind_.deletions = (int)jint(resp, "deletions");
        if (!rewind_.canFiles) rewind_.error = why.empty() ? "Claude Code n'a pas gardé l'état des fichiers." : why;
    } else if (rewind_.phase == Rewind::Phase::Files) {
        if (!ok || !resp.value("canRewind", false))
            return rewindFinish(why.empty() ? "les fichiers n'ont pas pu être remis dans leur état d'avant" : why, true);
        rewind_.phase = Rewind::Phase::Conversation;
        if (processRunning()) rewindRequest("rewind_conversation", {{"target_message_uuid", rewind_.uuid}});
        else rewindFinish("", false);
    } else if (rewind_.phase == Rewind::Phase::Conversation) {
        // Session impossible à raccourcir (message déjà résumé par /compact…) : elle est abandonnée, et Claude reçoit
        // le fil restant au prochain message (App::contextFor).
        rewindFinish("", ok && resp.value("rewound", false));
    }
}

void ClaudeSession::rewindFinish(const std::string& error, bool keepSession) {
    const size_t at = rewind_.entry;
    rewind_ = {};
    rewindId_.clear();
    rewindQueued_ = {};
    std::string text;
    if (error.empty() && at < entries.size()) {
        text = entries[at].text;
        entries.erase(entries.begin() + (std::ptrdiff_t)at, entries.end());
        streamingEntry_ = -1;
        lastUserText_.clear();
        lastUserImages_.clear();
        if (!keepSession) {
            stop();
            claudeSessionId.clear();
            for (auto& e : entries) e.uuid.clear();  // identifiants de la session abandonnée
        }
        dirty = true;
    }
    if (onRewound) onRewound(*this, text, error);
}

json ClaudeSession::userMessage(const std::string& text, const std::vector<ImageAttachment>& images) {
    json content;
    if (images.empty()) {
        content = text;
    } else {
        content = json::array();
        for (auto& img : images)
            content.push_back({{"type", "image"},
                               {"source", {{"type", "base64"}, {"media_type", img.mediaType}, {"data", img.base64}}}});
        if (!text.empty()) content.push_back({{"type", "text"}, {"text", text}});
    }
    return {{"type", "user"}, {"message", {{"role", "user"}, {"content", content}}}};
}

void ClaudeSession::send(const std::string& text, const std::vector<ImageAttachment>& images) {
    if (util::trim(text).empty() && images.empty()) return;
    Entry e;
    e.kind = EntryKind::User;
    e.text = text;
    e.time = util::nowUnix();
    e.attachments = (int)images.size();
    if (!mediaDir.empty())
        for (auto& im : images)
            if (std::string p = saveMediaImage(mediaDir, im.mediaType, im.base64); !p.empty()) e.media.push_back(p);
    e.uuid = util::newUuid();  // la CLI émet alors les command_lifecycle de ce message
    entries.push_back(e);
    if (title == "Nouvelle conversation" || title.empty()) title = util::firstLine(text, 60);
    dirty = true;
    lastUserText_ = text;
    lastUserImages_ = images;
    json msg = userMessage(text, images);

    if (restartPending && state != SessionState::Busy) {
        restartPending = false;
        stop();
    }
    if (!processRunning()) {
        if (!startProcess()) return;
    }
    msg["uuid"] = e.uuid;
    if (state == SessionState::Busy) writeMidTurn(std::move(msg), false);
    else writeJson(msg);
    if (state != SessionState::Busy) turnStartTime = lastNow_;
    state = SessionState::Busy;
    statusText = "Envoi…";
    thinkingTokens = 0;
}

void ClaudeSession::writeMidTurn(json msg, bool automatic) {
    if (!msg.contains("uuid")) msg["uuid"] = util::newUuid();
    midTurn_.push_back({msg["uuid"].get<std::string>(), automatic});
    ++queuedMessages;
    writeJson(msg);
}

// Lu dans le tour en cours (ou annulé) : il n'aura pas de résultat à lui.
void ClaudeSession::messageTaken(const std::string& uuid) {
    auto it = std::find_if(midTurn_.begin(), midTurn_.end(), [&](const MidTurn& m) { return m.uuid == uuid; });
    if (it == midTurn_.end()) return;
    midTurn_.erase(it);
    if (queuedMessages > 0) --queuedMessages;
}

bool ClaudeSession::steer(const std::string& text) {
    // Seul un outil en cours garantit un appel de plus dans ce tour ; sinon le message en ouvrirait un autre.
    if (state != SessionState::Busy || !lifecycleSeen_ || !toolRunning()) return false;
    writeMidTurn(userMessage(text, {}), true);
    addSystemNote("Message automatique envoyé pendant le tour : " + text);
    return true;
}

bool ClaudeSession::toolRunning() const {
    for (auto it = entries.rbegin(); it != entries.rend(); ++it) {
        if (!it->parentToolUseId.empty()) continue;
        if (it->kind == EntryKind::User) break;
        if (it->kind == EntryKind::ToolUse && !it->toolDone) return true;
    }
    return false;
}

std::vector<std::string> ClaudeSession::pendingMessages() const {
    std::vector<std::string> ids;
    for (auto& m : midTurn_) ids.push_back(m.uuid);
    return ids;
}

void ClaudeSession::interrupt() {
    if (!processRunning() || state != SessionState::Busy) return;
    // Un rappel pas encore lu relancerait un tour après l'interruption.
    for (auto& m : midTurn_)
        if (m.automatic) sendControl("cancel_async_message", {{"message_uuid", m.uuid}});
    sendControl("interrupt");
    ++interruptCount;
    permissions.clear();
    statusText = "Interruption…";
}

void ClaudeSession::setModel(const std::string& model) {
    config.model = model;
    if (processRunning()) sendControl("set_model", {{"model", model.empty() ? "default" : cliModelArg(model)}});
    addSystemNote("Modèle : " + (model.empty() ? std::string("par défaut") : model));
}

void ClaudeSession::setPermissionMode(const std::string& mode) {
    config.permissionMode = mode;
    if (processRunning()) sendControl("set_permission_mode", {{"mode", mode}});
    addSystemNote("Mode d'autorisation : " + mode);
}

void ClaudeSession::applyConfig(const SessionConfig& cfg) {
    SessionConfig old = config;
    if (cfg.model != old.model) setModel(cfg.model);
    if (cfg.permissionMode != old.permissionMode) setPermissionMode(cfg.permissionMode);
    bool restartNeeded = cfg.needsRestartComparedTo(old);
    if (cfg.systemPrompt != old.systemPrompt || cfg.systemPromptMode != old.systemPromptMode) freshPrompt_ = true;
    config = cfg;
    dirty = true;
    if (restartNeeded && processRunning()) {
        if (state == SessionState::Busy) {
            restartPending = true;
            addSystemNote("Configuration modifiée : elle s'appliquera à la fin du tour en cours.");
        } else {
            stop();
            addSystemNote("Configuration modifiée : la session reprendra avec les nouveaux réglages au prochain message.");
        }
    }
}

void ClaudeSession::respondPermission(const std::string& requestId, bool allow, const std::string& denyMessage,
                                      const json& updatedInput, bool alwaysAllow) {
    auto it = std::find_if(permissions.begin(), permissions.end(),
                           [&](const PermissionRequest& p) { return p.requestId == requestId; });
    if (it == permissions.end()) return;
    json resp;
    if (allow) {
        resp = {{"behavior", "allow"}, {"updatedInput", updatedInput.is_null() ? it->input : updatedInput}};
        if (alwaysAllow && it->suggestions.is_array() && !it->suggestions.empty())
            resp["updatedPermissions"] = it->suggestions;
    } else {
        if (!it->isQuestion)
            noteRefusal(it->toolUseId.empty() ? it->requestId : it->toolUseId, it->toolName, "refus de l'utilisateur",
                        it->input);
        resp = {{"behavior", "deny"}, {"message", denyMessage.empty() ? "L'utilisateur a refusé cette action." : denyMessage}};
    }
    writeJson({{"type", "control_response"},
               {"response", {{"subtype", "success"}, {"request_id", requestId}, {"response", resp}}}});
    permissions.erase(it);
    statusText = allow ? "Exécution…" : "Refusé";
}

namespace {
std::mutex g_stopMu;
std::vector<std::thread> g_stops;  // arrêts en arrière-plan (stop(false))
}  // namespace

void ClaudeSession::joinBackgroundStops() {
    std::vector<std::thread> v;
    {
        std::lock_guard<std::mutex> lk(g_stopMu);
        v.swap(g_stops);
    }
    for (auto& t : v)
        if (t.joinable()) t.join();
}

void ClaudeSession::stop(bool wait) {
    if (process_ && !wait) {
        std::lock_guard<std::mutex> lk(g_stopMu);
        g_stops.emplace_back([p = std::move(process_)]() mutable {
            p->shutdown(1500);
            p.reset();
        });
    } else if (process_) {
        process_->shutdown(1500);
        for (auto& l : process_->poll())
            if (l.isStderr) stderrLog.push_back(l.text);
        process_.reset();
    }
    forgetProcessTurn();
    state = SessionState::Stopped;
    statusText.clear();
}

// Ce qui attendait le processus disparu n'aura jamais de résultat. Les messages de l'utilisateur restent au fil.
void ClaudeSession::forgetProcessTurn() {
    for (auto& e : entries) e.streaming = false;
    permissions.clear();
    queuedMessages = 0;
    midTurn_.clear();
    lifecycleSeen_ = false;
}

void ClaudeSession::restart() {
    stop();
    addSystemNote("Session arrêtée — elle reprendra au prochain message.");
}

void ClaudeSession::update(double now) {
    lastNow_ = now;
    // Pas de réponse, ou processus disparu : l'aperçu se passe des fichiers, l'action s'arrête sans rien retirer.
    if (rewind_.phase == Rewind::Phase::Preview || rewind_.working())
        if (!processRunning() || now - rewindSince_ > 60) rewindAnswer(false, json::object(), "Claude Code n'a pas répondu.");
    if (!process_) return;
    for (auto& l : process_->poll()) {
        if (l.isStderr) {
            if (!util::trim(l.text).empty()) stderrLog.push_back(l.text);
            if (stderrLog.size() > 500) stderrLog.erase(stderrLog.begin(), stderrLog.begin() + 100);
        } else {
            handleLine(l.text, now);
            if (!process_) return;  // session abandonnée par un retour en arrière (rewindFinish)
        }
    }
    if (!process_->running()) {
        // Lire ce qui reste avant de conclure.
        for (auto& l : process_->poll()) {
            if (l.isStderr) stderrLog.push_back(l.text);
            else handleLine(l.text, now);
            if (!process_) return;
        }
        int code = process_->exitCode();
        bool wasBusy = state == SessionState::Busy;
        std::string errTail;
        for (size_t i = stderrLog.size() > 6 ? stderrLog.size() - 6 : 0; i < stderrLog.size(); ++i)
            errTail += stderrLog[i] + "\n";
        process_->shutdown(0);
        process_.reset();
        state = SessionState::Stopped;
        statusText.clear();
        forgetProcessTurn();

        bool notFound = util::containsInsensitive(errTail, "no conversation found") ||
                        util::containsInsensitive(errTail, "not found");
        if (triedResume_ && !sawInit_ && notFound && !lastUserText_.empty()) {
            addSystemNote("La session Claude Code d'origine est introuvable : nouvelle session (le résumé est injecté s'il existe).");
            claudeSessionId.clear();
            Entry* last = nullptr;
            for (auto& e : entries) {
                e.uuid.clear();  // identifiants de la session introuvable
                if (e.kind == EntryKind::User) last = &e;
            }
            if (last) last->uuid = util::newUuid();
            if (startProcess()) {
                json msg = userMessage(lastUserText_, {});
                if (last) msg["uuid"] = last->uuid;
                writeJson(msg);
                state = SessionState::Busy;
            }
            return;
        }
        if (code != 0 && isAuthErrorText(errTail)) {
            addSystemNote(util::trim(errTail), true);
            authFailed = true;
            if (onAuthError) onAuthError(*this);
            return;
        }
        if (wasBusy || code != 0)
            addSystemNote("Le processus Claude Code s'est arrêté (code " + std::to_string(code) + ")." +
                              (errTail.empty() ? "" : "\n" + errTail),
                          code != 0);
        return;
    }
    if (restartPending && state == SessionState::Idle) {
        restartPending = false;
        stop();
    }
}

void ClaudeSession::handleLine(const std::string& line, double now) {
    if (util::trim(line).empty()) return;
    json j = json::parse(line, nullptr, false);
    if (j.is_discarded() || !j.is_object()) {
        stderrLog.push_back("[stdout] " + line);
        return;
    }
    std::string type = jstr(j, "type");
    std::string parent = jstr(j, "parent_tool_use_id");
    if (type == "system") {
        std::string sub = jstr(j, "subtype");
        if (sub == "init") handleInit(j);
        else if (sub == "status") {
            std::string st = jstr(j, "status");
            if (st == "requesting") statusText = "Requête à l'API…";
            else if (st == "compacting") statusText = "Compactage du contexte…";
            else if (!st.empty()) statusText = st;
        } else if (sub == "thinking_tokens") {
            thinkingTokens = jint(j, "estimated_tokens");
            statusText = "Réflexion…";
        } else if (sub == "compact_boundary") {
            addSystemNote("Contexte compacté.");
        } else if (sub == "api_retry" || sub == "api_error") {
            statusText = "Nouvelle tentative API…";
        }
    } else if (type == "assistant") {
        // Échec d'authentification : le CLI fabrique un message assistant (<synthetic>) qui répète l'erreur, puis un
        // résultat en erreur. On n'affiche que le second, sous forme de carte « reconnectez-vous ».
        if (jstr(j, "error") == "authentication_failed") {
            authErrorPending_ = true;
            return;
        }
        // Modèle refusé (Fable sans crédits d'usage, modèle inexistant…) : même schéma, carte « changer de modèle ».
        if (std::string err = jstr(j, "error"); !err.empty()) {
            std::string text;
            for (auto& c : j.value("message", json::object()).value("content", json::array()))
                if (jstr(c, "type") == "text") text += jstr(c, "text");
            if (isUsageLimitText(text)) {  // limite de 5 h / de la semaine : aucun modèle n'est en cause
                limitPending_ = usageLimitWindow(text);
                limitText_ = text;
                return;
            }
            if (ModelAccess a = modelAccessFromError(err, text); a != ModelAccess::Unknown) {
                modelErrorPending_ = a;
                return;
            }
        }
        handleAssistant(j.value("message", json::object()), parent);
    } else if (type == "user") {
        handleUser(j.value("message", json::object()), parent);
    } else if (type == "stream_event") {
        handleStreamEvent(j.value("event", json::object()), parent);
    } else if (type == "rate_limit_event") {
        if (onRateLimit) onRateLimit(j.value("rate_limit_info", json::object()));
    } else if (type == "command_lifecycle") {
        lifecycleSeen_ = true;
        if (std::string st = jstr(j, "state"); st == "started" || st == "cancelled")
            messageTaken(jstr(j, "command_uuid"));
    } else if (type == "result") {
        handleResult(j, now);
    } else if (type == "control_request") {
        handleControlRequest(j);
    } else if (type == "control_response") {
        handleControlResponse(j);
    }
}

void ClaudeSession::handleInit(const json& j) {
    sawInit_ = true;
    std::string sid = jstr(j, "session_id");
    if (!sid.empty() && sid != claudeSessionId) {
        claudeSessionId = sid;
        dirty = true;
    }
    tools.clear();
    for (auto& t : j.value("tools", json::array()))
        if (t.is_string()) tools.push_back(t.get<std::string>());
    mcpServers.clear();
    for (auto& m : j.value("mcp_servers", json::array())) mcpServers.emplace_back(jstr(m, "name"), jstr(m, "status"));
    activeModel = jstr(j, "model", activeModel);
    activePermissionMode = jstr(j, "permissionMode", activePermissionMode);
    cliVersion = jstr(j, "claude_code_version", cliVersion);
    if (stats.lastModel.empty()) stats.lastModel = activeModel;
}

void ClaudeSession::handleControlResponse(const json& j) {
    json r = j.value("response", json::object());
    std::string id = jstr(r, "request_id");
    if (!rewindId_.empty() && id == rewindId_)
        return rewindAnswer(jstr(r, "subtype") != "error", r.value("response", json::object()), jstr(r, "error"));
    if (jstr(r, "subtype") == "error") {
        addSystemNote("Commande refusée par Claude Code : " + jstr(r, "error"), true);
        return;
    }
    json resp = r.value("response", json::object());
    if (id == initRequestId_) {
        commands.clear();
        for (auto& c : resp.value("commands", json::array()))
            commands.push_back({jstr(c, "name"), jstr(c, "description"), jstr(c, "argumentHint")});
        models.clear();
        for (auto& m : resp.value("models", json::array())) {
            ModelInfo mi{jstr(m, "value"), jstr(m, "displayName"), jstr(m, "description")};
            for (auto& e : m.value("supportedEffortLevels", json::array()))
                if (e.is_string()) mi.effortLevels.push_back(e.get<std::string>());
            models.push_back(mi);
        }
        outputStyles.clear();
        for (auto& s : resp.value("available_output_styles", json::array()))
            if (s.is_string()) outputStyles.push_back(s.get<std::string>());
        if (resp.contains("account")) accountPlan = jstr(resp["account"], "subscriptionType");
        activePermissionMode = jstr(resp, "current_permission_mode", activePermissionMode);
        cliVersion = jstr(resp, "claude_code_version", cliVersion);
        if (state == SessionState::Starting) {
            state = SessionState::Idle;
            statusText.clear();
        }
        if (!rewindQueued_.first.empty()) {
            auto q = std::exchange(rewindQueued_, {});
            rewindId_ = sendControl(q.first, std::move(q.second));
        }
    } else if (resp.contains("model")) {
        activeModel = jstr(resp, "model", activeModel);
    } else if (resp.contains("mode")) {
        activePermissionMode = jstr(resp, "mode", activePermissionMode);
    }
}

void ClaudeSession::handleControlRequest(const json& j) {
    json req = j.value("request", json::object());
    std::string sub = jstr(req, "subtype");
    std::string id = jstr(j, "request_id");
    if (sub == "can_use_tool") {
        PermissionRequest p;
        p.requestId = id;
        p.toolName = jstr(req, "tool_name");
        p.toolUseId = jstr(req, "tool_use_id");
        p.description = jstr(req, "description");
        p.input = req.value("input", json::object());
        p.suggestions = req.value("permission_suggestions", json::array());
        p.isQuestion = p.toolName == "AskUserQuestion";
        permissions.push_back(std::move(p));
        statusText = "En attente de votre décision…";
        return;
    }
    // Requête non gérée : on répond une erreur pour ne pas bloquer le CLI.
    writeJson({{"type", "control_response"},
               {"response", {{"subtype", "error"}, {"request_id", id}, {"error", "Non pris en charge par ClaudeDesk : " + sub}}}});
}

void ClaudeSession::noteRefusal(const std::string& toolUseId, const std::string& tool, const std::string& reason,
                                const json& input) {
    if (tool == "AskUserQuestion" || tool == "ExitPlanMode") return;
    if (!toolUseId.empty() && !refusedIds_.insert(toolUseId).second) return;
    std::string detail;
    for (const char* k : {"command", "file_path", "notebook_path", "path", "url", "pattern"})
        if (detail = jstr(input, k); !detail.empty()) break;
    if (refusals_.size() < 50) refusals_.push_back({tool, reason, commandExcerpt(detail)});
}

Entry* ClaudeSession::findTool(const std::string& toolUseId) {
    for (auto it = entries.rbegin(); it != entries.rend(); ++it)
        if (it->kind == EntryKind::ToolUse && it->toolUseId == toolUseId) return &*it;
    return nullptr;
}

void ClaudeSession::handleStreamEvent(const json& ev, const std::string& parent) {
    if (!parent.empty()) return;  // seuls les messages principaux sont diffusés en direct
    std::string t = jstr(ev, "type");
    if (t == "content_block_start") {
        json cb = ev.value("content_block", json::object());
        std::string bt = jstr(cb, "type");
        if (bt == "text" || bt == "thinking") {
            Entry e;
            e.kind = bt == "text" ? EntryKind::Assistant : EntryKind::Thinking;
            e.streaming = true;
            e.time = util::nowUnix();
            entries.push_back(e);
            streamingEntry_ = (int)entries.size() - 1;
            statusText = bt == "text" ? "Rédaction…" : "Réflexion…";
        } else if (bt == "tool_use") {
            statusText = "Prépare : " + jstr(cb, "name") + "…";
        }
    } else if (t == "content_block_delta") {
        if (streamingEntry_ < 0 || streamingEntry_ >= (int)entries.size()) return;
        json d = ev.value("delta", json::object());
        std::string dt = jstr(d, "type");
        if (dt == "text_delta") entries[streamingEntry_].text += jstr(d, "text");
        else if (dt == "thinking_delta") entries[streamingEntry_].text += jstr(d, "thinking");
    } else if (t == "content_block_stop") {
        streamingEntry_ = -1;
    }
}

void ClaudeSession::handleAssistant(const json& msg, const std::string& parent) {
    std::string mid = jstr(msg, "id");
    auto finalizeStreaming = [&](EntryKind kind, const std::string& text) -> bool {
        if (!parent.empty()) return false;
        for (auto it = entries.rbegin(); it != entries.rend() && it != entries.rbegin() + 8; ++it) {
            if (it->streaming && it->kind == kind) {
                if (!text.empty() || kind == EntryKind::Assistant) it->text = text;
                it->streaming = false;
                it->messageId = mid;
                return true;
            }
        }
        return false;
    };
    for (auto& b : msg.value("content", json::array())) {
        std::string bt = jstr(b, "type");
        // Outils du fil principal : un bloc peut revenir dans plusieurs événements, compté une fois (par id).
        if (parent.empty() && (bt == "tool_use" || bt == "server_tool_use")) {
            const std::string id = jstr(b, "id");
            if (id.empty() || toolUseIdsCounted_.insert(id).second) stats.toolCalls++;
        }
        Entry e;
        e.time = util::nowUnix();
        e.messageId = mid;
        e.parentToolUseId = parent;
        if (bt == "text") {
            std::string text = jstr(b, "text");
            if (finalizeStreaming(EntryKind::Assistant, text)) continue;
            e.kind = EntryKind::Assistant;
            e.text = text;
        } else if (bt == "thinking" || bt == "redacted_thinking") {
            if (finalizeStreaming(EntryKind::Thinking, jstr(b, "thinking"))) continue;
            e.kind = EntryKind::Thinking;
            e.text = jstr(b, "thinking");
        } else if (bt == "tool_use" || bt == "server_tool_use") {
            e.kind = EntryKind::ToolUse;
            e.toolName = jstr(b, "name");
            e.toolUseId = jstr(b, "id");
            json input = b.value("input", json::object());
            e.toolInput = input.dump(2, ' ', false, json::error_handler_t::replace);
            e.text = toolSummary(e.toolName, input);
            if (parent.empty()) statusText = "Outil : " + e.text;
        } else {
            continue;
        }
        entries.push_back(std::move(e));
        dirty = true;
    }
    if (parent.empty() && msg.contains("usage")) {
        const json& u = msg["usage"];
        int64_t ctx = jint(u, "input_tokens") + jint(u, "cache_creation_input_tokens") + jint(u, "cache_read_input_tokens") +
                      jint(u, "output_tokens");
        if (ctx > 0) stats.contextTokens = ctx;
        if (!mid.empty() && mid != lastUsageMsgId_) {
            lastUsageMsgId_ = mid;
            stats.apiCalls++;
        }
        std::string model = jstr(msg, "model");
        if (!model.empty()) stats.lastModel = model;
        if (!model.empty() && model != "<synthetic>" && onModelAnswered) onModelAnswered(*this, model);
    }
}

void ClaudeSession::handleUser(const json& msg, const std::string& parent) {
    const json& c = msg.contains("content") ? msg["content"] : json();
    if (c.is_array()) {
        for (auto& b : c) {
            if (jstr(b, "type") != "tool_result") continue;
            if (Entry* tool = findTool(jstr(b, "tool_use_id"))) {
                tool->toolResult = flattenContent(b.contains("content") ? b["content"] : json());
                tool->toolError = b.value("is_error", false);
                tool->toolDone = true;
                if (tool->toolError)
                    if (std::string why = refusalReason(tool->toolResult, permissionModeNow()); !why.empty())
                        noteRefusal(tool->toolUseId, tool->toolName, why, json::parse(tool->toolInput, nullptr, false));
                // Images rendues par l'outil (capture d'écran, graphique MCP…) : gardées pour l'aperçu. Pas celles de Read :
                // le fichier existe déjà.
                if (!mediaDir.empty() && tool->toolName != "Read" && b.contains("content") && b["content"].is_array())
                    for (auto& im : b["content"]) {
                        if (jstr(im, "type") != "image" || !im.contains("source") || tool->media.size() >= 12) continue;
                        const json& src = im["source"];
                        std::string p = saveMediaImage(mediaDir, jstr(src, "media_type"), jstr(src, "data"));
                        if (!p.empty()) tool->media.push_back(p);
                    }
                dirty = true;
            }
        }
    } else if (c.is_string() && parent.empty()) {
        // Sortie d'une commande locale (/cost, /context…) renvoyée comme message utilisateur.
        std::string s = c.get<std::string>();
        if (util::startsWith(s, "<local-command-stdout>")) {
            util::replaceAll(s, "<local-command-stdout>", "");
            util::replaceAll(s, "</local-command-stdout>", "");
            addSystemNote(util::trim(s));
        }
    }
    if (parent.empty() && state == SessionState::Busy) statusText = "Analyse du résultat…";
}

void ClaudeSession::handleResult(const json& j, double now) {
    for (auto& e : entries) e.streaming = false;
    streamingEntry_ = -1;

    TurnStat ts;
    ts.time = util::nowUnix();
    ts.durationS = jint(j, "duration_ms") / 1000.0;
    if (j.contains("model_usage_since_last_result") && j["model_usage_since_last_result"].is_object()) {
        for (auto& [model, mu] : j["model_usage_since_last_result"].items()) {
            ts.costUsd += mu.value("costUSD", 0.0);
            ts.inputTokens += mu.value("inputTokens", (int64_t)0) + mu.value("cacheReadInputTokens", (int64_t)0) +
                              mu.value("cacheCreationInputTokens", (int64_t)0);
            ts.outputTokens += mu.value("outputTokens", (int64_t)0);
            stats.cacheReadTokens += mu.value("cacheReadInputTokens", (int64_t)0);
            stats.cacheWriteTokens += mu.value("cacheCreationInputTokens", (int64_t)0);
            stats.inputTokens += mu.value("inputTokens", (int64_t)0);
        }
    } else {
        double total = j.value("total_cost_usd", 0.0);
        ts.costUsd = std::max(0.0, total - lastProcessCost_);
        json u = j.value("usage", json::object());
        ts.inputTokens = jint(u, "input_tokens") + jint(u, "cache_read_input_tokens") + jint(u, "cache_creation_input_tokens");
        ts.outputTokens = jint(u, "output_tokens");
        stats.cacheReadTokens += jint(u, "cache_read_input_tokens");
        stats.cacheWriteTokens += jint(u, "cache_creation_input_tokens");
        stats.inputTokens += jint(u, "input_tokens");
    }
    lastProcessCost_ = j.value("total_cost_usd", lastProcessCost_);
    if (j.contains("modelUsage") && j["modelUsage"].is_object()) {
        for (auto& [model, mu] : j["modelUsage"].items()) {
            int64_t cw = mu.value("contextWindow", (int64_t)0);
            if (model == stats.lastModel || stats.contextWindow == 0) stats.contextWindow = cw;
        }
    }
    // Liste des refus du tour : rattrape ceux que le flux n'a pas montrés (sous-agent, formule inconnue).
    if (auto it = j.find("permission_denials"); it != j.end() && it->is_array()) {
        const std::string mode = permissionModeNow();
        const char* why = mode == "auto"                          ? "mode automatique"
                          : mode == "plan" || mode == "dontAsk"   ? "lecture seule"
                                                                  : "autorisation non accordée";
        for (auto& d : *it)
            if (d.is_object())
                noteRefusal(jstr(d, "tool_use_id"), jstr(d, "tool_name"), why, d.value("tool_input", json::object()));
    }
    std::string sub = jstr(j, "subtype");
    bool isError = j.value("is_error", false) || (sub != "success" && !sub.empty());
    bool authError = isError && (authErrorPending_ || isAuthErrorText(jstr(j, "result")));
    authErrorPending_ = false;
    ModelAccess refusedAs = isError && !authError ? modelErrorPending_ : ModelAccess::Unknown;
    if (isError && !authError && refusedAs == ModelAccess::Unknown) refusedAs = modelAccessFromError("", jstr(j, "result"));
    modelErrorPending_ = ModelAccess::Unknown;
    std::string limitWin = isError && !authError ? limitPending_ : std::string();
    std::string limitText = limitText_;
    if (isError && !authError && limitWin.empty() && isUsageLimitText(jstr(j, "result"))) {
        limitText = jstr(j, "result");
        limitWin = usageLimitWindow(limitText);
    }
    limitPending_.clear();
    limitText_.clear();
    const bool limited = !limitWin.empty();
    if (limited) refusedAs = ModelAccess::Unknown;
    // Passerelle des comptes d'IA sans compte disponible : marqueur « [ClaudeDesk] » dans l'erreur.
    const bool unavailable = isError && !authError && !limited && jstr(j, "result").find("[ClaudeDesk]") != std::string::npos;
    if (unavailable) refusedAs = ModelAccess::Unknown;
    const bool refused = refusedAs != ModelAccess::Unknown;

    lastTurnCostUsd = ts.costUsd;
    stats.costUsd += ts.costUsd;
    stats.outputTokens += ts.outputTokens;
    stats.apiSeconds += jint(j, "duration_api_ms") / 1000.0;
    // Un tour refusé faute de connexion n'est pas une réponse : il ne compte pas (l'orchestrateur renverra le
    // message après la reconnexion au lieu de prendre l'erreur pour le travail de l'agent).
    if (!authError && !refused && !limited && !unavailable) {
        stats.turns++;
        stats.turnHistory.push_back(ts);
        if (stats.turnHistory.size() > 400) stats.turnHistory.erase(stats.turnHistory.begin());
    }
    if (authError) {
        std::string msg = jstr(j, "result");
        addSystemNote(msg.empty() ? "Échec d'authentification (authentication_failed)." : msg, true);
        authFailed = true;
    } else if (limited) {
        usageLimited = limitWin;
        std::string when;  // « resets 8:30am (Europe/Paris) » → « réinitialisation : 8:30am (Europe/Paris) »
        if (size_t p = util::toLower(limitText).find("resets "); p != std::string::npos) {
            when = limitText.substr(p + 7);
            if (size_t e = when.find(" ·"); e != std::string::npos) when = when.substr(0, e);
        }
        addSystemNote(std::string("Message non traité : limite ") +
                          (limitWin == "seven_day" ? "hebdomadaire" : "de 5 h") + " atteinte" +
                          (when.empty() ? "." : " (réinitialisation : " + util::trim(when) + ")."),
                      true);
    } else if (unavailable) {
        providerUnavailable = true;
        providerError = jstr(j, "result");
        if (size_t p = providerError.find("[ClaudeDesk]"); p != std::string::npos) providerError = providerError.substr(p + 13);
        if (size_t e = providerError.find("\"}"); e != std::string::npos) providerError.resize(e);
        providerError = util::trim(providerError);
        addSystemNote(util::truncateUtf8(providerError, 300), true);
    } else if (refused) {
        modelRefused = refusedAs;
        modelRefusedName = !config.model.empty() ? config.model : activeModel;
        addSystemNote(modelRefusalText(modelRefusedName, refusedAs), true);
    } else if (isError) {
        std::string msg = jstr(j, "result");
        if (msg.empty() && j.contains("errors"))
            for (auto& e : j["errors"]) msg += (e.is_string() ? e.get<std::string>() : e.dump()) + "\n";
        if (sub == "error_max_budget_usd") msg = "Budget maximal atteint pour cette session.";
        if (sub == "error_during_execution" && msg.empty()) msg = "Tour interrompu.";
        addSystemNote(msg.empty() ? "Le tour s'est terminé avec une erreur (" + sub + ")." : msg, sub != "error_during_execution");
    }
    std::string sid = jstr(j, "session_id");
    if (!sid.empty() && sid != claudeSessionId) claudeSessionId = sid;

    if (queuedMessages > 0) {  // un message pas encore lu ouvre le tour suivant
        --queuedMessages;
        if (!midTurn_.empty()) midTurn_.erase(midTurn_.begin());
        turnStartTime = now;
    } else {
        state = SessionState::Idle;
        statusText.clear();
    }
    dirty = true;
    if (!isError) {
        authFailed = false;
        modelRefused = ModelAccess::Unknown;
        usageLimited.clear();
        providerUnavailable = false;
    }
    if (authError && onAuthError) onAuthError(*this);
    if (unavailable && onProviderUnavailable) onProviderUnavailable(*this);
    if (limited && onUsageLimit) onUsageLimit(*this);
    if (refused && onModelRefused) onModelRefused(*this);
    if (onTurnFinished) onTurnFinished(*this);
}

bool ClaudeSession::resendLast(const std::string& note) {
    if (state == SessionState::Busy || state == SessionState::Starting) return false;
    std::string text = lastUserText_;
    std::vector<ImageAttachment> images = lastUserImages_;
    if (text.empty() && images.empty())  // conversation rechargée : le texte du dernier message suffit
        for (auto it = entries.rbegin(); it != entries.rend(); ++it)
            if (it->kind == EntryKind::User) {
                text = it->text;
                break;
            }
    if (util::trim(text).empty() && images.empty()) return false;
    // Nouveau processus : celui en place garde l'ancienne connexion en mémoire.
    stop();
    authFailed = false;
    usageLimited.clear();
    providerUnavailable = false;  // renvoyé (ex. sur Claude après un refus de la passerelle) : plus en erreur
    providerError.clear();
    if (!note.empty()) addSystemNote(note);
    lastUserText_ = text;
    lastUserImages_ = images;
    if (!startProcess()) return false;
    json msg = userMessage(text, images);
    for (auto it = entries.rbegin(); it != entries.rend(); ++it)
        if (it->kind == EntryKind::User) {
            msg["uuid"] = it->uuid = util::newUuid();
            break;
        }
    writeJson(msg);
    turnStartTime = lastNow_;
    state = SessionState::Busy;
    statusText = "Envoi…";
    thinkingTokens = 0;
    return true;
}

json ClaudeSession::toJson() const {
    json ents = json::array();
    for (auto& e : entries)
        if (!e.streaming) ents.push_back(entryToJson(e));
    return {{"id", localId},       {"title", title},           {"claudeSessionId", claudeSessionId},
            {"cwd", cwd},          {"config", config},          {"stats", stats.toJson()},
            {"entries", ents},     {"version", 1}};
}

void ClaudeSession::fromJson(const json& j) {
    localId = j.value("id", localId);
    title = j.value("title", title);
    claudeSessionId = j.value("claudeSessionId", "");
    cwd = j.value("cwd", cwd);
    if (j.contains("config")) config = j["config"].get<SessionConfig>();
    stats.fromJson(j.value("stats", json::object()));
    entries.clear();
    for (auto& e : j.value("entries", json::array())) entries.push_back(entryFromJson(e));
    dirty = false;
}

}  // namespace claude
