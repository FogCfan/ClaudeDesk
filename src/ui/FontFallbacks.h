#pragma once
// Polices de secours fournies (assets/fonts) et table de remplacement. Sans dépendance ImGui : tests/test_glyphs.cpp
// vérifie avec ces mêmes listes que chaque caractère des textes de src/ a un dessin, quel que soit le système.

namespace ui {

// Fusionnées, dans cet ordre, avant les polices de secours du système.
inline constexpr const char* kBundledFallbackFonts[] = {
    "DejaVuSans-Symbols.ttf",  // flèches, formes, signes (sous-ensemble de DejaVu Sans)
    "NotoEmoji-Subset.ttf",    // pictogrammes et emoji, en noir et blanc (sous-ensemble de Noto Emoji)
};

// Caractères absents de ces polices, dessinés avec un équivalent.
struct GlyphRemap {
    unsigned from, to;
};
inline constexpr GlyphRemap kGlyphRemaps[] = {
    {0x29C9, 0x2750},  // carrés superposés (fenêtre détachée)
    {0xFF1A, ':'},  // deux-points pleine chasse (messages de la CLI)
};

}  // namespace ui
