// Page secondaire : tableau de bord des conversations en cours.
// Une carte par conversation ouverte (état, progression, dernières actions,
// autorisations en un clic, réponse rapide) + un fil d'activité global.
// S'affiche dans la fenêtre principale (Ctrl+2) ou dans sa propre fenêtre (Ctrl+Maj+D).
#include <algorithm>
#include <optional>
#include <set>
#include <cfloat>

#include <SDL3/SDL.h>
#include <set>

#include <imgui.h>
#include <imgui_stdlib.h>

#include "util/Shortcuts.h"
#include "app/App.h"
#include "ui/Dictation.h"
#include "ui/Anim.h"
#include "ui/Theme.h"
#include "util/Paths.h"
#include "util/Strings.h"

namespace app {

using claude::EntryKind;
using claude::SessionState;
using json = nlohmann::json;

namespace {

enum class CardState { Attention, Working, Starting, Ready, Sleeping, Failed };

CardState cardState(const claude::ClaudeSession& s) {
    if (!s.permissions.empty()) return CardState::Attention;
    if (s.state == SessionState::Busy) return CardState::Working;
    if (s.state == SessionState::Starting) return CardState::Starting;
    if (!s.entries.empty() && s.entries.back().kind == EntryKind::Error) return CardState::Failed;
    if (s.state == SessionState::Idle) return CardState::Ready;
    return CardState::Sleeping;
}

ImVec4 stateColor(CardState st) {
    const auto& p = ui::palette();
    switch (st) {
        case CardState::Attention: return p.warn;
        case CardState::Working: return p.accent;
        case CardState::Starting: return p.link;
        case CardState::Ready: return p.ok;
        case CardState::Failed: return p.err;
        case CardState::Sleeping: return p.dim;
    }
    return p.dim;
}

const char* stateText(CardState st) {
    switch (st) {
        case CardState::Attention: return "Attend votre décision";
        case CardState::Working: return "Claude travaille";
        case CardState::Starting: return "Démarrage";
        case CardState::Ready: return "Prêt — à vous";
        case CardState::Failed: return "Erreur";
        case CardState::Sleeping: return "En veille";
    }
    return "";
}

// Dernière liste de tâches de Claude (TodoWrite) : terminées / total / tâche en cours.
struct TodoProgress {
    int done = 0, total = 0;
    std::string current;
};
TodoProgress todoProgress(const claude::ClaudeSession& s) {
    TodoProgress tp;
    for (auto it = s.entries.rbegin(); it != s.entries.rend(); ++it) {
        if (it->kind != EntryKind::ToolUse || it->toolName != "TodoWrite" || !it->parentToolUseId.empty()) continue;
        json in = json::parse(it->toolInput, nullptr, false);
        if (!in.is_object() || !in.contains("todos")) break;
        for (auto& t : in["todos"]) {
            ++tp.total;
            std::string st = t.value("status", "");
            if (st == "completed") ++tp.done;
            if (st == "in_progress" && tp.current.empty()) tp.current = t.value("activeForm", t.value("content", ""));
        }
        break;
    }
    return tp;
}

std::string clock(int64_t t) {
    std::string iso = util::isoFromUnix(t);
    return iso.size() >= 19 ? iso.substr(11, 8) : iso;
}

}  // namespace

// ---------------------------------------------------------------------------

void App::drawPageSwitch() {
    const auto& pal = ui::palette();
    const int attention = (int)dashRequests().size();
    int working = 0;
    for (auto& oc : open_)
        if (oc->session->permissions.empty() && oc->session->state == SessionState::Busy) ++working;
    ImGui::Dummy(ImVec2(ImGui::GetFontSize(), 0));
    auto pageButton = [&](const char* label, bool selected, const char* flashKey) {
        ImVec4 bg = selected ? pal.accentSoft : ImVec4(0, 0, 0, 0);
        if (!selected)  // signal d'attention : la page a changé d'état sans qu'on la regarde
            if (ImVec4 f = flashColor(flashKey); f.w > 0) bg = f;
        ImGui::PushStyleColor(ImGuiCol_Button, bg);
        ImGui::PushStyleColor(ImGuiCol_Text, selected ? pal.accent : ImGui::GetStyleColorVec4(ImGuiCol_Text));
        bool r = ImGui::SmallButton(label);
        ImGui::PopStyleColor(2);
        return r;
    };
    if (pageButton("Cockpit", page_ == 0 && !dash_, "page0")) page_ = 0;
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Page principale : conversations et projets (%s)", util::shortcutText("Ctrl+1").c_str());
    std::string lbl = "Tableau de bord";
    if (working) lbl += "  ● " + std::to_string(working);
    if (attention) lbl += "  ⚠ " + std::to_string(attention);
    lbl += "###dashpage";
    if (pageButton(lbl.c_str(), page_ == 1 || dash_ != nullptr, "page1")) {
        if (dash_) SDL_RaiseWindow(dash_->window);
        else page_ = 1;
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Toutes les conversations en cours d'un coup d'œil (%s)\n"
                          "● = Claude travaille   ⚠ = attend votre décision", util::shortcutText("Ctrl+2").c_str());
    {
        const auto& runs = orchList();
        const int active = activeOrchestrations(runs);
        bool question = false, running = false;
        for (auto& s : runs) {
            if (active <= 1 && !s.shown) continue;  // une seule : celle de la page
            question |= s.state == claude::OrchState::WaitingHuman;
            if (const claude::Orchestrator* e = orchEngine(s.id)) running |= e->running();
        }
        std::string ol = "Orchestrateur";
        if (active > 1) ol += "  ● " + std::to_string(active) + (question ? "  ❓" : "");
        else if (question) ol += "  ❓";
        else if (running) ol += "  ●";
        ol += "###orchpage";
        if (question) ImGui::PushStyleColor(ImGuiCol_Text, pal.warn);  // le fond clignote (signal « page2 »)
        if (pageButton(ol.c_str(), page_ == 2, "page2")) page_ = 2;
        if (question) ImGui::PopStyleColor();
        if (ImGui::IsItemHovered()) {
            const std::string count = active > 1 ? "\n" + std::to_string(active) + " orchestrations actives" : "";
            ImGui::SetTooltip("L'orchestrateur et son équipe d'agents (%s)\n"
                              "● = l'orchestration avance   ❓ = elle attend votre réponse%s",
                              util::shortcutText("Ctrl+3").c_str(), count.c_str());
        }
    }
    {
        std::string dl = "Designer";
        if (designerBusy()) dl += "  ●";
        dl += "###designpage";
        if (pageButton(dl.c_str(), page_ == 3, "page3")) page_ = 3;
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Concevoir un projet et son équipe d'agents à partir d'une description (%s)\n"
                              "● = Claude est en train de concevoir", util::shortcutText("Ctrl+4").c_str());
    }
    {
        // Comptes d'IA : un compte en pause après un refus (429…) ou sans clé se signale d'un point.
        std::string al = "Comptes";
        int64_t nowS = util::nowUnix();
        int down = 0;
        for (const prov::Account& a : hub_.book().accounts)
            if (a.enabled && (hub_.ledger().health(a.id).cooldownUntil > nowS || !hub_.usable(a))) ++down;
        if (down) al += "  ◌ " + std::to_string(down);
        al += "###accountspage";
        if (pageButton(al.c_str(), page_ == 4, "page4")) page_ = 4;
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Comptes d'IA (Claude, gratuits, locaux, payants), budgets, abonnements et répartition "
                              "automatique des tâches (%s)%s",
                              util::shortcutText("Ctrl+5").c_str(), down ? "\n◌ = comptes en pause ou à compléter" : "");
    }
}

// ---------------------------------------------------------------------------
// Tableau de bord : une ligne par demande et par travail, le détail de la ligne choisie à côté.

namespace {

const char* const kOrchKey = "orch:";

void dimWrapped(const std::string& text) {
    ImGui::PushStyleColor(ImGuiCol_Text, ui::palette().dim);
    ImGui::PushTextWrapPos(0.0f);
    ui::plainText(text);
    ImGui::PopTextWrapPos();
    ImGui::PopStyleColor();
}

}  // namespace

// Membres des équipes : conversation → orchestration et nom (« Projet › Orchestrateur » pour le cerveau).
std::map<std::string, std::pair<std::string, std::string>> App::dashTeam() {
    std::map<std::string, std::pair<std::string, std::string>> team;
    for (auto& s : orchList()) {
        const claude::Orchestrator* e = orchEngine(s.id);
        if (!e) continue;
        for (auto& [agent, id] : e->agentConv) team[id] = {s.id, s.name + " › " + agent};
        if (!e->brainConvId.empty()) team[e->brainConvId] = {s.id, s.name + " › " + app::kBrainLabel};
    }
    return team;
}

std::vector<DashRequest> App::dashRequests() {
    const auto team = dashTeam();
    std::vector<PendingSource> sources;
    for (auto& oc : open_) {
        auto& s = *oc->session;
        if (s.permissions.empty()) continue;
        ws::Folder* f = folderOf(*oc);
        auto member = team.find(s.localId);
        PendingSource src;
        src.convId = s.localId;
        src.who = member != team.end() ? member->second.second
                  : f && !f->name.empty() ? f->name + " › " + s.title
                                          : s.title;
        for (auto& p : s.permissions)
            src.items.push_back({p.requestId, claude::toolAction(p.toolName), p.isQuestion, p.toolName == "ExitPlanMode"});
        sources.push_back(std::move(src));
    }
    // La synthèse date du début de l'image : la question est relue sur le moteur.
    std::vector<PendingChef> chefs;
    for (auto& c : pendingChefs(orchList()))
        if (const claude::Orchestrator* e = orchEngine(c.orch); e && e->state == claude::OrchState::WaitingHuman)
            chefs.push_back({c.orch, c.who, e->questionSeq});
    std::vector<PendingPublish> publications;
    for (auto& s : orchList())
        if (const claude::Orchestrator* e = orchEngine(s.id); e && publishListedFor(s.id, *e))
            publications.push_back({s.id, s.name, publishListText(e->publishRequest()), e->publishRequest().state,
                                    e->publishRequest().unconfirmed});
    std::vector<DashRequest> list = listRequests(sources, chefs, publications);
    for (auto& s : orchList())
        if (const claude::Orchestrator* e = orchEngine(s.id))
            for (const claude::AccessEntry& a : e->access.pending()) {
                DashRequest r;
                r.key = "access|" + s.id + "|" + std::to_string(a.id);
                r.orch = s.id;
                r.who = s.name + " › " + kBrainLabel;
                r.what = "Lire " + a.path;
                r.access = a.id;
                list.push_back(std::move(r));
            }
    return list;
}

void App::dashCollect(std::vector<DashRequest>& requests, std::vector<DashWork>& works) {
    requests = dashRequests();

    std::set<std::string> listed;  // orchestrations montrées depuis la mémoire
    for (auto& s : orchList()) {   // questions d'abord, puis actives
        const claude::Orchestrator* e = orchEngine(s.id);
        if (!e || (e->state == claude::OrchState::Idle && e->brainConvId.empty() && e->cycle == 0)) continue;
        listed.insert(s.id);
        DashWork w;
        w.key = kOrchKey + s.id;
        w.project = s.id;
        w.name = s.name;
        int active = s.working;
        if (s.shown)  // l'équipe affichée : aussi les agents occupés hors d'une tâche
            if (ws::Folder* proj = workspace_.findFolderByPath(util::pathFromUtf8(s.id))) {
                active = 0;
                for (ws::Folder* a : proj->agents()) active += agentView(a->name).working;
            }
        w.info = "étape " + std::to_string(s.cycle) +
                 (s.maxCycles > 0 ? "/" + std::to_string(s.maxCycles) : std::string());
        if (active) w.info += " · " + std::to_string(active) + (active > 1 ? " actifs" : " actif");
        w.state = claude::orchStateLabel(s.state);
        if (!s.waitReason.empty()) w.state += " · " + s.waitReason;
        const bool waits = s.state == claude::OrchState::WaitingHuman || s.state == claude::OrchState::Paused ||
                           s.state == claude::OrchState::UsagePause;
        const bool running = e->running();
        w.tone = waits ? 2 : running ? 1 : s.state == claude::OrchState::Finished ? 3 : 0;
        w.icon = s.state == claude::OrchState::WaitingHuman ? "?" : waits ? "‖" : running ? "▶" : "✓";
        // Agents au repos mais tâche de fond en cours : la ligne ne doit pas ressembler à un travail terminé.
        const std::string bg = app::onlyJobsStatus(*e, util::nowUnix());
        if (!bg.empty()) w.state = bg, w.tone = 1, w.icon = "▶";
        if (e->access.hasPending()) w.state = "Attend votre accord de lecture", w.tone = 2, w.icon = "?";
        if (s.budget >= 0) w.tail = "budget " + std::to_string((int)(s.budget * 100 + 0.5)) + " %";
        works.push_back(std::move(w));
    }
    for (auto& s : dashSaved_) {
        if (listed.count(s.path)) continue;
        DashWork w;
        w.key = kOrchKey + s.path;
        w.project = s.path;
        w.name = s.name;
        w.info = "étape " + std::to_string(s.cycle) + (s.maxCycles > 0 ? "/" + std::to_string(s.maxCycles) : std::string());
        w.state = s.state;
        w.tone = s.waiting ? 2 : 0;
        w.icon = s.waiting ? "?" : "·";
        works.push_back(std::move(w));
    }
}

void App::dashReadSaved(bool wait) {
    dashSavedFor_ = orchProject_;
    if (dashSince_ < 0) dashSince_ = settings_.dashSeenAt > 0 ? settings_.dashSeenAt : util::nowUnix();
    std::vector<std::filesystem::path> files;
    for (auto& p : workspace_.projects())
        if (!orchEngine(util::pathToUtf8(p->path))) files.push_back(p->path / "_orchestrateur.json");
    dashStore_.refresh(files);
    if (wait) dashStore_.poll(true);
    dashFillSaved();
}

void App::dashFillSaved() {
    dashSaved_.clear();
    for (auto& p : workspace_.projects()) {
        const std::string path = util::pathToUtf8(p->path);
        DashSaved s;
        if (const claude::Orchestrator* e = orchEngine(path))
            s = dashSaved(dashRecord(*e), dashSince_);
        else if (const DashRecord* r = dashStore_.find(p->path / "_orchestrateur.json"))
            s = dashSaved(*r, dashSince_);
        else
            continue;
        s.path = path;
        s.name = p->name;
        if (s.cycle > 0 || s.waiting) dashSaved_.push_back(std::move(s));
    }
}

// État d'une discussion ouverte pour sa ligne ; `side` reste vide au repos (la date en tient lieu).
void App::dashTalkState(const OpenConversation& oc, int& tone, const char*& icon, std::string& side) {
    const auto& s = *oc.session;
    const CardState st = cardState(s);
    if (st == CardState::Working || st == CardState::Starting)
        tone = 1, icon = "●", side = "travaille " + util::humanDuration((int64_t)(now_ - s.turnStartTime));
    else if (st == CardState::Attention)
        tone = 2, icon = "⚠", side = "attend";
    else if (st == CardState::Failed)
        tone = 4, icon = "✗", side = "erreur";
}

void App::drawDashActions(const std::vector<RowAction>& actions, const std::string& conv, const std::string& orch,
                          bool detached) {
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);  // lisibles sur le fond d'une ligne
    for (size_t k = 0; k < actions.size(); ++k) {
        if (k) ImGui::SameLine();
        if (!ImGui::Button(rowActionLabel(actions[k]))) continue;
        const int i = conv.empty() ? -1 : indexOfConversation(conv);
        switch (actions[k]) {
            case RowAction::Open:
                if (detached) SDL_RaiseWindow(window_);
                if (i >= 0) focusConversation(i);
                else if (!conv.empty()) {
                    if (openConversation(conv)) page_ = 0;
                    else toast("Cette discussion ne peut pas être ouverte.", true);
                } else orchShow(orch, false);
                break;
            case RowAction::Interrupt:
                if (i >= 0) open_[i]->session->interrupt();
                break;
            case RowAction::Pause: orchPause(orch, "mise en pause depuis le tableau de bord"); break;
            case RowAction::Resume:
                if (const OrchVerdict v = orchResume(orch); !v.ok) toast(v.reason, true);
                break;
        }
    }
    ImGui::PopStyleVar();
}

// En tête d'une discussion dépliée : état, modèle, contexte, coût et avancement.
void App::drawDashTalkInfo(OpenConversation& oc, bool detached, bool actionsOnRow) {
    auto& s = *oc.session;
    const CardState st = cardState(s);
    std::string info = !s.activeModel.empty() ? s.activeModel : s.config.model.empty() ? std::string("modèle par défaut") : s.config.model;
    if (s.stats.contextWindow > 0)
        info += " · contexte " + std::to_string((int)(100.0 * s.stats.contextTokens / s.stats.contextWindow)) + " %";
    info += " · " + util::formatUsd(s.stats.costUsd);
    const TodoProgress tp = todoProgress(s);
    if (tp.total > 0)
        info += " · " + std::to_string(tp.done) + " / " + std::to_string(tp.total) + (tp.total > 1 ? " tâches" : " tâche");
    ImGui::AlignTextToFramePadding();  // même ligne de base que « Ouvrir »
    ImGui::TextColored(stateColor(st), "%s", stateText(st));
    ImGui::SameLine();
    dimWrapped(info);
    if (actionsOnRow) return;
    ui::sameLineIfFits(ui::buttonWidth("Ouvrir"));
    drawDashActions({RowAction::Open}, s.localId, {}, detached);
}

void App::drawDashOrchestration(const DashWork& w, bool detached, bool actionsOnRow) {
    const auto& pal = ui::palette();
    const std::string id = w.project;
    OrchSummary s;  // copie : les actions changent les orchestrations
    for (auto& it : orchList())
        if (it.id == id) s = it;
    dimWrapped(w.info);  // le titre et l'état sont sur la ligne dépliée
    claude::Orchestrator* e = orchEngine(id);
    if (!actionsOnRow)
        drawDashActions(workActions(true, e, e && e->running(), e ? e->state : claude::OrchState::Idle), {}, id,
                        detached);
    if (!e) return;
    const bool paused = e->state == claude::OrchState::Paused || e->state == claude::OrchState::UsagePause;
    e = orchEngine(id);  // la reprise a pu la relire du disque
    if (!e) return;
    dimWrapped("Budget : " + e->budgetLabel());
    if (e->budgetFraction() >= 0)
        drawBudgetGauge(e->budgetFraction(), e->tolerance(), std::min(ImGui::GetContentRegionAvail().x, ImGui::GetFontSize() * 18),
                        ImGui::GetTextLineHeight() * 0.5f);
    if (paused && !e->pauseReason.empty()) {
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextColored(pal.warn, "En pause : %s", e->pauseReasonAt(util::nowUnix()).c_str());
        ImGui::PopTextWrapPos();
    }
    if (e->state == claude::OrchState::Finished && !e->finalSummary.empty()) {
        std::string sum = util::firstLine(e->finalSummary, 240);
        util::replaceAll(sum, "**", "");
        dimWrapped("✓ " + sum);
    }
    if (!e->log.empty()) dimWrapped("Dernier événement : " + e->log.back().text);
    ImGui::Spacing();
    if (s.shown)
        drawOrchestratorTeam(true);
    else  // les cartes de l'équipe sont celles de la page : ici, le compte seulement
        dimWrapped("Équipe : " + std::to_string(s.agents) + " · tâches en cours : " + std::to_string(s.working) +
                   " · en file : " + std::to_string(s.queued));
}

void App::drawActivityFeed() {
    const auto& pal = ui::palette();
    ImGui::PushFont(fontBold, 0.0f);
    ImGui::TextUnformatted("Fil d'activité");
    ImGui::PopFont();
    ImGui::SameLine();
    static bool onlyImportant = false;
    // Puces à droite : filtre « important » (bascule) et Effacer
    float bw = ui::buttonWidth("✓ Important") + ui::buttonWidth("Effacer") + ImGui::GetStyle().ItemSpacing.x;
    ImGui::SameLine(std::max(ImGui::GetCursorPosX(), ImGui::GetWindowContentRegionMax().x - bw));
    if (ui::chip(onlyImportant ? "✓ Important###imp" : "Important###imp", onlyImportant ? &pal.accent : &pal.dim))
        onlyImportant = !onlyImportant;
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Masquer les appels d'outils, ne garder que l'essentiel");
    ImGui::SameLine();
    ImGui::BeginDisabled(activity_.empty());
    if (ui::chip("Effacer", &pal.dim)) activity_.clear();
    ImGui::EndDisabled();
    ImGui::Separator();
    // Ordre chronologique, le plus récent en bas. Comportement « hybride » : tant que le fil est tout en bas
    // (ou à l'ouverture), il suit les nouvelles entrées ; si l'utilisateur remonte pour lire une entrée, il
    // reste en place et un bouton signale les nouveautés.
    ImGui::BeginChild("##events");
    const float tol = ImGui::GetTextLineHeight() * 0.5f;
    // Mesures de la frame précédente : à la première frame, max = 0, donc « en bas » (suivi par défaut).
    bool atBottom = ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - tol;
    if (feedJump_) {  // bouton « ↓ nouvelles entrées » cliqué
        feedJump_ = false;
        atBottom = true;
    }
    if (activity_.empty())
        ImGui::TextWrapped("Les actions de Claude dans toutes les conversations ouvertes s'afficheront ici : "
                           "outils utilisés, demandes d'autorisation, fins de tour, erreurs.");
    // Les 250 plus récentes (selon le filtre), affichées de la plus ancienne à la plus récente.
    std::vector<const ActivityEvent*> shown;
    for (auto& ev : activity_) {
        if (onlyImportant && ev.kind == ActivityKind::Tool) continue;
        shown.push_back(&ev);
        if (shown.size() >= 250) break;
    }
    int n = 0;
    auto feedSel = std::make_optional<ui::SelScope>("##feedsel");  // un glisser prend plusieurs lignes
    for (auto it = shown.rbegin(); it != shown.rend(); ++it) {
        const ActivityEvent& ev = **it;
        ++n;
        ImVec4 c = ev.kind == ActivityKind::Attention ? pal.warn
                   : ev.kind == ActivityKind::Done    ? pal.ok
                   : ev.kind == ActivityKind::Error   ? pal.err
                   : ev.kind == ActivityKind::Tool    ? pal.dim
                                                      : pal.link;
        const char* icon = ev.kind == ActivityKind::Attention ? "⚠"
                           : ev.kind == ActivityKind::Done    ? "✓"
                           : ev.kind == ActivityKind::Error   ? "✗"
                           : ev.kind == ActivityKind::Tool    ? "·"
                                                              : "›";
        ImGui::PushID(n);
        ImGui::TextDisabled("%s", clock(ev.time).c_str());
        ImGui::SameLine();
        ImGui::TextColored(c, "%s", icon);
        ImGui::SameLine();
        // Titre cliquable : ouvre la conversation
        std::string t = util::truncateUtf8(ev.title, 28);
        ImGui::PushStyleColor(ImGuiCol_Text, pal.accent);
        if (ImGui::Selectable(t.c_str(), false, ImGuiSelectableFlags_None, ImGui::CalcTextSize(t.c_str()))) {
            for (int i = 0; i < (int)open_.size(); ++i)
                if (open_[i]->session->localId == ev.convId) focusConversation(i);
        }
        ImGui::PopStyleColor();
        ImGui::SameLine();
        ImGui::PushStyleColor(ImGuiCol_Text, ev.kind == ActivityKind::Tool ? pal.dim : ImGui::GetStyleColorVec4(ImGuiCol_Text));
        ImGui::PushTextWrapPos(0.0f);
        ui::plainText(ev.text);
        ImGui::PopTextWrapPos();
        ImGui::PopStyleColor();
        ImGui::PopID();
    }
    feedSel.reset();
    if (atBottom) {
        ImGui::SetScrollHereY(1.0f);
        feedSeenSeq_ = activitySeq_;
    } else {
        // Remonté dans le fil : bouton flottant, en bas de la zone visible, vers les entrées les plus récentes.
        uint64_t fresh = activitySeq_ > feedSeenSeq_ ? activitySeq_ - feedSeenSeq_ : 0;
        std::string label = fresh > 0 ? "↓ " + std::to_string(fresh) + (fresh > 1 ? " nouvelles entrées" : " nouvelle entrée")
                                      : std::string("↓ Plus récentes");
        const ImGuiStyle& st = ImGui::GetStyle();
        ImVec2 sz = ImGui::CalcTextSize(label.c_str());
        sz.x += st.FramePadding.x * 2;
        sz.y += st.FramePadding.y * 2;
        ImVec2 winPos = ImGui::GetWindowPos(), winSize = ImGui::GetWindowSize();
        ImGui::SetCursorScreenPos(ImVec2(winPos.x + std::max(0.0f, (winSize.x - sz.x) * 0.5f),
                                         winPos.y + winSize.y - sz.y - st.ItemSpacing.y));
        ImGui::PushStyleColor(ImGuiCol_Button, fresh > 0 ? pal.accent : ImGui::GetStyleColorVec4(ImGuiCol_Button));
        if (fresh > 0) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, 1, 1, 1));
        if (ImGui::Button(label.c_str())) feedJump_ = true;
        if (fresh > 0) ImGui::PopStyleColor();
        ImGui::PopStyleColor();
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Revenir en bas : le fil suivra de nouveau les nouvelles entrées");
    }
    ImGui::EndChild();
}

}  // namespace app
