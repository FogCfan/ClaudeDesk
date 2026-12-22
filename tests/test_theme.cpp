// Contraste WCAG de tous les couples de couleurs des trois thèmes (texte 4,5:1 ; focus et icônes 3:1).
#include <doctest/doctest.h>

#include <cstdio>
#include <string>

#include "ui/ThemeColors.h"

namespace {

using ui::Rgb;
using ui::ThemeColors;
using Member = Rgb ThemeColors::*;

struct Named {
    const char* name;
    Member m;
};

#define ROLE(x) Named{#x, &ThemeColors::x}
const Named kSurfaces[] = {ROLE(bg), ROLE(popup), ROLE(card), ROLE(code), ROLE(user), ROLE(field), ROLE(button)};
const Named kTexts[] = {ROLE(text), ROLE(textDisabled), ROLE(dim),  ROLE(accent),  ROLE(ok),     ROLE(warn),
                        ROLE(err),  ROLE(link),         ROLE(codeText), ROLE(diffAdd), ROLE(diffDel)};
const Named kShapes[] = {ROLE(focus),     ROLE(iconFolder),  ROLE(iconAgent), ROLE(iconChat),    ROLE(iconWorkDir),
                         ROLE(iconFile),  ROLE(iconCode),    ROLE(iconText),  ROLE(iconData),    ROLE(iconImage),
                         ROLE(iconPdf),   ROLE(iconAudio),   ROLE(iconConcept), ROLE(iconDocument), ROLE(iconHybrid)};
const char* const kThemes[] = {"sombre", "clair", "crépuscule"};

void expect(const char* theme, const char* fg, const char* bg, Rgb a, Rgb b, double min) {
    const double r = ui::contrast(a, b);
    char line[160];
    std::snprintf(line, sizeof line, "%s : %s sur %s = %.2f (min %.1f)", theme, fg, bg, r, min);
    CHECK_MESSAGE(r >= min, std::string(line));
}

}  // namespace

TEST_CASE("thèmes : formule de contraste") {
    CHECK(ui::contrast({0, 0, 0}, {255, 255, 255}) == doctest::Approx(21.0));
    CHECK(ui::contrast({119, 119, 119}, {255, 255, 255}) == doctest::Approx(4.48).epsilon(0.01));
}

TEST_CASE("thèmes : texte lisible sur les fonds, les champs et le bouton principal (4,5:1)") {
    for (int i = 0; i < 3; ++i) {
        const ThemeColors t = ui::themeColors(i);
        for (auto& fg : kTexts)
            for (auto& bg : kSurfaces) expect(kThemes[i], fg.name, bg.name, t.*fg.m, t.*bg.m, 4.5);
        expect(kThemes[i], "onAccent", "accentFill", t.onAccent, t.accentFill, 4.5);
        expect(kThemes[i], "onAccent", "accentFillHover", t.onAccent, t.accentFillHover, 4.5);
    }
}

TEST_CASE("thèmes : contour de focus et icônes visibles (3:1)") {
    for (int i = 0; i < 3; ++i) {
        const ThemeColors t = ui::themeColors(i);
        for (auto& fg : kShapes)
            for (auto& bg : kSurfaces) expect(kThemes[i], fg.name, bg.name, t.*fg.m, t.*bg.m, 3.0);
    }
}
