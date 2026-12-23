# Version C « Poste de pilotage »
Conception du 2026-12-22, sans code. Codes `C-01` à `C-10` : fiches d'idées. Dans tout le texte, « Ctrl » se lit ⌘ sur Mac.
## 1. Le principe
1. L'application s'ouvre sur le tableau de bord : une liste de tous les travaux, et le détail de la ligne choisie à côté (`C-01`).
2. Ce qui attend une décision est en tête de liste et se traite en série : répondre affiche la demande suivante (`C-02`).
3. Une palette (Ctrl+K) atteint tout : projet, agent, conversation, commande, réglage. Elle sert aussi à lancer un travail (`C-03`).
4. Clavier pour aller vite, souris pour tout faire : chaque raccourci est écrit à côté de sa commande.
5. La densité vient de colonnes alignées et d'une ligne par travail, pas d'un texte plus petit.

**Une journée type.** 9 h : ouverture, « Depuis hier : Boutique a fini 4 tâches, 1 échec » et 3 demandes en attente. Trois réponses à la
suite, sans changer d'écran. 9 h 05 : Ctrl+Maj+N, un objectif pour Atlas, « Démarrer ». 9 h 10 : discussion dans le Cockpit ; la barre
d'état signale une demande de Boutique, Ctrl+J, réponse, retour au texte en cours. 11 h : Ctrl+Maj+O, Entrée, pour changer de projet.
## 2. Les trois écrans
### Tableau de bord
```
 Cockpit  [Tableau de bord · 3 à traiter]  Orchestrateur  Designer  Comptes            Ctrl+K Chercher   5 h 47 %
 Depuis hier 18:10 : Boutique 4 tâches finies, 1 échec · Atlas attend une réponse [Voir] [Masquer]  [ Déléguer ]
 ┌ Filtrer…            Tout | Actifs ─────────────────────┬─────────────────────────────────────────────────┐
 │ À TRAITER 3                                            │ Boutique › Tests          attend depuis 4 min   │
 │▌⚠ Boutique  Tests     autorisation : commande    4 min │ Demande l'autorisation d'exécuter une commande  │
 │ ? Atlas     Chef      question, projet arrêté    2 min │   ctest --preset debug                          │
 │ ? Boutique  Vitrine   question : format          1 min │   dossier : ~/dev/boutique.agents/tests         │
 │ TRAVAUX 3                              + Conversation  │ [ Autoriser  Alt+A ] [Toujours  Alt+T]          │
 │ ▶ Boutique  étape 6/20   3 actifs      budget 41 %     │ [Refuser  Alt+R]  Raison (facultative)…         │
 │ ? Atlas     cycle 2      attend une réponse     12 %   │ ─────────────────────────────────────────────── │
 │ ▶ Divers    Traduire la notice         travaille 0:42  │ Ensuite : Atlas › Chef  [Passer]      [Ouvrir]  │
 └────────────────────────────────────────────────────────┴─────────────────────────────────────────────────┘
```
- **Action principale** : le bouton plein du détail quand une demande est choisie. Sans demande, « Déléguer » ; jamais deux boutons pleins.
- **Reste visible** : demandes, travaux avec état écrit en mots, agents, cycle, budget, usage du compte, filtre.
- **Se déplie dans le détail** : une orchestration montre équipe, dernier événement, pause ou reprise ; une conversation montre sa dernière
  réponse et un message rapide. Le fil d'activité s'ouvre par « Voir » ; « Tout interrompre » n'apparaît que pendant un travail.
- **Part en Configuration** : rien. **Retiré** : la grille de cartes, remplacée par les lignes et le détail ; « Répondre dans le cockpit », par
  la réponse sur place. Le coût passe de la carte au détail ; « Fenêtre séparée », au menu Affichage et dans la palette.
### Cockpit
```
 ┌ Travaux | Projets ──────┬ Parseur ×   Notice ×   + ───────────────────────────────── Résultats   Rechercher   … ┐
 │ ⚠ Boutique › Tests      │                                                                                       │
 │ ▶ Boutique     6/20     │   Conversation                                                                        │
 │▌▶ Notice       0:42     │                                                                                       │
 │ + Conversation          ├───────────────────────────────────────────────────────────────────────────────────────┤
 │                         │ Écrire à Claude…                                                         [ Envoyer ]  │
 │                         │ Opus · effort élevé · mode normal    + Joindre    mémoire             contexte 71 %   │
 └─────────────────────────┴───────────────────────────────────────────────────────────────────────────────────────┘
 À traiter 3 · Boutique : Tests demande une autorisation  Ctrl+J                                       5 h 47 %
```
- **Action principale** : « Envoyer ». **Reste visible** : onglets, colonne latérale (`C-09`), champ, modèle, pièces jointes, mémoire,
  autorisation ou question de la conversation ouverte. L'anneau de contexte n'apparaît qu'à partir de 60 %.
- **Se déplie** : effort et mode (clic sur leur nom), récap et export (« … »), compte d'IA s'il y en a plusieurs. L'arbre des projets est
  l'autre face de la colonne. Inspecteur et Usage s'ouvrent à la demande, et leur état ouvert est retenu.
- **Part en Configuration** : le panneau Configuration n'est plus ouvert d'office. **Retiré** : le menu Configuration (doublon) devient une
  entrée « Réglages… » ; le bouton « ⧉ » de la barre de titre ; « Tout enregistrer » du menu (Ctrl+S reste).
### Orchestrateur
```
 Boutique ▾   ▶ travaille · étape 6/20 · 3 actifs     budget ━━━━━───── 41 %     [ Pause ]  Arrêter   Réglages   …
 ┌ ÉQUIPE ──────────────────────────────────────────┬ Discussion   Bilan   Résultats   Pilotage   Journal ───────┐
 │ Agent      État        Tâche              Depuis │                                                            │
 │▌Tests      attend ⚠    Couvrir le panier   4 min │   Discussion avec le chef de projet                        │
 │ Vitrine    travaille   Page produit       12 min │                                                            │
 ├──────────────────────────────────────────────────┤                                                            │
 │ Tests : demande une autorisation      [Répondre] │ Écrire au chef de projet…                       [Envoyer]  │
 └──────────────────────────────────────────────────┴────────────────────────────────────────────────────────────┘
```
- **Action principale**, une selon l'état : Démarrer, Répondre, Reprendre, Pause (bouton simple) ou Lire le bilan. Projet jamais lancé :
  le formulaire « Déléguer » du § 4 occupe la page.
- **Reste visible** : état, cycle, budget, équipe en colonnes (`C-06`), discussion, raison d'une pause ou d'un blocage avec ses boutons.
- **Se déplie** : ouvrir ou arrêter un agent (sa ligne), repères et relance du budget (clic sur la barre), arrêt des agents et de
  l'intégration (« … »). Réglages : une page avec recherche, cinq groupes repliés qui résument leurs écarts au défaut (`C-10`).
- **Part en Configuration** : mémoire et cache, propreté du produit, seuils du modèle local. **Retiré** : l'en-tête réglable en hauteur
  et sa version réduite (il tient en une ligne) ; la bascule simples / avancés (groupes repliés). Aucun réglage du moteur ne disparaît.
## 3. La palette
**Ouvrir** : Ctrl+K, ou le champ « Chercher » de la barre de titre. Échap ferme et rend le focus au champ quitté, texte intact.
**Contenu.** Vide : demandes en attente, cinq derniers éléments ouverts, commandes de l'écran. Selon la saisie : projets, orchestrations,
agents, conversations, commandes, réglages avec leur valeur (« Thème : sombre »), modèles pour la conversation nommée dans la ligne.
Filtres, au clavier ou par trois boutons : `>` commandes, `@` projets et agents, `#` conversations. Deux lignes ferment la liste :
« Demander à Claude : … » et « Déléguer : … », avec le texte saisi ; elles passent en premier si rien d'autre ne correspond.

**Classement.** Sans accents ni casse : début du nom, puis début d'un mot, initiales (« tdb »), texte contenu. À égalité : ce qui attend une
décision, l'écran courant, le plus récent. Huit résultats, sans bouger tant que la saisie ne change pas. Commande indisponible : grisée,
avec sa raison. Commande qui arrête ou supprime : jamais présélectionnée, toujours confirmée. L'index vient des projets en mémoire ; chercher
parmi les résultats de tous les projets demanderait un index sur disque, hors de cette version.

| Nouveau raccourci | macOS | Windows | Effet |
|---|---|---|---|
| Palette | ⌘K | Ctrl+K | Chercher, commander, lancer |
| À traiter | ⌘J | Ctrl+J | Ouvrir les demandes par-dessus toute page ; de nouveau : fermer |
| Déléguer | ⌘⇧N | Ctrl+Maj+N | Formulaire de lancement |
| Changer d'orchestration | ⌘⇧O | Ctrl+Maj+O | Palette limitée aux orchestrations, la précédente présélectionnée |
| Colonne latérale | ⌘B | Ctrl+B | Montrer ou masquer (Cockpit) |
| Liste ; question | ↑ ↓ ↩ ; 1 à 9, ⌘↩ | ↑ ↓ Entrée ; 1 à 9, Ctrl+Entrée | Choisir, ouvrir ; cocher, envoyer (chiffres inactifs pendant une saisie) |

**Inchangés** : Ctrl+N, W, S, F, L, virgule, 1 à 5, 0, +, −, Page haut et bas ; Ctrl+Maj+D, R, C, M ; Ctrl+haut et bas ; Alt+A, T, R ; F1,
Maj+F1. Aucun des nouveaux n'est pris dans le code. Évités : Ctrl+Alt (AltGr), et ⌘H, ⌘M, ⌘Q, ⌘Tab (macOS). À corriger au passage :
- **Échap** interrompt aujourd'hui la conversation active même quand une autre page la cache. Ici : il ferme d'abord ce qui est ouvert, et
  n'interrompt que depuis le Cockpit. Ailleurs, « Interrompre » est dans le détail et dans la palette.
- **Alt+A, T, R** ne répondent pas pendant une saisie (ImGui les prend pour du texte). Choisir une demande met donc le focus sur sa ligne,
  pas sur un champ. Les menus affichent « Ctrl » sur Mac : ils devront y écrire ⌘.
## 4. Plusieurs orchestrations à la fois
- **Lancer** (`C-08`) : « Déléguer » ouvre un formulaire par-dessus la page : projet (le dernier utilisé), objectif, niveau de budget,
  « Réglages… », « Démarrer ». Le bouton est grisé avec la raison donnée par `orchCanLaunch` (dossier déjà pris, voie locale occupée).
- **Suivre** : une ligne par orchestration, avec ce qu'elle attend (place, quota). Dès deux actives, le total « 3 agents sur 3 » s'affiche.
- **Passer de l'une à l'autre** (`C-05`) : Ctrl+Maj+O puis Entrée revient à la précédente ; sinon, taper le début du nom. À la souris : clic
  sur la ligne, ou le nom du projet en tête de page. Changer d'affichage n'arrête rien.
- **Répondre partout** (`C-04`) : au tableau de bord, dans le détail ; ailleurs, Ctrl+J ou un clic sur la barre d'état ouvre le même panneau
  à droite, sans quitter la page. Projet et agent sont toujours la première ligne de la demande, en gras.
- **Ne pas se tromper de demande** : ordre d'arrivée, donc une nouvelle s'ajoute en bas et ne déplace jamais la sélection. Après une
  réponse, les boutons de la suivante restent inertes 0,4 s, contre le double-clic. La réponse porte l'identifiant de la demande ; si elle a
  disparu, un message le dit et rien n'est envoyé. La commande à autoriser est affichée ; au-delà de six lignes, « 12 lignes de plus ».
- **Pas d'accord groupé** : autoriser plusieurs demandes d'un geste ferait accepter sans lire. « Toujours autoriser » reste là pour cela.
## 5. Fenêtre étroite, souris, thèmes
- **820 px** : une colonne, la liste au-dessus (45 % de la hauteur au plus), le détail dessous. Le budget de la ligne passe dans le détail,
  jamais l'état ni le projet. Cockpit : la colonne latérale devient un bouton. Orchestrateur : l'équipe devient un onglet. Barre de titre :
  les menus se réunissent sous un seul bouton, « Chercher » devient une icône. « À traiter » prend toute la largeur.
- **Souris** : chaque raccourci a son bouton ou son entrée de menu ; un clic choisit, un double-clic ouvre. Cibles : 24 px au moins.
- **Thèmes** : couleurs par rôle de `ui::palette()`, rien en dur. État : une icône et un mot. Ligne choisie : un fond et un trait à gauche.
## 6. Parcours clés
« Auj. » : estimations de l'inventaire. « Prévu » : lu sur les schémas, à mesurer. Hors saisie de texte et hors lignes des listes.

| Parcours | Clics auj. | Clics prévus | Touches prévues | Options auj. | Options prévues |
|---|---|---|---|---|---|
| Lancer une discussion | 1 (accueil), sinon « + » | 2 : « + Conversation », « Envoyer » | Ctrl+K, texte, Entrée | ≈ 35 | ≈ 14 |
| Déléguer un objectif | 4 à 6 | 2 : « Déléguer », « Démarrer » | Ctrl+Maj+N, texte, Ctrl+Entrée | ≈ 30 | ≈ 9 |
| Répondre au chef de projet / à un agent | 2 à 3 / 4 | 2 au tableau de bord, 3 ailleurs | Ctrl+J, 1, Ctrl+Entrée | ≈ 20 / ≈ 25 | ≈ 7 |
| Autoriser, depuis une autre page | non chiffré | 2 : barre d'état, « Autoriser » | Ctrl+J, Alt+A | non chiffré | ≈ 6 |
| Changer de modèle | 2 | 2 | Ctrl+K, « opus », Entrée | 5 puces | 3 noms |
| Résultat, conversation ouverte / ancienne | 2 / 4 et une recherche | 2 / 4 et le nom à taper | – / Ctrl+K, nom, Entrée, puis 2 clics | ≈ 35 | ≈ 14 |

Perdu : un clic de plus que l'accueil pour discuter. À vide, l'écran propose « Demander à Claude », « Déléguer », « Voir un exemple ».
## 7. Réalisation
| Tâche | Contenu | Fichiers | Dépend de |
|---|---|---|---|
| 1. Tableau de bord | Liste et détail, réponses en série, « Depuis hier » (`C-07`), ouverture sur cette page, 820 px | `Dashboard.cpp`, `App.h`, `App.cpp`, `Settings.*` | Composant commun de réponse aux demandes |
| 2. Palette et clavier | Ctrl+K, Ctrl+J et son panneau, Ctrl+Maj+N, Ctrl+Maj+O, Échap, aide des raccourcis | `CommandPalette.{h,cpp}` (nouveau), test du classement, `CMakeLists.txt`, `AppMenus.cpp`, `App.cpp`, `App.h` | Tâche 1 ; registre des commandes s'il existe |
| 3. Cockpit et Orchestrateur | Colonne latérale, panneaux à la demande, en-tête d'une ligne, équipe en colonnes, réglages repliés | `ConversationView.cpp`, `PromptEditor.cpp`, `WorkspacePanel.cpp`, `OrchestratorPanel.cpp`, `ConfigPanel.cpp` | Tâche 1 ; se coupe en deux si besoin |

**Moteur à plusieurs orchestrations** (étapes de `02-multi-orchestrations.md`, seule la 1 est faite)
- Dès maintenant, à une seule orchestration : tout le reste, par un petit adaptateur sur `orch_` et `open_`, seul à changer ensuite.
- Attend l'étape 3 : la raison « attend une place » ; la 6 : `orchList`, `orchCanLaunch`, `orchAnswer` ; la 7 : une deuxième orchestration
  active. D'ici là, « Déléguer » dit laquelle est en cours, et Ctrl+Maj+O ne change de projet que si rien ne travaille, comme aujourd'hui.

**Contrat des captures.** `dashboard`, `orchestrator`, `orchestrator:budget`, `orchestrator:execution`, `designer`, `comptes`, `config:1` et
`light` ouvrent le même écran, groupe de réglages déplié. `artefacts:un` et `projets:fichiers` forcent le Cockpit, le second avec la
colonne sur « Projets ». Sans `--panel`, « Accueil » montrera le tableau de bord : c'est l'écran d'ouverture de cette version.

| Risque | Parade |
|---|---|
| Autoriser la mauvaise demande | Règles du § 4, testées sans fenêtre : ordre, sélection, identifiant périmé |
| Échap ou Alt+A reçus deux fois, par le panneau et par la page | Une seule zone de réponse active à la fois ; le panneau passe avant la page |
| `OrchestratorPanel.cpp` modifié aussi par le moteur | Tâche 3 en dernier, après reprise de la base ; dessin seulement |
