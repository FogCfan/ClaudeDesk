// Vrais clics pour les essais (--scenario) : repère les éléments affichés par les points d'accroche de test d'ImGui
// (IMGUI_ENABLE_TEST_ENGINE, défini en Debug seulement) et clique par la file d'événements d'ImGui, jamais par le
// système. Dans les autres builds, tout est vide : ni effet ni coût. Détail : docs/architecture.md, « Vrais clics ».
#pragma once
#include <string>

struct ImGuiWindow;

namespace app::probe {

#ifdef IMGUI_ENABLE_TEST_ENGINE
void name(const char* label);  // donne un libellé au dernier élément dessiné (InvisibleButton, texte, ligne à la main)
#else
inline void name(const char*) {}
#endif

// Relevé des débordements (--debordements) : éléments retenus image par image, sans toucher à la souris.
void watchItems();
// Libellé et hauteur de l'élément de la fenêtre qui va le plus à droite au-delà de `limit` ; vide si aucun n'est nommé.
std::string widest(const ImGuiWindow* window, float limit, float& y);

void enable();  // contexte ImGui courant ; dès lors la vraie souris et le vrai clavier y sont ignorés
bool enabled();
void feed();    // à chaque image, juste avant ImGui::NewFrame

struct Target {
    std::string label;   // partie visible du libellé ; « ##id » : identifiant ; « Début* » : préfixe
    std::string window;  // « dans » : morceau du nom de la fenêtre ImGui (vide : partout)
    int rank = 1;        // « rang » : le n-ième des éléments de ce libellé
};

// Une action se poursuit sur plusieurs images : rappeler la même à chaque image jusqu'à ce qu'elle ne soit plus
// « en cours » ; reset() avant la suivante. « error » est vide quand elle a réussi.
struct Result {
    bool done = false;
    std::string error;
};
void reset();
Result click(const Target& t, bool timedOut);
Result see(const Target& t, bool wanted, bool timedOut);
Result type(const std::string& text, bool timedOut);
Result key(const std::string& chord);

void requestCapture(const std::string& path);
std::string takeCapture();  // chemin demandé (BMP), à écrire après le rendu ; vide sinon

}  // namespace app::probe
