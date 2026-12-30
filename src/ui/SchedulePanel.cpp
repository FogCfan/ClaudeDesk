// Fenêtre « Tâches planifiées » et lancement des échéances. Modèle et calcul des dates : app/Schedule (testé).
#include <algorithm>

#include <imgui.h>
#include <imgui_stdlib.h>

#include "app/App.h"
#include "ui/Dictation.h"
#include "ui/NarrowFit.h"
#include "ui/Theme.h"
#include "util/Paths.h"
#include "util/Strings.h"

namespace app {

namespace {
std::string folderLabel(ws::Folder* f) { return f ? f->displayPath() : std::string("Dossier par défaut"); }
}  // namespace

void App::initSchedule() {
    schedulePath_ = util::pathToUtf8(util::pathFromUtf8(dataDir_) / "taches-planifiees.json");
    schedule_.load(schedulePath_);
}

// Vide : la tâche peut partir. Sinon ce qui la retient ; elle partira dès que c'est réglé.
std::string App::scheduleBlocked(const ScheduledTask& t) {
    if (claudeExe_.empty()) return "Claude Code introuvable";
    if (authProblem_) return "attend votre connexion à Claude";
    const int64_t now = util::nowUnix();
    if (apiBilling()) {
        if (settings_.apiLimits.block && !apiOverrideActive() && apiLimitState().level == claude::ApiLimitLevel::Reached)
            return "attend : limite de dépenses API atteinte";
    } else {
        for (const char* name : {"five_hour", "seven_day"})
            if (const claude::RateWindow* w = usage_.find(name); w && w->resetsAt > now && (w->utilization >= 0.995 || w->status == "rejected"))
                return "attend la remise à zéro de l'usage, " + util::humanWhen(w->resetsAt);
    }
    if (const int at = indexOfConversation(t.lastConv); at >= 0 && !t.lastConv.empty())
        if (const auto st = open_[at]->session->state; st == claude::SessionState::Busy || st == claude::SessionState::Starting)
            return "attend la fin de l'exécution précédente";
    return {};
}

bool App::runScheduled(const std::string& id) {
    const ScheduledTask* found = schedule_.find(id);
    if (!found) return false;
    const ScheduledTask t = *found;
    ws::Folder* folder = t.folder.empty() ? nullptr : workspace_.findFolderByPath(util::pathFromUtf8(t.folder));
    if (!folder) folder = defaultFolder();
    OpenConversation* oc = newConversation(folder, {}, false);
    auto& s = *oc->session;
    const int64_t now = util::nowUnix();
    s.title = t.title + " · " + util::humanDate(now);
    if (!t.model.empty() && modelUsable(t.model)) s.config.model = t.model;
    if (!t.permissionMode.empty()) s.config.permissionMode = t.permissionMode;
    const std::string conv = s.localId;
    schedule_.ran(id, conv, now);
    if (!sendText(*oc, t.prompt, {}, false)) {
        schedule_.hold(id, "le message n'est pas parti");
        return false;
    }
    toast("Tâche planifiée lancée : " + t.title);
    return true;
}

void App::tickSchedule() {
    if (now_ - scheduleAt_ < 1.0 || now_ < 4.0 || !optScreenshot_.empty()) return;
    scheduleAt_ = now_;
    for (const std::string& id : schedule_.due(util::nowUnix())) {
        const std::string why = scheduleBlocked(*schedule_.find(id));
        if (why.empty()) runScheduled(id);
        else schedule_.hold(id, why);
    }
    if (std::exchange(schedule_.dirty, false)) schedule_.save(schedulePath_);
}

void App::drawSchedule() {
    if (!showSchedule_) return;
    const auto& pal = ui::palette();
    const float em = ImGui::GetFontSize();
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowSize(ImVec2(std::min(vp->WorkSize.x - 32, em * 40), std::min(vp->WorkSize.y - 32, em * 34)),
                             ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowPos(vp->GetWorkCenter(), ImGuiCond_FirstUseEver, ImVec2(0.5f, 0.5f));
    if (!ImGui::Begin("Tâches planifiées###planifiees", &showSchedule_, ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoCollapse)) {
        ImGui::End();
        return;
    }
    if (scheduleEditing_) drawScheduleForm();
    else {
        ImGui::PushTextWrapPos(0);
        ImGui::TextColored(pal.dim, settings_.closeToTray ? "Elles partent tant que ClaudeDesk tourne, fenêtre fermée comprise."
                                                          : "Elles partent tant que ClaudeDesk est ouvert.");
        ImGui::PopTextWrapPos();
        if (!settings_.closeToTray) {
            ui::checkboxWrapped("Fermer la fenêtre garde ClaudeDesk actif", &settings_.closeToTray,
                                "ClaudeDesk continue alors dans la zone de notification.");
        }
        ImGui::Spacing();
        if (ui::fitButton("Nouvelle tâche…")) {
            scheduleDraft_ = {};
            scheduleDraft_.folder = selectedFolder_;
            scheduleClock_ = clockText(scheduleDraft_.minute);
            scheduleEditing_ = true;
        }
        ImGui::Separator();
        std::string removeId, runId;
        for (ScheduledTask& t : schedule_.tasks) {
            ImGui::PushID(t.id.c_str());
            bool on = t.enabled;
            if (ImGui::Checkbox("##on", &on)) {
                ScheduledTask changed = t;
                changed.enabled = on;
                schedule_.put(std::move(changed), util::nowUnix());
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip(on ? "Active" : "En pause");
            ImGui::SameLine();
            ImGui::BeginGroup();
            ImGui::PushFont(fontBold, 0.0f);
            ImGui::TextUnformatted(ui::fitText(t.title, ImGui::GetContentRegionAvail().x).c_str());
            ImGui::PopFont();
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", util::truncateUtf8(t.prompt, 600).c_str());
            std::string when = repeatText(t);
            if (t.enabled && t.next > 0) when += " · prochaine " + util::humanWhen(t.next);
            ImGui::PushTextWrapPos(0);
            ImGui::TextColored(pal.dim, "%s", when.c_str());
            if (!t.note.empty()) ImGui::TextColored(pal.warn, "%s", t.note.c_str());
            ImGui::PopTextWrapPos();
            if (ui::fitChip("Lancer maintenant")) runId = t.id;
            if (t.lastRun > 0 && !t.lastConv.empty()) {
                ui::sameLineIfFits(ui::buttonWidth("Dernière exécution"));
                if (ui::fitChip("Dernière exécution")) {
                    if (openConversation(t.lastConv)) page_ = 0;
                    else toast("Cette conversation n'existe plus.", true);
                }
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", util::humanWhen(t.lastRun).c_str());
            }
            ui::sameLineIfFits(ui::buttonWidth("Modifier"));
            if (ui::fitChip("Modifier")) {
                scheduleDraft_ = t;
                scheduleClock_ = clockText(t.minute);
                scheduleEditing_ = true;
            }
            ui::sameLineIfFits(ui::buttonWidth("Supprimer"));
            if (ui::fitChip("Supprimer")) ImGui::OpenPopup("##supprimer");
            if (ImGui::BeginPopup("##supprimer")) {
                if (ImGui::MenuItem("Supprimer cette tâche")) removeId = t.id;
                ImGui::EndPopup();
            }
            ImGui::EndGroup();
            ImGui::Separator();
            ImGui::PopID();
        }
        if (!removeId.empty()) schedule_.remove(removeId);
        if (!runId.empty()) {
            const std::string why = scheduleBlocked(*schedule_.find(runId));
            if (why.empty()) runScheduled(runId);
            else toast("Pas lancée : " + why + ".", true);
        }
    }
    ImGui::End();
}

void App::drawScheduleForm() {
    const auto& pal = ui::palette();
    const float em = ImGui::GetFontSize();
    ScheduledTask& t = scheduleDraft_;
    if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::InputTextWithHint("##titre", "Nom, par exemple « Revue du matin »", &t.title);
    ImGui::TextUnformatted("Message envoyé à Claude");
    ui::withMic("##message", 0, [&](float w) { return ImGui::InputTextMultiline("##message", &t.prompt, ImVec2(w, em * 7)); });

    static const char* repeats[] = {"Une fois", "Chaque jour", "En semaine", "Chaque semaine"};
    int repeat = (int)t.repeat;
    if (ui::segmented("##repetition", &repeat, repeats, 4)) t.repeat = (Repeat)repeat;
    if (t.repeat == Repeat::Weekly) {
        static const char* days[] = {"dimanche", "lundi", "mardi", "mercredi", "jeudi", "vendredi", "samedi"};
        ImGui::SetNextItemWidth(ui::fitItemWidth(em * 8, "Jour"));
        if (ImGui::BeginCombo("Jour", days[t.weekday])) {
            for (int d : {1, 2, 3, 4, 5, 6, 0})
                if (ImGui::Selectable(days[d], d == t.weekday)) t.weekday = d;
            ImGui::EndCombo();
        }
    }
    ImGui::SetNextItemWidth(ui::fitItemWidth(em * 5, "Heure"));
    ImGui::InputText("Heure", &scheduleClock_);
    const bool clockOk = parseClock(scheduleClock_, &t.minute);
    if (clockOk) ui::sideNote(("prochaine : " + util::humanWhen(nextOccurrence(t, util::nowUnix()))).c_str());
    else ImGui::TextColored(pal.err, "Heure attendue sous la forme 09:00.");

    ws::Folder* current = t.folder.empty() ? nullptr : workspace_.findFolderByPath(util::pathFromUtf8(t.folder));
    ImGui::SetNextItemWidth(ui::fitItemWidth(em * 20, "Projet"));
    if (ImGui::BeginCombo("Projet", folderLabel(current).c_str())) {
        if (ImGui::Selectable("Dossier par défaut", !current)) t.folder.clear();
        std::function<void(ws::Folder*)> list = [&](ws::Folder* f) {
            if (f->archive) return;
            const std::string path = util::pathToUtf8(f->path);
            if (ImGui::Selectable((f->displayPath() + "##" + path).c_str(), f == current)) t.folder = path;
            for (auto& c : f->children) list(c.get());
        };
        for (auto& p : workspace_.projects()) list(p.get());
        ImGui::EndCombo();
    }
    const claude::ModelFamily* family = claude::findModelFamily(t.model);
    ImGui::SetNextItemWidth(ui::fitItemWidth(em * 14, "Modèle"));
    if (ImGui::BeginCombo("Modèle", family ? claude::familyLabel(*family).c_str() : "Par défaut")) {
        if (ImGui::Selectable("Par défaut", t.model.empty())) t.model.clear();
        for (const auto& f : claude::modelFamilies())
            if (modelUsable(f.alias) && ImGui::Selectable(claude::familyLabel(f).c_str(), t.model == f.alias)) t.model = f.alias;
        ImGui::EndCombo();
    }
    // « Tout autoriser » n'est pas proposé : personne n'est devant l'écran. Le réglage par défaut peut l'être.
    std::string mode = "Par défaut";
    for (auto& c : claude::permissionModeChoices())
        if (t.permissionMode == c.value) mode = c.label;
    ImGui::SetNextItemWidth(ui::fitItemWidth(em * 14, "Autorisations"));
    if (ImGui::BeginCombo("Autorisations", mode.c_str())) {
        if (ImGui::Selectable("Par défaut", t.permissionMode.empty())) t.permissionMode.clear();
        for (auto& c : claude::permissionModeChoices()) {
            if (std::string(c.value) == "bypassPermissions") continue;
            if (ImGui::Selectable(c.label, t.permissionMode == c.value)) t.permissionMode = c.value;
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", c.help);
        }
        ImGui::EndCombo();
    }
    ui::checkboxWrapped("Rattraper si ClaudeDesk était fermé", &t.catchUp,
                        "La tâche part à l'ouverture, une seule fois, même si plusieurs échéances sont passées.");
    ImGui::Spacing();
    const bool ok = clockOk && !util::trim(t.prompt).empty();
    ImGui::BeginDisabled(!ok);
    ui::pushAccentButton();
    if (ImGui::Button("Enregistrer")) {
        if (util::trim(t.title).empty()) t.title = util::firstLine(t.prompt, 50);
        t.enabled = true;
        schedule_.put(t, util::nowUnix());
        scheduleEditing_ = false;
    }
    ui::popAccentButton();
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("Annuler")) scheduleEditing_ = false;
}

}  // namespace app
