#pragma once
// Dictée dans les champs de saisie, par la dictée du SYSTÈME (macOS : Dictée ; Windows : saisie vocale, Win+H).
// ClaudeDesk n'écoute pas le micro : il place le curseur dans le champ, puis demande au système d'ouvrir sa dictée, qui
// écrit dans le champ actif comme un clavier. Langue, autorisation du micro et arrêt : ceux du système.
#include <functional>
#include <string>

namespace ui {

bool dictationAvailable();  // faux sous Linux : aucun bouton
// Nom de la dictée et façon de l'arrêter, pour les infobulles.
std::string dictationHelp();

// Champ suivi d'un petit bouton micro. `field(largeur)` dessine le champ (`id` = son libellé) ; sa valeur est rendue.
// `width` <= 0 : largeur restante. Le dernier élément ImGui est ensuite le groupe champ + bouton.
bool withMic(const char* id, float width, const std::function<bool(float)>& field);

// Ouvre la dictée dès qu'un champ a le clavier (l'appelant vient de le lui donner, ou il l'avait déjà).
void requestDictation();
// Une fois par image, après le dessin de l'interface. Faux : la dictée demandée n'a pas pu s'ouvrir.
bool tickDictation(double now);
// Texte provisoire du système (événement SDL_EVENT_TEXT_EDITING) : affiché sous le curseur, ImGui ne le montre pas.
void setComposition(const char* text);

// Tests : écrit ce texte au lieu d'ouvrir la dictée (le micro n'est jamais allumé) ; `clickFirst` : comme si le premier
// bouton micro dessiné était cliqué.
void simulateDictation(const std::string& text, bool clickFirst = false);

}  // namespace ui
