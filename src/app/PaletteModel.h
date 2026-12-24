// Palette de commandes (Ctrl+K), sans ImGui : entrées, recherche et classement.
#pragma once

#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace app::palette {

enum class Kind { Action, Page, Panel, Project, Theme, Agent, Conversation, Setting };
const char* kindName(Kind k);

struct Item {
    std::string id;            // stable d'une ouverture à l'autre (entrées récentes)
    Kind kind = Kind::Action;
    std::string label;
    std::string detail;        // où cela se trouve (« Projet › Thème »), cherché aussi
    std::string keywords;      // autres mots qui y mènent, non affichés
    std::string shortcut;      // « Ctrl+N », "" sinon
    std::string blocked;       // pourquoi l'action est impossible maintenant, "" si possible
    int suggest = 0;           // > 0 : proposée quand le champ est vide (les plus fortes d'abord)
    std::function<void()> run;
};

// Note d'une entrée pour la saisie : -1 si un des mots manque. Sans accents ni majuscules, mots dans n'importe quel
// ordre ; début de mot mieux classé que le milieu, lettres oubliées tolérées à partir de trois lettres tapées.
int score(const Item& item, std::string_view query);

// Entrées à montrer (rangs dans `items`), la meilleure d'abord. Champ vide : les récentes puis les suggestions, au plus
// `emptyMax`. `recent` : identifiants, le plus récent en tête.
std::vector<int> rank(const std::vector<Item>& items, std::string_view query, const std::vector<std::string>& recent = {},
                      size_t emptyMax = 9, size_t max = 60);

// Rien ne correspond à la saisie : de quoi en faire quelque chose (« Poser cette question », « Déléguer ce travail »).
// Sans `run` : l'affichage le fournit. Vide si la saisie est vide.
std::vector<Item> fallbacks(std::string_view query);
inline constexpr const char* kAskId = "ask";
inline constexpr const char* kDelegateId = "delegate-text";

// Ligne suivante ou précédente (`dir` = ±1), en boucle ; 0 si la liste est vide.
int step(int current, int dir, int count);

// Retient l'entrée choisie, en tête, sans doublon.
void remember(std::vector<std::string>& recent, const std::string& id, size_t max = 5);

}  // namespace app::palette
