#include <doctest/doctest.h>

#include <cstdio>
#include <filesystem>
#include <fstream>

#include "app/Settings.h"
#include "app/StepModel.h"
#include "util/Paths.h"
#include "ui/ThemeColors.h"

using namespace app;

TEST_CASE("Une chose à la fois : demande montrée, ligne de choix, marge haute") {
    CHECK(app::stepRequestIndex({"a", "b"}, "b") == 1);
    CHECK(app::stepRequestIndex({"a", "b"}, "disparue") == 0);
    CHECK(app::stepRowSpare({100, 100}, 210, 8) >= 0);
    CHECK(app::stepRowSpare({100, 100}, 200, 8) < 0);
    CHECK(app::stepTopMargin(600, 300) == doctest::Approx(108));
    CHECK(app::stepTopMargin(400, 380) == doctest::Approx(10));
    CHECK(app::stepTopMargin(400, 500) == 0);
}

TEST_CASE("écrans à une chose : « Plus tard » présente la suivante comme une demande neuve") {
    app::StepState st;
    st.show("a", 1);
    st.focus = st.scrollTop = false, st.reply = "brouillon", st.question = 1, st.detail = true;
    st.show("a", 2);  // même demande à l'image suivante : rien n'est touché
    CHECK(st.reply == "brouillon");
    CHECK_FALSE(st.focus);
    CHECK(st.armedAt == 1);
    st.request = "b";  // « Plus tard »
    st.show("b", 3);
    CHECK(st.reply.empty());
    CHECK(st.focus);
    CHECK(st.scrollTop);
    CHECK(st.question == 0);
    CHECK_FALSE(st.detail);
    CHECK(st.armedAt == 3);
}

TEST_CASE("écrans à une chose : quel chiffre agit, et quand") {
    const std::vector<int> home{1, 2, 4, 5};  // « Répondre » masqué : le 3 reste libre
    CHECK(stepDigit(2, false, false, false, home) == 2);
    CHECK(stepDigit(3, false, false, false, home) == 0);
    CHECK(stepDigit(2, true, false, false, home) == 0);   // chiffre tapé dans un texte
    CHECK(stepDigit(2, false, true, false, home) == 0);   // raccourci avec Ctrl, Alt ou ⌘
    CHECK(stepDigit(2, false, false, true, home) == 0);   // fenêtre surgissante ouverte
    CHECK(stepDigit(0, false, false, false, home) == 0);
}

TEST_CASE("écrans à une chose : jamais plus de 9 choix") {
    CHECK(stepPageCount(9) == 1);
    CHECK(stepPageSize(9, 0) == 9);
    CHECK(stepPageCount(10) == 2);
    CHECK(stepPageSize(10, 0) == 8);
    CHECK(stepPageFirst(10, 1) == 8);
    CHECK(stepPageSize(10, 1) == 2);
    CHECK(stepPageFirst(10, 2) == 0);  // retour à la première page
}

TEST_CASE("écrans à une chose : contrastes des deux thèmes") {
    for (int theme : {0, 1}) {
        const ui::ThemeColors t = ui::themeColors(theme);
        const struct { const char* name; ui::Rgb fg, bg; } pairs[] = {
            {"texte/fond", t.text, t.bg},          {"texte/choix", t.text, t.button},
            {"texte/survol", t.text, t.user},      {"secondaire/fond", t.dim, t.bg},
            {"envoyer", t.onAccent, t.accentFill}, {"focus/fond", t.focus, t.bg}};
        for (const auto& p : pairs) {
            const double r = ui::contrast(p.fg, p.bg);
            std::printf("contraste %s %s : %.2f\n", theme ? "clair" : "sombre", p.name, r);
            CHECK(r >= 4.5);
        }
    }
}

TEST_CASE("Mode simplifié : absent de settings.json, puis enregistré et relu") {
    const auto file = std::filesystem::temp_directory_path() / "desk-test-mode-simplifie.json";
    const std::string path = util::pathToUtf8(file);
    std::ofstream(file) << "{\"theme\": 1}";
    app::Settings s;
    s.load(path);
    CHECK_FALSE(s.simpleMode);
    s.simpleMode = true;
    s.save(path);
    app::Settings again;
    again.load(path);
    CHECK(again.simpleMode);
    CHECK(again.theme == 1);
    std::filesystem::remove(file);
}
