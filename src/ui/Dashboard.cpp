// Page secondaire : tableau de bord des conversations en cours.
// Une carte par conversation ouverte (état, progression, dernières actions,
// autorisations en un clic, réponse rapide) + un fil d'activité global.
// S'affiche dans la fenêtre principale (Ctrl+2) ou dans sa propre fenêtre (Ctrl+Maj+D).
#include <algorithm>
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

int statePriority(CardState st) {
    switch (st) {
        case CardState::Attention: return 0;
        case CardState::Failed: return 1;
        case CardState::Working: return 2;
        case CardState::Starting: return 3;
        case CardState::Ready: return 4;
        case CardState::Sleeping: return 5;
    }
    return 6;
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
            ImGui::SetTooltip("Le chef de projet automatique et son équipe d'agents (%s)\n"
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
            ImGui::SetTooltip("Comptes d'IA (Claude, gratuits, locaux, payants), budgets, abonnements et routage "
                              "automatique des tâches (%s)%s",
                              util::shortcutText("Ctrl+5").c_str(), down ? "\n◌ = comptes en pause ou à compléter" : "");
    }
}

// ---------------------------------------------------------------------------
// Tableau de bord : une ligne par demande et par travail, le détail de la ligne choisie à côté.

namespace {

const char* const kOrchKey = "orch:";

// Texte coupé à la largeur donnée.
std::string fitted(std::string t, float room) {
    for (size_t n = t.size(); n > 1 && ImGui::CalcTextSize(t.c_str()).x > room; --n) t = util::truncateUtf8(t, n - 1);
    return t;
}

std::string waited(int64_t since) {
    const int64_t s = util::nowUnix() - since;
    return s < 60 ? std::string("< 1 min") : util::humanDuration(s);
}

// Une ligne de liste en colonnes alignées : icône, nom, description, valeur à droite.
bool dashRow(const std::string& key, bool selected, const char* icon, const ImVec4& tone, const std::string& name,
             const std::string& info, const std::string& tail) {
    const auto& pal = ui::palette();
    const float fs = ImGui::GetFontSize();
    const float h = std::max(24.0f, ImGui::GetFrameHeight());
    ImGui::PushStyleColor(ImGuiCol_Header, pal.accentSoft);
    const bool clicked = ImGui::Selectable(("##" + key).c_str(), selected, ImGuiSelectableFlags_AllowDoubleClick, ImVec2(0, h));
    ImGui::PopStyleColor();
    const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s\n%s", name.c_str(), info.c_str());
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (selected) dl->AddRectFilled(a, ImVec2(a.x + 3, b.y), ImGui::GetColorU32(pal.accent));
    const float y = a.y + (b.y - a.y - ImGui::GetTextLineHeight()) * 0.5f;
    const float w = b.x - a.x;
    const float tailW = tail.empty() ? 0 : ImGui::CalcTextSize(tail.c_str()).x + fs * 0.5f;
    const float nameX = a.x + fs * 1.8f;
    const float nameW = std::min(w * 0.36f, fs * 13);
    const float infoX = nameX + nameW + fs * 0.6f;
    dl->AddText(ImVec2(a.x + fs * 0.6f, y), ImGui::GetColorU32(tone), icon);
    dl->AddText(ImVec2(nameX, y), ImGui::GetColorU32(ImGuiCol_Text), fitted(name, nameW).c_str());
    dl->AddText(ImVec2(infoX, y), ImGui::GetColorU32(pal.dim), fitted(info, b.x - tailW - infoX - fs * 0.3f).c_str());
    if (!tail.empty()) dl->AddText(ImVec2(b.x - tailW, y), ImGui::GetColorU32(pal.dim), tail.c_str());
    return clicked;
}

ImVec4 toneColor(int tone) {
    const auto& p = ui::palette();
    return tone == 1 ? p.accent : tone == 2 ? p.warn : tone == 3 ? p.ok : tone == 4 ? p.err : p.dim;
}

void heading(ImFont* bold, const std::string& text) {
    ImGui::PushFont(bold, 0.0f);
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextUnformatted(text.c_str());
    ImGui::PopTextWrapPos();
    ImGui::PopFont();
}

void dimWrapped(const std::string& text) {
    ImGui::PushStyleColor(ImGuiCol_Text, ui::palette().dim);
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextUnformatted(text.c_str());
    ImGui::PopTextWrapPos();
    ImGui::PopStyleColor();
}

}  // namespace

// Membres des équipes : conversation → orchestration et nom (« Projet › Chef » pour le cerveau).
std::map<std::string, std::pair<std::string, std::string>> App::dashTeam() {
    std::map<std::string, std::pair<std::string, std::string>> team;
    for (auto& s : orchList()) {
        const claude::Orchestrator* e = orchEngine(s.id);
        if (!e) continue;
        for (auto& [agent, id] : e->agentConv) team[id] = {s.id, s.name + " › " + agent};
        if (!e->brainConvId.empty()) team[e->brainConvId] = {s.id, s.name + " › Chef"};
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
            publications.push_back({s.id, s.name, publishListText(e->publishRequest())});
    return listRequests(sources, chefs, publications);
}

void App::dashCollect(std::vector<DashRequest>& requests, std::vector<DashWork>& works) {
    const auto team = dashTeam();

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

    std::vector<std::pair<int, DashWork>> convs;
    for (auto& oc : open_) {
        auto& s = *oc->session;
        if (auto member = team.find(s.localId); member != team.end() && listed.count(member->second.first))
            continue;  // montrées avec leur orchestration
        if (oc->hiddenTab) continue;
        const CardState st = cardState(s);
        ws::Folder* f = folderOf(*oc);
        DashWork w;
        w.key = s.localId;
        w.convId = s.localId;
        w.name = f && !f->name.empty() ? f->name : std::string("Non classée");
        w.info = s.title;
        w.state = stateText(st);
        w.tone = st == CardState::Attention ? 2
                 : st == CardState::Working || st == CardState::Starting ? 1
                 : st == CardState::Ready                                ? 3
                 : st == CardState::Failed                               ? 4
                                                                         : 0;
        w.icon = w.tone == 2 ? "⚠" : w.tone == 1 ? "▶" : w.tone == 3 ? "✓" : w.tone == 4 ? "✗" : "·";
        w.tail = w.tone == 1 ? "travaille " + util::humanDuration((int64_t)(now_ - s.turnStartTime))
                 : w.tone == 2 ? "attend"
                 : w.tone == 3 ? "prêt"
                 : w.tone == 4 ? "erreur"
                               : "en veille";
        convs.emplace_back(statePriority(st), std::move(w));
    }
    std::stable_sort(convs.begin(), convs.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    for (auto& c : convs) works.push_back(std::move(c.second));
}

void App::dashReadSaved() {
    dashSaved_.clear();
    dashSavedFor_ = orchProject_;
    if (dashSince_ < 0) dashSince_ = settings_.dashSeenAt > 0 ? settings_.dashSeenAt : util::nowUnix();
    for (auto& p : workspace_.projects()) {
        std::string txt;
        if (!util::readFile(p->path / "_orchestrateur.json", txt)) continue;
        claude::Orchestrator o;
        try {
            o.fromJson(nlohmann::json::parse(txt));
        } catch (const std::exception&) {
            continue;
        }
        DashSaved s;
        s.path = util::pathToUtf8(p->path);
        s.name = p->name;
        s.state = claude::orchStateLabel(o.state);
        s.cycle = o.cycle;
        s.maxCycles = o.settings.maxCycles;
        s.waiting = o.state == claude::OrchState::WaitingHuman;
        for (auto& e : o.log) {
            if (e.time <= dashSince_) continue;
            const LogOutcome out = logOutcome(e.text);
            s.done += out == LogOutcome::Done;
            s.failed += out == LogOutcome::Failed;
        }
        if (s.cycle > 0 || s.waiting) dashSaved_.push_back(std::move(s));
    }
}

void App::drawDashboard(bool detached) {
    const auto& pal = ui::palette();
    const float fs = ImGui::GetFontSize();
    if (detached) {
        if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_D, ImGuiInputFlags_RouteGlobal)) dash_->closeRequested = true;
        if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_1, ImGuiInputFlags_RouteGlobal)) SDL_RaiseWindow(window_);
    }

    // Le disque n'est relu qu'à l'arrivée sur la page ou au changement d'orchestration affichée.
    const int frameNo = ImGui::GetFrameCount();
    const bool arrived = detached ? dashLastFrame_ < 0 : frameNo - dashLastFrame_ > 1;
    if (arrived || dashSavedFor_ != orchProject_) dashReadSaved();
    dashLastFrame_ = frameNo;

    std::vector<DashRequest> requests;
    std::vector<DashWork> works;
    dashCollect(requests, works);
    std::vector<std::string> keys;
    for (auto& r : requests) keys.push_back(r.key);
    // Demande choisie réglée ailleurs : le dire, sauf au retour sur la page (on vient d'y répondre soi-même).
    if (dashQueue_.sync(keys, now_, util::nowUnix()) && !arrived) dashLostUntil_ = now_ + 5;
    const std::string& sel = dashQueue_.selected();
    const bool onRequest = dashQueue_.has(sel);
    if (!onRequest && std::none_of(works.begin(), works.end(), [&](const DashWork& w) { return w.key == sel; }))
        dashQueue_.select(!requests.empty() ? dashQueue_.keys().front() : works.empty() ? std::string() : works.front().key);

    // --- Bandeau : depuis le dernier passage, puis « Déléguer » ---
    std::string news;
    if (!dashNewsHidden_)
        for (auto& s : dashSaved_) {
            const std::string t = newsText(s.name, s.done, s.failed, s.waiting);
            if (!t.empty()) news += (news.empty() ? "" : " · ") + t;
        }
    ImGui::AlignTextToFramePadding();
    if (!news.empty()) {
        const std::string line = sinceLabel(dashSince_, util::nowUnix()) + " : " + news;
        dimWrapped(line);
        // Boutons à la suite du texte s'il tient sur la ligne avec eux.
        const float buttons = ui::buttonWidth("Voir") + ui::buttonWidth("Masquer") + ui::buttonWidth("Déléguer") + fs * 2;
        if (ImGui::CalcTextSize(line.c_str()).x + buttons < ImGui::GetContentRegionAvail().x) ImGui::SameLine(0, fs);
        if (ui::chip(dashFeed_ ? "Fermer l'activité" : "Voir", &pal.link)) dashFeed_ = !dashFeed_;
        ImGui::SameLine();
        if (ui::chip("Masquer", &pal.dim)) {
            dashNewsHidden_ = true;
            settings_.dashSeenAt = util::nowUnix();
        }
    } else if (ui::chip(dashFeed_ ? "Fermer l'activité" : "Activité", &pal.dim))
        dashFeed_ = !dashFeed_;
    ui::sameLineIfFits(ui::buttonWidth("Déléguer"));
    const bool mainAction = !dashQueue_.has(dashQueue_.selected());  // un seul bouton plein à la fois
    if (mainAction) ui::pushAccentButton();
    if (ImGui::Button("Déléguer")) {
        openDelegateForm(detached, works);
    }
    if (mainAction) ui::popAccentButton();
    if (ImGui::IsItemHovered()) {
        std::string running;
        for (auto& s : orchList())
            if (s.active) running += (running.empty() ? "\nEn cours : " : ", ") + s.name;
        ImGui::SetTooltip("Confier un objectif à une équipe d'agents%s", running.c_str());
    }
    if (detached)  // la fenêtre séparée n'a pas de barre d'état : usage du compte
        for (auto& w : usage_.windows)
            if (w.name == "five_hour" && !apiBilling()) {
                ui::sameLineIfFits(fs * 6);
                ImGui::TextDisabled("5 h %d %%", (int)(w.current(util::nowUnix()) * 100 + 0.5));
            }
    ImGui::Separator();

    const ImVec2 avail = ImGui::GetContentRegionAvail();
    const bool narrow = avail.x < fs * 56;
    float listH = avail.y;
    if (narrow) {  // liste au-dessus, à la hauteur mesurée de son contenu, 60 % au plus
        const float rowH = std::max(24.0f, ImGui::GetFrameHeight()) + ImGui::GetStyle().ItemSpacing.y;
        listH = std::min(avail.y * 0.6f, dashListH_ > 0 ? dashListH_ : rowH * (requests.size() + works.size() + 3) + fs);
    }
    const float listW = narrow ? 0 : std::floor(avail.x * 0.48f);
    ImGui::BeginChild("##list", ImVec2(listW, narrow ? listH : 0), ImGuiChildFlags_Borders);
    drawDashList(requests, works, narrow);
    const float listContent = std::ceil(ImGui::GetCursorPosY() - ImGui::GetStyle().ItemSpacing.y + ImGui::GetStyle().WindowPadding.y);
    if (narrow && listContent != dashListH_) dashListH_ = listContent, ui::anim::markBusy();
    ImGui::EndChild();
    if (!narrow) ImGui::SameLine();
    ImGui::BeginChild("##detail", ImVec2(0, 0), ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding);
    if (dashFeed_) drawActivityFeed();
    else drawDashDetail(requests, works, detached);
    ImGui::EndChild();
    drawDelegateForm(detached);
}

void App::drawDashList(const std::vector<DashRequest>& requests, const std::vector<DashWork>& works, bool narrow) {
    const auto& pal = ui::palette();
    const float fs = ImGui::GetFontSize();
    const float tabs = ui::buttonWidth("Tout") + ui::buttonWidth("Actifs") + ImGui::GetStyle().ItemSpacing.x * 2;
    ImGui::SetNextItemWidth(std::max(fs * 8, ImGui::GetContentRegionAvail().x - tabs));
    ImGui::InputTextWithHint("##filter", "Filtrer…", &dashSearch_);
    const char* filters[] = {"Tout", "Actifs"};
    ui::sameLineIfFits(tabs - ImGui::GetStyle().ItemSpacing.x);
    ui::segmented("##dashfilter", &dashFilter_, filters, 2);
    dashFilter_ = std::clamp(dashFilter_, 0, 1);

    auto matches = [&](const std::string& a, const std::string& b) {
        return dashSearch_.empty() || util::containsInsensitive(a + " " + b, dashSearch_);
    };
    std::vector<std::string> visible;  // pour les flèches

    // Les demandes, dans leur ordre d'arrivée
    if (!requests.empty()) {
        ImGui::TextColored(pal.warn, "À TRAITER %d", (int)requests.size());
        for (auto& key : dashQueue_.keys())
            for (auto& r : requests) {
                if (r.key != key || !matches(r.who, r.what)) continue;
                visible.push_back(key);
                if (dashRow(key, dashQueue_.selected() == key, r.question ? "?" : "⚠", r.question ? pal.link : pal.warn,
                            r.who, r.what, waited(dashQueue_.since(key))))
                    dashQueue_.select(key), dashFeed_ = false;
            }
        ImGui::Spacing();
    }

    int shown = 0;
    for (auto& w : works) shown += dashFilter_ == 0 || w.tone == 1 || w.tone == 2;
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("TRAVAUX %d", shown);
    ui::sameLineIfFits(ui::buttonWidth("+ Conversation"));
    if (ui::chip("+ Conversation", &pal.link)) {
        const int page = page_;
        OpenConversation* oc = newConversation(nullptr);
        page_ = page;
        if (oc) oc->focusDashDraft = true, dashQueue_.select(oc->session->localId), dashFeed_ = false;
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Créée dans le dossier sélectionné du panneau Projets (ou « Divers »)");
    bool busy = false;
    for (auto& oc : open_) busy |= oc->session->state == SessionState::Busy;
    if (busy) {
        ui::sameLineIfFits(ui::buttonWidth("Tout interrompre"));
        if (ui::chip("Tout interrompre", &pal.err))
            for (auto& oc : open_)
                if (oc->session->state == SessionState::Busy) oc->session->interrupt();
    }

    std::string open;  // ligne à ouvrir (double-clic ou Entrée), traitée après le parcours
    for (auto& w : works) {
        if (dashFilter_ == 1 && w.tone != 1 && w.tone != 2) continue;
        if (!matches(w.name, w.info)) continue;
        visible.push_back(w.key);
        const bool orch = !w.project.empty();
        // Étroit : le budget passe dans le détail ; l'état et le projet restent.
        const std::string info = orch ? w.info + " · " + w.state : w.info;
        const std::string tail = orch && narrow ? std::string() : w.tail;
        if (dashRow(w.key, dashQueue_.selected() == w.key, w.icon, toneColor(w.tone), w.name, info, tail)) {
            dashQueue_.select(w.key), dashFeed_ = false;
            if (ImGui::IsMouseDoubleClicked(0)) open = w.key;
        }
    }
    if (works.empty() && requests.empty()) dimWrapped("Aucun travail en cours.");

    // Clavier : flèches pour choisir, Entrée pour ouvrir (jamais pendant une saisie).
    const ImGuiIO& io = ImGui::GetIO();
    if (!io.WantTextInput && !visible.empty() && !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId)) {
        const int step = ImGui::IsKeyPressed(ImGuiKey_DownArrow) ? 1 : ImGui::IsKeyPressed(ImGuiKey_UpArrow) ? -1 : 0;
        if (step) {
            auto it = std::find(visible.begin(), visible.end(), dashQueue_.selected());
            const int n = (int)visible.size();
            const int i = it == visible.end() ? 0 : (int)(it - visible.begin()) + step;
            dashQueue_.select(visible[std::clamp(i, 0, n - 1)]);
            dashFeed_ = false;
        }
        if (!io.KeyCtrl && !io.KeySuper && ImGui::IsKeyPressed(ImGuiKey_Enter, false)) open = dashQueue_.selected();
    }
    for (int i = 0; !open.empty() && i < (int)open_.size(); ++i)
        if (open_[i]->session->localId == open) {
            focusConversation(i);
            break;
        }
}

void App::drawDashDetail(const std::vector<DashRequest>& requests, const std::vector<DashWork>& works, bool detached) {
    const std::string sel = dashQueue_.selected();
    if (now_ < dashLostUntil_) {
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextColored(ui::palette().warn, "La demande choisie n'attend plus : rien n'a été envoyé.");
        ImGui::PopTextWrapPos();
    }
    for (auto& r : requests)
        if (r.key == sel) return drawDashRequest(r, requests, detached);
    for (int i = 0; i < (int)open_.size(); ++i)
        if (open_[i]->session->localId == sel) return drawDashConversation(*open_[i], i);
    for (auto& w : works)
        if (w.key == sel) return drawDashOrchestration(w, detached);

    heading(fontBold, "Rien en attente");
    dimWrapped("Lancez un travail : il apparaîtra dans la liste, avec ses demandes en tête.");
    if (ui::chip("Demander à Claude", &ui::palette().link)) {
        const int page = page_;
        OpenConversation* oc = newConversation(nullptr);
        page_ = page;
        if (oc) oc->focusDashDraft = true, dashQueue_.select(oc->session->localId);
    }
    ui::sameLineIfFits(ui::buttonWidth("Voir un exemple"));
    if (ui::chip("Voir un exemple", &ui::palette().link)) createExampleProject();
}

void App::drawDashRequest(const DashRequest& r, const std::vector<DashRequest>& requests, bool detached) {
    const auto& pal = ui::palette();
    const bool inert = dashQueue_.inert(now_);
    if (inert) ui::anim::markBusy();
    ImGui::TextDisabled("attend depuis %s", waited(dashQueue_.since(r.key)).c_str());
    int index = -1;
    for (int i = 0; i < (int)open_.size(); ++i)
        if (open_[i]->session->localId == r.convId) index = i;

    ImGui::BeginDisabled(inert);
    if (r.publish) {  // la carte commune ; réglée ou fermée, la demande sort de la liste
        drawRunPublish(r.orch);
        if (const claude::Orchestrator* e = orchEngine(r.orch); !e || !publishListedFor(r.orch, *e))
            dashQueue_.answered(r.key, now_);
    } else if (r.convId.empty()) {  // question du chef de projet : son formulaire
        heading(fontBold, r.who);
        drawRunQuestion(r.orch);
        if (const claude::Orchestrator* e = orchEngine(r.orch);
            !e || e->state != claude::OrchState::WaitingHuman || e->questionSeq != r.questionSeq)
            dashQueue_.answered(r.key, now_);
    } else if (index >= 0) {
        OpenConversation& oc = *open_[index];
        auto& perms = oc.session->permissions;
        auto find = [&] {
            return std::find_if(perms.begin(), perms.end(),
                                [&](const claude::PermissionRequest& p) { return p.requestId == r.requestId; });
        };
        auto it = find();
        if (it != perms.end()) {
            const claude::PermissionRequest p = *it;  // copie : répondre la retire
            // Question : 1 à 9 cochent, Ctrl+Entrée envoie.
            const ImGuiIO& io = ImGui::GetIO();
            const auto qs = p.isQuestion ? p.input.value("questions", nlohmann::json::array()) : nlohmann::json::array();
            if (p.isQuestion && !inert && !io.WantTextInput && !delegate_.open) {
                if (!qs.empty() && !io.KeyCtrl && !io.KeySuper && !io.KeyAlt) {
                    const auto options = qs[0].value("options", nlohmann::json::array());
                    for (int k = 0; k < (int)options.size() && k < 9; ++k)
                        if (ImGui::IsKeyPressed((ImGuiKey)(ImGuiKey_1 + k), false) ||
                            ImGui::IsKeyPressed((ImGuiKey)(ImGuiKey_Keypad1 + k), false)) {
                            const std::string q = qs[0].value("question", std::string());
                            const std::string label = options[k].value("label", std::string());
                            std::string& ans = oc.answers[q];
                            if (!qs[0].value("multiSelect", false)) ans = label, oc.otherAnswers[q].clear();
                            else {  // cocher / décocher
                                auto v = util::split(ans, '\x1f');
                                const bool had = std::find(v.begin(), v.end(), label) != v.end();
                                ans.clear();
                                for (auto& x : v)
                                    if (!x.empty() && x != label) ans += (ans.empty() ? "" : "\x1f") + x;
                                if (!had) ans += (ans.empty() ? "" : "\x1f") + label;
                            }
                        }
                }
                bool complete = !qs.empty();
                for (auto& q : qs) {
                    const std::string text = q.value("question", std::string());
                    complete &= !oc.answers[text].empty() || !util::trim(oc.otherAnswers[text]).empty();
                }
                if (complete && ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_Enter, ImGuiInputFlags_RouteGlobal))
                    sendQuestionAnswers(oc, p);
            }
            if (find() != perms.end()) {
                drawPendingRequest(oc, p, r.who, true);
                if (p.isQuestion) {
#ifdef __APPLE__
                    ImGui::TextDisabled("1 à 9 : choisir · ⌘Entrée : envoyer");
#else
                    ImGui::TextDisabled("%s", util::shortcutText("1 à 9 : choisir · Ctrl+Entrée : envoyer").c_str());
#endif
                }
            }
            if (find() == perms.end()) dashQueue_.answered(r.key, now_);
        }
    }
    ImGui::EndDisabled();

    ImGui::Separator();
    const std::string next = dashQueue_.next(r.key);
    for (auto& n : requests)
        if (n.key == next) {
            ImGui::AlignTextToFramePadding();
            dimWrapped("Ensuite : " + n.who);
            ui::sameLineIfFits(ui::buttonWidth("Passer"));
            if (ui::chip("Passer", &pal.dim)) dashQueue_.skip(now_);
            ui::sameLineIfFits(ui::buttonWidth("Ouvrir"));
        }
    if (ui::chip("Ouvrir", &pal.link)) {
        if (detached) SDL_RaiseWindow(window_);
        if (index >= 0) focusConversation(index);
        else orchShow(r.orch, !r.publish);
    }
}

void App::drawDashOrchestration(const DashWork& w, bool detached) {
    const auto& pal = ui::palette();
    const std::string id = w.project;
    OrchSummary s;  // copie : les actions changent les orchestrations
    for (auto& it : orchList())
        if (it.id == id) s = it;
    heading(fontBold, "Orchestration — " + w.name);
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextColored(toneColor(w.tone), "%s", w.state.c_str());
    ImGui::PopTextWrapPos();
    dimWrapped(w.info);
    auto goPage = [&] {
        if (detached) SDL_RaiseWindow(window_);
        orchShow(id, false);
    };
    claude::Orchestrator* e = orchEngine(id);
    if (ui::chip("Ouvrir", &pal.link)) goPage();
    if (!e) return;
    const bool paused = e->state == claude::OrchState::Paused || e->state == claude::OrchState::UsagePause;
    if (e->running() && e->state != claude::OrchState::WaitingHuman && !paused) {
        ImGui::SameLine();
        if (ui::chip("Pause", &pal.dim)) orchPause(id, "mise en pause depuis le tableau de bord");
    } else if (paused) {
        ImGui::SameLine();
        if (ui::chip("Reprendre", &pal.link))
            if (const OrchVerdict v = orchResume(id); !v.ok) toast(v.reason, true);
    }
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

void App::drawDashConversation(OpenConversation& oc, int index) {
    auto& s = *oc.session;
    const auto& pal = ui::palette();
    const CardState st = cardState(s);
    ImGui::PushID(s.localId.c_str());
    heading(fontBold, s.title);
    std::string state = stateText(st);
    if (st == CardState::Working || st == CardState::Starting)
        state += " · " + util::humanDuration((int64_t)(now_ - s.turnStartTime));
    ImGui::TextColored(stateColor(st), "%s", state.c_str());
    ws::Folder* f = folderOf(oc);
    std::string info = f ? f->displayPath() : "Non classée";
    info += "  ·  " + (!s.activeModel.empty() ? s.activeModel : s.config.model.empty() ? std::string("défaut") : s.config.model);
    if (s.stats.contextWindow > 0)
        info += "  ·  contexte " + std::to_string((int)(100.0 * s.stats.contextTokens / s.stats.contextWindow)) + " %";
    info += "  ·  " + util::formatUsd(s.stats.costUsd);
    dimWrapped(info);
    if (ui::chip("Ouvrir", &pal.link)) focusConversation(index);
    if (s.state == SessionState::Busy) {
        ImGui::SameLine();
        if (ui::chip("Interrompre", &pal.err)) s.interrupt();
    }
    ImGui::Separator();

    ImGui::BeginChild("##body", ImVec2(0, -ImGui::GetFrameHeightWithSpacing() * 1.3f));
    const TodoProgress tp = todoProgress(s);
    if (tp.total > 0) {
        ImGui::TextDisabled("%d / %d %s", tp.done, tp.total, tp.total > 1 ? "tâches" : "tâche");
        if (!tp.current.empty()) dimWrapped("◐ " + tp.current);
    }
    const claude::Entry* last = nullptr;
    for (auto it = s.entries.rbegin(); it != s.entries.rend() && !last; ++it)
        if (it->parentToolUseId.empty() &&
            (it->kind == EntryKind::User || (it->kind == EntryKind::Assistant && !it->text.empty())))
            last = &*it;
    if (last) {
        ImGui::TextColored(last->kind == EntryKind::User ? pal.accent : pal.dim, "%s",
                           last->kind == EntryKind::User ? "Votre dernier message"
                           : last->streaming              ? "Claude écrit…"
                                                          : "Dernière réponse");
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextUnformatted(util::truncateUtf8(last->text, 900).c_str());
        ImGui::PopTextWrapPos();
    } else
        dimWrapped("Conversation vide : écrivez votre premier message ci-dessous.");
    ImGui::EndChild();

    const float sendW = ui::buttonWidth("Envoyer") + ImGui::GetStyle().ItemSpacing.x;
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - sendW);
    if (oc.focusDashDraft) {
        ImGui::SetKeyboardFocusHere();
        oc.focusDashDraft = false;
    }
    const char* hint = s.state == SessionState::Busy ? "Ajouter une consigne (mise en file)…" : "Message rapide… (Entrée)";
    const bool enter = ui::withMic("##quick", ImGui::CalcItemWidth(), [&](float w) {
        ImGui::SetNextItemWidth(w);
        return ImGui::InputTextWithHint("##quick", hint, &oc.dashDraft, ImGuiInputTextFlags_EnterReturnsTrue);
    });
    ImGui::SameLine();
    const bool click = ImGui::Button("Envoyer");
    if ((enter || click) && !util::trim(oc.dashDraft).empty()) {
        if (sendText(oc, oc.dashDraft)) oc.dashDraft.clear();
        oc.focusDashDraft = enter;
    }
    ImGui::PopID();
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
        ImGui::TextUnformatted(ev.text.c_str());
        ImGui::PopTextWrapPos();
        ImGui::PopStyleColor();
        ImGui::PopID();
    }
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
