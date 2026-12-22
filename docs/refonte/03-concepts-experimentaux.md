# Concepts expérimentaux

État au 2026-12-22. Six interfaces qui testent des hypothèses laissées de côté par A (épurée), B (guidée) et C (pilotage). Deux sont à
prototyper d'abord : **D « Fil unique »** et **E « Une chose à la fois »**.

**Compter les clics.** Même règle que `inventaire.md` : un clic ou une touche qui valide compte 1, la saisie ne compte pas. Départ : écran
principal du concept, projet existant. Les cinq parcours sont dans l'ordre : *lancer* une discussion, *déléguer* un objectif, *répondre* à
une question d'agent, changer de *modèle*, *retrouver* un résultat ancien (recherche en plus). Aujourd'hui : 1 · 4 à 6 · 4 · 2 · 4, soit
**15 à 17**. Les chiffres ci-dessous sont des prévisions, à recompter sur prototype.

**Limite commune.** Dear ImGui n'expose rien aux lecteurs d'écran (VoiceOver, Narrateur). « Accessible » : clavier, taille, contraste, charge mentale.

## D « Fil unique » : sans cockpit
**Idée.** Il n'y a plus de pages ni de panneaux : discussions, travaux délégués, questions et résultats sont les éléments d'une seule
colonne, ce qui attend une réponse en haut. Un champ unique, toujours présent, sert à demander, déléguer et chercher.
**Question.** Le cockpit et ses panneaux servent-ils encore à quelque chose ?
```
┌──────────────────────────────────────────────────────────────┐
│ Tout · À traiter 2 · En cours 3 · Résultats     [Projet ▾] … │
│ ┌ ? Boutique › Tests ─────────────────────────────────────┐  │
│ │ Quelle base pour les essais ?  (•) SQLite  ( ) Postgres │  │
│ │                                            [Répondre]   │  │
│ └─────────────────────────────────────────────────────────┘  │
│ ▸ En cours   Boutique : refonte du panier     3 agents, 40 % │
│ ▾ Discussion Analyse des ventes                    il y a 2 h│
│     … derniers messages, dépliés sur place …    [courbe.svg] │
│ ┌ [Demander | Déléguer]  Projet : Boutique ▾  Opus ▾ ──────┐ │
│ │ Que voulez-vous faire ?                        [Envoyer] │ │
│ └──────────────────────────────────────────────────────────┘ │
└──────────────────────────────────────────────────────────────┘
```
**Clics : 9 à 11.** Lancer 1 (Entrée) · déléguer 2 (« Déléguer », « Démarrer »), 4 pour un autre projet · répondre 2 (choix, « Répondre »)
· modèle 2 (puce, modèle) · retrouver 2 (« Résultats », vignette).
**Ce qu'on perd.** Deux discussions côte à côte, l'arbre des projets toujours visible (devenu un filtre), les panneaux ancrables.
**Faisabilité : moyenne.** Nouveau `src/ui/FeedPage.cpp` (à déclarer dans `CMakeLists.txt`), dessiné à la place du dockspace dans
`App::frame` (`src/app/App.cpp`). `drawConversation` se réutilise dans l'élément déplié. Difficulté : hauteurs variables et défilement
stable quand un élément grandit ; un seul élément déplié à la fois la réduit beaucoup.
**Risque principal.** Le fil déborde avec dix agents : sans regroupement par travail, l'essentiel se noie.

## E « Une chose à la fois » : pensé pour l'accessibilité
**Idée.** L'écran ne montre qu'une question ou qu'un contenu, en grands caractères, avec des réponses numérotées de 1 à 9. Tout se fait au
clavier : chiffre pour choisir, Entrée pour valider, Échap pour revenir, toujours les mêmes touches.
**Question.** Peut-on tout faire sans souris, sans lire de petits textes et sans rien garder en tête ?
```
┌──────────────────────────────────────────────────────────────┐
│ Accueil                                      2 vous attendent│
│      Que voulez-vous faire ?                                 │
│      [1]  Discuter avec Claude                               │
│      [2]  Confier un travail                                 │
│      [3]  Répondre              2 questions en attente       │
│      [4]  Retrouver un résultat                              │
│      [5]  Régler                                             │
│ Échap : retour     1 à 5 : choisir     F1 : aide             │
└──────────────────────────────────────────────────────────────┘
```
**Clics : 14.** Lancer 2 (1, Entrée) · déléguer 4 (2, projet, « Continuer », « Démarrer » avec budget conseillé) · répondre 3 (3, choix,
Entrée) · modèle 3 (« Options », « Modèle », choix, depuis une discussion) · retrouver 2 (4, résultat). Peu de gain en nombre : le gain
est ailleurs, 5 options affichées au lieu de 35, aucune cible à viser, aucun trajet à retenir.
**Ce qu'on perd.** La vue d'ensemble : on ne voit jamais deux travaux ensemble. À la différence de B, ni pages ni navigation.
**Faisabilité : facile à moyenne.** Nouveau `src/ui/StepPage.cpp` : une pile d'écrans et un composant de choix numéroté.
`NavEnableKeyboard` est déjà actif et la taille des polices se règle à chaud. Difficulté : les chiffres ne doivent pas agir pendant une
saisie, et le focus doit être posé à chaque changement d'écran.
**Risque principal.** Paraître enfantin ou lent à qui n'en a pas besoin ; il faudrait alors en faire un mode, pas l'interface.

## F « Satellite » : une petite fenêtre toujours au premier plan
**Idée.** Une pastille reste au-dessus des autres logiciels, indique ce qui attend et se déplie en mini-fenêtre pour demander ou répondre.
La grande fenêtre ne s'ouvre que pour lire ou régler en détail.
**Question.** Faut-il vraiment quitter son éditeur pour répondre à un agent ?
```
 repliée                      dépliée (380 × 520)
┌──────────────────────┐     ┌──────────────────────────────┐
│ ● 3 en cours   ? 2   │     │ ? Boutique › Tests     1 / 2 │
└──────────────────────┘     │ Quelle base pour les essais ?│
                             │ [SQLite]   [Postgres]        │
                             │                   [Répondre] │
                             │ Récents : courbe.svg  bilan  │
                             │ [Demander | Déléguer] Opus ▾ │
                             │ Écrire…            [Envoyer] │
                             │ Ouvrir la grande fenêtre     │
                             └──────────────────────────────┘
```
**Clics : 14 à 16 repliée** (un de moins chacun si dépliée). Lancer 2 · déléguer 3, 5 pour un autre projet · répondre 3 · modèle 3 · retrouver 3.
**Ce qu'on perd.** De la place à l'écran en permanence ; les longues réponses se lisent mal dans 380 px.
**Faisabilité : moyenne.** `SecondaryWindow` (`src/app/App.h`) gère déjà une deuxième fenêtre avec son contexte ImGui, mais une seule
(`dash_`) : à généraliser dans `src/app/App.cpp` (événements, polices, fermeture). SDL3 fournit `SDL_WINDOW_ALWAYS_ON_TOP` et une icône de
zone de notification (`SDL_CreateTray`), mais aucun raccourci clavier global.
**Risque principal.** Comportement propre à chaque système (espaces de macOS, plein écran), et dérangement permanent.

## G « Cahier » : le projet est un document
**Idée.** Chaque projet est une page qu'on lit et qu'on écrit : objectif, questions ouvertes, décisions, travaux, résultats. On demande ou
on confie depuis un paragraphe, et la réponse vient se ranger à sa place.
**Question.** Et si l'on suivait un projet par ce qu'il produit, et non par ses conversations ?
```
┌────────────┬─────────────────────────────────────────────────┐
│ Cahiers    │ Boutique                              Réglages… │
│ • Boutique │ OBJECTIF   Refaire le panier…        [Confier]  │
│   Ventes   │ QUESTIONS  ? Quelle base ? (•)SQLite [Répondre] │
│ + Nouveau  │ DÉCISIONS  12-20  Panier sans compte            │
│            │ TRAVAUX    Tests : en cours     Écran : terminé │
│            │ RÉSULTATS  [courbe] [bilan] [capture]           │
│            │ | écrire ici…                       [Demander]  │
└────────────┴─────────────────────────────────────────────────┘
```
**Clics : 10 à 12.** Lancer 2 (nouvelle ligne, « Demander ») · déléguer 2 (« Confier », « Démarrer »), 3 pour un autre cahier · répondre
2, 3 dans un autre cahier · modèle 2 (« Réglages », modèle) · retrouver 2 (cahier, vignette).
**Ce qu'on perd.** Le fil exact des échanges, relégué derrière un lien ; les discussions sans projet n'ont pas de place naturelle.
**Faisabilité : difficile.** `src/ui/Markdown.cpp` affiche mais n'édite pas : il faut une édition bloc par bloc, un format sur disque
(`src/workspace`) et une synthèse à jour, donc du quota.
**Risque principal.** Un document périmé ou inexact inspire une confiance qu'il ne mérite pas.

## H « Chronologie » : le temps comme axe
**Idée.** Une bande par projet, le temps de gauche à droite : blocs pour les travaux, losanges pour les questions, carrés pour les
résultats. Au retour, une zone « depuis votre dernier passage » montre ce qui a changé.
**Question.** Comprend-on mieux une longue absence en voyant le déroulement plutôt qu'une liste ?
```
┌──────────────────────────────────────────────────────────────┐
│ [Heure | Jour | Semaine]        ▒ depuis votre passage (8 h) │
│            10 h      12 h      14 h      16 h     maintenant │
│ Boutique   ███ Tests ███▒▒▒▒▒▒◆ question        ███ Écran ▶  │
│        +   ██ Écran ██   ■ capture                           │
│ Ventes +   ███ Analyse ██■ courbe                            │
├──────────────────────────────────────────────────────────────┤
│ ◆ Tests, 14 h 10 : quelle base ?  [SQLite] [Postgres]        │
└──────────────────────────────────────────────────────────────┘
```
**Clics : 13.** Lancer 2 (« + », Entrée) · déléguer 3 (« + », « Déléguer », « Démarrer ») · répondre 3 (losange, choix, « Répondre ») ·
modèle 3 (bloc, puce, modèle) · retrouver 2 (période, carré).
**Ce qu'on perd.** La lecture suivie d'une discussion, et la densité : les heures creuses occupent de la place.
**Faisabilité : moyenne.** Nouveau `src/ui/TimelinePage.cpp`, dessin simple (`ImDrawList`) ; les messages portent déjà une heure
(`Entry::time`, `src/claude/Transcript.h`). Difficulté : lire l'historique sans accès disque à chaque image, et le focus clavier.
**Risque principal.** Joli et peu utile un jour ordinaire : l'intérêt se limite au retour d'absence.

## I « Carte » : un plan que l'on parcourt
**Idée.** Les projets sont des zones sur un grand plan, conversations et agents des cartes que l'on place. On zoome pour lire.
**Question.** La mémoire des lieux aide-t-elle à retrouver ses travaux ?
```
┌──────────────────────────────────────────────────────────────┐
│ ╭ Boutique ─────────────╮          ╭ Ventes ──────────╮      │
│ │ [Tests ?]   [Écran ▶] │          │ [Analyse]        │      │
│ │       ╲      ╱        │          │     └ [courbe]   │      │
│ │      [Objectif]       │          ╰──────────────────╯      │
│ ╰───────────────────────╯     ╭ Site ─────╮                  │
│                               │ [Accueil] │      ┌ plan ┐    │
│  −  100 %  +   [Tout voir]    ╰───────────╯      │ ▫ ▪▫ │    │
└──────────────────────────────────────────────────┴──────┴────┘
```
**Clics : 13**, déplacements non comptés. Lancer 2 (endroit vide, Entrée) · déléguer 3 (zone, « Déléguer », « Démarrer ») · répondre 3
(carte, choix, « Répondre ») · modèle 3 (carte, puce, modèle) · retrouver 2 (zone, vignette).
**Ce qu'on perd.** Le tri et le rangement automatiques ; l'usage au clavier devient pénible ; 820 px ne montrent presque rien.
**Faisabilité : difficile.** Les contrôles ImGui ne suivent pas un zoom : trois niveaux de détail à dessiner, positions à enregistrer.
**Risque principal.** On passe son temps à ranger et à se déplacer au lieu de travailler.

## Classement
Notes de 1 à 5 selon les « Critères de jugement » de `00-plan.md` : avis sans essai. Faisabilité hors total.

| Rang | Concept | Clics (15 à 17 auj.) | Parcours | Action évidente, rien de perdu | Accessibilité | Style, 820 px | Total | Faisabilité |
|---|---|---|---|---|---|---|---|---|
| 1 | D Fil unique | 9 à 11 | 5 | 4 | 4 | 4 | 17 | moyenne |
| 2 | E Une chose à la fois | 14 | 3 | 5 | 5 | 4 | 17 | facile à moyenne |
| 3 | G Cahier | 10 à 12 | 4 | 4 | 3 | 4 | 15 | difficile |
| 4 | F Satellite | 14 à 16 | 3 | 4 | 3 | 4 | 14 | moyenne |
| 5 | H Chronologie | 13 | 3 | 3 | 2 | 3 | 11 | moyenne |
| 6 | I Carte | 13 | 3 | 2 | 1 | 2 | 8 | difficile |

**Retenus : D et E.** D a le moins de clics et teste l'hypothèse la plus forte, se passer du cockpit. E est le seul à placer
l'accessibilité avant la vitesse, et le moins cher. Ils s'opposent : tout dans une colonne, ou une seule chose à l'écran.
**Écartés pour l'instant.** F s'ajoute à n'importe quelle version au lieu d'en remplacer une, et les captures communes ne le montreraient
pas : à revoir après le choix final. G demande un format de données et du quota ; H ne sert qu'au retour d'absence ; I nuit au clavier.

## Cahiers des charges des deux prototypes
**Règles communes.** Données inventées, build Debug, un seul fichier d'interface nouveau, moteur inchangé. Chaque idée visible a sa fiche
(`D-01`, `E-01`…). Moins de 60 appels d'outils par prototype, captures comprises ; à 45, on arrête d'ajouter et on termine. Les 12 lignes
de `SCREENS` (`outils/versions.py`) restent ouvrables par le même `--panel` :

| `--panel` | D ouvre | E ouvre |
|---|---|---|
| (aucun), `light` | le fil ; idem en clair | l'accueil ; idem en clair |
| `artefacts:un` (1400 et 820 px) | la discussion dépliée, son résultat visible | la discussion seule, son résultat visible |
| `projets:fichiers` | le fil, filtre des projets ouvert | choix du projet |
| `dashboard` | le fil filtré « En cours » | « Répondre » : première demande, ou « Rien n'attend » |
| `orchestrator` | le travail délégué, déplié | « Confier un travail » : objectif |
| `orchestrator:budget`, `:execution` | page actuelle, onglet demandé | page actuelle, onglet demandé |
| `designer`, `comptes`, `config:1` | page ou panneau actuel, en pleine fenêtre | page ou panneau actuel, en pleine fenêtre |

### Prototype D
- **Écrans (3).** Le fil et son champ ; un élément déplié (discussion ou travail délégué) ; le filtre des projets.
- **Réel.** Envoi d'une demande, dépliage d'une discussion, autorisations et questions traitées sur place, modèle, démarrage d'un travail, filtres.
- **Simplifié.** 50 éléments récents au plus, un seul déplié ; « Résultats » limité aux discussions ouvertes ; pas de regroupement ;
  réglages, Designer et Comptes gardent leur page actuelle, ouverte par « … ».
- **Fini quand.** Les 12 captures existent ; lancer, déléguer, répondre et modèle tiennent en 1, 2, 2 et 2 clics recomptés dans le code ;
  rien de coupé à 820 px ; tout le fil se parcourt au clavier ; build Debug et tests passent.

### Prototype E
- **Écrans (3).** L'accueil numéroté ; l'écran de choix ou de saisie (projet, objectif, réponse, modèle) ; la discussion en lecture.
- **Réel.** Discuter, confier un travail avec le budget conseillé, répondre aux questions et autorisations une par une, changer de modèle,
  touches 1 à 9, Entrée, Échap, F1. Texte à 24 px au moins, cibles à 44 px, contrastes à 4,5:1 calculés.
- **Simplifié.** « Retrouver » liste les résultats des discussions ouvertes ; au-delà de 9 choix, page suivante ; « Régler » : page actuelle.
- **Fini quand.** Les 12 captures existent ; les cinq parcours sont écrits touche par touche et vérifiés dans le code, sans souris ;
  jamais plus de 9 choix à l'écran ; un chiffre tapé dans un texte ne déclenche rien ; build Debug et tests passent.
