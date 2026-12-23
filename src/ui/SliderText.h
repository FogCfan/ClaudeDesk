#pragma once
// Calculs des curseurs de ui::sliderInt / sliderFloat (sans dépendance ImGui, testés).
#include <algorithm>
#include <string>

namespace ui {

// Texte à mesurer pour réserver la place d'une valeur : chaque chiffre vaut « 8 », la largeur ne dépend donc
// pas des chiffres affichés pendant le glissement.
inline std::string sliderMeasureText(std::string s) {
    for (char& c : s)
        if (c >= '0' && c <= '9') c = '8';
    return s;
}

// Barre et valeur tiennent-elles sur une ligne ?
inline bool sliderValueFits(float total, float valueWidth, float gap, float minBar) {
    return total - gap - valueWidth >= minBar;
}

// Largeur de la barre : la largeur demandée couvre la barre, l'écart et la valeur.
inline float sliderBarWidth(float total, float valueWidth, float gap, float minBar) {
    return std::max(minBar, total - gap - valueWidth);
}

}  // namespace ui
