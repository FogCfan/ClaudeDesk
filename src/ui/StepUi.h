#pragma once
// Briques communes des écrans « une chose à la fois » (StepPage.cpp, StepFlows.cpp).
#include <string>
#include <vector>

#include <imgui.h>

#include "app/StepModel.h"

namespace app::step {

struct Choice {
    int num;
    std::string label;
    std::string detail = {};
    bool muted = false;  // rien à y faire pour l'instant : sans fond, texte atténué
};

// Taille à passer à PushFont pour une lettre de `em` pixels réels (corps au sens CSS), jamais sous `em` si
// l'échelle de l'interface est réduite. Entière (ui::fontPx).
float textSize(ImFont* font, float em);
// Choix numérotés : rend le numéro activé (chiffre, Entrée sur le choix atteint, ou clic), 0 sinon.
// `row` : sur une seule ligne si la largeur le permet.
int drawChoices(const std::vector<Choice>& choices, bool& focus, bool row = false);
// Liste longue : 9 choix au plus, le dernier passant à la page suivante. Rend l'indice choisi, ou -1.
int drawList(const std::vector<Choice>& all, StepState& st);
void title(ImFont* bold, const char* text);
void paragraph(const std::string& text, bool dim = false);

}  // namespace app::step
