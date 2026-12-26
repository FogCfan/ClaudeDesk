// Demande de lecture hors du projet : la même carte sur la page Orchestrateur, le volet « Voir » et le tableau de bord.
#include <filesystem>

#include <imgui.h>

#include "app/App.h"
#include "claude/Orchestrator.h"
#include "ui/Theme.h"
#include "util/Paths.h"

namespace app {

void App::drawRunAccess(const std::string& id, int only) {
    const claude::Orchestrator* e = orchEngine(id);
    if (!e) return;
    const std::vector<claude::AccessEntry> asks = e->access.pending();  // copie : un clic les change
    const auto& pal = ui::palette();
    const float fs = ImGui::GetFontSize();
    for (const claude::AccessEntry& a : asks) {
        if (only && a.id != only) continue;
        ImGui::PushID(id.c_str());
        ImGui::PushID(a.id);
        ImGui::PushStyleColor(ImGuiCol_Border, pal.warn);
        ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 8.0f);
        ImGui::BeginChild("##access", ImVec2(0, 0),
                          ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_AlwaysUseWindowPadding);
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();
        ImGui::PushTextWrapPos(0.0f);
        ImGui::PushFont(fontBold, 0.0f);
        ImGui::TextColored(pal.warn, "%s", a.dir ? "Lire ce dossier hors du projet ?" : "Lire ce fichier hors du projet ?");
        ImGui::PopFont();
        ImGui::PushFont(fontMono, 0.0f);
        ImGui::TextUnformatted(a.path.c_str());
        ImGui::PopFont();
        if (!a.reason.empty()) ImGui::TextUnformatted(a.reason.c_str());
        ImGui::TextDisabled("%s Les outils de modification y sont refusés, mais ce n'est pas un verrou : un script peut "
                            "encore y écrire.",
                            a.dir ? "Tout son contenu, pour le lire." : "Ce seul fichier, pour le lire.");
        if (!a.warning.empty()) ImGui::TextColored(pal.err, "⚠ %s", a.warning.c_str());
        ImGui::PopTextWrapPos();
        ImGui::Dummy(ImVec2(0, fs * 0.2f));
        claude::AccessState choice = claude::AccessState::Pending;
        ImGui::PushStyleColor(ImGuiCol_Button, pal.accent);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, pal.accent);
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, 1, 1, 1));
        if (ImGui::Button("Autoriser pour cet objectif")) choice = claude::AccessState::Objective;
        ImGui::PopStyleColor(3);
        ui::sameLineIfFits(ui::buttonWidth("Toujours pour ce projet"));
        if (ImGui::Button("Toujours pour ce projet")) choice = claude::AccessState::Always;
        ui::sameLineIfFits(ui::buttonWidth("Refuser"));
        if (ImGui::Button("Refuser")) choice = claude::AccessState::Refused;
        ImGui::EndChild();
        ImGui::PopID();
        ImGui::PopID();
        if (choice != claude::AccessState::Pending) orchDecideAccess(id, a.id, choice);
    }
}

}  // namespace app

namespace app {

// Deux demandes inventées (un dossier, un fichier sensible). Rien n'est lancé : seulement sur une instance de capture.
void App::demoAccess() {
    if (optScreenshot_.empty() || optDataDir_.empty() || optWorkspace_.empty()) return;
    namespace fs = std::filesystem;
    const fs::path base = workspace_.root().parent_path(), cwd = base / "depots" / "paiement",
                   outside = base / "rapports";
    std::error_code ec;
    fs::create_directories(cwd, ec);
    fs::create_directories(outside, ec);
    util::writeFileAtomic(outside / ".env", "CLE=exemple\n");
    ws::Folder* project = workspace_.createProject("Boutique en ligne", util::pathToUtf8(cwd));
    if (!project || !workspace_.createFolder(project, "Paiement") || !loadOrchestrator(project)) return;
    shownRun()->engaged = true;
    claude::Orchestrator& o = *orch_;
    o.state = claude::OrchState::Working;
    o.cycle = 2;
    o.settings.maxCycles = 8;
    o.settings.budgetMode = "subscription";
    o.subscription = true;
    o.access.request({util::pathToUtf8(outside), "Lire le rapport d'audit que vous avez mentionné."}, {}, claude::userHome());
    o.access.request({util::pathToUtf8(outside / ".env"), "Vérifier les noms des variables attendues."}, {},
                     claude::userHome());
    selectTab_ = -1;
    ++orchFrame_;
}

}  // namespace app
