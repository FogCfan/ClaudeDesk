// Comptes d'IA : intégration du Hub (src/providers) dans l'application et page 4 « Comptes » (Ctrl+5).
//
// Ce qu'apporte cette page, inspirée de free-claude-code (proxy local qui fait parler Claude Code à d'autres
// fournisseurs) :
//   - plusieurs comptes, sur plusieurs fournisseurs (Claude abonnement / clé API, offres gratuites NVIDIA NIM, Groq,
//     Cerebras, Gemini, OpenRouter, GitHub Models, serveurs locaux, DeepSeek, Kimi, GLM…) ;
//   - l'usage de chacun (débit, quotas du jour, budget du mois, pauses après refus) et l'économie réalisée ;
//   - le routage automatique des tâches (récaps, agents de l'orchestrateur, conversations) vers le compte le moins
//     coûteux qui sait faire, avec secours ;
//   - les abonnements (prix, échéances, valeur tirée de chacun).
#include <algorithm>
#include <cmath>

#include <imgui.h>
#include <imgui_stdlib.h>

#include "app/App.h"
#include "ui/Theme.h"
#include "util/Paths.h"
#include "util/Strings.h"

using nlohmann::json;

namespace app {

namespace {

std::string pct(double f) { return std::to_string((int)std::lround(std::clamp(f, 0.0, 9.99) * 100)) + " %"; }

std::string money(double usd) {
    char b[32];
    if (usd >= 100) std::snprintf(b, sizeof b, "%.0f $", usd);
    else if (usd >= 1) std::snprintf(b, sizeof b, "%.2f $", usd);
    else std::snprintf(b, sizeof b, "%.3f $", usd);
    std::string s = b;
    util::replaceAll(s, ".", ",");
    return s;
}

std::string amount(double v, const std::string& cur) {
    char b[32];
    std::snprintf(b, sizeof b, "%.2f", v);
    std::string s = b;
    util::replaceAll(s, ".", ",");
    if (util::endsWith(s, ",00")) s.resize(s.size() - 3);
    return s + " " + cur;
}

ImVec4 planColor(prov::PlanKind k) {
    const auto& pal = ui::palette();
    switch (k) {
        case prov::PlanKind::Free: return pal.ok;
        case prov::PlanKind::Local: return pal.link;
        case prov::PlanKind::Subscription: return pal.accent;
        default: return pal.warn;
    }
}

void dimWrapped(const char* text) {
    ImGui::PushStyleColor(ImGuiCol_Text, ui::palette().dim);
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextUnformatted(text);
    ImGui::PopTextWrapPos();
    ImGui::PopStyleColor();
}

// Carte : fond, coins arrondis, contenu dans un groupe ; renvoie la hauteur utilisée.
struct Card {
    ImVec2 p0;
    float w;
    ImDrawList* dl;
    explicit Card(float width) : p0(ImGui::GetCursorScreenPos()), w(width), dl(ImGui::GetWindowDrawList()) {
        dl->ChannelsSplit(2);
        dl->ChannelsSetCurrent(1);
        const float pad = ImGui::GetFontSize() * 0.6f;
        ImGui::SetCursorScreenPos(ImVec2(p0.x + pad, p0.y + pad));
        ImGui::BeginGroup();
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + w - 2 * pad);
    }
    void end(const ImVec4* stripe = nullptr) {
        const float pad = ImGui::GetFontSize() * 0.6f;
        ImGui::PopTextWrapPos();
        ImGui::EndGroup();
        ImVec2 p1(p0.x + w, ImGui::GetItemRectMax().y + pad);
        dl->ChannelsSetCurrent(0);
        dl->AddRectFilled(p0, p1, ui::col(ui::palette().cardBg), 4.0f);
        if (stripe) dl->AddRectFilled(p0, ImVec2(p0.x + 3, p1.y), ui::col(*stripe), 4.0f, ImDrawFlags_RoundCornersLeft);
        dl->ChannelsMerge();
        ImGui::SetCursorScreenPos(ImVec2(p0.x, p1.y));
        ImGui::Dummy(ImVec2(w, ImGui::GetStyle().ItemSpacing.y));
    }
};

}  // namespace

// ===========================================================================================================
// Intégration
// ===========================================================================================================

void App::initAccounts() {
    hub_.init(dataDir_, &usage_);
    if (hub_.book().anyGatewayAccount() && !hub_.gateway().running())
        toast("Passerelle des comptes d'IA : démarrage impossible (port occupé ?).", true);
}

void App::applyPendingFallbacks() {
    // Bascules sur Claude demandées pendant la lecture d'un processus : appliquées ici, hors de cette lecture.
    if (pendingFallbacks_.empty()) return;
    std::vector<std::string> ids;
    ids.swap(pendingFallbacks_);
    for (const std::string& id : ids)
        for (auto& oc : open_)
            if (oc->session->localId == id) {
                auto& s = *oc->session;
                hub_.releaseRoute(id);
                sessionRoutes_.erase(id);
                s.config.account = prov::kDefaultClaudeAccount;
                s.dirty = true;
                if (!s.resendLast("Comptes gratuits indisponibles : message renvoyé sur Claude."))
                    s.stop();  // le prochain message partira sur Claude
            }
}

bool App::fallbackPending(const std::string& localId) const {
    return std::find(pendingFallbacks_.begin(), pendingFallbacks_.end(), localId) != pendingFallbacks_.end();
}

void App::tickAccounts() {
    applyPendingFallbacks();  // déjà fait avant l'orchestrateur ; ici pour une bascule demandée entre-temps
    if (now_ - accountsLastTick_ < 0.5) return;
    accountsLastTick_ = now_;
    int64_t t = util::nowUnix();
    for (auto it = sessionRoutes_.begin(); it != sessionRoutes_.end();) {
        bool open = false;
        for (auto& oc : open_)
            if (oc->session->localId == it->first) open = true;
        if (open) {
            ++it;
            continue;
        }
        hub_.releaseRoute(it->first);
        it = sessionRoutes_.erase(it);
    }
    size_t before = hub_.events().size();
    hub_.tick(t);
    // Une bascule de la passerelle sur un compte de secours se voit dans le fil d'activité.
    if (hub_.events().size() > before) {
        size_t fresh = std::min(hub_.events().size() - before, (size_t)5);
        for (size_t i = 0; i < fresh; ++i) {
            const prov::GatewayEvent& e = hub_.events()[i];
            if (!e.failover) continue;
            ActivityEvent ev;
            ev.time = e.time;
            ev.title = e.label.empty() ? "Passerelle" : e.label;
            ev.text = hub_.accountName(e.account) + " refuse (" + util::truncateUtf8(e.message, 80) + ") : compte suivant.";
            ev.kind = ActivityKind::Attention;
            activity_.push_front(ev);
            ++activitySeq_;
        }
    }
}

bool App::folderConfidential(const ws::Folder* f) const {
    if (!f) return false;
    const ws::Folder* p = f->project();
    return p && p->confidential;
}

bool App::claudeOnlySession(const std::string& id) const {
    const claude::OrchRun* run = orchRunOf(id);
    return run && run->engine.settings.excellence() && isOrchConversation(id);
}

prov::RouteRequest App::routeRequestFor(const OpenConversation& oc) const {
    const auto& s = *oc.session;
    prov::RouteRequest r;
    r.role = isOrchBrain(s.localId) ? prov::Role::Brain : isOrchConversation(s.localId) ? prov::Role::Agent : prov::Role::Chat;
    r.model = !s.config.model.empty() ? s.config.model : s.stats.lastModel;
    r.effort = s.config.effort;
    r.contextTokens = s.stats.contextTokens;
    ws::Folder* f = const_cast<App*>(this)->folderOf(oc);
    r.sensitive = folderConfidential(f);
    if (claudeOnlySession(s.localId)) r.lane = "claude";
    return r;
}

std::vector<claude::EnvOverride> App::sessionEnvironment(claude::ClaudeSession& s) {
    OpenConversation* oc = nullptr;
    for (auto& o : open_)
        if (o->session.get() == &s) oc = o.get();
    const int64_t t = util::nowUnix();
    prov::RouteDecision d;
    auto it = sessionRoutes_.find(s.localId);
    const std::string& acc = s.config.account;
    // Excellence : seuls les comptes Claude servent l'orchestration, même si un autre compte a été choisi à la main.
    const bool top = claudeOnlySession(s.localId);
    auto isClaude = [&](const std::string& id) {
        if (id == prov::kDefaultClaudeAccount) return true;
        const prov::Account* a = hub_.book().find(id);
        return a && a->isClaude();
    };
    if (top && !(it != sessionRoutes_.end() && !it->second.viaGateway && isClaude(it->second.account) &&
                 (acc.empty() || !isClaude(acc) || it->second.account == acc))) {
        if (!acc.empty() && isClaude(acc)) d = hub_.decisionFor(acc);
        else {
            prov::RouteRequest r = oc ? routeRequestFor(*oc) : prov::RouteRequest{};
            r.lane = "claude";
            d = hub_.route(r, t);
        }
        sessionRoutes_[s.localId] = d;
    } else if (it != sessionRoutes_.end() && (top || acc.empty() || it->second.account == acc)) {
        d = it->second;  // décision déjà prise (orchestrateur, ou démarrage précédent)
    } else if (acc.empty()) {
        prov::RouteRequest r = oc ? routeRequestFor(*oc) : prov::RouteRequest{};
        d = hub_.route(r, t);
        sessionRoutes_[s.localId] = d;
        if (d.economized) hub_.logDecision(s.title.empty() ? "conversation" : s.title, d, t);
    } else {
        d = hub_.decisionFor(acc);
        sessionRoutes_[s.localId] = d;
    }
    std::string err;
    auto env = hub_.environmentFor(d, s.localId, s.title, &err);
    if (!err.empty()) {
        hub_.logError(s.title, err, t);
        toast(err, true);
    }
    s.accountLabel = d.account == prov::kDefaultClaudeAccount ? std::string() : hub_.accountName(d.account);
    // Clé API : le cerveau de l'orchestrateur garde son cache 1 h (voir OrchestratorSettings::brainLongCache).
    // Variable vérifiée dans le CLI : « Unset = automatic: 1 hour on a Claude subscription […], 5 minutes on an API key ».
    const claude::OrchRun* owner = orchRunOf(s.localId);
    if (apiBilling() && d.account == prov::kDefaultClaudeAccount && owner && owner->engine.settings.brainLongCache &&
        isOrchBrain(s.localId))
        env.push_back({"CLAUDE_CODE_PROMPT_CACHE_TTL", std::string("1h")});
    // Excellence : les sous-agents lancés dans la session (Agent, équipes, workflows) suivent aussi. Variables
    // officielles (documentation des sous-agents, CLI 2.1.257 et plus) ; FORCE passe devant le modèle demandé à
    // l'appel et celui des définitions d'agents.
    excellenceSessions_.erase(s.localId);
    if (top) {
        if (std::string m = owner->engine.effectiveModel("opus"); !m.empty()) {  // claudeOnly : propriétaire connue
            env.push_back({"CLAUDE_CODE_SUBAGENT_MODEL", claude::cliModelArg(m)});
            env.push_back({"CLAUDE_CODE_SUBAGENT_MODEL_FORCE", std::string("1")});
            excellenceSessions_.insert(s.localId);
        }
    }
    return env;
}

void App::setConversationAccount(OpenConversation& oc, const std::string& account) {
    auto& s = *oc.session;
    if (s.config.account == account) return;
    sessionRoutes_.erase(s.localId);
    claude::SessionConfig cfg = s.config;
    cfg.account = account;
    s.applyConfig(cfg);  // relance le processus (--resume) avec le nouvel environnement
    s.dirty = true;
    hub_.logDecision(s.title, account.empty() ? prov::RouteDecision{} : hub_.decisionFor(account), util::nowUnix());
}

std::string App::sessionAccountLabel(const claude::ClaudeSession& s) const {
    auto it = sessionRoutes_.find(s.localId);
    std::string acc = it != sessionRoutes_.end() ? it->second.account : s.config.account;
    std::string serving = hub_.servingAccount(s.localId);
    if (!serving.empty()) acc = serving;  // un secours a pris le relais
    if (acc.empty() || acc == prov::kDefaultClaudeAccount) return "Claude";
    return hub_.accountName(acc);
}

void App::onProviderUnavailable(claude::ClaudeSession& s) {
    const int64_t t = util::nowUnix();
    hub_.logError(s.title, "Aucun compte de la passerelle disponible : " + util::truncateUtf8(s.providerError, 200), t);
    if (!hub_.book().policy.fallbackToClaude) {
        toast("« " + util::truncateUtf8(s.title, 40) + " » : aucun compte disponible (secours Claude désactivé).", true);
        return;
    }
    // Secours : la conversation repasse sur Claude et le message est renvoyé (l'historique est local, il suit).
    hub_.noteFallback();
    pendingFallbacks_.push_back(s.localId);
}

bool App::accountTurnFinished(claude::ClaudeSession& s) {
    const int64_t t = util::nowUnix();
    auto it = sessionRoutes_.find(s.localId);
    std::string acc = it != sessionRoutes_.end() ? it->second.account : s.config.account;
    const claude::TurnStat* ts = s.stats.turnHistory.empty() ? nullptr : &s.stats.turnHistory.back();
    long long in = ts ? ts->inputTokens : 0, out = ts ? ts->outputTokens : 0;
    if (it != sessionRoutes_.end() && it->second.viaGateway) {
        // Le coût que calcule la CLI est celui qu'aurait facturé Claude : c'est l'économie réalisée.
        std::string serving = hub_.servingAccount(s.localId);
        hub_.ledger().addEquivalent(serving.empty() ? acc : serving, t, s.lastTurnCostUsd);
        return false;
    }
    if (acc.empty() || acc == prov::kDefaultClaudeAccount) {
        hub_.recordClaudeTurn(prov::kDefaultClaudeAccount, s.lastTurnCostUsd, in, out, apiBilling(), t, s.stats.lastModel);
        return true;  // dépense de la clé API par défaut, suivie comme avant (ApiBudget)
    }
    const prov::Account* a = hub_.book().find(acc);
    hub_.recordClaudeTurn(acc, s.lastTurnCostUsd, in, out, a && a->provider == "claude_api", t, s.stats.lastModel);
    return false;  // autre compte Claude : sa dépense est dans le journal des comptes, pas dans le crédit par défaut
}

void App::routeOneShot(claude::OneShot& j, prov::Role role, const std::string& model, bool confidential) {
    prov::RouteRequest r;
    r.role = role;
    r.model = model;
    r.sensitive = confidential;
    const int64_t t = util::nowUnix();
    prov::RouteDecision d = hub_.route(r, t);
    if (d.account == prov::kDefaultClaudeAccount) return;
    std::string key = "oneshot:" + util::newUuid().substr(0, 8);
    j.extraEnv = hub_.environmentFor(d, key, j.label);
    j.account = d.viaGateway ? key : d.account;  // passerelle : la route, pour retrouver le compte qui a servi
    hub_.logDecision(j.label, d, t);
}

// Appel servi par un autre compte qui traîne (ou attendu d'urgence par l'orchestrateur) : il repart sur Claude.
bool App::moveOneShotToClaude(claude::OneShot& j, const std::string& why) {
    if (j.finished() || j.account.empty()) return false;
    const int64_t t = util::nowUnix();
    if (util::startsWith(j.account, "oneshot:")) hub_.releaseRoute(j.account);
    hub_.logError(j.label, "repart sur Claude — " + why, t);
    hub_.noteFallback();
    return j.restartOnClaude();
}

// Délai des appels servis par un autre compte (récaps, synthèses) : au-delà, sur Claude.
void App::tickOneShotFallbacks() {
    for (auto& j : jobs_)
        if (!j->finished() && !j->account.empty() && j->fallbackAfterSec > 0 && j->elapsedSec() > j->fallbackAfterSec)
            moveOneShotToClaude(*j, "pas de réponse en " + std::to_string(j->fallbackAfterSec) + " s");
}

bool App::oneShotFinished(claude::OneShot& j) {
    if (j.account.empty()) return true;
    const int64_t t = util::nowUnix();
    if (util::startsWith(j.account, "oneshot:")) {
        std::string serving = hub_.servingAccount(j.account);
        if (!serving.empty()) hub_.ledger().addEquivalent(serving, t, j.costUsd());
        hub_.releaseRoute(j.account);
        return false;
    }
    const prov::Account* a = hub_.book().find(j.account);
    hub_.recordClaudeTurn(j.account, j.costUsd(), 0, 0, a && a->provider == "claude_api", t, "");
    return false;
}

void App::refreshAccountUsage(const std::string& accountId) {
    const prov::Account* a = hub_.book().find(accountId);
    if (!a || !a->isClaude() || claudeExe_.empty()) return;
    std::string target = "#usage:" + accountId;
    for (auto& j : jobs_)
        if (j->target == target) return;
    auto job = std::make_unique<claude::OneShot>();
    job->label = "Usage : " + a->displayName();
    job->target = target;
    job->streamJson = true;
    job->slashCommands = true;
    job->extraEnv = hub_.environmentFor(hub_.decisionFor(accountId), target, job->label);
    std::string id = accountId;
    job->onEvent = [this, id](const json& j) {
        claude::UsageTracker* u = hub_.claudeUsage(id);
        if (!u) return;
        std::string type = j.value("type", ""), txt;
        if (type == "rate_limit_event") u->onRateLimitEvent(j.value("rate_limit_info", json::object()));
        if (type == "assistant" && j.contains("message") && j["message"].is_object())
            for (const auto& b : j["message"].value("content", json::array()))
                if (b.is_object() && b.value("type", "") == "text") txt += b.value("text", "");
        if (!txt.empty() && u->onUsageText(txt)) u->dirty = true;
    };
    job->onDone = [this, id](claude::OneShot& j) {
        hub_.releaseRoute("#usage:" + id);
        j.account.clear();
        if (!j.ok()) toast("Mesure impossible : " + util::truncateUtf8(j.error(), 200), true);
    };
    if (job->start(claudeExe_, "haiku", "/usage", util::pathToUtf8(util::homeDir()))) jobs_.push_back(std::move(job));
}

// ===========================================================================================================
// Puce de la barre sous le fil
// ===========================================================================================================

void App::drawAccountChip(OpenConversation& oc) {
    auto& s = *oc.session;
    const auto& pal = ui::palette();
    std::string cur = s.config.account.empty() ? "Auto · " + sessionAccountLabel(s) : sessionAccountLabel(s);
    std::string label = cur + "  ▾###qaccount";
    ui::sameLineIfFits(ui::buttonWidth(label.c_str()));
    bool economized = sessionAccountLabel(s) != "Claude";
    if (ui::chip(label.c_str(), economized ? &pal.ok : &pal.dim)) ImGui::OpenPopup("##qaccountpop");
    if (ImGui::IsItemHovered()) {
        auto it = sessionRoutes_.find(s.localId);
        ImGui::SetTooltip("Compte d'IA qui répond dans cette conversation%s%s\nLe changer relance la session (historique conservé).",
                          it != sessionRoutes_.end() ? "\n" : "", it != sessionRoutes_.end() ? it->second.reason.c_str() : "");
    }
    if (ImGui::BeginPopup("##qaccountpop")) {
        if (ImGui::Selectable("Automatique (politique de routage)", s.config.account.empty())) setConversationAccount(oc, "");
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", prov::routingModeSummary(hub_.book().policy.mode));
        if (ImGui::Selectable("Claude (compte par défaut)", s.config.account == prov::kDefaultClaudeAccount))
            setConversationAccount(oc, prov::kDefaultClaudeAccount);
        ImGui::Separator();
        bool confidential = folderConfidential(folderOf(oc));
        for (const prov::Account& a : hub_.book().accounts) {
            std::string why = hub_.unusableReason(a);
            if (confidential && !a.isLocal() && !a.isClaude() && (!a.trusted || a.mayTrainOnData())) why = "projet confidentiel";
            std::string l = a.displayName() + "  ·  " + prov::planKindLabel(a.plan);
            ImGui::BeginDisabled(!why.empty());
            if (ImGui::Selectable(l.c_str(), s.config.account == a.id)) setConversationAccount(oc, a.id);
            ImGui::EndDisabled();
            if (!why.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", why.c_str());
        }
        ImGui::Separator();
        if (ImGui::Selectable("Gérer les comptes…")) page_ = 4;
        ImGui::EndPopup();
    }
}

// ===========================================================================================================
// Panneau Usage : une ligne par compte
// ===========================================================================================================

void App::drawAccountsUsageSection() {
    if (hub_.book().accounts.empty()) return;
    const auto& pal = ui::palette();
    const int64_t t = util::nowUnix();
    ImGui::Spacing();
    ImGui::SeparatorText("Comptes d'IA");
    double saved = hub_.savedThisMonth(t);
    if (saved > 0.005) {
        ImGui::TextColored(pal.ok, "Économisé ce mois : %s", money(saved).c_str());
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Ce qu'aurait coûté sur Claude (tarif public) le travail fait par les autres comptes.");
    }
    for (const prov::Account& a : hub_.book().accounts) {
        if (!a.enabled) continue;
        ImGui::PushID(a.id.c_str());
        std::string value;
        double frac = 0;
        prov::Health h = hub_.ledger().health(a.id);
        if (a.isClaude()) {
            const claude::UsageTracker* u = hub_.claudeUsage(a.id);
            const claude::RateWindow* w = u ? u->find("five_hour") : nullptr;
            frac = w ? w->current(t) : 0;
            value = w ? pct(frac) : "—";
        } else {
            prov::Availability av = hub_.ledger().check(a, t, 0);
            prov::DayTotals d = hub_.ledger().day(a.id, t);
            frac = std::max(av.dayFraction, av.monthFraction);
            value = std::to_string(d.requests) + " req.";
            if (a.effectiveLimits().rpd > 0) value += " / " + std::to_string(a.effectiveLimits().rpd);
        }
        std::string note;
        if (!hub_.usable(a)) note = hub_.unusableReason(a);
        else if (h.cooldownUntil > t) note = "en pause " + util::humanDuration(h.cooldownUntil - t);
        ui::meterRow(a.displayName().c_str(), (float)frac, value.c_str(), note.empty() ? nullptr : note.c_str(), nullptr,
                     ("##acc" + a.id).c_str());
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s · %s", prov::planKindLabel(a.plan), a.def() ? a.def()->name.c_str() : "");
        ImGui::PopID();
    }
    if (ui::chip("Gérer les comptes…")) page_ = 4;
}

// ===========================================================================================================
// Page « Comptes »
// ===========================================================================================================

void App::drawAccountsPage() {
    const auto& pal = ui::palette();
    const float fs = ImGui::GetFontSize();
    ImGui::Spacing();
    ImGui::PushFont(fontBold, 0.0f);
    ImGui::TextColored(pal.accent, "Comptes d'IA");
    ImGui::PopFont();
    ImGui::SameLine();
    ImGui::TextColored(pal.dim, "— budgets, abonnements et routage automatique");
    ImGui::Spacing();
    static const char* tabs[] = {"Vue d'ensemble", "Comptes", "Abonnements", "Routage", "Journal"};
    ui::segmented("##acctabs", &accountsTab_, tabs, 5);
    ImGui::Separator();
    ImGui::BeginChild("##accbody", ImVec2(0, 0), ImGuiChildFlags_None);
    const float w = std::min(ImGui::GetContentRegionAvail().x, fs * 60);
    switch (accountsTab_) {
        case 1: drawAccountsList(w); break;
        case 2: drawSubscriptions(w); break;
        case 3: drawRoutingSettings(w); break;
        case 4: drawAccountsJournal(w); break;
        default: drawAccountsOverview(w); break;
    }
    ImGui::EndChild();
}

// --- Vue d'ensemble -------------------------------------------------------------------------------------------

void App::drawAccountsOverview(float width) {
    const auto& pal = ui::palette();
    const float fs = ImGui::GetFontSize();
    const int64_t t = util::nowUnix();
    const auto& book = hub_.book();
    ImGui::Spacing();

    // Chiffres du mois : abonnements, dépenses à l'usage, économie, mode de routage.
    {
        double saved = hub_.savedThisMonth(t);
        double spent = hub_.spentThisMonth(t) + usage_.api.spentThisMonth(t);
        std::string subs = book.monthlyTotalText(t);
        struct Fig {
            const char* label;
            std::string value;
            ImVec4 color;
            const char* help;
        } figs[] = {
            {"Abonnements / mois", subs, ImGui::GetStyleColorVec4(ImGuiCol_Text), "Total des abonnements actifs (onglet Abonnements)."},
            {"Dépensé ce mois", money(spent), spent > 0 ? pal.warn : pal.dim, "Clés API et comptes à l'usage (hors abonnements)."},
            {"Économisé ce mois", money(saved), saved > 0 ? pal.ok : pal.dim,
             "Ce qu'aurait coûté sur Claude, au tarif public, le travail fait par les comptes gratuits, locaux et bon marché."},
            {"Routage", prov::routingModeLabel(book.policy.mode),
             book.policy.mode == prov::RoutingMode::Off ? pal.dim : pal.ok, prov::routingModeSummary(book.policy.mode)},
        };
        const int n = 4;
        const float gap = ImGui::GetStyle().ItemSpacing.x;
        int cols = width >= fs * 40 ? 4 : 2;
        float cw = (width - gap * (cols - 1)) / cols;
        for (int i = 0; i < n; ++i) {
            if (i % cols) ImGui::SameLine(0, gap);
            ImGui::BeginGroup();
            Card c(cw);
            ImGui::TextColored(pal.dim, "%s", figs[i].label);
            ImGui::PushFont(fontBold, fs * 1.35f);
            ImGui::TextColored(figs[i].color, "%s", figs[i].value.c_str());
            ImGui::PopFont();
            c.end();
            ImGui::EndGroup();
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", figs[i].help);
        }
    }

    ImGui::Spacing();
    ImGui::SeparatorText("Disponibilité");
    if (book.accounts.empty()) {
        dimWrapped("Seul votre compte Claude est configuré. Ajoutez des comptes gratuits (NVIDIA NIM, Groq, Gemini…) ou un "
                   "modèle local : ClaudeDesk leur confiera les récaps et les tâches simples, et gardera votre forfait Claude "
                   "pour ce qui en a besoin.");
        ImGui::Spacing();
        if (ImGui::Button("Ajouter un compte")) {
            accountsTab_ = 1;
            accountAdding_ = true;
        }
    }
    // Claude par défaut, puis chaque compte : une jauge par cellule, en grille (deux colonnes si la place le permet).
    const float gapX = fs * 1.5f;
    const int gridCols = width >= fs * 44 ? 2 : 1;
    const float cellW = (width - gapX * (gridCols - 1)) / gridCols;
    int cell = 0;
    auto row = [&](const std::string& name, const std::string& plan, const ImVec4& planCol, double frac, const std::string& value,
                   const std::string& note, bool down) {
        if (cell % gridCols) ImGui::SameLine(0, gapX);
        ++cell;
        ImGui::PushID(name.c_str());
        ImGui::BeginChild("##cell", ImVec2(cellW, 0), ImGuiChildFlags_AutoResizeY);
        std::string label = name + "  ";
        ImVec2 p = ImGui::GetCursorScreenPos();
        ui::meterRow(label.c_str(), (float)frac, value.c_str(), nullptr, nullptr, ("##ov" + name).c_str());
        // Formule en couleur, juste après le nom
        ImGui::GetWindowDrawList()->AddText(ImVec2(p.x + ImGui::CalcTextSize(label.c_str()).x, p.y), ui::col(planCol),
                                            plan.c_str());
        ImGui::TextColored(down ? pal.warn : pal.dim, "%s", note.empty() ? " " : note.c_str());
        ImGui::EndChild();
        ImGui::PopID();
    };
    {
        const claude::RateWindow* five = usage_.find("five_hour");
        const claude::RateWindow* week = usage_.find("seven_day");
        double f = five ? five->current(t) : 0;
        std::string note = week ? "semaine " + pct(week->current(t)) : std::string();
        row("Claude" + (usage_.subscription.empty() ? std::string() : " (" + usage_.subscription + ")"),
            apiBilling() ? "clé API" : "abonnement", pal.accent, f, five ? "5 h : " + pct(f) : "non mesuré", note, false);
    }
    for (const prov::Account& a : book.accounts) {
        if (!a.enabled) continue;
        prov::Health h = hub_.ledger().health(a.id);
        bool down = !hub_.usable(a) || h.cooldownUntil > t;
        std::string note = !hub_.usable(a) ? hub_.unusableReason(a)
                           : h.cooldownUntil > t ? "en pause " + util::humanDuration(h.cooldownUntil - t)
                                                 : std::string();
        if (a.isClaude()) {
            const claude::UsageTracker* u = hub_.claudeUsage(a.id);
            const claude::RateWindow* w = u ? u->find("five_hour") : nullptr;
            double f = w ? w->current(t) : 0;
            row(a.displayName(), prov::planKindLabel(a.plan), planColor(a.plan), f, w ? "5 h : " + pct(f) : "non mesuré", note, down);
            continue;
        }
        prov::Availability av = hub_.ledger().check(a, t, 0);
        prov::DayTotals d = hub_.ledger().day(a.id, t);
        prov::Limits lim = a.effectiveLimits();
        std::string value = std::to_string(d.requests) + (lim.rpd > 0 ? " / " + std::to_string(lim.rpd) : "") + " req. aujourd'hui";
        if (lim.tpd > 0) value += " · " + util::humanTokens(d.inputTokens + d.outputTokens) + " / " + util::humanTokens(lim.tpd);
        if (a.monthlyBudget > 0)
            value += " · " + money(hub_.ledger().month(a.id, t).costUsd) + " / " + money(a.monthlyBudget);
        row(a.displayName(), prov::planKindLabel(a.plan), planColor(a.plan), std::max(av.dayFraction, av.monthFraction), value,
            note, down);
    }

    // Activité des 14 derniers jours : requêtes servies hors Claude par jour.
    if (!book.accounts.empty()) {
        ImGui::Spacing();
        ImGui::SeparatorText("Travail confié aux autres comptes (14 jours)");
        std::vector<double> perDay(14, 0), equiv(14, 0);
        for (const prov::Account& a : book.accounts) {
            if (a.isClaude()) continue;
            auto days = hub_.ledger().days(a.id, 14, t);
            for (int i = 0; i < 14 && i < (int)days.size(); ++i) {
                perDay[i] += days[i].requests;
                equiv[i] += days[i].equivUsd;
            }
        }
        double mx = 1, total = 0;
        for (double v : perDay) mx = std::max(mx, v), total += v;
        if (total <= 0) ImGui::TextDisabled("Rien pour l'instant : les récaps et tâches confiés aux autres comptes apparaîtront ici.");
        else {
        const float h = fs * 3.2f, bw = std::min(fs * 1.6f, (width - fs) / 14.0f);
        ImVec2 p = ImGui::GetCursorScreenPos();
        ImDrawList* dl = ImGui::GetWindowDrawList();
        for (int i = 0; i < 14; ++i) {
            float bh = (float)(perDay[i] / mx) * h;
            ImVec2 a(p.x + i * bw + 1, p.y + h - bh), b(p.x + (i + 1) * bw - 2, p.y + h);
            dl->AddRectFilled(ImVec2(a.x, p.y + h - 1), b, ui::col(pal.dim, 0.35f));
            if (bh > 0) dl->AddRectFilled(a, b, ui::col(i == 13 ? pal.accent : pal.ok, 0.85f), 2.0f);
        }
        ImGui::InvisibleButton("##hist14", ImVec2(bw * 14, h));
        if (ImGui::IsItemHovered()) {
            int i = std::clamp((int)((ImGui::GetMousePos().x - p.x) / bw), 0, 13);
            ImGui::SetTooltip("%s\n%d requêtes · %s équivalent Claude", i == 13 ? "aujourd'hui" : ("il y a " + std::to_string(13 - i) + " j").c_str(),
                              (int)perDay[i], money(equiv[i]).c_str());
        }
        }
    }

    // Abonnements à venir
    if (!book.subscriptions.empty()) {
        ImGui::Spacing();
        ImGui::SeparatorText("Prochaines échéances");
        std::vector<std::pair<int64_t, const prov::Subscription*>> next;
        for (const prov::Subscription& s : book.subscriptions)
            if (int64_t r = s.nextRenewal(t); r > 0) next.push_back({r, &s});
        std::sort(next.begin(), next.end(), [](auto& x, auto& y) { return x.first < y.first; });
        for (size_t i = 0; i < next.size() && i < 4; ++i) {
            ImGui::TextUnformatted(next[i].second->name.c_str());
            ImGui::SameLine();
            ImGui::TextColored(pal.dim, "· %s le %s (dans %s)", amount(next[i].second->price, next[i].second->currency).c_str(),
                               util::humanDate(next[i].first).substr(0, 5).c_str(), util::humanDuration(next[i].first - t).c_str());
        }
        if (next.empty()) ImGui::TextDisabled("Aucun renouvellement prévu.");
    }
}

// --- Comptes --------------------------------------------------------------------------------------------------

void App::drawClaudeDefaultCard(float width) {
    const auto& pal = ui::palette();
    const int64_t t = util::nowUnix();
    Card c(width);
    ImGui::PushFont(fontBold, 0.0f);
    ImGui::TextUnformatted("Claude — compte de Claude Code");
    ImGui::PopFont();
    ImGui::SameLine();
    ui::badge(apiBilling() ? "clé API" : "abonnement", pal.accent);
    std::string who = auth_.known && !auth_.email.empty() ? auth_.email : std::string("connexion du CLI");
    ImGui::TextColored(pal.dim, "%s%s", who.c_str(), usage_.subscription.empty() ? "" : (" · " + usage_.subscription).c_str());
    if (const claude::RateWindow* five = usage_.find("five_hour")) {
        double f = five->current(t);
        ui::usageBar((float)f, ("session de 5 h : " + pct(f)).c_str(), 0, width * 0.55f, "##cdef5");
    }
    dimWrapped("Toujours disponible ; il sert tout ce que la politique de routage ne confie pas ailleurs. Facturation : "
               "Configuration › Général (abonnement ou clé API).");
    c.end(&pal.accent);
}

void App::drawAccountCard(prov::Account& a, float width) {
    const auto& pal = ui::palette();
    const int64_t t = util::nowUnix();
    ImGui::PushID(a.id.c_str());
    ImVec4 stripe = a.enabled ? planColor(a.plan) : pal.dim;
    Card c(width);
    ImGui::PushFont(fontBold, 0.0f);
    ImGui::TextColored(a.enabled ? ImGui::GetStyleColorVec4(ImGuiCol_Text) : pal.dim, "%s", a.displayName().c_str());
    ImGui::PopFont();
    ImGui::SameLine();
    ui::badge(prov::planKindLabel(a.plan), planColor(a.plan));
    if (a.isLocal()) {
        ImGui::SameLine();
        ui::badge("local", pal.link);
    }
    if (a.mayTrainOnData()) {
        ImGui::SameLine();
        ui::badge("données", pal.warn);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("L'offre gratuite de ce fournisseur peut servir à entraîner ses modèles : jamais utilisé pour un "
                              "projet confidentiel.");
    }
    const prov::ProviderDef* d = a.def();
    std::string sub = (d ? d->name : a.provider) + " · " + prov::apiFormatLabel(a.apiFormat());
    if (!a.isClaude()) sub += " · jusqu'au niveau " + std::string(prov::tierLabel(a.effectiveMaxTier()));
    ImGui::TextColored(pal.dim, "%s", sub.c_str());

    // État et usage
    std::string why = hub_.unusableReason(a);
    prov::Health h = hub_.ledger().health(a.id);
    if (!why.empty()) ImGui::TextColored(a.enabled ? pal.warn : pal.dim, "%s", why.c_str());
    else if (h.cooldownUntil > t)
        ImGui::TextColored(pal.warn, "En pause %s — %s", util::humanDuration(h.cooldownUntil - t).c_str(),
                           util::truncateUtf8(h.lastError, 120).c_str());
    if (a.isClaude()) {
        const claude::UsageTracker* u = hub_.claudeUsage(a.id);
        const claude::RateWindow* w = u ? u->find("five_hour") : nullptr;
        if (w) ui::usageBar((float)w->current(t), ("session de 5 h : " + pct(w->current(t))).c_str(), 0, width * 0.55f);
    } else {
        prov::DayTotals day = hub_.ledger().day(a.id, t), month = hub_.ledger().month(a.id, t);
        prov::Availability av = hub_.ledger().check(a, t, 0);
        std::string line = "Aujourd'hui : " + std::to_string(day.requests) + " req., " +
                           util::humanTokens(day.inputTokens + day.outputTokens) + " jetons";
        if (month.equivUsd > 0) line += " · ce mois : " + money(month.equivUsd) + " économisés";
        if (month.costUsd > 0) line += " · dépensé " + money(month.costUsd);
        ImGui::TextUnformatted(line.c_str());
        if (av.dayFraction > 0 || av.monthFraction > 0)
            ui::usageBar((float)std::max(av.dayFraction, av.monthFraction), pct(std::max(av.dayFraction, av.monthFraction)).c_str(), 0,
                         width * 0.55f);
    }
    // Actions
    if (ui::chip(accountEditing_ == a.id ? "Fermer la fiche" : "Modifier")) {
        accountEditing_ = accountEditing_ == a.id ? std::string() : a.id;
        accountKeyDraft_.clear();
        accountKeyError_.clear();
    }
    ImGui::SameLine();
    prov::ProbeState ps = hub_.probeState(a.id);
    ImGui::BeginDisabled(ps.running || a.isClaude());
    if (ui::chip(ps.running ? "Test…" : "Tester")) hub_.startProbe(a.id, "");
    ImGui::EndDisabled();
    if (a.isClaude()) {
        ImGui::SameLine();
        if (ui::chip("Mesurer l'usage")) refreshAccountUsage(a.id);
    }
    ImGui::SameLine();
    bool en = a.enabled;
    if (ImGui::Checkbox("Actif", &en)) {
        a.enabled = en;
        hub_.changed();
    }
    if (ps.done && !ps.running) {
        if (ps.ok) ImGui::TextColored(pal.ok, "✓ Répond en %.1f s : « %s »", ps.seconds, util::truncateUtf8(ps.text, 60).c_str());
        else ImGui::TextColored(pal.err, "✗ %s", util::truncateUtf8(ps.error, 240).c_str());
    }
    c.end(&stripe);
    ImGui::PopID();
}

void App::drawAccountsList(float width) {
    const auto& pal = ui::palette();
    ImGui::Spacing();
    if (ImGui::Button(accountAdding_ ? "Fermer" : "+ Ajouter un compte")) accountAdding_ = !accountAdding_;
    ImGui::SameLine();
    ImGui::TextColored(pal.dim, "Plusieurs comptes d'un même fournisseur sont possibles (quotas cumulés).");
    if (accountAdding_) drawAddAccount();
    ImGui::Spacing();
    drawClaudeDefaultCard(width);
    for (prov::Account& a : hub_.book().accounts) {
        drawAccountCard(a, width);
        if (accountEditing_ == a.id) drawAccountEditor();
    }
}

void App::drawAddAccount() {
    const auto& pal = ui::palette();
    const float fs = ImGui::GetFontSize();
    float avail = std::min(ImGui::GetContentRegionAvail().x, fs * 60);
    const float gap = ImGui::GetStyle().ItemSpacing.x;
    int cols = avail >= fs * 44 ? 3 : avail >= fs * 28 ? 2 : 1;
    float cw = (avail - gap * (cols - 1)) / cols;
    ImGui::Spacing();
    struct Group {
        const char* title;
        std::vector<prov::PlanKind> plans;
    } groups[] = {{"Gratuits", {prov::PlanKind::Free}},
                  {"Sur cette machine", {prov::PlanKind::Local}},
                  {"Claude, abonnements et payants", {prov::PlanKind::Subscription, prov::PlanKind::PayAsYouGo}}};
    for (auto& g : groups) {
        ImGui::SeparatorText(g.title);
        int i = 0;
        for (const prov::ProviderDef& d : prov::catalog()) {
            if (std::find(g.plans.begin(), g.plans.end(), d.plan) == g.plans.end()) continue;
            if (i % cols) ImGui::SameLine(0, gap);
            ++i;
            ImGui::PushID(d.id.c_str());
            ImGui::BeginGroup();
            Card c(cw);
            ImGui::PushFont(fontBold, 0.0f);
            ImGui::TextUnformatted(d.name.c_str());
            ImGui::PopFont();
            ImGui::TextColored(pal.dim, "%s", d.blurb.c_str());
            if (!d.limitsNote.empty()) ImGui::TextColored(pal.dim, "%s", d.limitsNote.c_str());
            if (ui::chip("Ajouter")) {
                prov::Account& a = hub_.book().addFromProvider(d.id, util::nowUnix());
                accountEditing_ = a.id;
                accountKeyDraft_.clear();
                accountKeyError_.clear();
                accountAdding_ = false;
                hub_.changed();
            }
            ImVec4 s = planColor(d.plan);
            c.end(&s);
            ImGui::EndGroup();
            ImGui::PopID();
        }
    }
}

void App::drawAccountEditor() {
    prov::Account* ap = hub_.book().find(accountEditing_);
    if (!ap) return;
    prov::Account& a = *ap;
    const auto& pal = ui::palette();
    const float fs = ImGui::GetFontSize();
    const prov::ProviderDef* d = a.def();
    bool changed = false;
    ImGui::PushID(("ed" + a.id).c_str());
    ImGui::Indent(fs);
    ImGui::BeginGroup();
    const float field = std::min(ImGui::GetContentRegionAvail().x, fs * 28);

    ImGui::SetNextItemWidth(field);
    if (ImGui::InputText("Nom", &a.label)) changed = true;

    // Clé / jeton
    if (!d || d->needsKey || a.isClaude()) {
        std::string what = a.provider == "claude_sub" ? "Jeton (claude setup-token)" : "Clé API";
        if (hub_.hasKey(a.id)) {
            ImGui::TextUnformatted((what + " : " + hub_.maskedKey(a.id)).c_str());
            ImGui::SameLine();
            if (ui::chip("Supprimer la clé")) {
                hub_.setKey(a.id, "", &accountKeyError_);
                changed = true;
            }
        }
        ImGui::SetNextItemWidth(field);
        ImGui::InputTextWithHint("##key", d && !d->keyHint.empty() ? d->keyHint.c_str() : "clé", &accountKeyDraft_,
                                 ImGuiInputTextFlags_Password);
        ImGui::SameLine();
        ImGui::BeginDisabled(util::trim(accountKeyDraft_).empty());
        if (ImGui::Button(hub_.hasKey(a.id) ? "Remplacer" : "Enregistrer")) {
            if (hub_.setKey(a.id, accountKeyDraft_, &accountKeyError_)) {
                accountKeyDraft_.clear();
                accountKeyError_.clear();
                changed = true;
                if (!a.isClaude()) hub_.startModelList(a.id);
            }
        }
        ImGui::EndDisabled();
        if (!accountKeyError_.empty()) ImGui::TextColored(pal.err, "%s", accountKeyError_.c_str());
        if (d && !d->keyUrl.empty()) {
            if (ui::chip(("Obtenir une clé : " + d->keyUrl).c_str())) util::openInShell(d->keyUrl);
        }
        if (a.provider == "claude_sub")
            dimWrapped("Pour un second abonnement Claude : dans un terminal, `claude setup-token` connecté à ce compte, puis "
                       "collez le jeton ici. ClaudeDesk le chiffre et ne l'utilise que pour les conversations de ce compte.");
        ImGui::TextColored(pal.dim, "Chiffrée sur ce PC (DPAPI) ; jamais transmise à Claude Code, seulement au fournisseur.");
    }

    // Adresse (personnalisé ou surcharge)
    if (!a.isClaude()) {
        ImGui::SetNextItemWidth(field);
        std::string hint = d ? d->baseUrl : "";
        if (ImGui::InputTextWithHint("Adresse du service", hint.empty() ? "https://…/v1" : hint.c_str(), &a.baseUrl)) changed = true;
        if (d && d->custom) {
            int fmt = a.apiFormat() == prov::ApiFormat::Anthropic ? 1 : 0;
            static const char* fmts[] = {"Compatible OpenAI", "Compatible Anthropic"};
            if (ui::segmented("##fmt", &fmt, fmts, 2)) {
                a.format = fmt ? "anthropic" : "openai";
                changed = true;
            }
        }
    }

    // Formule
    {
        int plan = (int)a.plan;
        static const char* plans[] = {"Gratuit", "Local", "Abonnement", "À l'usage"};
        ImGui::TextUnformatted("Formule");
        if (ui::segmented("##plan", &plan, plans, 4)) {
            a.plan = (prov::PlanKind)plan;
            changed = true;
        }
        if (a.plan == prov::PlanKind::PayAsYouGo) {
            ImGui::SetNextItemWidth(fs * 7);
            if (ImGui::InputDouble("Budget mensuel ($)", &a.monthlyBudget, 1, 5, "%.2f")) {
                a.monthlyBudget = std::max(0.0, a.monthlyBudget);
                changed = true;
            }
            ui::sideNote("0 = jamais choisi automatiquement (seulement à la main).");
            prov::Price p = a.effectivePrice();
            ImGui::SetNextItemWidth(fs * 5);
            if (ImGui::InputDouble("$/M entrée", &p.input, 0, 0, "%.2f")) {
                a.price.input = std::max(0.0, p.input);
                a.price.output = p.output;
                changed = true;
            }
            ImGui::SameLine();
            ImGui::SetNextItemWidth(fs * 5);
            if (ImGui::InputDouble("$/M sortie", &p.output, 0, 0, "%.2f")) {
                a.price.output = std::max(0.0, p.output);
                a.price.input = p.input;
                changed = true;
            }
        }
        if (a.plan == prov::PlanKind::Subscription || !hub_.book().subscriptions.empty()) {
            std::string cur = "aucun";
            if (const prov::Subscription* s = hub_.book().findSubscription(a.subscription)) cur = s->name;
            ImGui::SetNextItemWidth(field);
            if (ImGui::BeginCombo("Payé par l'abonnement", cur.c_str())) {
                if (ImGui::Selectable("aucun", a.subscription.empty())) {
                    a.subscription.clear();
                    changed = true;
                }
                for (const prov::Subscription& s : hub_.book().subscriptions)
                    if (ImGui::Selectable(s.name.c_str(), a.subscription == s.id)) {
                        a.subscription = s.id;
                        changed = true;
                    }
                ImGui::EndCombo();
            }
        }
    }

    // Modèles par niveau
    if (!a.isClaude()) {
        ImGui::Spacing();
        ImGui::TextUnformatted("Modèles du fournisseur pour chaque niveau de Claude");
        prov::ModelMap m = a.effectiveModels();
        prov::ProbeState ml = hub_.modelListState(a.id);
        auto modelField = [&](const char* label, std::string& v) {
            ImGui::SetNextItemWidth(field);
            bool c = false;
            std::string id = std::string("##m") + label;
            if (ImGui::InputTextWithHint(id.c_str(), "(niveau voisin)", &v)) c = true;
            ImGui::SameLine();
            ImGui::TextUnformatted(label);
            if (!ml.models.empty()) {
                ImGui::SameLine();
                std::string pop = std::string("##pick") + label;
                if (ui::chip((std::string("choisir▾###b") + label).c_str())) ImGui::OpenPopup(pop.c_str());
                if (ImGui::BeginPopup(pop.c_str())) {
                    ImGui::SetNextItemWidth(fs * 14);
                    ImGui::InputTextWithHint("##flt", "filtrer", &accountModelFilter_);
                    ImGui::BeginChild("##ml", ImVec2(fs * 22, fs * 14));
                    for (const std::string& name : ml.models) {
                        if (!accountModelFilter_.empty() && !util::containsInsensitive(name, accountModelFilter_)) continue;
                        if (ImGui::Selectable(name.c_str(), name == v)) {
                            v = name;
                            c = true;
                            ImGui::CloseCurrentPopup();
                        }
                    }
                    ImGui::EndChild();
                    ImGui::EndPopup();
                }
            }
            return c;
        };
        bool mc = false;
        mc |= modelField("Opus", m.opus);
        mc |= modelField("Sonnet", m.sonnet);
        mc |= modelField("Haiku", m.haiku);
        if (mc) {
            a.models = m;
            changed = true;
        }
        ImGui::BeginDisabled(ml.running);
        if (ui::chip(ml.running ? "Recherche…" : "Découvrir les modèles du fournisseur")) hub_.startModelList(a.id);
        ImGui::EndDisabled();
        if (ml.done && !ml.ok) {
            ImGui::SameLine();
            ImGui::TextColored(pal.err, "%s", util::truncateUtf8(ml.error, 160).c_str());
        } else if (ml.done) {
            ImGui::SameLine();
            ImGui::TextColored(pal.dim, "%d modèles", (int)ml.models.size());
        }
        int tier = a.effectiveMaxTier() - 1;
        static const char* tiers[] = {"Haiku", "Sonnet", "Opus"};
        ImGui::TextUnformatted("Peut remplacer Claude jusqu'au niveau");
        if (ui::segmented("##tier", &tier, tiers, 3)) {
            a.maxTier = tier + 1;
            changed = true;
        }
        ui::sideNote("Le routeur ne confie à ce compte que des tâches de ce niveau ou en dessous.");
    }

    // Limites
    if (!a.isClaude()) {
        ImGui::Spacing();
        prov::Limits l = a.effectiveLimits();
        bool lc = false;
        ImGui::TextUnformatted("Limites (celles de l'offre, indicatives : à ajuster)");
        auto intField = [&](const char* label, int& v, const char* tip) {
            ImGui::SetNextItemWidth(fs * 6);
            if (ImGui::InputInt(label, &v, 0)) {
                v = std::max(0, v);
                lc = true;
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s (0 = aucune)", tip);
        };
        intField("req/min", l.rpm, "Requêtes par minute");
        ImGui::SameLine();
        intField("req/jour", l.rpd, "Requêtes par jour");
        int tpdK = (int)(l.tpd / 1000);
        intField("k jetons/jour", tpdK, "Milliers de jetons par jour");
        l.tpd = (long long)tpdK * 1000;
        ImGui::SameLine();
        intField("simultanées", l.concurrent, "Requêtes en même temps (1 pour un serveur local)");
        int ctxK = l.maxContext / 1000;
        intField("k contexte", ctxK, "Contexte maximal en milliers de jetons : une conversation plus longue part ailleurs");
        l.maxContext = ctxK * 1000;
        ImGui::SameLine();
        intField("sortie max", l.maxOutput, "Plafond de max_tokens envoyé (0 = 16 k en OpenAI)");
        if (lc) {
            a.limits = l;
            a.limitsCustom = true;
            changed = true;
        }
    }

    // Routage
    ImGui::Spacing();
    if (ui::checkboxWrapped("De confiance (projets confidentiels acceptés)", &a.trusted,
                            "Un projet marqué confidentiel n'est envoyé qu'à Claude, aux comptes locaux et à ceux-ci. "
                            "Jamais à une offre qui peut entraîner ses modèles sur vos données."))
        changed = true;
    if (ui::checkboxWrapped("Proposé pour les conversations manuelles", &a.allowChat)) changed = true;
    ImGui::SetNextItemWidth(fs * 8);
    if (ImGui::SliderInt("Priorité", &a.priority, 0, 100, "%d")) changed = true;
    ui::sideNote("0 = choisi d'abord parmi les comptes de même formule.");
    ImGui::SetNextItemWidth(field);
    if (ImGui::InputTextWithHint("Note", "facultatif", &a.note)) changed = true;

    ImGui::Spacing();
    ImGui::PushStyleColor(ImGuiCol_Text, pal.err);
    if (ui::chip("Supprimer ce compte")) ImGui::OpenPopup("##delacc");
    ImGui::PopStyleColor();
    if (ImGui::BeginPopup("##delacc")) {
        ImGui::Text("Supprimer « %s » et sa clé ?", a.displayName().c_str());
        if (ImGui::Button("Supprimer")) {
            std::string id = a.id;
            hub_.setKey(id, "");
            hub_.book().remove(id);
            accountEditing_.clear();
            hub_.changed();
            ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
            ImGui::EndGroup();
            ImGui::Unindent(fs);
            ImGui::PopID();
            return;
        }
        ImGui::SameLine();
        if (ImGui::Button("Annuler")) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    ImGui::EndGroup();
    ImGui::Unindent(fs);
    ImGui::Separator();
    ImGui::PopID();
    if (changed) hub_.changed();
}

// --- Abonnements ----------------------------------------------------------------------------------------------

void App::drawSubscriptions(float width) {
    const auto& pal = ui::palette();
    const float fs = ImGui::GetFontSize();
    const int64_t t = util::nowUnix();
    auto& book = hub_.book();
    ImGui::Spacing();
    ImGui::TextUnformatted(("Total mensuel : " + book.monthlyTotalText(t)).c_str());
    ImGui::SameLine();
    ImGui::TextColored(pal.dim, "(abonnements actifs, annuels ramenés au mois)");
    if (ImGui::Button("+ Ajouter un abonnement")) {
        prov::Subscription& s = book.addSubscription("Nouvel abonnement", t);
        subEditing_ = s.id;
        hub_.changed();
    }
    ImGui::SameLine();
    if (ui::chip("Ajouter mon abonnement Claude")) {
        std::string name = usage_.subscription.empty() ? "Claude Pro" : usage_.subscription;
        prov::Subscription& s = book.addSubscription(name, t);
        s.provider = "claude_sub";
        s.price = util::containsInsensitive(name, "max") ? 100 : 18;
        subEditing_ = s.id;
        hub_.changed();
    }
    if (book.subscriptions.empty())
        dimWrapped("Notez vos abonnements (Claude Pro/Max, GLM Coding Plan, ChatGPT…) : ClaudeDesk rappelle leurs échéances, "
                   "en fait le total et montre ce que vous en tirez (travail fait, équivalent au tarif public).");
    ImGui::Spacing();
    bool changed = false;
    std::string removeId;
    for (prov::Subscription& s : book.subscriptions) {
        ImGui::PushID(s.id.c_str());
        bool active = s.activeAt(t);
        ImVec4 stripe = active ? pal.accent : pal.dim;
        Card c(width);
        ImGui::PushFont(fontBold, 0.0f);
        ImGui::TextColored(active ? ImGui::GetStyleColorVec4(ImGuiCol_Text) : pal.dim, "%s", s.name.c_str());
        ImGui::PopFont();
        ImGui::SameLine();
        ui::badge(prov::subStatusLabel(s.status), active ? pal.ok : pal.dim);
        std::string line = amount(s.price, s.currency) + (s.periodMonths == 12 ? " / an" : s.periodMonths == 1 ? " / mois" : " / " + std::to_string(s.periodMonths) + " mois");
        if (int64_t r = s.nextRenewal(t); r > 0)
            line += " · prochaine échéance le " + util::humanDate(r).substr(0, 5) + " (dans " + util::humanDuration(r - t) + ")";
        else if (s.endsAt > 0)
            line += " · fin le " + util::humanDate(s.endsAt).substr(0, 5);
        ImGui::TextColored(pal.dim, "%s", line.c_str());
        // Valeur tirée : travail fait par les comptes payés par cet abonnement (équivalent Claude) ce mois.
        double value = 0;
        int linked = 0;
        for (const prov::Account& a : book.accounts)
            if (a.subscription == s.id) {
                ++linked;
                value += hub_.ledger().month(a.id, t).equivUsd;
            }
        if (s.provider == "claude_sub") value += hub_.ledger().month(prov::kDefaultClaudeAccount, t).equivUsd;
        if (value > 0 && s.monthlyCost() > 0) {
            double ratio = value / s.monthlyCost();
            ImGui::TextColored(ratio >= 1 ? pal.ok : pal.warn, "Ce mois : %s de travail au tarif public (%.1f× le prix mensuel)",
                               money(value).c_str(), ratio);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Ce qu'aurait coûté à l'usage le travail fait avec cet abonnement ce mois-ci (devises non converties).");
        } else if (linked == 0 && s.provider != "claude_sub") {
            ImGui::TextColored(pal.dim, "Aucun compte rattaché (fiche d'un compte › « Payé par l'abonnement »).");
        }
        if (ui::chip(subEditing_ == s.id ? "Fermer" : "Modifier")) subEditing_ = subEditing_ == s.id ? std::string() : s.id;
        if (subEditing_ == s.id) {
            const float field = std::min(width - fs * 2, fs * 22);
            ImGui::SetNextItemWidth(field);
            if (ImGui::InputText("Nom", &s.name)) changed = true;
            ImGui::SetNextItemWidth(fs * 6);
            if (ImGui::InputDouble("Prix", &s.price, 0, 0, "%.2f")) {
                s.price = std::max(0.0, s.price);
                changed = true;
            }
            ImGui::SameLine();
            ImGui::SetNextItemWidth(fs * 4);
            if (ImGui::InputText("Devise", &s.currency)) changed = true;
            int period = s.periodMonths == 12 ? 1 : 0;
            static const char* periods[] = {"Mensuel", "Annuel"};
            if (ui::segmented("##period", &period, periods, 2)) {
                s.periodMonths = period ? 12 : 1;
                changed = true;
            }
            ImGui::SetNextItemWidth(fs * 6);
            if (ImGui::SliderInt("Jour de prélèvement", &s.billingDay, 1, 28)) changed = true;
            int st = (int)s.status;
            static const char* sts[] = {"Actif", "Essai", "En pause", "Résilié"};
            if (ui::segmented("##status", &st, sts, 4)) {
                s.status = (prov::SubStatus)st;
                if ((s.status == prov::SubStatus::Cancelled || s.status == prov::SubStatus::Trial) && s.endsAt <= 0) {
                    int64_t r = prov::Subscription{s}.nextRenewal(t);
                    s.endsAt = r > 0 ? r : t + 30 * 86400;
                }
                changed = true;
            }
            if (ui::checkboxWrapped("Renouvellement automatique", &s.autoRenew)) changed = true;
            std::string prov = "—";
            if (const prov::ProviderDef* d = prov::findProvider(s.provider)) prov = d->name;
            ImGui::SetNextItemWidth(field);
            if (ImGui::BeginCombo("Fournisseur", prov.c_str())) {
                for (const prov::ProviderDef& d : prov::catalog())
                    if (ImGui::Selectable(d.name.c_str(), s.provider == d.id)) {
                        s.provider = d.id;
                        changed = true;
                    }
                ImGui::EndCombo();
            }
            ImGui::SetNextItemWidth(field);
            if (ImGui::InputTextWithHint("Note", "facultatif", &s.note)) changed = true;
            ImGui::PushStyleColor(ImGuiCol_Text, pal.err);
            if (ui::chip("Supprimer cet abonnement")) removeId = s.id;
            ImGui::PopStyleColor();
        }
        c.end(&stripe);
        ImGui::PopID();
    }
    if (!removeId.empty()) {
        book.removeSubscription(removeId);
        changed = true;
    }
    if (changed) hub_.changed();
}

// --- Routage --------------------------------------------------------------------------------------------------

void App::drawRoutingSettings(float width) {
    const auto& pal = ui::palette();
    const float fs = ImGui::GetFontSize();
    auto& p = hub_.book().policy;
    bool changed = false;
    ImGui::Spacing();
    dimWrapped("Le routage décide, pour chaque récap, chaque tâche d'agent et (si vous le voulez) chaque conversation, quel "
               "compte répond : le moins coûteux qui sait faire et qui a de la marge. Les forfaits payants, Claude en tête, "
               "restent pour ce qui en a besoin.");
    ImGui::Spacing();
    // Trois cartes de mode
    {
        const float gap = ImGui::GetStyle().ItemSpacing.x;
        int cols = width >= fs * 36 ? 3 : 1;
        float cw = (width - gap * (cols - 1)) / cols;
        prov::RoutingMode modes[] = {prov::RoutingMode::Off, prov::RoutingMode::Balanced, prov::RoutingMode::Max};
        for (int i = 0; i < 3; ++i) {
            if (i % cols) ImGui::SameLine(0, gap);
            ImGui::PushID(i);
            ImGui::BeginGroup();
            bool sel = p.mode == modes[i];
            ImVec4 stripe = sel ? pal.accent : pal.dim;
            Card c(cw);
            ImGui::PushFont(fontBold, 0.0f);
            ImGui::TextColored(sel ? pal.accent : ImGui::GetStyleColorVec4(ImGuiCol_Text), "%s", prov::routingModeLabel(modes[i]));
            ImGui::PopFont();
            ImGui::TextColored(pal.dim, "%s", prov::routingModeSummary(modes[i]));
            c.end(&stripe);
            ImGui::EndGroup();
            if (ImGui::IsItemClicked()) {
                p.mode = modes[i];
                changed = true;
            }
            if (ImGui::IsItemHovered()) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            ImGui::PopID();
        }
    }
    ImGui::Spacing();
    ImGui::SeparatorText("Ce qui peut partir ailleurs");
    ImGui::BeginDisabled(p.mode == prov::RoutingMode::Off);
    changed |= ui::checkboxWrapped("Récaps et synthèses sur les comptes gratuits", &p.recapsOnFree,
                                   "Les récaps (niveau Haiku) sont les tâches les plus faciles à déporter.");
    changed |= ui::checkboxWrapped("Conversations « Automatique » sur les comptes gratuits", &p.chatOnFree,
                                   "Sinon, vos conversations restent sur Claude, sauf si vous choisissez un compte (puce sous le fil).");
    changed |= ui::checkboxWrapped("Le cerveau de l'orchestrateur reste sur Claude (recommandé)", &p.brainOnClaude);
    ImGui::SeparatorText("Disponibilité");
    changed |= ui::checkboxWrapped("Si aucun compte gratuit ne répond, basculer sur Claude", &p.fallbackToClaude,
                                   "Sinon la tâche attend qu'un compte gratuit se libère.");
    changed |= ui::checkboxWrapped("Plusieurs comptes Claude : le moins entamé d'abord", &p.balanceClaude);
    float reserve = (float)p.reserve * 100, ceil = (float)p.claudeCeiling * 100;
    ImGui::SetNextItemWidth(fs * 10);
    if (ImGui::SliderFloat("Réserve sur les quotas du jour", &reserve, 0, 50, "%.0f %%")) {
        p.reserve = reserve / 100.0;
        changed = true;
    }
    ui::sideNote("On s'arrête avant le bout du quota d'un compte gratuit.");
    ImGui::SetNextItemWidth(fs * 10);
    if (ImGui::SliderFloat("Plafond d'un compte Claude (session de 5 h)", &ceil, 30, 100, "%.0f %%")) {
        p.claudeCeiling = ceil / 100.0;
        changed = true;
    }
    ImGui::EndDisabled();

    // Aperçu : ce que ferait le routeur maintenant
    ImGui::Spacing();
    ImGui::SeparatorText("Aperçu : où partirait…");
    const int64_t t = util::nowUnix();
    struct Ex {
        const char* label;
        prov::RouteRequest r;
    } ex[] = {{"un récap", {prov::Role::Recap, "haiku"}},
              {"une tâche d'agent Haiku", {prov::Role::Agent, "haiku", "medium"}},
              {"une tâche d'agent Sonnet", {prov::Role::Agent, "sonnet", "medium"}},
              {"une tâche d'agent Opus", {prov::Role::Agent, "opus", "high"}},
              {"le cerveau de l'orchestrateur", {prov::Role::Brain, "opus", "high"}},
              {"une conversation", {prov::Role::Chat, "sonnet"}}};
    for (auto& e : ex) {
        prov::RouteDecision d = hub_.route(e.r, t);
        ImGui::TextUnformatted(e.label);
        ImGui::SameLine(fs * 14);
        ImGui::TextColored(d.economized ? pal.ok : pal.dim, "→ %s", d.reason.c_str());
    }

    ImGui::Spacing();
    ImGui::SeparatorText("Passerelle locale");
    if (hub_.gateway().running())
        ImGui::TextColored(pal.dim, "En service sur %s (127.0.0.1 seulement, jeton secret). %d requête(s) en cours.",
                           hub_.gateway().baseUrl().c_str(), hub_.gateway().activeRequests());
    else
        ImGui::TextColored(pal.dim, "Arrêtée : elle démarre dès qu'un compte non-Claude est actif.");
    if (hub_.fallbacks() > 0)
        ImGui::TextColored(pal.warn, "%d bascule(s) sur Claude depuis le lancement (aucun compte gratuit disponible).",
                           hub_.fallbacks());
    if (changed) hub_.changed();
}

// --- Journal --------------------------------------------------------------------------------------------------

void App::drawAccountsJournal(float width) {
    const auto& pal = ui::palette();
    const float fs = ImGui::GetFontSize();
    (void)width;
    ImGui::Spacing();
    ImGui::SeparatorText("Décisions de routage");
    if (hub_.decisions().empty()) ImGui::TextDisabled("Aucune décision depuis le lancement.");
    int n = 0;
    for (const prov::DecisionLog& d : hub_.decisions()) {
        if (++n > 80) break;
        ImGui::TextColored(pal.dim, "%s", util::humanDate(d.time).substr(6).c_str());
        ImGui::SameLine(fs * 3.5f);
        ImGui::TextColored(d.error ? pal.err : d.economized ? pal.ok : ImGui::GetStyleColorVec4(ImGuiCol_Text), "%s",
                           util::truncateUtf8(d.who, 40).c_str());
        ImGui::SameLine();
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextColored(pal.dim, "%s", d.text.c_str());
        ImGui::PopTextWrapPos();
    }
    ImGui::Spacing();
    ImGui::SeparatorText("Requêtes de la passerelle");
    if (hub_.events().empty()) ImGui::TextDisabled("Aucune requête depuis le lancement.");
    n = 0;
    for (const prov::GatewayEvent& e : hub_.events()) {
        if (++n > 150) break;
        ImGui::TextColored(pal.dim, "%s", util::humanDate(e.time).substr(6).c_str());
        ImGui::SameLine(fs * 3.5f);
        ImVec4 c = e.ok ? pal.ok : e.failover ? pal.warn : pal.err;
        ImGui::TextColored(c, "%s", e.ok ? "✓" : e.failover ? "↷" : "✗");
        ImGui::SameLine();
        std::string line = hub_.accountName(e.account.empty() ? std::string("?") : e.account);
        if (!e.model.empty()) line += " · " + e.model;
        if (e.ok)
            line += " · " + util::humanTokens(e.inputTokens) + " → " + util::humanTokens(e.outputTokens) + " · " +
                    std::to_string((int)std::lround(e.seconds)) + " s";
        else
            line += " · " + util::truncateUtf8(e.message, 160);
        if (!e.label.empty()) line += "  (" + util::truncateUtf8(e.label, 30) + ")";
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextUnformatted(line.c_str());
        ImGui::PopTextWrapPos();
    }
}

}  // namespace app

namespace app {

// ===========================================================================================================
// Orchestrateur
// ===========================================================================================================

void App::orchPrepareAccount(OpenConversation& oc, const std::string& lane, bool brain, const std::string& model,
                             const std::vector<std::string>& avoid, bool claudeOnly) {
    auto& s = *oc.session;
    // Qualité changée : le processus en cours garde l'ancien environnement (sous-agents), il repart avec --resume.
    if ((excellenceSessions_.count(s.localId) > 0) != claudeOnly && s.processRunning() &&
        s.state != claude::SessionState::Busy)
        s.stop();
    // Compte choisi à la main sur cette conversation : on le respecte, sauf autre fournisseur en Excellence.
    if (!s.config.account.empty()) {
        const prov::Account* a = hub_.book().find(s.config.account);
        if (!claudeOnly || s.config.account == prov::kDefaultClaudeAccount || (a && a->isClaude())) return;
    }
    prov::RouteRequest r = routeRequestFor(oc);
    r.role = brain ? prov::Role::Brain : prov::Role::Agent;
    if (!model.empty()) r.model = model;
    r.lane = claudeOnly ? std::string("claude") : lane;
    const int64_t t = util::nowUnix();
    prov::RouteDecision d = hub_.route(r, t);
    // Compte constaté incapable de lancer des commandes, pour une tâche qui en demande : elle part sur Claude.
    if (!claudeOnly && (lane.empty() || lane == "auto") && std::find(avoid.begin(), avoid.end(), d.account) != avoid.end()) {
        r.lane = "claude";
        d = hub_.route(r, t);
        d.reason = "tâche à commandes : compte sans commandes écarté — " + d.reason;
    }
    auto it = sessionRoutes_.find(s.localId);
    std::string before = it != sessionRoutes_.end() ? it->second.account : std::string(prov::kDefaultClaudeAccount);
    bool sameChain = it != sessionRoutes_.end() && it->second.chain == d.chain;
    if (d.account == before && sameChain) return;
    std::string who = s.title.empty() ? std::string("agent") : s.title;
    hub_.logDecision(who, d, t);
    if (it != sessionRoutes_.end() && it->second.viaGateway && !d.viaGateway) hub_.releaseRoute(s.localId);
    sessionRoutes_[s.localId] = d;
    // Autre compte : nouvel environnement, donc nouveau processus (l'historique local suit avec --resume).
    if (d.account != before && s.processRunning() && s.state != claude::SessionState::Busy) s.stop();
    else if (d.viaGateway && s.processRunning())
        hub_.environmentFor(d, s.localId, s.title);  // même compte via la passerelle : la chaîne de secours est mise à jour
}

std::string App::orchAccountOf(const claude::ClaudeSession& s, bool* freeAccount, std::string* accountId) const {
    if (freeAccount) *freeAccount = false;
    if (accountId) accountId->clear();
    auto it = sessionRoutes_.find(s.localId);
    std::string acc = it != sessionRoutes_.end() ? it->second.account : s.config.account;
    if (it != sessionRoutes_.end() && it->second.viaGateway) {
        std::string serving = hub_.servingAccount(s.localId);
        if (!serving.empty()) acc = serving;
    }
    if (acc.empty() || acc == prov::kDefaultClaudeAccount) return {};
    if (accountId) *accountId = acc;
    const prov::Account* a = hub_.book().find(acc);
    if (!a) return acc;
    if (freeAccount) *freeAccount = a->plan == prov::PlanKind::Free || a->plan == prov::PlanKind::Local;
    return a->displayName();
}

std::string App::orchLanesNote() {
    const auto& book = hub_.book();
    const int64_t t = util::nowUnix();
    std::string list;
    for (const prov::Account& a : book.accounts) {
        if (!a.enabled || !hub_.usable(a) || a.isClaude()) continue;
        prov::Health h = hub_.ledger().health(a.id);
        prov::Availability av = hub_.ledger().check(a, t, book.policy.reserve);
        list += "\n- `" + a.id + "` : " + a.displayName() + " (" + prov::planKindLabel(a.plan) + ", jusqu'au niveau " +
                prov::tierLabel(a.effectiveMaxTier());
        if (std::string m = a.effectiveModels().forTier(a.effectiveMaxTier()); !m.empty()) list += ", modèle " + m;
        list += ")";
        if (h.cooldownUntil > t) list += " — en pause " + util::humanDuration(h.cooldownUntil - t);
        else if (!av.ok) list += " — indisponible : " + av.reason;
        else if (av.dayFraction > 0) list += " — quota du jour utilisé à " + pct(av.dayFraction);
    }
    for (const prov::Account& a : book.accounts)
        if (a.enabled && hub_.usable(a) && a.isClaude())
            list += "\n- `" + a.id + "` : " + a.displayName() + " (autre compte Claude)";
    if (list.empty()) return {};
    std::string n = "Comptes d'IA disponibles pour les agents (en plus de Claude) :" + list +
                    "\nRoutage automatique : " + prov::routingModeLabel(book.policy.mode) + " — " +
                    prov::routingModeSummary(book.policy.mode) +
                    "\nTu peux confier une tâche à l'un de ces comptes QUAND TU LE JUGES BON, quel que soit le routage "
                    "automatique : ajoute `voie=<id>` à la délégation, ou `voie=gratuit` (le meilleur compte gratuit "
                    "disponible), `voie=local`, `voie=claude`. Un compte « jusqu'au niveau Sonnet » peut remplacer Sonnet : "
                    "pour une tâche de niveau Sonnet bien bornée et vérifiable (tests, corrections ciblées, documentation, "
                    "recherche dans le code, code répétitif), préfère-le à Claude, ce qui ménage le forfait payant. Garde "
                    "Claude pour la conception, le débogage délicat, les gros refactorings et les corrections après un échec "
                    "d'un compte gratuit. Le compte qui a servi figure dans le compte rendu (coût hors budget s'il est "
                    "gratuit). Si le compte choisi échoue, ClaudeDesk renvoie la tâche sur Claude.";
    return n;
}

}  // namespace app
