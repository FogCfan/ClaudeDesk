#include <doctest/doctest.h>

#include "ui/OverflowProbe.h"

using namespace ui::overflow;

TEST_CASE("débordement : seuil, défilement et contenu qui tient") {
    CHECK(excess(300, 300, false) == 0);
    CHECK(excess(302, 300, false) == 0);  // au seuil : arrondi
    CHECK(excess(303, 300, false) == 3);
    CHECK(excess(200, 300, false) == 0);
    CHECK(excess(500, 300, true) == 0);  // une barre de défilement permet d'y aller
}

TEST_CASE("débordement : bord visible = le plus étroit de la fenêtre, des parentes et de l'écran") {
    CHECK(visibleRight(640, {}) == 640);
    CHECK(visibleRight(640, {900}) == 640);
    CHECK(visibleRight(640, {600, 420, 630}) == 420);
}
