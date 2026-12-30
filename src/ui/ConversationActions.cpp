// Dupliquer une conversation, et revenir avant un de ses messages.
//
// Copie : le fichier de session de Claude Code est dupliqué aussitôt (claude::duplicateSession). `--fork-session` ne
// copierait qu'au premier message, avec ce que l'originale aurait reçu ou perdu entre-temps.
// Retour : ClaudeSession::previewRewind demande à Claude Code ce qui changerait, l'utilisateur choisit, applyRewind agit.
#include <algorithm>

#include <imgui.h>

#include "app/App.h"
#include "claude/History.h"
#include "ui/NarrowFit.h"
#include "ui/Theme.h"
#include "util/Strings.h"

namespace app {

using claude::EntryKind;
using claude::SessionState;

std::string App::conversationActionBlocked(const OpenConversation& oc) const {
    const auto& s = *oc.session;
    if (orchManages(s.localId) || isOrchConversation(s.localId)) return "Cette conversation est conduite par l'orchestrateur.";
    if (s.state == SessionState::Busy || s.state == SessionState::Starting) return "Disponible à la fin de la réponse.";
    if (s.rewind().working()) return "Retour en arrière en cours.";
    return {};
}

OpenConversation* App::duplicateConversation(const std::string& id) {
    int at = indexOfConversation(id);
    if (at < 0) return nullptr;
    if (std::string why = conversationActionBlocked(*open_[at]); !why.empty()) {
        toast(why, true);
        return nullptr;
    }
    ws::Folder* folder = folderOf(*open_[at]);
    const std::string cwd = open_[at]->session->cwd;
    OpenConversation* copy = newConversation(folder, cwd);
    const OpenConversation& from = *open_[at];  // newConversation ajoute à la fin : le rang reste valable
    const auto& src = *from.session;
    auto& s = *copy->session;
    s.title = util::truncateUtf8(src.title, 80) + " (copie)";
    s.config = src.config;
    s.entries = src.entries;
    // Session introuvable : la copie n'en a pas, et Claude reçoit le fil au premier message (contextFor).
    s.claudeSessionId = claude::duplicateSession(src.claudeSessionId);
    if (s.claudeSessionId.empty())
        for (auto& e : s.entries) e.uuid.clear();
    // Taille du contexte, mais pas les dépenses : elles sont déjà comptées dans l'original.
    s.stats.contextTokens = src.stats.contextTokens;
    s.stats.contextWindow = src.stats.contextWindow;
    s.stats.lastModel = src.stats.lastModel;
    copy->injectContext = from.injectContext;
    copy->meta.recap = from.meta.recap;
    copy->meta.recapTime = from.meta.recapTime;
    copy->seenEntries = s.entries.size();  // rien de nouveau pour le journal d'activité
    saveConversation(*copy);
    page_ = 0;
    toast("Conversation dupliquée : l'originale ne changera pas.");
    return copy;
}

void App::askRewind(OpenConversation& oc, int entry) {
    if (std::string why = conversationActionBlocked(oc); !why.empty()) {
        toast(why, true);
        return;
    }
    auto& s = *oc.session;
    s.claudeExe = claudeExe_;
    if (!s.processRunning()) s.extraContext = contextFor(oc);
    if (!s.previewRewind((size_t)entry)) return;
    rewindConv_ = s.localId;
    rewindFiles_ = true;
}

// Fin du retour en arrière (ClaudeSession::onRewound) : le texte du message retiré revient dans l'éditeur.
void App::conversationRewound(const std::string& id, const std::string& text, const std::string& error) {
    const int at = indexOfConversation(id);
    if (at < 0) return;
    if (!error.empty()) return toast("Retour en arrière impossible : " + error, true);
    OpenConversation& oc = *open_[at];
    oc.cache.clear();
    oc.expanded.clear();
    oc.collapsedOverride.clear();
    oc.selectable.clear();
    oc.textSel = {};
    oc.turnArtifacts.clear();
    oc.allArtifactsAt = -1e9;
    oc.touchedAt = 0;
    oc.touched.clear();
    oc.seenEntries = oc.session->entries.size();
    // Un résumé fait depuis raconte ce qui vient d'être retiré.
    if (oc.session->entries.empty() || oc.meta.recapTime > oc.session->entries.back().time) {
        oc.meta.recap.clear();
        oc.meta.recapTime = 0;
    }
    if (util::trim(oc.draft).empty()) {
        oc.draft = oc.replaceDraft = text;
        oc.hasReplace = oc.cursorToEnd = true;
    }
    oc.focusEditor = oc.scrollToBottom = true;
    saveConversation(oc, true);
    toast("Revenu avant ce message.");
}

void App::drawRewindDialog() {
    if (rewindConv_.empty()) return;
    const char* kTitle = "Revenir avant ce message";
    const int at = indexOfConversation(rewindConv_);
    using Phase = claude::Rewind::Phase;
    if (at < 0 || open_[at]->session->rewind().phase == Phase::None) {  // fermée, ou retour terminé
        rewindConv_.clear();
        return;
    }
    auto& s = *open_[at]->session;
    const claude::Rewind& r = s.rewind();
    const auto& pal = ui::palette();
    const float em = ImGui::GetFontSize();
    if (!ImGui::IsPopupOpen(kTitle)) ImGui::OpenPopup(kTitle);
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x * 0.5f, vp->WorkPos.y + vp->WorkSize.y * 0.42f),
                            ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(std::min(em * 32, vp->WorkSize.x - 32), 0));
    bool open = true;
    if (!ImGui::BeginPopupModal(kTitle, &open, ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove)) {
        if (!open) s.cancelRewind(), rewindConv_.clear();
        return;
    }
    ImGui::PushTextWrapPos(0);
    if (r.entry < s.entries.size())
        ImGui::TextUnformatted(("« " + util::firstLine(s.entries[r.entry].text, 160) + " »").c_str());
    ImGui::TextColored(pal.dim, "Ce message et tout ce qui le suit sont retirés de la conversation. Son texte revient dans "
                                "l'éditeur. Pour garder la suite, dupliquez d'abord la conversation.");
    ImGui::Spacing();
    if (r.phase == Phase::Preview) {
        ui::spinner((float)now_, pal.accent);
        ImGui::SameLine();
        ImGui::TextUnformatted("Recherche des fichiers modifiés…");
    } else if (r.canFiles && !r.files.empty()) {
        const std::string label = r.files.size() == 1 ? "Remettre aussi le fichier modifié"
                                                      : "Remettre aussi les " + std::to_string(r.files.size()) + " fichiers modifiés";
        ui::checkboxWrapped(label.c_str(), &rewindFiles_);
        ImGui::Indent(em);
        for (size_t i = 0; i < r.files.size() && i < 8; ++i) {
            ImGui::TextColored(pal.dim, "%s", ui::fitText(ui::shortPath(r.files[i], 3), ImGui::GetContentRegionAvail().x).c_str());
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", r.files[i].c_str());
        }
        if (r.files.size() > 8) ImGui::TextColored(pal.dim, "et %d autres", (int)r.files.size() - 8);
        ImGui::Unindent(em);
        if (rewindFiles_)
            ImGui::TextColored(pal.warn, "Ces fichiers reprennent leur état d'avant le message : ce que vous y avez changé "
                                         "depuis est perdu aussi. Ce qu'une commande a modifié n'est pas suivi.");
    } else if (r.canFiles) {
        ImGui::TextColored(pal.dim, "Aucun fichier à remettre en état.");
    } else {
        ImGui::TextColored(pal.warn, "Les fichiers resteront tels qu'ils sont.");
        if (ImGui::IsItemHovered() && !r.error.empty()) ImGui::SetTooltip("%s", r.error.c_str());
    }
    ImGui::PopTextWrapPos();
    ImGui::Dummy(ImVec2(0, em * 0.2f));

    const bool ready = r.phase == Phase::Ready;
    const char* go = "Revenir";
    const float width = ui::buttonWidth("Annuler") + ui::buttonWidth(go) + ImGui::GetStyle().ItemSpacing.x;
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, ImGui::GetContentRegionAvail().x - width));
    ImGui::BeginDisabled(r.working());
    const bool cancel = ImGui::Button("Annuler") || (!r.working() && ImGui::IsKeyPressed(ImGuiKey_Escape));
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(!ready);
    ui::pushAccentButton();
    const bool confirm = ImGui::Button(go);
    ui::popAccentButton();
    ImGui::EndDisabled();
    if (cancel || !open) {
        s.cancelRewind();
        rewindConv_.clear();
        ImGui::CloseCurrentPopup();
    } else if (confirm) {
        s.applyRewind(rewindFiles_ && r.canFiles && !r.files.empty());
    }
    ImGui::EndPopup();
}

}  // namespace app
