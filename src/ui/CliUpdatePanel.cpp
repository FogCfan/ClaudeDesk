// Mises à jour de Claude Code : suivi (tickCliUpdate), carte de notification et réglage de Configuration › Général.
// Moteur : claude/CliUpdate.h ; spec : docs/etudes-features/mise-a-jour-claude-code.md.
#include <algorithm>

#include <SDL3/SDL.h>

#include "app/App.h"
#include "ui/Anim.h"
#include "ui/NarrowFit.h"
#include "ui/Theme.h"
#include "util/Strings.h"

namespace app {

namespace {
constexpr int64_t kCheckEveryS = 24 * 3600;
constexpr int64_t kWaitingEveryS = 3 * 3600;  // version publiée mais pas encore proposée par WinGet
constexpr double kIdleBeforeAutoS = 60;       // calme demandé avant une installation automatique
}  // namespace

// "auto", "notify" ou "off", après les réglages de Claude Code lui-même (DISABLE_UPDATES, DISABLE_AUTOUPDATER).
std::string App::cliUpdatePolicy() const {
    if (cliUpdater_.rules().noUpdates) return "off";
    if (settings_.cliUpdates == "auto" && cliUpdater_.rules().noAuto) return "notify";
    return settings_.cliUpdates;
}

// Rien ne travaille : ni conversation, ni orchestrateur, ni récap (Windows verrouille claude.exe quand il tourne).
bool App::nothingRunning() const {
    const std::vector<claude::OrchRun*> runs = orchRuns_.all();
    if (!jobs_.empty() || (localRt_ && !localRt_->idle()) ||
        std::any_of(runs.begin(), runs.end(), [](const claude::OrchRun* r) { return r->engine.running() || r->engine.draining(); }))
        return false;
    for (auto& oc : open_)
        if (oc->session->state == claude::SessionState::Busy || oc->session->state == claude::SessionState::Starting)
            return false;
    return true;
}

void App::checkCliUpdate(bool manual) {
    if (!cliUpdater_.check(claudeExe_, manual || cliUpdatePolicy() != "off")) {
        if (manual && !cliUpdater_.error().empty()) toast("Vérification impossible : " + cliUpdater_.error(), true);
        return;
    }
    cliCheckManual_ = manual;
    cliCheckedAt_ = util::nowUnix();
}

void App::requestCliUpdate() {
    cliUpdateWanted_ = true;
    cliUpdateFailed_ = false;
}

void App::tickCliUpdate() {
    using Event = claude::CliUpdater::Event;
    if (claudeExe_.empty() || (!optScreenshot_.empty() && optPanel_ != "maj:reel")) return;
    const int64_t now = util::nowUnix();

    Event ev = cliUpdater_.update();
    if (cliUpdater_.catalogChanged) {
        cliUpdater_.catalogChanged = false;
        settings_.cliCatalog = claude::cliCatalog();
    }
    const claude::CliVersions& v = cliUpdater_.versions();
    if (ev == Event::Checked && cliCheckManual_) {
        cliCheckManual_ = false;
        if (!cliUpdater_.error().empty()) toast(cliUpdater_.error(), true);
        else if (!v.updateAvailable() && !v.waiting()) toast("Claude Code est à jour (" + v.installed + ").");
        cliUpdateDismissed_.clear();
    } else if (ev == Event::Updated) {
        std::string models;
        for (auto& f : claude::modelFamilies()) models += (models.empty() ? "" : ", ") + claude::familyLabel(f);
        toast("Claude Code mis à jour : " + cliUpdater_.previous() + " → " + v.installed + ". Modèles : " + models + ".");
        settings_.cliUpdateFailed.clear();
        if (!windowFocused_ && settings_.notifyOnFinish) SDL_FlashWindow(window_, SDL_FLASH_UNTIL_FOCUSED);
    } else if (ev == Event::UpdateFailed) {
        cliUpdateFailed_ = true;
        cliUpdateDismissed_.clear();
        settings_.cliUpdateFailed = v.offered;  // plus d'essai automatique pour cette version : bouton seulement
    }
    if (cliUpdater_.step() != claude::CliUpdater::Step::Idle) return;

    if (cliCheckedAt_ == 0 || now - cliCheckedAt_ > (v.waiting() ? kWaitingEveryS : kCheckEveryS)) {
        checkCliUpdate(false);  // au lancement, puis une fois par jour
        return;
    }
    if (!nothingRunning()) cliBusyAt_ = now_;
    if (!v.updateAvailable()) {
        cliUpdateWanted_ = false;
        return;
    }
    bool automatic = cliUpdatePolicy() == "auto" && settings_.cliUpdateFailed != v.offered &&
                     now_ - cliBusyAt_ > kIdleBeforeAutoS;
    if (!cliUpdateWanted_ && !automatic) return;
    if (!nothingRunning()) return;  // demandée : partira dès que tout le monde aura fini
    // Les sessions au repos tiennent encore claude.exe ouvert : elles reprendront (--resume) au prochain message.
    restartIdleSessions(open_);
    claude::ClaudeSession::joinBackgroundStops();
    cliUpdateWanted_ = false;
    if (!cliUpdater_.install(claudeExe_)) {
        cliUpdateFailed_ = true;
        settings_.cliUpdateFailed = v.offered;
    }
}

// Carte en haut à droite : reste affichée jusqu'à une décision (un toast de 4 s passerait inaperçu).
void App::drawCliUpdateCard() {
    const claude::CliVersions& v = cliUpdater_.versions();
    const bool updating = cliUpdater_.step() == claude::CliUpdater::Step::Updating;
    if (!updating) {
        if (!v.updateAvailable() || cliUpdateDismissed_ == v.offered) return;
        // Automatique : rien à demander tant que l'installation n'a pas échoué.
        const std::string policy = cliUpdatePolicy();
        bool ask = policy == "notify" || (policy == "auto" && settings_.cliUpdateFailed == v.offered);
        if (!cliUpdateFailed_ && !cliUpdateWanted_ && !ask) return;
    }
    const auto& pal = ui::palette();
    const float fs = ImGui::GetFontSize();
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x - 16, vp->WorkPos.y + 16), ImGuiCond_Always, ImVec2(1, 0));
    ImGui::SetNextWindowSize(ImVec2(std::min(fs * 24, vp->WorkSize.x - 32), 0));
    ImGui::Begin("##majclaude", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoDocking);
    auto dim = [&](const std::string& t) {
        ImGui::PushStyleColor(ImGuiCol_Text, pal.dim);
        ImGui::TextWrapped("%s", t.c_str());
        ImGui::PopStyleColor();
    };
    if (updating) {
        ui::spinner((float)now_, pal.accent);
        ui::anim::markBusy();
        ImGui::SameLine();
        ImGui::TextWrapped("Mise à jour de Claude Code…");
        dim("Quelques minutes au plus. Attendez la fin pour envoyer un message.");
        ImGui::End();
        return;
    }
    ImGui::PushFont(fontBold, 0.0f);
    ImGui::TextWrapped("%s", cliUpdateFailed_ ? "Mise à jour de Claude Code non aboutie" : "Mise à jour de Claude Code disponible");
    ImGui::PopFont();
    dim(v.installed + " → " + v.offered);
    if (cliUpdateFailed_) {
        ImGui::TextWrapped("%s", util::truncateUtf8(cliUpdater_.error(), 240).c_str());
        dim("Claude Code est peut-être ouvert ailleurs (terminal, éditeur). Fermez-le puis réessayez, ou lancez : " +
            cliUpdater_.command().display);
    } else if (cliUpdateWanted_) {
        dim("Elle démarrera dès que les réponses en cours seront finies.");
    }
    ImGui::Spacing();
    if (!cliUpdateWanted_) {
        ImGui::PushStyleColor(ImGuiCol_Button, pal.accent);
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, 1, 1, 1));
        if (ImGui::Button(cliUpdateFailed_ ? "Réessayer" : "Mettre à jour")) requestCliUpdate();
        ImGui::PopStyleColor(2);
        ImGui::SameLine();
        if (cliUpdateFailed_) {
            if (ui::chip("Copier la commande")) ImGui::SetClipboardText(cliUpdater_.command().display.c_str());
            ImGui::SameLine();
        }
    }
    if (ui::chip(cliUpdateWanted_ ? "Annuler" : "Plus tard")) {
        cliUpdateWanted_ = cliUpdateFailed_ = false;
        cliUpdateDismissed_ = v.offered;
    }
    ImGui::End();
}

// Configuration › Général, section « Claude Code ».
void App::drawCliUpdateSettings() {
    const auto& pal = ui::palette();
    const claude::CliVersions& v = cliUpdater_.versions();
    const auto step = cliUpdater_.step();
    if (!v.installed.empty()) {
        ImGui::Text("Version %s", v.installed.c_str());
        std::string status = cliInstallName(cliUpdater_.installKind());
        ImVec4 color = ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled);
        if (step == claude::CliUpdater::Step::Updating) status = "mise à jour en cours…";
        else if (v.updateAvailable()) status = v.offered + " disponible", color = pal.warn;
        else if (v.waiting()) status = v.latest + " publiée", color = pal.warn;
        else if (!v.latest.empty()) status = "à jour", color = pal.ok;
        ui::sameLineIfFits(ImGui::CalcTextSize(status.c_str()).x);
        ImGui::TextColored(color, "%s", status.c_str());
        if (v.waiting()) {
            ImGui::PushStyleColor(ImGuiCol_Text, pal.dim);
            ImGui::TextWrapped("%s ne la propose pas encore. ClaudeDesk revérifie toutes les 3 heures.",
                               cliInstallName(cliUpdater_.installKind()));
            ImGui::PopStyleColor();
        }
    }
    ImGui::TextUnformatted("Mises à jour");
    static const char* const ids[] = {"auto", "notify", "off"};
    static const char* const labels[] = {"Automatiques", "Me prévenir", "Jamais"};
    int cur = settings_.cliUpdates == "notify" ? 1 : settings_.cliUpdates == "off" ? 2 : 0;
    if (ui::segmented("##majcli", &cur, labels, 3)) settings_.cliUpdates = ids[cur];
    ui::helpMarker("Automatiques : installées quand aucune conversation ni aucun agent ne travaille.\n"
                   "Les nouveaux modèles de Claude arrivent avec les mises à jour de Claude Code.");
    if (cliUpdater_.rules().noUpdates || (cur == 0 && cliUpdater_.rules().noAuto)) {
        ImGui::PushStyleColor(ImGuiCol_Text, pal.dim);
        ImGui::TextWrapped("%s", cliUpdater_.rules().noUpdates
                                     ? "Les mises à jour sont interdites par un réglage de Claude Code (DISABLE_UPDATES)."
                                     : "Un réglage de Claude Code (DISABLE_AUTOUPDATER) coupe l'automatique : ClaudeDesk vous prévient.");
        ImGui::PopStyleColor();
    }
    ImGui::BeginDisabled(step != claude::CliUpdater::Step::Idle || claudeExe_.empty());
    if (v.updateAvailable() && !cliUpdater_.rules().noUpdates) {
        if (ui::fitSmallButton("Mettre à jour maintenant")) cliUpdateDismissed_.clear(), requestCliUpdate();
        ui::sameLineIfFits(ui::buttonWidth("Vérifier maintenant"));
    }
    if (ui::fitSmallButton(step == claude::CliUpdater::Step::Checking ? "Vérification…" : "Vérifier maintenant"))
        checkCliUpdate(true);
    ImGui::EndDisabled();
}

// Captures : --panel maj | maj:echec | maj:cours | maj:attente ; maj:reel = vraie vérification (rien d'installé).
void App::setupCliUpdateTest() {
    if (optPanel_.rfind("maj", 0) != 0) return;
    settings_.cliUpdates = "notify";
    showConfig_ = true, configTab_ = 5;
    if (optPanel_ == "maj:reel") return;
    claude::CliVersions& v = cliUpdater_.testVersions();
    v = {"2.1.351", "2.1.354", optPanel_ == "maj:attente" ? "2.1.351" : "2.1.354"};
    if (optPanel_ == "maj:cours") cliUpdateWanted_ = true;
    if (optPanel_ == "maj:echec") {
        cliUpdateFailed_ = true;
        cliUpdater_.testError("Le fichier claude.exe est utilisé par un autre programme.");
    }
}

}  // namespace app
