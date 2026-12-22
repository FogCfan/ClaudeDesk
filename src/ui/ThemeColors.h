#pragma once
// Couleurs des trois thèmes, sans dépendance à ImGui : appliquées par Theme.cpp, vérifiées (contraste WCAG) par
// tests/test_theme.cpp.
#include <algorithm>
#include <cmath>

namespace ui {

struct Rgb {
    int r, g, b;
};

struct ThemeColors {
    // Fonds : fenêtre, menus, cartes, code, message de l'utilisateur, champ, bouton.
    Rgb bg, popup, card, code, user, field, button;
    // Textes.
    Rgb text, textDisabled, dim, accent, ok, warn, err, link, codeText, diffAdd, diffDel;
    // Bouton principal (fond et texte), contour du focus clavier.
    Rgb accentFill, accentFillHover, onAccent, focus;
    // Icônes à couleur propre.
    Rgb iconFolder, iconAgent, iconChat, iconWorkDir, iconFile, iconCode, iconText, iconData, iconImage, iconPdf,
        iconAudio, iconConcept, iconDocument, iconHybrid;
};

// `theme` : 0 sombre, 1 clair, 2 crépuscule (ordre de ThemeId).
inline ThemeColors themeColors(int theme) {
    ThemeColors t{};
    if (theme == 1) {
        t.bg = {250, 249, 246}, t.popup = {255, 255, 255}, t.card = {246, 244, 240}, t.code = {238, 236, 232};
        t.user = {240, 234, 226}, t.field = {236, 233, 228}, t.button = {232, 228, 222};
        t.text = {0, 0, 0}, t.textDisabled = {105, 102, 96}, t.dim = {105, 102, 96};
        t.accent = {164, 76, 47}, t.ok = {33, 117, 58}, t.warn = {141, 91, 14}, t.err = {191, 48, 48};
        t.link = {30, 99, 198}, t.codeText = {70, 60, 120}, t.diffAdd = {27, 118, 46}, t.diffDel = {189, 50, 50};
        t.accentFill = {164, 76, 47}, t.accentFillHover = {148, 68, 42}, t.onAccent = {255, 255, 255};
        t.focus = {164, 76, 47};
        t.iconFolder = {166, 123, 38}, t.iconAgent = {26, 147, 116}, t.iconChat = {56, 107, 219};
        t.iconWorkDir = {107, 107, 122}, t.iconFile = {115, 115, 122}, t.iconCode = {41, 102, 204};
        t.iconText = {102, 102, 117}, t.iconData = {166, 124, 9}, t.iconImage = {133, 71, 194};
        t.iconPdf = {199, 51, 46}, t.iconAudio = {20, 140, 128}, t.iconConcept = {170, 122, 4};
        t.iconDocument = {189, 66, 51}, t.iconHybrid = {128, 77, 199};
        return t;
    }
    const bool dusk = theme == 2;
    t.bg = dusk ? Rgb{28, 25, 36} : Rgb{27, 26, 25};
    t.popup = dusk ? Rgb{34, 30, 44} : Rgb{33, 32, 30};
    t.card = dusk ? Rgb{36, 32, 46} : Rgb{34, 33, 31};
    t.code = dusk ? Rgb{24, 22, 32} : Rgb{22, 22, 21};
    t.user = dusk ? Rgb{52, 44, 62} : Rgb{46, 42, 38};
    t.field = dusk ? Rgb{44, 39, 56} : Rgb{42, 41, 39};
    t.button = dusk ? Rgb{46, 41, 59} : Rgb{42, 41, 39};
    t.text = {206, 202, 196}, t.dim = {150, 145, 138}, t.textDisabled = t.dim;
    t.accent = {217, 119, 87}, t.ok = {110, 200, 120}, t.warn = {235, 180, 70}, t.err = {240, 100, 95};
    t.link = {120, 170, 255}, t.codeText = {214, 200, 255}, t.diffAdd = {110, 200, 120}, t.diffDel = {240, 110, 100};
    t.accentFill = {197, 82, 45}, t.accentFillHover = {181, 76, 41}, t.onAccent = {255, 255, 255};
    t.focus = {217, 119, 87};
    if (dusk) {  // fonds un peu plus clairs : texte coloré un cran au-dessus
        t.dim = t.textDisabled = {154, 150, 143};
        t.accent = t.focus = {219, 125, 94};
        t.err = {241, 109, 104};
    }
    t.iconFolder = {219, 181, 107}, t.iconAgent = {97, 204, 168}, t.iconChat = {133, 168, 245};
    t.iconWorkDir = {158, 158, 173}, t.iconFile = {179, 179, 184}, t.iconCode = {102, 163, 245};
    t.iconText = {204, 204, 214}, t.iconData = {235, 199, 77}, t.iconImage = {184, 133, 235};
    t.iconPdf = {235, 107, 102}, t.iconAudio = {97, 204, 184}, t.iconConcept = {245, 204, 77};
    t.iconDocument = {235, 133, 117}, t.iconHybrid = {184, 143, 240};
    return t;
}

// Rapport de contraste WCAG 2.x entre deux couleurs opaques (1 à 21).
inline double contrast(Rgb a, Rgb b) {
    auto lum = [](Rgb c) {
        auto lin = [](int v) {
            double x = v / 255.0;
            return x <= 0.04045 ? x / 12.92 : std::pow((x + 0.055) / 1.055, 2.4);
        };
        return 0.2126 * lin(c.r) + 0.7152 * lin(c.g) + 0.0722 * lin(c.b);
    };
    const double la = lum(a), lb = lum(b);
    return (std::max(la, lb) + 0.05) / (std::min(la, lb) + 0.05);
}

}  // namespace ui
