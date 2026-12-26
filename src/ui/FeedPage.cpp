// Page « Tableau de bord » : une colonne centrée. Ce qui attend une réponse en tête (la première demande ouverte),
// puis les travaux délégués, puis les discussions ; un seul élément déplié ; un champ toujours présent en bas.
#include "app/App.h"
#include "app/DashModel.h"
#include "claude/Transcript.h"

#include <algorithm>
#include <cfloat>
#include <ctime>
#include <functional>
#include <set>

#include <SDL3/SDL.h>
#include <imgui.h>
#include <imgui_internal.h>
#include <misc/cpp/imgui_stdlib.h>

#include "claude/Models.h"
#include "ui/Anim.h"
#include "ui/Dictation.h"
#include "ui/Icons.h"
#include "ui/Theme.h"
#include "util/Paths.h"
#include "util/Shortcuts.h"
#include "util/Strings.h"

namespace app {
namespace {

constexpr int kRecentTalks = 8;          // au-delà, ou plus vieilles : « Plus anciens »
constexpr int64_t kRecentAge = 3 * 86400;
enum Filter { All = 0, ToHandle = 1, Running = 2, Results = 3 };
enum class Kind { Request, Work, Talk, Older };

struct Item {
    Kind kind = Kind::Talk;
    std::string key;    // conversation, sinon « q:projet » (question du chef de projet) ou clé du travail
    std::string conv;   // conversation à déplier ("" : ouvre une page)
    std::string project, title, detail, side;
    bool older = false;   // rangé sous « Plus anciens »
    DashRequest request;  // Kind::Request
    DashWork work;        // Kind::Work
    const char* icon = "·";
    int tone = 0;  // 0 au repos, 1 travaille, 2 attend, 3 fini, 4 erreur
    int64_t time = 0;
};

std::string firstLine(const std::string& s) { return s.substr(0, s.find('\n')); }

std::string waited(int64_t since) {
    const int64_t s = util::nowUnix() - since;
    return s < 60 ? std::string("< 1 min") : util::humanDuration(s);
}

}  // namespace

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
    if (dashStore_.poll()) dashFillSaved();
    if (dashStore_.busy()) ui::anim::markBusy();  // des images jusqu'à l'arrivée du résultat

    // --- Les éléments ---
    auto projectOf = [](ws::Folder* f) {
        const ws::Folder* p = f ? f->project() : nullptr;
        return p ? util::pathToUtf8(p->path) : std::string();
    };
    std::vector<DashRequest> requests;
    std::vector<DashWork> works;
    dashCollect(requests, works);
    std::vector<std::string> keys;
    for (auto& r : requests) keys.push_back(r.key);
    // Demande visée réglée ailleurs : le dire, sauf au retour sur la page (on vient d'y répondre soi-même).
    if (dashQueue_.sync(keys, now_, util::nowUnix()) && !arrived) dashLostUntil_ = now_ + 5;
    if (!requests.empty() && !dashQueue_.has(dashQueue_.selected())) dashQueue_.select(dashQueue_.keys().front());

    std::vector<Item> pending, delegated, talks;
    std::set<std::string> asked;  // conversations représentées par leur demande
    for (const std::string& key : dashQueue_.keys())
        for (const DashRequest& r : requests) {
            if (r.key != key) continue;
            Item it;
            it.kind = Kind::Request;
            it.conv = r.convId;
            it.key = r.key;
            it.request = r;
            if (!r.convId.empty()) asked.insert(r.convId);
            const int i = r.convId.empty() ? -1 : indexOfConversation(r.convId);
            it.project = i >= 0 ? projectOf(folderOf(*open_[i])) : r.orch;
            it.title = r.who;
            it.detail = firstLine(r.what);
            it.side = std::string(r.publish ? "Publication à valider" : r.access ? "Accès en lecture" : r.question ? "Question"
                                                                                       : "Autorisation") +
                      " · " + waited(dashQueue_.since(r.key));
            it.icon = r.question ? "?" : "⚠";
            it.tone = 2;
            pending.push_back(std::move(it));
        }
    const std::string finished = claude::orchStateLabel(claude::OrchState::Finished);
    const std::string idle = claude::orchStateLabel(claude::OrchState::Idle);
    for (const DashWork& w : works) {
        Item it;
        it.kind = Kind::Work;
        it.key = w.key;
        it.work = w;
        it.project = w.project;
        it.title = "Travail délégué · " + w.name;
        it.detail = w.info;
        it.side = w.state + (w.tail.empty() ? "" : " · " + w.tail);
        it.icon = "▸";
        it.tone = w.tone;
        it.older = w.state.rfind(finished, 0) == 0 || w.state.rfind(idle, 0) == 0;
        delegated.push_back(std::move(it));
    }

    std::set<std::string> seen;
    auto addTalk = [&](const std::string& id, ws::Folder* f, const std::string& title, int64_t time) {
        if ((asked.count(id) && id != feed_.open) || !seen.insert(id).second) return;
        Item it;
        it.key = it.conv = id;
        it.project = projectOf(f);
        it.title = title;
        if (f) it.detail = f->displayPath();
        it.time = time;
        if (const int i = indexOfConversation(id); i >= 0) dashTalkState(*open_[i], it.tone, it.icon, it.side);
        talks.push_back(std::move(it));
    };
    std::set<std::string> continued;  // sessions prolongées : seule la dernière de la suite est listée
    std::function<void(ws::Folder*)> collectContinued = [&](ws::Folder* f) {
        for (auto& m : f->conversations)
            if (!m.continues.empty()) continued.insert(m.continues);
        for (auto& c : f->children) collectContinued(c.get());
    };
    std::function<void(ws::Folder*)> walk = [&](ws::Folder* f) {
        if (!isAgentFolder(f))  // les conversations des agents appartiennent au travail délégué
            for (auto& m : f->conversations)
                if (!continued.count(m.id) && !isBrainConversation(f, m)) addTalk(m.id, f, m.title, m.updated);
        for (auto& c : f->children) walk(c.get());
    };
    // Discussions ouvertes et pas encore enregistrées
    for (auto& oc : open_) {
        const std::string& id = oc->session->localId;
        ws::Folder* f = folderOf(*oc);
        if (!oc->session->entries.empty() && !workspace_.findConversation(id).second && !(f && isAgentFolder(f)) && !isOrchBrain(id))
            addTalk(id, f, oc->meta.title, (int64_t)std::time(nullptr));
    }
    for (auto& p : workspace_.projects()) collectContinued(p.get());
    for (auto& p : workspace_.projects()) walk(p.get());
    std::stable_sort(talks.begin(), talks.end(), [](const Item& a, const Item& b) { return a.time > b.time; });
    // Un élément déplié : l'ordre reste celui d'avant, rien ne saute pendant qu'on lit
    if (!feed_.open.empty()) {
        auto rank = [&](const Item& it) {
            auto p = std::find(feed_.order.begin(), feed_.order.end(), it.key);
            return p == feed_.order.end() ? -1 : (int)(p - feed_.order.begin());
        };
        std::stable_sort(talks.begin(), talks.end(), [&](const Item& a, const Item& b) { return rank(a) < rank(b); });
    }
    feed_.order.clear();
    int rankInList = 0;
    for (Item& it : talks) {
        feed_.order.push_back(it.key);
        it.older = it.tone == 0 && (++rankInList > kRecentTalks || util::nowUnix() - it.time > kRecentAge);
    }

    // Filtres
    auto inProject = [&](const Item& it) { return feed_.project.empty() || it.project == feed_.project; };
    auto found = [&](const Item& it) {
        return dashSearch_.empty() ||
               util::containsInsensitive(it.title + " " + it.detail + " " + it.side, dashSearch_);
    };
    auto hasResults = [&](const Item& it) {  // limité aux discussions ouvertes
        const int i = it.conv.empty() ? -1 : indexOfConversation(it.conv);
        return i >= 0 && !conversationArtifacts(*open_[i]).empty();
    };
    auto matches = [&](const Item& it, int filter) {
        if (!inProject(it) || !found(it)) return false;
        if (filter == ToHandle) return it.kind == Kind::Request;
        if (filter == Running) return it.kind != Kind::Request && (it.tone == 1 || it.tone == 2);
        if (filter == Results) return hasResults(it);
        return true;
    };
    int nPending = 0, nRunning = 0;
    std::vector<const Item*> shown, old;
    const bool grouped = feed_.filter == All && dashSearch_.empty();  // une recherche montre tout
    for (auto* list : {&pending, &delegated, &talks})
        for (const Item& it : *list) {
            nPending += matches(it, ToHandle);
            nRunning += matches(it, Running);
            if (matches(it, feed_.filter)) (grouped && it.older && it.key != feed_.open ? old : shown).push_back(&it);
        }
    Item older;
    older.kind = Kind::Older;
    older.key = "older";
    older.title = "Plus anciens · " + std::to_string(old.size());
    if (!old.empty()) {
        shown.push_back(&older);
        if (feed_.older) shown.insert(shown.end(), old.begin(), old.end());
    }
    // La demande ouverte : celle qui est visée, sinon la première affichée.
    std::string head;
    for (const Item* it : shown)
        if (it->kind == Kind::Request && (head.empty() || it->key == dashQueue_.selected())) head = it->key;
    if (!head.empty() && head != dashQueue_.selected()) dashQueue_.select(head);

    // Déplie ou replie une ligne : même effet au clic et à Entrée
    // Images restantes avant de faire remonter « Plus anciens » après un dépliage (voir la ligne plus bas)
    const ImGuiID olderScrollKey = ImGui::GetID("##olderscroll");
    auto activate = [&](const Item& it) {
        if (it.kind == Kind::Older) {
            feed_.older = !feed_.older;
            if (feed_.older) {  // la liste n'a sa vraie hauteur qu'à l'image suivante : on attend deux images
                ImGui::GetStateStorage()->SetInt(olderScrollKey, 3);
                ui::anim::markBusy();
            }
            return;
        }
        if (it.kind == Kind::Request) {
            dashQueue_.select(it.key);
            return;
        }
        if (feed_.open == it.key) {
            feed_.open.clear();
            return;
        }
        if (it.kind == Kind::Talk) {
            const int page = page_;
            const bool ok = openConversation(it.conv, false);
            page_ = page;
            if (!ok) {
                toast("Cette discussion ne peut pas être ouverte.", true);
                return;
            }
        }
        feed_.open = it.key;
        feed_.openY = -1;
        feed_.scrollToOpen = true;
    };
    // Clavier : flèches, Entrée, Échap. Les touches sont prises à la navigation d'ImGui hors saisie et menus.
    bool enterRequest = false;  // Entrée sur la demande ouverte : le clavier passe dans sa carte
    {
        const ImGuiIO& io = ImGui::GetIO();
        if (ImGui::IsMouseClicked(0) || ImGui::IsKeyPressed(ImGuiKey_Tab, false) || io.WantTextInput) feed_.keys = false;
        const ImGuiID owner = ImGui::GetID("##feedkeys");
        const bool popup = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
        auto pressed = [&](ImGuiKey key, ImGuiInputFlags flags) {
            ImGui::SetKeyOwner(key, owner);
            return ImGui::IsKeyPressed(key, flags, owner);
        };
        if (!io.WantTextInput && !popup) {
            const bool up = pressed(ImGuiKey_UpArrow, ImGuiInputFlags_Repeat);
            const bool down = pressed(ImGuiKey_DownArrow, ImGuiInputFlags_Repeat);
            const bool escape = pressed(ImGuiKey_Escape, ImGuiInputFlags_None);
            const bool enter = feed_.keys && !io.KeyCtrl && !io.KeySuper && pressed(ImGuiKey_Enter, ImGuiInputFlags_None);
            int at = -1;
            for (int i = 0; i < (int)shown.size(); ++i)
                if (shown[i]->key == feed_.cursor) at = i;
            if ((up || down) && !shown.empty()) {
                const int n = (int)shown.size();
                at = !feed_.keys || at < 0 ? (down ? 0 : n - 1) : std::clamp(at + (down ? 1 : -1), 0, n - 1);
                feed_.cursor = shown[at]->key;
                feed_.keys = feed_.reveal = true;
                ImGui::ClearActiveID();
            }
            if (enter && at >= 0) {
                if (shown[at]->kind == Kind::Request && shown[at]->key == head) enterRequest = true, feed_.keys = false;
                else activate(*shown[at]);
            }
            if (escape) {
                if (!feed_.open.empty()) feed_.open.clear();
                else feed_.focus = true, feed_.keys = false;
            }
        }
    }

    // --- La colonne centrée ---
    const float avail = ImGui::GetContentRegionAvail().x;
    const float width = std::min(avail, fs * 56);
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (avail - width) * 0.5f);
    ImGui::BeginChild("##feedcol", ImVec2(width, 0), ImGuiChildFlags_NavFlattened, ImGuiWindowFlags_NoScrollbar);

    // Depuis le dernier passage
    std::string news;
    if (!dashNewsHidden_)
        for (auto& s : dashSaved_) {
            const std::string t = newsText(s.name, s.done, s.failed, s.waiting);
            if (!t.empty()) news += (news.empty() ? "" : " · ") + t;
        }
    if (!news.empty()) {
        const std::string line = sinceLabel(dashSince_, util::nowUnix()) + " : " + news;
        ImGui::AlignTextToFramePadding();
        ImGui::PushTextWrapPos(0.0f);
        ui::plainText(line, pal.dim);
        ImGui::PopTextWrapPos();
        const float buttons = ui::buttonWidth("Fermer l'activité") + ui::buttonWidth("Masquer") + fs * 2;
        if (ImGui::CalcTextSize(line.c_str()).x + buttons < ImGui::GetContentRegionAvail().x) ImGui::SameLine(0, fs);
        if (ui::chip(dashFeed_ ? "Fermer l'activité" : "Voir", &pal.link)) dashFeed_ = !dashFeed_;
        ImGui::SameLine();
        if (ui::chip("Masquer", &pal.dim)) {
            dashNewsHidden_ = true;
            settings_.dashSeenAt = util::nowUnix();
        }
    }

    // En-tête : filtres, recherche, projet, activité
    {
        const char* labels[] = {"Tout", "À traiter", "En cours", "Résultats"};
        const int counts[] = {0, nPending, nRunning, 0};
        ui::segmented("##feedfilter", &feed_.filter, labels, 4, counts);
        ui::sameLineIfFits(fs * 8);
        ImGui::SetNextItemWidth(std::min(fs * 12, ImGui::GetContentRegionAvail().x));
        ImGui::InputTextWithHint("##filter", "Filtrer…", &dashSearch_);
        std::string name = "Tous les projets";
        for (auto& p : workspace_.projects())
            if (util::pathToUtf8(p->path) == feed_.project) name = p->name;
        const std::string projectLabel = ui::fitText(name, fs * 11) + "  ▾###feedproject";
        ui::sameLineIfFits(ui::buttonWidth(projectLabel.c_str()));
        if (ui::chip(projectLabel.c_str())) ImGui::OpenPopup("##feedprojects");
        if (ImGui::BeginPopup("##feedprojects")) {
            if (ImGui::Selectable("Tous les projets", feed_.project.empty())) feed_.project.clear();
            for (auto& p : workspace_.projects()) {
                const std::string path = util::pathToUtf8(p->path);
                if (ImGui::Selectable((p->name + "##" + path).c_str(), feed_.project == path)) feed_.project = path;
            }
            ImGui::Separator();
            if (ImGui::Selectable("Nouveau projet…")) openNewProject_ = true;
            ImGui::EndPopup();
        }
        if (news.empty()) {
            const char* activity = dashFeed_ ? "Fermer l'activité" : "Activité";
            ui::sameLineIfFits(ui::buttonWidth(activity));
            if (ui::chip(activity, &pal.dim)) dashFeed_ = !dashFeed_;
        }
        bool busy = false;
        for (auto& oc : open_) busy |= oc->session->state == claude::SessionState::Busy;
        if (busy) {
            ui::sameLineIfFits(ui::buttonWidth("Tout interrompre"));
            if (ui::chip("Tout interrompre", &pal.err))
                for (auto& oc : open_)
                    if (oc->session->state == claude::SessionState::Busy) oc->session->interrupt();
        }
        if (detached)  // la fenêtre séparée n'a pas de barre d'état : usage du compte
            for (auto& w : usage_.windows)
                if (w.name == "five_hour" && !apiBilling()) {
                    ui::sameLineIfFits(fs * 6);
                    ImGui::TextDisabled("5 h %d %%", (int)(w.current(util::nowUnix()) * 100 + 0.5));
                }
    }
    ImGui::Separator();
    if (now_ < dashLostUntil_) {
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextColored(pal.warn, "La demande visée n'attend plus : rien n'a été envoyé.");
        ImGui::PopTextWrapPos();
    }

    // Notifications : celle d'une demande affichée ici n'ajoute rien (le journal « Activité » la garde). Les autres
    // ont leur bande réservée entre la liste et le champ : les trois dernières, les erreurs d'abord.
    std::vector<Toast> band;
    for (Toast& t : toasts_) {
        bool& covered = detached ? t.inDetached : t.inPage;
        if (!t.error && !dashFeed_)
            for (const Item* it : shown)
                if (it->kind == Kind::Request && announces(t.text, it->request)) covered = true;
        if (!covered && t.until >= now_) band.push_back(t);
    }
    while (band.size() > 3) {
        auto info = std::find_if(band.begin(), band.end(), [](const Toast& t) { return !t.error; });
        band.erase(info == band.end() ? band.begin() : info);
    }
    float bandH = 0;
    if (!band.empty()) {
        const ImGuiStyle& style = ImGui::GetStyle();
        const float wrap = ImGui::GetContentRegionAvail().x - style.WindowPadding.x * 2;
        bandH = style.WindowPadding.y * 2 - style.ItemSpacing.y;
        for (const Toast& t : band)
            bandH += ImGui::CalcTextSize(t.text.c_str(), nullptr, false, wrap).y + style.ItemSpacing.y;
    }

    // La liste, ou le journal d'activité
    const float listH = std::max(fs * 6, ImGui::GetContentRegionAvail().y - feed_.composerH -
                                             (band.empty() ? 0 : bandH + ImGui::GetStyle().ItemSpacing.y));
    ImGui::BeginChild("##feedlist", ImVec2(0, listH), ImGuiChildFlags_NavFlattened);
    bool openShown = dashFeed_;
    if (dashFeed_) {
        drawActivityFeed();
    } else if (shown.empty()) {
        const bool nothing = pending.empty() && delegated.empty() && talks.empty();
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextColored(pal.dim, "%s",
                           !dashSearch_.empty()      ? "Rien ne correspond à ce filtre."
                           : feed_.filter == ToHandle  ? "Rien n'attend votre réponse."
                           : feed_.filter == Running   ? "Rien n'est en cours."
                           : feed_.filter == Results   ? "Aucun résultat dans les discussions ouvertes."
                           : nothing ? "Rien en attente. Écrivez votre première demande ci-dessous : ce que vous lancez apparaît ici."
                                     : "Rien à montrer pour ce projet.");
        ImGui::PopTextWrapPos();
        if (nothing) {
            if (ui::chip("Demander à Claude", &pal.link)) feed_.mode = 0, feed_.focus = true;
            ui::sameLineIfFits(ui::buttonWidth("Voir un exemple"));
            if (ui::chip("Voir un exemple", &pal.link)) createExampleProject();
        }
    }
    for (const Item* it : shown) {
        if (dashFeed_) break;
        const bool open = (it->kind == Kind::Work || it->kind == Kind::Talk) && feed_.open == it->key;
        const bool aimed = feed_.keys && feed_.cursor == it->key;
        ImGui::PushID(it->key.c_str());
        if (aimed && feed_.reveal) ImGui::SetScrollHereY(0.3f), feed_.reveal = false;
        // Contenu ajouté au-dessus de l'élément déplié (nouvelle demande) : la vue suit
        if (open && it->kind == Kind::Talk) {
            const float y = ImGui::GetCursorPosY();
            if (feed_.scrollToOpen) ImGui::SetScrollHereY(0.0f);
            else if (feed_.openY >= 0 && y != feed_.openY) ImGui::SetScrollY(ImGui::GetScrollY() + y - feed_.openY);
            feed_.openY = y;
            feed_.scrollToOpen = false;
        }
        openShown |= open;
        if (it->key == head && it->kind == Kind::Request) {  // la demande ouverte se règle dans sa carte
            const DashRequest& r = it->request;
            ws::Folder* proj = workspace_.findFolderByPath(util::pathFromUtf8(it->project));
            ImGui::BeginChild("##req", ImVec2(0, 0), ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY |
                                                          ImGuiChildFlags_NavFlattened);
            const std::string title = "Projet " + (proj ? proj->name : std::string("non classé")) + " · " + it->side;
            ImGui::TextColored(pal.warn, "%s", ui::fitText(title, ImGui::GetContentRegionAvail().x).c_str());
            if (aimed) {
                const ImVec2 a = ImGui::GetWindowPos();
                ImGui::GetWindowDrawList()->AddRect(
                    a, ImVec2(a.x + ImGui::GetWindowWidth(), a.y + ImGui::GetWindowHeight()), ui::col(pal.accent, 0.9f), 6);
            }
            if (enterRequest) ImGui::SetKeyboardFocusHere();
            const int index = r.convId.empty() ? -1 : indexOfConversation(r.convId);
            const bool inert = dashQueue_.inert(now_);
            if (inert) ui::anim::markBusy();
            ImGui::BeginDisabled(inert);
            if (r.publish) {  // la carte commune ; réglée ou fermée, la demande sort de la liste
                drawRunPublish(r.orch);
                if (const claude::Orchestrator* e = orchEngine(r.orch); !e || !publishListedFor(r.orch, *e))
                    dashQueue_.answered(r.key, now_);
            } else if (r.access) {
                drawRunAccess(r.orch, r.access);
                const claude::Orchestrator* e = orchEngine(r.orch);
                bool open = false;
                if (e)
                    for (auto& a : e->access.pending()) open |= a.id == r.access;
                if (!open) dashQueue_.answered(r.key, now_);
            } else if (r.convId.empty()) {  // question du chef de projet : son formulaire
                ImGui::PushTextWrapPos(0.0f);
                ImGui::TextUnformatted(r.who.c_str());
                ImGui::PopTextWrapPos();
                feedCard_ = true;
                drawRunQuestion(r.orch);
                feedCard_ = false;
                if (const claude::Orchestrator* e = orchEngine(r.orch);
                    !e || e->state != claude::OrchState::WaitingHuman || e->questionSeq != r.questionSeq)
                    dashQueue_.answered(r.key, now_);
            } else if (index >= 0) {
                drawDashPermission(*open_[index], r, inert);
            }
            ImGui::EndDisabled();
            if (!dashQueue_.next(r.key).empty()) {
                if (ui::chip("Passer", &pal.dim)) dashQueue_.skip(now_);
                ui::sameLineIfFits(ui::buttonWidth("Ouvrir"));
            }
            if (ui::chip("Ouvrir", &pal.link)) {
                if (detached) SDL_RaiseWindow(window_);
                if (index >= 0) focusConversation(index);
                else orchShow(r.orch, !r.publish);
            }
            ImGui::EndChild();
            ImGui::PopID();
            continue;
        }
        const float w = ImGui::GetContentRegionAvail().x;
        const bool twoLines = !open && it->kind != Kind::Older;
        const float line = ImGui::GetTextLineHeight();
        const float h = (twoLines ? line * 2 + 2 : line) + fs * 0.8f;
        const ImVec2 p = ImGui::GetCursorScreenPos();
        std::vector<RowAction> actions;
        if (it->kind == Kind::Talk) {
            const int i = indexOfConversation(it->conv);
            actions = talkActions(it->tone == 1 || it->tone == 2,
                                  i >= 0 && open_[i]->session->state == claude::SessionState::Busy, open);
        } else if (it->kind == Kind::Work) {
            const claude::Orchestrator* e = orchEngine(it->project);
            actions = workActions(it->tone == 1 || it->tone == 2, e, e && e->running(),
                                  e ? e->state : claude::OrchState::Idle);
        }
        float actionsW = 0;
        for (RowAction a : actions)
            actionsW += ui::buttonWidth(rowActionLabel(a)) + ImGui::GetStyle().ItemSpacing.x;
        ImGui::SetNextItemAllowOverlap();  // les boutons posés sur la ligne prennent leurs clics
        if (ui::cardButton("##row", ImVec2(w, h))) activate(*it);
        if (it->kind == Kind::Older) {  // après un dépliage : « Plus anciens » remonte en haut de la liste, une fois
            ImGuiStorage* st = ImGui::GetStateStorage();
            if (const int left = st->GetInt(olderScrollKey, 0); left > 0) {
                st->SetInt(olderScrollKey, left - 1);
                if (left == 1 && feed_.older) ImGui::SetScrollHereY(0.0f);
            }
        }
        // Discussion sans titre : le début du premier message en tient lieu (lu sur le disque une seule fois).
        std::string title = it->title;
        if (it->kind == Kind::Talk && (title.empty() || title == "Nouvelle conversation") && ImGui::IsItemVisible())
            title = feedTitle(it->conv);
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 q(p.x + w, p.y + h);
        const bool hovered = ImGui::IsItemHovered() || (ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(p, q));
        dl->AddRectFilled(p, q, ImGui::GetColorU32(hovered ? ImGuiCol_HeaderHovered : ImGuiCol_FrameBg), 6);
        if (open || aimed) dl->AddRect(p, q, ui::col(pal.accent, aimed ? 1.0f : 0.8f), 6, 0, aimed ? 2.0f : 1.0f);
        const float x = p.x + fs * 0.6f, tx = x + fs * 1.3f;
        float y = p.y + fs * 0.4f;
        const ImVec4 iconColor = it->tone == 2 ? pal.warn : it->tone == 4 ? pal.err : pal.dim;
        const char* icon = it->kind == Kind::Older ? (feed_.older ? "▾" : "▸") : open ? "▾" : it->icon;
        dl->AddText(ImVec2(x, y), ui::col(iconColor, 1.0f), icon);
        std::string side = !it->side.empty() || it->kind == Kind::Older ? it->side : util::humanDate(it->time);
        const float right = q.x - actionsW;  // les boutons gardent leur place, le titre se raccourcit d'abord
        side = ui::fitText(side, (right - tx) * 0.45f);
        const float sideW = ImGui::CalcTextSize(side.c_str()).x;
        dl->AddText(ImVec2(right - fs * 0.6f - sideW, y), ui::col(it->tone == 2 ? pal.warn : pal.dim, 1.0f), side.c_str());
        dl->AddText(ImVec2(tx, y), it->kind == Kind::Older ? ui::col(pal.dim, 1.0f) : ImGui::GetColorU32(ImGuiCol_Text),
                    ui::fitText(title, right - tx - sideW - fs * 1.6f).c_str());
        if (twoLines)
            dl->AddText(ImVec2(tx, y + line + 2), ui::col(pal.dim, 1.0f), ui::fitText(it->detail, right - tx - fs * 0.6f).c_str());
        if (!actions.empty()) {
            ImGui::SetCursorScreenPos(ImVec2(right, p.y + (h - ImGui::GetFrameHeight()) * 0.5f));
            drawDashActions(actions, it->conv, it->kind == Kind::Work ? it->project : std::string(), detached);
            ImGui::SetCursorScreenPos(p);  // la suite reprend sous la ligne
            ImGui::Dummy(ImVec2(w, h));
        }

        if (open && it->kind == Kind::Work) {
            ImGui::BeginChild("##open", ImVec2(0, 0), ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY |
                                                          ImGuiChildFlags_NavFlattened);
            // Dernier compte rendu reçu d'un agent, tant que le chef de projet le garde
            if (const claude::Orchestrator* e = orchEngine(it->project)) {
                const claude::OrchTask* last = nullptr;
                for (const claude::OrchTask& t : e->tasks)
                    if (!t.report.empty() && (!last || t.doneAt > last->doneAt)) last = &t;
                if (last) {
                    ImGui::PushTextWrapPos(0.0f);
                    ImGui::TextDisabled("Dernier compte rendu, %s :", last->agent.c_str());
                    ui::plainText(util::truncateUtf8(last->report, 300));
                    ImGui::PopTextWrapPos();
                    ImGui::Separator();
                }
            }
            drawDashOrchestration(it->work, detached, !actions.empty());
            ImGui::EndChild();
        } else if (open) {
            if (const int i = indexOfConversation(it->conv); i >= 0) {
                if (!detached) active_ = i;
                // Hauteur fixe : le texte qui arrive défile à l'intérieur, les lignes voisines ne bougent pas
                ImGui::BeginChild("##open", ImVec2(0, std::max(fs * 16, listH - h - fs * 1.2f)),
                                  ImGuiChildFlags_Borders | ImGuiChildFlags_NavFlattened);
                drawDashTalkInfo(*open_[i], detached, !actions.empty());
                feedEmbed_ = true;
                drawConversation(*open_[i]);
                feedEmbed_ = false;
                // Fil remonté : le bouton « ↓ » replace le curseur sans rien poser ensuite, ce qu'ImGui refuse
                // (arrêt en Debug). Un élément vide, sans agrandir la zone.
                ImGui::SetCursorPosY(ImGui::GetCursorPosY() - ImGui::GetStyle().ItemSpacing.y);
                ImGui::Dummy(ImVec2(0, 0));
                ImGui::EndChild();
            }
        }
        ImGui::PopID();
    }
    ImGui::EndChild();
    if (!openShown) feed_.open.clear();  // filtré ou disparu : le champ ne le vise plus

    if (!band.empty()) {
        ImGui::BeginChild("##feedtoasts", ImVec2(0, bandH), ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar);
        for (const Toast& t : band) drawToastText(t, 0.0f, true);
        if (ImGui::IsWindowHovered() && ImGui::IsMouseClicked(0)) toasts_.clear();
        ImGui::EndChild();
    }
    drawFeedComposer(detached);
    ImGui::EndChild();
    drawDelegateForm(detached);
}

// La demande d'autorisation ou la question d'une conversation. Question : 1 à 9 cochent, Ctrl+Entrée envoie.
void App::drawDashPermission(OpenConversation& oc, const DashRequest& r, bool inert) {
    auto& perms = oc.session->permissions;
    auto find = [&] {
        return std::find_if(perms.begin(), perms.end(),
                            [&](const claude::PermissionRequest& p) { return p.requestId == r.requestId; });
    };
    auto it = find();
    if (it == perms.end()) return;
    const claude::PermissionRequest p = *it;  // copie : répondre la retire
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

std::string App::feedTitle(const std::string& id) {
    std::string& first = feed_.titles[id];
    if (const int i = indexOfConversation(id); i >= 0) {
        for (const claude::Entry& e : open_[i]->session->entries)
            if (e.kind == claude::EntryKind::User) {
                first = util::firstLine(e.text, 60);
                break;
            }
    } else if (!feed_.titles.count(id + "\n")) {  // lu une seule fois sur le disque
        feed_.titles[id + "\n"];
        nlohmann::json j;
        if (const auto found = workspace_.findConversation(id);
            found.second && workspace_.loadConversation(*found.second, j))
            for (auto& e : j.value("entries", nlohmann::json::array()))
                if (e.value("kind", "") == "user") {
                    first = util::firstLine(e.value("text", ""), 60);
                    break;
                }
    }
    return first.empty() ? std::string("Nouvelle discussion") : first;
}

bool App::hasProject() {
    for (auto& p : workspace_.projects())
        if (p->name != "Divers") return true;
    return false;
}

void App::drawFeedComposer(bool detached) {
    const auto& pal = ui::palette();
    const float fs = ImGui::GetFontSize();
    const float y0 = ImGui::GetCursorPosY();
    ImGui::BeginChild("##composer", ImVec2(0, 0), ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY |
                                                      ImGuiChildFlags_NavFlattened);
    const int target = feed_.open.empty() || feed_.mode != 0 || dashFeed_ ? -1 : indexOfConversation(feed_.open);
    OpenConversation* oc = target >= 0 ? open_[target].get() : nullptr;

    const char* modes[] = {"Demander", "Déléguer"};
    ui::segmented("##feedmode", &feed_.mode, modes, 2);

    // Projet (ou discussion visée)
    if (oc) {
        const std::string title = oc->meta.title.empty() ? std::string("cette discussion") : "« " + oc->meta.title + " »";
        const std::string label = ui::fitText("Suite de " + title, fs * 14) + "  ×###feedtarget";
        ui::sameLineIfFits(ui::buttonWidth(label.c_str()));
        if (ui::chip(label.c_str())) feed_.open.clear();
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s\nClic : écrire plutôt une nouvelle demande", title.c_str());
    } else if (feed_.mode == 0 || hasProject()) {  // « Déléguer » sans projet : la phrase sous le champ le dit
        ws::Folder* f = feedProject();
        const std::string label = "Projet : " + ui::fitText(f ? f->name : std::string("aucun"), fs * 10) + "  ▾###feedtarget";
        ui::sameLineIfFits(ui::buttonWidth(label.c_str()));
        if (ui::chip(label.c_str())) ImGui::OpenPopup("##feedtargetpop");
        if (ImGui::BeginPopup("##feedtargetpop")) {
            for (auto& p : workspace_.projects()) {
                const std::string path = util::pathToUtf8(p->path);
                if (ImGui::Selectable((p->name + "##" + path).c_str(), p.get() == f)) feed_.project = path;
            }
            ImGui::EndPopup();
        }
    }

    if (feed_.mode == 0) drawSettingsChip(oc, &feed_.next, true);  // de la discussion visée, sinon de la prochaine

    // Le champ et son unique bouton principal (« Déléguer » : le bouton est sous le budget)
    const bool talk = feed_.mode == 0;
    const float bw = talk ? ui::buttonWidth("Envoyer") : 0;
    // La discussion visée travaille : l'arrêt reste à portée, où que l'on soit dans le fil
    const bool busy = talk && oc && oc->session->state == claude::SessionState::Busy;
    const float sw = busy ? ImGui::GetTextLineHeight() * 2 : 0;
    if (feed_.focus) ImGui::SetKeyboardFocusHere(), feed_.focus = false;
    const ImVec2 box(ImGui::GetContentRegionAvail().x - (talk ? bw + ImGui::GetStyle().ItemSpacing.x : 0) -
                         (busy ? sw + ImGui::GetStyle().ItemSpacing.x : 0),
                     ImGui::GetTextLineHeight() * 2 + ImGui::GetStyle().FramePadding.y * 2);
    const std::string before = feed_.draft;
    // Demander : Entrée envoie. Déléguer : Entrée passe à la ligne, Ctrl+Entrée démarre (un travail coûte).
    bool active = false, left = false;
    bool submit = ui::withMic("##feeddraft", box.x, [&](float w) {
        const bool enter = ImGui::InputTextMultiline("##feeddraft", &feed_.draft, ImVec2(w, box.y),
                                                     ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_WordWrap |
                                                         (talk ? ImGuiInputTextFlags_CtrlEnterForNewLine : 0));
        active = ImGui::IsItemActive(), left = ImGui::IsItemDeactivated();
        const ImVec2 p = ImGui::GetItemRectMin(), pad = ImGui::GetStyle().FramePadding;
        if (feed_.draft.empty())  // indication, même quand le champ a le curseur
            ImGui::GetWindowDrawList()->AddText(
                ImVec2(p.x + pad.x + 3, p.y + pad.y), ui::col(pal.dim, 1.0f),
                ui::fitText(!talk ? "Que faut-il obtenir ?"
                            : oc && oc->session->state == claude::SessionState::Busy
                                ? "Ajouter une consigne (mise en file)…"
                                : "Que voulez-vous faire ?",
                            w - pad.x * 2)
                    .c_str());
        return enter;
    });
    if (left && ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {  // Échap quitte le champ sans effacer la saisie
        feed_.draft = before;
        if (!feed_.open.empty()) feed_.open.clear();
    }
    if (active && feed_.draft.empty() && ImGui::IsKeyPressed(ImGuiKey_UpArrow, false) && !feed_.order.empty()) {
        ImGui::ClearActiveID();
        feed_.keys = feed_.reveal = true;
        feed_.cursor = feed_.order.back();
    }
    if (talk) {
        if (busy) {
            ImGui::SameLine();
            const ImVec2 p = ImGui::GetCursorScreenPos();
            if (ImGui::Button("##stop", ImVec2(sw, box.y))) oc->session->interrupt();
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Interrompre le tour en cours");
            const float is = sw * 0.46f;
            ui::drawIcon(ImGui::GetWindowDrawList(), ui::Icon::Stop,
                         ImVec2(p.x + (sw - is) * 0.5f, p.y + (box.y - is) * 0.5f), is,
                         ui::col(ImGui::GetStyleColorVec4(ImGuiCol_Text)));
        }
        ImGui::SameLine();
        // Un seul bouton plein à la fois : tant qu'une demande attend, « Envoyer » ne l'est qu'avec une saisie.
        const bool primary = dashQueue_.keys().empty() || !feed_.draft.empty();
        if (primary) ui::pushAccentButton();
        submit |= ImGui::Button("Envoyer", ImVec2(bw, box.y));
        if (primary) ui::popAccentButton();
        if (submit) feedSend(oc);
    } else {
        drawFeedDelegate(detached);
        if (submit && !delegate_.open) feedSend(nullptr);
    }
    ImGui::EndChild();
    feed_.composerH = ImGui::GetCursorPosY() - y0;
}

ws::Folder* App::feedProject() {
    if (ws::Folder* f = workspace_.findFolderByPath(util::pathFromUtf8(feed_.project))) return f;
    if (feed_.mode == 0) return defaultFolder();
    // Un travail va à un projet libre qui a une équipe : celui déjà affiché d'abord
    auto isFree = [&](const std::string& path) {
        const claude::Orchestrator* e = orchEngine(path);
        return !e || e->state == claude::OrchState::Idle || e->state == claude::OrchState::Finished;
    };
    std::vector<std::string> projects, wanted;
    if (isFree(orchProject_)) wanted.push_back(orchProject_);
    for (auto& p : workspace_.projects())
        if (p->name != "Divers") {
            projects.push_back(util::pathToUtf8(p->path));
            if (!p->agents().empty() && isFree(projects.back())) wanted.push_back(projects.back());
        }
    ws::Folder* f = workspace_.findFolderByPath(util::pathFromUtf8(delegateDefault(wanted, projects)));
    return f ? f : defaultFolder();
}

// Sous le champ en mode « Déléguer » : le brouillon, les contrôles et le départ sont ceux du formulaire « Déléguer »,
// donc ceux de la page Orchestrateur.
void App::drawFeedDelegate(bool detached) {
    const auto& pal = ui::palette();
    if (delegate_.open) return;  // le formulaire complet est ouvert : le brouillon est à lui
    if (!hasProject()) {
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextDisabled("Aucun projet : le Designer prépare d'abord le travail.");
        ImGui::PopTextWrapPos();
        ImGui::BeginDisabled(util::trim(feed_.draft).empty());
        ui::pushAccentButton();  // la seule action de l'écran
        const bool prepare = ImGui::Button("Préparer");
        ui::popAccentButton();
        if (prepare) {
            delegate_.project.clear();
            delegate_.detached = detached;
            delegate_.drafts[""].objective = feed_.draft;
            delegatePrepare();
            feed_.draft.clear();
        }
        ImGui::EndDisabled();
        return;
    }
    ws::Folder* f = feedProject();
    if (!f) return;
    const std::string path = util::pathToUtf8(f->path);
    DelegateDraft& draft = delegate_.drafts[path];
    if (!feed_.draft.empty()) draft.objective = feed_.draft, draft.typed = true, draft.suggest = false;
    const std::string seen = path + "\n" + feed_.draft;
    if (delegate_.project != path || feed_.seen != seen || now_ - delegate_.readAt > 1.0) {
        if (delegate_.project != path) delegate_.error.clear();
        delegate_.project = path;
        feed_.seen = seen;
        delegateRefresh();
    }
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("Budget");
    ImGui::SameLine();
    ImGui::PushItemWidth(-FLT_MIN);
    drawDelegateBudget();
    ImGui::PopItemWidth();

    const bool blocked = !delegate_.block.empty();
    ImGui::BeginDisabled(blocked || util::trim(feed_.draft).empty());
    ui::pushAccentButton();
    const bool go = ImGui::Button("Démarrer");
    ui::popAccentButton();
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", util::shortcutText("Ctrl+Entrée").c_str());
    const std::string& why = blocked ? delegate_.block : delegate_.error;
    if (!why.empty()) {
        ui::sameLineIfFits(ImGui::CalcTextSize(why.c_str()).x);
        ImGui::PushTextWrapPos(0.0f);
        ui::plainText(why, pal.warn);
        ImGui::PopTextWrapPos();
        ui::sameLineIfFits(ui::buttonWidth("Ouvrir la page"));
        if (ui::chip("Ouvrir la page", &pal.link)) openProjectOrchestrator(f);
    }
    drawFeedTeam(f, detached);
    if (go) feedSend(nullptr);
}

// Sous le budget : équipe et modèles du projet en une ligne, puis le formulaire complet.
void App::drawFeedTeam(ws::Folder* f, bool detached) {
    const auto& pal = ui::palette();
    const claude::OrchestratorSettings& s = delegate_.preview.settings;
    const size_t team = f->agents().size();
    auto name = [](const std::string& m) { return m.empty() ? std::string("par défaut") : claude::modelDisplayName(m); };
    const std::string summary = std::to_string(team) + (team > 1 ? " agents" : " agent") + " · orchestrateur " +
                                name(s.brainModel) + " · agents " + name(s.defaultWorkerModel);
    const float links = ui::buttonWidth("Modifier") + ui::buttonWidth("Plus de réglages…") +
                        ImGui::GetStyle().ItemSpacing.x * 2;
    ImGui::AlignTextToFramePadding();
    const float room = ImGui::GetContentRegionAvail().x;
    const float textRoom = room - links > ImGui::GetFontSize() * 12 ? room - links : room - ui::buttonWidth("Modifier") * 1.3f;
    const std::string shown = ui::fitText(summary, textRoom);
    ImGui::TextDisabled("%s", shown.c_str());
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", summary.c_str());
    ui::sameLineIfFits(ui::buttonWidth("Modifier"));
    if (ui::chip("Modifier", &pal.link) && orchLoad(delegate_.project)) {
        orchSettingsTab_ = 2;
        openOrchestratorPage(false);
        if (detached) SDL_RaiseWindow(window_);
    }
    ui::sameLineIfFits(ui::buttonWidth("Plus de réglages…"));
    if (ui::chip("Plus de réglages…")) {
        const std::string path = delegate_.project;
        openDelegateForm(detached, {});
        delegate_.project = path;
        delegate_.fromField = true;
        handToForm(delegate_.drafts[path], feed_.draft);
        feed_.draft.clear();
        delegateRefresh();
    }
}


void App::feedSend(OpenConversation* oc) {
    ws::Folder* folder = feedProject();
    if (util::trim(feed_.draft).empty()) return;
    if (feed_.mode == 1) {
        if (!folder || delegate_.project != util::pathToUtf8(folder->path)) return;
        const std::string path = delegate_.project;
        delegate_.drafts[path].objective = feed_.draft;
        delegateStart();  // refusé : la raison reste sous le budget, la saisie aussi
        if (delegate_.drafts.count(path)) return;
        feed_.draft.clear();
        feed_.mode = feed_.filter = 0;
        feed_.open = "orch:" + path;
        feed_.focus = true;
        return;
    }
    if (!oc) {
        const int page = page_;
        oc = newConversation(folder ? folder : defaultFolder());
        page_ = page;
        if (!oc) return;
        feed_.next.applyTo(oc->session->config);
    }
    if (!sendText(*oc, feed_.draft, {}, true)) return;
    feed_.draft.clear();
    feed_.filter = 0;
    feed_.open = oc->session->localId;
    feed_.openY = -1;
    feed_.scrollToOpen = true;
    feed_.focus = true;
}

}  // namespace app
