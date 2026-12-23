// Affichage des raccourcis : « Ctrl » devient Cmd (et Option pour le mot) sous macOS.
#include <doctest/doctest.h>

#include "util/Shortcuts.h"

using util::shortcutText;

TEST_CASE("raccourcis : Windows inchangé") {
    CHECK(shortcutText("Ctrl+N", false) == "Ctrl+N");
    CHECK(shortcutText("Maj+Entrée / Ctrl+Entrée", false) == "Maj+Entrée / Ctrl+Entrée");
    CHECK(shortcutText("Ctrl++ / Ctrl+- / Ctrl+0", false) == "Ctrl++ / Ctrl+- / Ctrl+0");
}

TEST_CASE("raccourcis : macOS remplace Ctrl par Cmd") {
    CHECK(shortcutText("Ctrl+N", true) == "Cmd+N");
    CHECK(shortcutText("Ctrl+Maj+R", true) == "Cmd+Maj+R");
    CHECK(shortcutText("Ctrl+,", true) == "Cmd+,");
    CHECK(shortcutText("Maj+Entrée / Ctrl+Entrée", true) == "Maj+Entrée / Cmd+Entrée");
    CHECK(shortcutText("Ctrl+C / X / V", true) == "Cmd+C / X / V");
    CHECK(shortcutText("Ctrl+Z / Ctrl+Y", true) == "Cmd+Z / Cmd+Y");
    CHECK(shortcutText("Ctrl++ / Ctrl+- / Ctrl+0", true) == "Cmd++ / Cmd+- / Cmd+0");
    CHECK(shortcutText("Ctrl+molette", true) == "Cmd+molette");
    CHECK(shortcutText("Ctrl+PgSuiv / PgPréc", true) == "Cmd+PgSuiv / PgPréc");
}

TEST_CASE("raccourcis : mots et déplacements par mot sous macOS") {
    CHECK(shortcutText("Ctrl+← / →", true) == "Option+← / →");
    CHECK(shortcutText("Ctrl+flèches…", true) == "Option+flèches…");
    CHECK(shortcutText("Ctrl+Retour arrière", true) == "Option+Retour arrière");
    CHECK(shortcutText("Ctrl+↑ / ↓", true) == "Cmd+↑ / ↓");
}

TEST_CASE("raccourcis : « Ctrl » dans une phrase, pas dans un mot") {
    CHECK(shortcutText("« Ctrl+N » ouvre", true) == "« Cmd+N » ouvre");
    CHECK(shortcutText("clic droit ou Ctrl+V", true) == "clic droit ou Cmd+V");
    CHECK(shortcutText("MonCtrl+N", true) == "MonCtrl+N");
    CHECK(shortcutText("Contrôle", true) == "Contrôle");
    CHECK(shortcutText("", true) == "");
    CHECK(shortcutText("Ctrl", true) == "Cmd");
}

TEST_CASE("raccourcis : la version sans plateforme suit la compilation") {
#ifdef __APPLE__
    CHECK(shortcutText("Ctrl+K") == "Cmd+K");
#else
    CHECK(shortcutText("Ctrl+K") == "Ctrl+K");
#endif
}

TEST_CASE("raccourcis : Alt devient Option sous macOS seulement") {
    CHECK(util::shortcutText("Alt+A", true) == "Option+A");
    CHECK(util::shortcutText("Alt+A", false) == "Alt+A");
    CHECK(util::shortcutText("Alt+A / Alt+T / Alt+R", true) == "Option+A / Option+T / Option+R");
    CHECK(util::shortcutText("Alternative", true) == "Alternative");
}

TEST_CASE("raccourcis : Quitter est Cmd+Q sous macOS, Alt+F4 sous Windows") {
    CHECK(util::shortcutText("Alt+F4", true) == "Cmd+Q");
    CHECK(util::shortcutText("Alt+F4", false) == "Alt+F4");
}
