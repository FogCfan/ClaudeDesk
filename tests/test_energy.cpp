// Préréglages d'énergie (Settings) et migration des réglages existants.
#include <doctest/doctest.h>

#include <filesystem>

#include "app/Settings.h"
#include "util/Paths.h"
#include "util/Strings.h"

using namespace app;
namespace fs = std::filesystem;

TEST_CASE("énergie : chaque préréglage se reconnaît après application") {
    for (int m : {EnergyPerformance, EnergyBalanced, EnergySaver}) {
        Settings s;
        applyEnergyPreset(s, m);
        CHECK(energyPresetMatches(s, m));
        for (int other : {EnergyPerformance, EnergyBalanced, EnergySaver})
            if (other != m) CHECK_FALSE(energyPresetMatches(s, other));
    }
    Settings s;
    applyEnergyPreset(s, EnergySaver);
    CHECK(s.fpsMode == 1);
    CHECK(s.fpsCap == 30);
    CHECK(s.ecoIdle);
    CHECK(s.backgroundFps == 10);
    CHECK_FALSE(s.animations);
    // Un réglage de détail modifié : ce n'est plus le préréglage (l'application passe en « Personnalisé »).
    s.animations = true;
    CHECK_FALSE(energyPresetMatches(s, EnergySaver));
    // Automatique et Personnalisé ne sont pas des préréglages fixes.
    CHECK_FALSE(energyPresetMatches(s, EnergyAuto));
    CHECK_FALSE(energyPresetMatches(s, EnergyCustom));
}

TEST_CASE("énergie : réglages par défaut = Performance, migration des anciens réglages") {
    Settings def;
    CHECK(def.energyMode == EnergyAuto);
    CHECK(energyPresetMatches(def, EnergyPerformance));  // un fixe garde exactement le rendu d'avant

    fs::path f = fs::temp_directory_path() / ("claudedesk_energy_" + util::newUuid().substr(0, 8) + ".json");
    // Ancien fichier aux réglages d'origine : Automatique
    util::writeFileAtomic(f, R"({"fpsMode":0,"animations":true})");
    Settings a;
    a.load(util::pathToUtf8(f));
    CHECK(a.energyMode == EnergyAuto);
    // Ancien fichier personnalisé (économie au repos cochée à la main) : on ne l'écrase pas
    util::writeFileAtomic(f, R"({"fpsMode":0,"ecoIdle":true})");
    Settings b;
    b.load(util::pathToUtf8(f));
    CHECK(b.energyMode == EnergyCustom);
    // Aller-retour
    b.energyMode = EnergyBalanced;
    b.energyOnBattery = EnergyBalanced;
    b.backgroundFps = 12;
    b.save(util::pathToUtf8(f));
    Settings c;
    c.load(util::pathToUtf8(f));
    CHECK(c.energyMode == EnergyBalanced);
    CHECK(c.energyOnBattery == EnergyBalanced);
    CHECK(c.backgroundFps == 12);
    std::error_code ec;
    fs::remove(f, ec);
}

TEST_CASE("polices : migration des anciens réglages") {
    fs::path f = fs::temp_directory_path() / ("claudedesk_fonts_" + util::newUuid().substr(0, 8) + ".json");
#ifdef _WIN32
    const std::string defaultUi = "system";  // v3 : Segoe UI, comme VS Code
#else
    const std::string defaultUi = "plex";
#endif
    // Très ancien réglage (Segoe UI, 17 px, lissage léger) : hinting de la police, puis style de VS Code (v3)
    util::writeFileAtomic(f, R"({"fontSize":17,"fontRenderer":0})");
    Settings a;
    a.load(util::pathToUtf8(f));
    CHECK(a.uiFont == defaultUi);
    CHECK(a.fontSize == 17.0f);
    CHECK(a.fontRenderer == 3);
    CHECK(a.fontWeight == doctest::Approx(1.15f));
    // Version précédente (Inter sans grille, jugée floue)
    util::writeFileAtomic(f, R"({"fontSize":18,"uiFont":"inter","fontRenderer":1})");
    Settings b;
    b.load(util::pathToUtf8(f));
    CHECK(b.uiFont == defaultUi);
    CHECK(b.fontRenderer == 3);
    // Choix explicite de la police du système : respecté
    util::writeFileAtomic(f, R"({"uiFont":"system","fontRenderer":2})");
    Settings c;
    c.load(util::pathToUtf8(f));
    CHECK(c.uiFont == "system");
    CHECK(c.fontRenderer == 2);
    // Après migration : les choix de l'utilisateur ne bougent plus
    b.uiFont = "inter";
    b.fontRenderer = 1;
    b.save(util::pathToUtf8(f));
    Settings d;
    d.load(util::pathToUtf8(f));
    CHECK(d.uiFont == "inter");
    CHECK(d.fontRenderer == 1);
    std::error_code ec;
    fs::remove(f, ec);
}

TEST_CASE("polices v3 : style de VS Code, texte plus petit") {
    fs::path f = fs::temp_directory_path() / ("claudedesk_fonts3_" + util::newUuid().substr(0, 8) + ".json");
    // Réglages v2 courants (IBM Plex agrandie) : Segoe UI sous Windows, 17 px, traits moins épaissis
    util::writeFileAtomic(f, R"({"fontsVersion":2,"fontSize":20,"uiFont":"plex","fontWeight":1.3})");
    Settings a;
    a.load(util::pathToUtf8(f));
#ifdef _WIN32
    CHECK(a.uiFont == "system");
#else
    CHECK(a.uiFont == "plex");
#endif
    CHECK(a.fontSize == 17.0f);
    CHECK(a.fontWeight == doctest::Approx(1.15f));
    CHECK(a.fontsVersion == 3);
    // Police et épaisseur choisies explicitement : gardées
    util::writeFileAtomic(f, R"({"fontsVersion":2,"fontSize":20,"uiFont":"noto","fontWeight":1.5})");
    Settings b;
    b.load(util::pathToUtf8(f));
    CHECK(b.uiFont == "noto");
    CHECK(b.fontWeight == doctest::Approx(1.5f));
    // Après la migration v3 : la taille choisie ensuite n'est plus touchée
    b.fontSize = 19.0f;
    b.save(util::pathToUtf8(f));
    Settings c;
    c.load(util::pathToUtf8(f));
    CHECK(c.fontSize == 19.0f);
    std::error_code ec;
    fs::remove(f, ec);
}
