// Contrôle des captures (--debordements) : relève ce qui sort de la zone visible en largeur, sans barre de défilement
// horizontale pour l'atteindre. Le calcul (ici, sans ImGui, testé) est séparé de la lecture des fenêtres (.cpp).
#pragma once
#include <algorithm>
#include <string>
#include <vector>

namespace ui::overflow {

constexpr float kThreshold = 2.0f;  // en pixels : en deçà, ce sont des arrondis

// Dépassement à droite ; 0 s'il est sous le seuil ou si le contenu peut défiler.
inline float excess(float contentRight, float visibleRight, bool scrollsX) {
    const float over = contentRight - visibleRight;
    return scrollsX || over <= kThreshold ? 0.0f : over;
}

// Bord droit réellement visible : le plus à gauche de ceux de la fenêtre, de ses parentes et de l'écran.
inline float visibleRight(float screenRight, const std::vector<float>& edges) {
    for (float e : edges) screenRight = std::min(screenRight, e);
    return screenRight;
}

struct Found {
    std::string window, kind, element;  // kind : contenu, menu ou colonne
    float px = 0, x = 0, y = 0;         // x, y : bord visible et hauteur de l'élément (ou haut de la fenêtre)
};

void watch();                             // contexte ImGui courant : retenir les éléments, pour les nommer
std::vector<Found> collect();             // après le rendu d'une image
void write(const std::string& path);      // collect(), en JSON

}  // namespace ui::overflow
