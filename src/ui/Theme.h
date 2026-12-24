#pragma once
#include <cmath>
#include <string>
#include <string_view>
#include <imgui.h>

#include "ui/ThemeColors.h"

namespace ui {

struct Palette {
    ImVec4 accent;       // couleur principale (orange Claude)
    ImVec4 accentSoft;
    ImVec4 userBg;       // fond des messages utilisateur
    ImVec4 cardBg;       // fond des cartes (outils, permissions)
    ImVec4 codeBg;
    ImVec4 codeText;
    ImVec4 dim;          // texte secondaire
    ImVec4 ok, warn, err;
    ImVec4 link;
    ImVec4 diffAdd, diffDel;
    // Bouton principal : fond (plus soutenu que `accent`, pour que `onAccent` reste lisible) et texte.
    ImVec4 accentFill, accentFillHover, onAccent;
    ImVec4 focus;  // contour de l'élément atteint au clavier
};

enum class ThemeId { Dark = 0, Light = 1, Dusk = 2 };

// `compact` : marges et espacements réduits (densité « compacte »).
void applyTheme(ThemeId id, float scale, bool compact = false);
// Taille à donner à `AddText` et `CalcTextSizeA`. ImGui ne prépare les lettres qu'aux tailles entières : une taille
// fractionnaire les étire, et des traits fins disparaissent sans filtrage (rendu logiciel). Mesurer et dessiner avec
// la même valeur. `PushFont` arrondit déjà de lui-même.
inline float fontPx(float size) { return std::floor(size + 0.5f); }

const Palette& palette();
// Les couleurs brutes du thème courant (icônes).
const ThemeColors& themeRgb();

inline ImU32 col(const ImVec4& c, float alphaMul = 1.0f) {
    return ImGui::ColorConvertFloat4ToU32(ImVec4(c.x, c.y, c.z, c.w * alphaMul));
}

// Petit indicateur d'activité animé (trois points).
void spinner(float t, const ImVec4& color);
// Étiquette arrondie colorée (statut, modèle…).
void badge(const char* text, const ImVec4& color);
// Bouton d'aide « (?) » avec infobulle.
void helpMarker(const char* text);
// --- Mise en page qui s'adapte aux panneaux étroits ---
// Largeur d'un bouton portant ce libellé (texte visible + marges du cadre).
float buttonWidth(const char* label);
// À appeler avant un élément de largeur `w` : il reste sur la ligne courante s'il y tient, sinon il passe dessous.
void sameLineIfFits(float w);
// Largeur d'un champ à étiquette : `desired`, réduite pour que champ + étiquette tiennent dans la place restante.
float fitItemWidth(float desired, const char* label = nullptr);
// Texte raccourci pour tenir dans `width` pixels avec la police courante (règles dans ui/FitText.h).
std::string fitText(std::string_view text, float width);
// Note grisée à la suite de l'élément précédent, avec retour à la ligne (ou dessous si la place manque).
void sideNote(const char* text);
// Barre de progression colorée selon le seuil.
// `animId` non nul : le remplissage glisse en douceur vers la valeur.
// Style épuré : barre fine, valeur écrite À CÔTÉ (jamais par-dessus le remplissage).
// Curseurs : mêmes paramètres qu'ImGui, mais la valeur est écrite à droite de la barre, jamais dessous la poignée.
// La largeur demandée couvre barre + valeur ; IsItemHovered & co. visent toujours la barre.
struct SliderExtra {
    const char* special = nullptr;  // texte d'un état particulier (« aucune »), place toujours réservée
    bool show = false;              // cet état est actif : il remplace le nombre
    bool valueElsewhere = false;    // le nombre est déjà affiché à côté : ne pas le répéter
};
bool sliderInt(const char* label, int* v, int lo, int hi, const char* format = "%d", ImGuiSliderFlags flags = 0,
               const SliderExtra& extra = {});
bool sliderFloat(const char* label, float* v, float lo, float hi, const char* format = "%.3f",
                 ImGuiSliderFlags flags = 0, const SliderExtra& extra = {});
void usageBar(float fraction, const char* overlay, float height = 0, float width = -1, const char* animId = nullptr);
// Couleur d'un niveau d'usage : vert → orange → rouge.
ImVec4 levelColor(float fraction);
// Jauge circulaire : anneau coloré selon le niveau, gros chiffre au centre (`bigFont` : police grasse, ou nullptr),
// petite légende dessous (facultative). Occupe un carré de `diameter`.
void ringGauge(float fraction, float diameter, const char* bigText, const char* caption = nullptr, ImFont* bigFont = nullptr,
               const char* animId = nullptr);
// Mini anneau (barre de menu, listes) aligné sur la ligne de texte.
void miniRing(float fraction, float size = 0, const char* animId = nullptr);
// --- Éléments cliquables : hauteur minimale de 24 px (à la police de 17 px), proportionnelle à la police ---
float minHitSize();
// Bouton discret (remplace ImGui::SmallButton, haut d'une seule ligne de texte).
bool smallButton(const char* label);
// Bouton carré pour une icône ou un signe seul (« x »).
bool iconButton(const char* label);
// Couleurs du bouton principal (fond accent, texte lisible) ; à refermer par popAccentButton.
void pushAccentButton();
void popAccentButton();
// Zone cliquable d'une carte dessinée à la main : atteinte par Tab et les flèches, activée par Entrée ou Espace, avec
// un contour de focus en navigation clavier seulement. L'appelant dessine la carte ensuite, dans le rectangle donné.
bool cardButton(const char* id, const ImVec2& size);
// Bloc dépliable : une ligne « titre · résumé » (cliquable sur toute la largeur et au clavier, résumé raccourci si la
// place manque, entier en infobulle), puis le contenu une fois ouvert. Fermé au départ ; `forceOpen` l'ouvre à sa
// première apparition (captures `--panel`). Si true : dessiner le contenu, puis appeler endDisclosure.
bool beginDisclosure(const char* id, const char* title, const char* summary = nullptr, bool forceOpen = false);
void endDisclosure();
// Puce plate, à la manière de la barre d'état de VS Code : texte seul, cadre au survol. Renvoie true au clic.
bool chip(const char* label, const ImVec4* color = nullptr);
// Poignée de séparation entre deux zones (à la manière des panneaux de VS Code). `horizontal` : barre horizontale
// qui sépare le haut du bas (*size = hauteur de la zone du haut) ; sinon barre verticale (*size = largeur de gauche).
// Glisser pour redimensionner (borné à [minSize, maxSize]), double-clic pour revenir à `defaultSize`.
// Occupe toute la largeur (ou hauteur) disponible et `thickness` px dans l'autre sens. Renvoie true si *size a changé.
bool splitter(const char* id, bool horizontal, float* size, float minSize, float maxSize, float defaultSize,
              float thickness = 0);
// Case à cocher dont le libellé passe à la ligne au lieu d'être coupé (panneaux étroits). `help` : infobulle.
bool checkboxWrapped(const char* label, bool* v, const char* help = nullptr);
// Rangée de boutons exclusifs (« Sombre | Clair | Crépuscule ») ; passe à la ligne si la place manque.
bool segmented(const char* id, int* value, const char* const* labels, int count,
               const int* badges = nullptr);  // badges : nombre en pastille après chaque libellé
// Chemin raccourci pour l'affichage (« …\Documents\ClaudeDesk ») : les `keep` derniers éléments.
std::string shortPath(const std::string& path, int keep = 2);
// Ligne de mesure : libellé à gauche, valeur à droite (en gras), barre fine dessous, note grisée facultative.
void meterRow(const char* label, float fraction, const char* value, const char* note = nullptr, ImFont* valueFont = nullptr,
              const char* animId = nullptr);

}  // namespace ui
