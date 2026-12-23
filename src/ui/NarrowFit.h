#pragma once
// Volets étroits : libellés raccourcis (texte complet en infobulle) plutôt que coupés au bord. Un libellé qui tient
// reste tel quel, identifiant ImGui compris.
#include <imgui.h>

#include <algorithm>
#include <string>

#include "ui/Theme.h"

namespace ui {

// `label` s'il tient dans la place restante, `chrome` étant la largeur du composant hors texte.
inline std::string narrowLabel(const char* label, float chrome) {
    const char* end = label;
    while (*end && !(end[0] == '#' && end[1] == '#')) ++end;
    const std::string shown(label, end);
    const float room = ImGui::GetContentRegionAvail().x - chrome;
    if (ImGui::CalcTextSize(shown.c_str()).x <= room) return label;
    return fitText(shown, std::max(1.0f, room)) + "###" + label;
}

inline void narrowTooltip(const std::string& used, const char* label) {
    if (used != label && ImGui::IsItemHovered())
        ImGui::SetTooltip("%.*s", (int)(std::string(label).find("##") == std::string::npos ? std::string(label).size()
                                                                                             : std::string(label).find("##")),
                          label);
}

inline bool fitButton(const char* label, const ImVec2& size = ImVec2(0, 0)) {
    const std::string s = narrowLabel(label, ImGui::GetStyle().FramePadding.x * 2);
    const bool r = ImGui::Button(s.c_str(), size);
    narrowTooltip(s, label);
    return r;
}

inline bool fitSmallButton(const char* label) {
    const std::string s = narrowLabel(label, ImGui::GetStyle().FramePadding.x * 2);
    const bool r = smallButton(s.c_str());
    narrowTooltip(s, label);
    return r;
}

inline bool fitChip(const char* label) {
    const std::string s = narrowLabel(label, ImGui::GetStyle().FramePadding.x * 2);
    const bool r = chip(s.c_str());
    narrowTooltip(s, label);
    return r;
}

inline bool fitTreeNode(const char* label, ImGuiTreeNodeFlags flags = 0) {
    // Le texte affiché est donné à part : l'identifiant reste celui de `label`, et la partie cachée d'un « ### » ne
    // compte pas dans la largeur.
    const std::string s = narrowLabel(label, ImGui::GetTreeNodeToLabelSpacing());
    const std::string shown = s.substr(0, s.find("##"));
    const bool r = ImGui::TreeNodeEx(label, flags, "%s", shown.c_str());
    narrowTooltip(s, label);
    return r;
}

// Titre de section : ImGui ne le replie pas.
inline void fitSeparator(const char* label) {
    const std::string s = narrowLabel(label, ImGui::GetStyle().SeparatorTextPadding.x * 2);
    ImGui::SeparatorText(s.substr(0, s.find("##")).c_str());
    narrowTooltip(s, label);
}

// Champ dont le libellé est à droite : s'il n'y a plus la place pour les deux, le libellé passe au-dessus. Rend
// l'identifiant à donner au champ, dont la largeur est déjà fixée ; `reserve` garde la place de ce qui le suit.
inline std::string fieldLabel(const char* label, float desired, float reserve = 0) {
    const float lw = ImGui::CalcTextSize(label).x + ImGui::GetStyle().ItemInnerSpacing.x;
    const float minW = ImGui::GetFontSize() * 4.0f;
    const bool above = ImGui::GetContentRegionAvail().x - reserve < lw + minW;
    if (above) ImGui::TextWrapped("%s", label);
    const float avail = ImGui::GetContentRegionAvail().x - reserve - (above ? 0 : lw);
    ImGui::SetNextItemWidth(std::max(minW, std::min(desired, avail)));
    return above ? std::string("##") + label : std::string(label);
}

// Largeur à garder pour un helpMarker qui suit un élément sur la même ligne.
inline float helpMarkerWidth() { return ImGui::GetTextLineHeight() + ImGui::GetStyle().ItemSpacing.x; }

}  // namespace ui
