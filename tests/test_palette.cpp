// Palette de commandes : recherche et classement (app/PaletteModel).
#include <doctest/doctest.h>

#include "app/PaletteModel.h"

using namespace app::palette;

namespace {
Item make(const char* id, Kind kind, const char* label, const char* detail = "", int suggest = 0) {
    Item it;
    it.id = id;
    it.kind = kind;
    it.label = label;
    it.detail = detail;
    it.suggest = suggest;
    return it;
}

std::vector<std::string> ids(const std::vector<Item>& items, const char* query,
                             const std::vector<std::string>& recent = {}) {
    std::vector<std::string> out;
    for (int i : rank(items, query, recent)) out.push_back(items[i].id);
    return out;
}
using Ids = std::vector<std::string>;
}  // namespace

TEST_CASE("palette : accents, majuscules et ordre des mots sans effet") {
    const std::vector<Item> items = {make("a", Kind::Setting, "Modèles autorisés", "Orchestrateur › Modèles"),
                                     make("b", Kind::Conversation, "Élaguer l'arbre", "Boutique › Idées")};
    CHECK(ids(items, "MODELES autorises") == Ids{"a"});
    CHECK(ids(items, "autorisés modèles") == Ids{"a"});
    CHECK(ids(items, "elaguer") == Ids{"b"});
    CHECK(ids(items, "idees boutique") == Ids{"b"});   // le lieu et la nature sont cherchés
    CHECK(ids(items, "reglage modeles") == Ids{"a"});
    CHECK(ids(items, "modeles elaguer").empty());      // tous les mots sont requis
}

TEST_CASE("palette : début de mot mieux classé, lettres oubliées tolérées") {
    const std::vector<Item> items = {make("milieu", Kind::Action, "Reprojeter la carte"),
                                     make("debut", Kind::Action, "Nouveau projet"),
                                     make("conv", Kind::Action, "Nouvelle conversation")};
    CHECK(ids(items, "proj") == Ids{"debut", "milieu"});
    CHECK(ids(items, "convrsation") == Ids{"conv"});
    CHECK(ids(items, "nvlle conv") == Ids{"conv"});
    CHECK(ids(items, "cv").empty());                   // trop court pour deviner
    CHECK(ids(items, "cxyz").empty());
}

TEST_CASE("palette : aucun résultat, deux façons d'en faire quelque chose") {
    const std::vector<Item> items = {make("a", Kind::Action, "Nouvelle conversation")};
    CHECK(ids(items, "pourquoi le test casse").empty());
    const std::vector<Item> extra = fallbacks("pourquoi le test casse");
    REQUIRE(extra.size() == 2);
    CHECK(extra[0].id == kAskId);
    CHECK(extra[1].id == kDelegateId);
    CHECK(fallbacks("   ").empty());
}

TEST_CASE("palette : une action grisée reste trouvée, après celles qui sont possibles") {
    std::vector<Item> items = {make("stop", Kind::Action, "Interrompre Claude", "", 50),
                               make("agent", Kind::Action, "Interrompre un agent")};
    items[0].blocked = "Claude ne répond pas.";
    CHECK(ids(items, "interrompre") == Ids{"agent", "stop"});
    CHECK(ids(items, "interrompre claude") == Ids{"stop"});
    CHECK(ids(items, "").empty());  // grisée : jamais proposée d'emblée
}

TEST_CASE("palette : champ vide, récentes puis suggestions, pas tout le catalogue") {
    std::vector<Item> items;
    for (int i = 0; i < 30; ++i) items.push_back(make(std::to_string(i).c_str(), Kind::Theme, "Thème"));
    items[3].suggest = 10;
    items[5].suggest = 20;
    CHECK(ids(items, "") == Ids{"5", "3"});
    std::vector<std::string> recent;
    remember(recent, "7");
    remember(recent, "3");
    remember(recent, "7");
    CHECK(recent == Ids{"7", "3"});
    CHECK(ids(items, "  ", recent) == Ids{"7", "3", "5"});
    for (auto& it : items) it.suggest = 1;
    CHECK(ids(items, "").size() == 9);
}

TEST_CASE("palette : la sélection boucle") {
    CHECK(step(0, -1, 3) == 2);
    CHECK(step(2, 1, 3) == 0);
    CHECK(step(0, 1, 0) == 0);
}

TEST_CASE("palette : les anciens mots mènent toujours à la commande renommée") {
    auto make = [](const char* label, const char* keywords) {
        Item it;
        it.label = label;
        it.keywords = keywords;
        return it;
    };
    CHECK(score(make("Réflexion : Élevé", "changer effort"), "effort") >= 0);
    CHECK(score(make("Usage", "quota limites consommation"), "quota") >= 0);
    CHECK(score(make("Générer le résumé", "récap récapitulatif"), "récap") >= 0);
    CHECK(score(make("Configuration : Mode", "permissions autorisations plan"), "permission") >= 0);
}
