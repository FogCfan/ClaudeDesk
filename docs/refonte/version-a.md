# Version A « Épurée »

Conception du 2026-12-22, branche `exp/ui-a`. Rien n'est codé : les nombres « prévus » se comptent sur les schémas. `A-01` à `A-09` : fiches d'idées.

## 1. Le principe
1. Mêmes pages, mêmes noms, mêmes raccourcis : on enlève, on ne déménage pas.
2. Un écran montre ce qui sert à chaque visite ; le reste est à un clic, replié **à l'endroit où il était**.
3. Un bloc replié résume ce qui diffère du défaut (« Équipe : 5 agents à la fois »). Un réglage modifié n'est donc jamais caché.
4. Ce qui engage la sécurité ou l'argent reste écrit en clair : mode sans confirmation, budget, clé API.
5. Peu de cadres : un titre, de l'air, un trait fin. Le cadre est réservé à ce qui attend une réponse.

**Ce qu'un habitué remarquera en premier** : la conversation occupe la place des panneaux Usage et Configuration. Une note le dit au premier
lancement, avec « Rouvrir » pour tout rétablir. Les panneaux ouverts sont retenus ; aujourd'hui, les quatre reviennent à chaque lancement.

**Jusqu'où simplifier ?** Jusqu'au premier geste fréquent qui coûterait un clic de plus. Des gestes plus rares le paient : liste au § 5.

## 2. Les trois écrans
### Barre de titre, commune
```
[logo] Fichier Session Affichage Aide   Cockpit  Tableau de bord  Orchestrateur  Designer  Comptes    [! 2 à traiter]  ◔ 34 %
```
- **Visible** : 4 menus, 5 pages, jauge de quota (clic : panneau Usage). « À traiter » n'existe que s'il y a quelque chose (A-01).
- **Retiré** : le menu Configuration, remplacé par « Fichier › Réglages… » (Ctrl+,) ; le bouton « fenêtre séparée » (reste dans
  Affichage et Ctrl+Maj+D) ; « Tout enregistrer » du menu (Ctrl+S reste) ; le Journal du menu Affichage (reste dans Aide) ; la démo ImGui.
- **Part en Configuration** : thème, taille, énergie, réflexion, outils, retour à la ligne, dossier des projets, connexion.
### Cockpit — action principale : écrire à Claude
```
┌ Projets ───────────┬ Division par zéro │ Parseur │ + ────────────────────────────┐
│ + Projet        …  │ Division par zéro            Résultats (3)  Rechercher  …   │
│ [Filtrer        ]  │   Vous      Que renvoie 1/0 ?                                │
│ ▾ Mini calculatrice│                                                             │
│    ▾ Code          │   Claude    Bonne approche. Voici le test à ajouter…         │
│      Division par… │             ▸ 4 outils utilisés                              │
│ ── Division par… ──│ Modèle par défaut ▾    + Joindre    ✓ Mémoire                │
│ Reprendre Détails ▸│ [ Écrivez à Claude…                        micro  Envoyer ]  │
└────────────────────┴─────────────────────────────────────────────────────────────┘
```
- **Visible** : onglets, « Résultats », « Rechercher », une puce de réglage, joindre, mémoire, envoyer ; Projets avec créer et filtrer ;
  « Reprendre » sous l'arbre dès qu'une conversation est sélectionnée.
- **Une puce au lieu de trois** (A-03) : elle ouvre modèle, effort et mode, sur trois rangées. Fermée, elle nomme tout ce qui n'est pas au
  défaut : « Opus · effort élevé · mode plan ». Un mode sans confirmation y est écrit en couleur d'alerte, avec son icône.
- **Se déplie** : anneau de contexte (dans la puce ; visible dès 60 %, seuil à confirmer), Inspecteur (« Détails »), Usage (jauge), Configuration (Ctrl+,) ; menu « … » de l'en-tête : récap, repartir, exporter ;
  menu « … » de Projets : importer, relire, légende ; compte d'IA, dans la puce, s'il y en a plusieurs.
- **Accueil** (aucune conversation) : « Une question ? » avec son champ, puis « Laisser Claude choisir », « Choisir un type de projet ▸ »
  (les cartes actuelles) et « Autres départs ▸ » (importer, visite, guide, exemple) (A-02).
- **Part en Configuration** : rien, tout y est déjà. **Retiré** : aucune fonction.
### Tableau de bord — action principale : répondre ; sinon « Nouvelle conversation »
```
 Tableau de bord                              + Nouvelle conversation    Toutes | Actives    Activité ▸
 À TRAITER (2)
 ┃ ? Boutique › Paiement      Quel prestataire ?     ( ) Stripe  ( ) Adyen  ( ) Autre…      [Répondre]
 ┃ ! Calculatrice › Tests     Lancer « ctest »       [Autoriser]  Toujours  Refuser          Détails ▸
 ORCHESTRATIONS                                      Agents : 3 sur 3 (Boutique 2, Calculatrice 1)
 ▾ Boutique        ? Attend votre réponse   étape 3/8   ▬▬▬──── 34 % de la session     Pause   Ouvrir
      Paiement  ? question          Catalogue  ▸ travaille, 4 min          Au repos : Textes
 ▸ Calculatrice    ▸ En cours               étape 1/5   ▬────── 12 %                   Pause   Ouvrir
 CONVERSATIONS
 ▸ Division par zéro    au repos    « Bonne approche. Voici le test à ajouter… »               Ouvrir
```
- **Visible** : ce qui attend, une ligne par orchestration, une ligne par conversation. « Tout interrompre » seulement pendant un travail.
- **Se déplie** (A-04) : une orchestration → ses agents et le dernier événement ; une conversation → dernière réponse, chemin, coût et
  message rapide ; « Activité » → le fil, à droite, comme aujourd'hui. L'état ouvert ou fermé est retenu.
- **Retiré** : « Répondre dans le cockpit » (réponse sur place) ; le filtre « À traiter » (devenu la première section) ; « Fenêtre
  séparée » sur la page (menu Affichage). **Part en Configuration** : rien.
### Orchestrateur — action principale selon l'état : Démarrer, Répondre, Reprendre ou Lire le bilan ; aucune pendant le travail
Orchestration neuve (A-05) : objectif, budget et « Démarrer » au même endroit.
```
 [Mini calculatrice ▾]                                                                            …
 Que faut-il obtenir ?
 [ Ajouter l'opérateur puissance, avec ses tests.                                        micro ]
 Budget    Bas | Moyen | Élevé | Max abonnement      ≈ part de la session, écrite ici
 Équipe    3 agents : Code, Tests, Idées                                             [ Démarrer ]
 Réglages ▸  tout est au défaut
```
Orchestration en cours, ici avec une question (A-06) : l'en-tête tient sur une ligne, au lieu de deux cartes.
```
 [Mini calculatrice ▾]  ? Attend votre réponse · cycle 3/8   ▬▬▬──── 34 %         Pause   Arrêter ▾   …
 ┃ ? Quelle priorité pour l'opérateur puissance ?   ( ) Haute  ( ) Comme la multiplication  ( ) Autre…
 ┃                                    Précisions ▸     Laisser décider     [Envoyer la réponse]
 Équipe (3)   Résultats (2)   Réglages            │ Discussion
 ✓ Tests   terminé   Écrire les tests de priorité │ …
 ▸ Code    travaille, 4 min                       │ [ Écrire au chef de projet…                 Envoyer ]
```
- **Visible** : projet, état, cycle, budget, commandes, équipe, résultats, discussion à droite. « Bilan ✓ » en premier onglet quand il
  existe ; « Pilotage » seulement avec un modèle local, comme aujourd'hui. « Réessayer » l'intégration quand elle est bloquée.
- **Se déplie** : clic sur la barre → repères, limite, équivalent API, « Relancer le budget » ; menu « … » → Journal ; « Arrêter ▾ » →
  l'orchestration, les agents tout de suite, ou après leur tâche.
- **Onglet Réglages** (A-07) : une page au lieu de cinq onglets, avec des groupes aux noms connus, tous repliés et résumés, dans cet ordre :
  Objectif et budget · Modèles (dont Excellence) · Exécution : équipe, suivi, droits du chef de projet, isolation, autorisations, Git · Économie.
  « Autorisations » montre toujours son résumé. Un champ « Chercher un réglage » ouvre le bon groupe.
- **Part en Configuration** (valeurs de départ des nouveaux projets) : mémoire, propreté du produit, seuils du modèle local. Un projet qui s'en
  écarte garde les siennes, dans un groupe « Propre à ce projet ». En attendant ces valeurs communes, ces groupes restent en bas de l'onglet.
- **Retiré** : la bascule « simples / avancés » (les groupes repliés la remplacent) et « Réduire l'en-tête » (il l'est toujours).

## 3. Demandes des agents et orchestrations multiples
- **Un seul composant, trois emplacements** (A-01) : le bouton « ! 2 à traiter » de la barre de titre, depuis toute page ; la première section du
  tableau de bord ; et, pour ce qui le concerne, l'écran où l'on est (conversation ou orchestration). Répondre à un endroit la retire des autres.
- Chaque demande dit **projet › agent**, sa nature en toutes lettres et le texte utile : commande, question, début du plan. « Détails ▸ »
  montre la demande entière ; « Ouvrir » mène à la conversation, sans être obligatoire. Un plan se lit et s'approuve dans « Détails ».
- **Pas de réponse par accident** : une nouvelle demande se range en bas, ne prend jamais le focus et n'accepte un clic qu'après une
  demi-seconde. Une réponse à une question périmée est refusée (`orchAnswer`). « Toujours » garde sa portée ; pas de « Tout autoriser ».
- **Plusieurs orchestrations** (A-08) : une ligne chacune au tableau de bord, questions en tête. Sur la page Orchestrateur, le sélecteur de projet
  devient la liste (« ? Boutique — attend », « ▸ Calculatrice — en cours ») ; pas de rangée d'onglets de plus. Changer de projet n'arrête rien.
- La ligne « Agents : 3 sur 3 » apparaît à partir de deux orchestrations actives. Une attente donne sa raison (« attend une place »), un lancement
  refusé grise « Démarrer » avec sa phrase dessous (`orchCanLaunch`). Avec une seule orchestration, rien de tout cela ne s'affiche.

## 4. Étroit, clavier, thèmes
**À 820 px** (A-09) : la conversation garde toute la largeur.
- Barre : la jauge se réduit à l'anneau, « À traiter » à « ! 2 ». Si la place manque encore (boutons de fenêtre), les quatre menus passent
  sous « ≡ ». Les noms des pages ne sont jamais coupés.
- Cockpit : sous 900 px, Projets se replie en un bouton « Projets » à gauche des onglets, et s'ouvre par-dessus. Le choix de l'utilisateur en
  fenêtre large n'est pas modifié ; un panneau rouvert exprès reste ouvert.
- Tableau de bord : une ligne passe sur deux rangées (nom et état, puis barre et boutons) ; Activité s'ouvre dessous.
- Orchestrateur : la discussion devient un onglet, comme aujourd'hui ; les choix d'une question s'empilent.
- **Clavier** : rien ne change dans les raccourcis actuels. Ajout d'un seul, libre aujourd'hui : **Ctrl+J** ouvre « À traiter », focus sur la première
  demande. Flèches entre les choix, Entrée pour répondre, Alt+A / T / R sur la demande qui a le focus, Échap ferme et rend le focus. Un bloc
  replié s'ouvre avec Entrée ou la flèche droite. Tout élément dépliable est un vrai bouton (`ui::cardButton`, `ui::smallButton`).
- **Thèmes** : seulement les couleurs de `Theme.h`, déjà portées à 4,5:1 ; chaque état a une icône et un mot. Les blocs se distinguent par l'espace
  et le titre, pas par un écart de fond, trop faible en clair. L'orange reste à la sélection et à l'action principale ; une demande porte un trait d'alerte.

## 5. Parcours clés
Clics hors saisie. « Aujourd'hui » vient de l'inventaire. « Options prévues » : propres à l'écran + barre de titre (4 menus, 5 pages, jauge = 10).

| Parcours | Clics : aujourd'hui → prévu | Options : aujourd'hui → prévues | Remarque |
|---|---|---|---|
| Lancer une discussion | 1 → 1 | ≈ 35 → 10 + 10 | cible de 12 tenue hors barre de titre |
| Déléguer (projet existant) | 4 à 6 → 2 à 4 | ≈ 30 → 10 + 10 | 2 si le projet est déjà choisi, 4 sinon ; champ prêt à écrire |
| Répondre à l'orchestrateur | 2 à 3 → 2 à 3 | ≈ 20 → 7 + 10 | mêmes clics, sans quitter la page |
| Répondre à un agent | 4 → 3 (2 depuis le tableau de bord) | ≈ 25 → 7 + 10 | cible de 2 manquée d'un clic ailleurs |
| Changer de modèle | 2 → 2 | 5 puces → 3 | effort et mode : 2 clics aussi |
| Résultat, conversation ouverte | 2 → 2 | ≈ 35 → 13 + 10 | inchangé |
| Résultat, conversation ancienne | 4 + recherche → 3 + recherche | ≈ 35 → 13 + 10 | « Résultats » au menu de la ligne ; cible de 2 : voir § 6 |

- **Le clic manquant est voulu** : un choix ne part pas dès qu'on le touche, car un agent agit aussitôt sur la réponse.
- **Gestes qui coûtent un clic de plus** : arrêter l'orchestration (« Pause » reste à 1) ; lire son Journal ; récap, repartir, exporter une
  conversation ; importer un projet ; choisir un type de projet à l'accueil ; message rapide sur une carte du tableau de bord, une fois si elle reste ouverte.

## 6. Réalisation en trois tâches, chacune vérifiée (`versions.py verifier`, puis `captures --ici a`, images relues)
| Tâche | Idées | Fichiers | Risques et parades |
|---|---|---|---|
| **1. Barre et Cockpit** | A-02, A-03, A-09 | `AppMenus.cpp`, `App.{h,cpp}`, `Settings.{h,cpp}`, `ConversationView.cpp`, `PromptEditor.cpp`, `WorkspacePanel.cpp`, `Dashboard.cpp` (sélecteur de pages) | Disposition enregistrée (`imgui.ini`) : ne changer que la visibilité, jamais l'ancrage. La visite guidée montre les quatre panneaux : les rouvrir pendant la visite, puis remettre l'état. |
| **2. Orchestrateur** | A-05, A-06, A-07 | `OrchestratorPanel.cpp`, `LocalModesPanel.cpp`, `App.cpp` (`--panel`), `Settings.{h,cpp}` | Conflits avec le moteur multiple, qui touche ce fichier : reprendre la base avant, ne déplacer que l'affichage. Réglage perdu en route : comparer à l'inventaire, ligne à ligne. |
| **3. À traiter, Tableau de bord, plusieurs projets** | A-01, A-04, A-08 | `Dashboard.cpp`, `PermissionPanel.cpp`, `AppMenus.cpp`, `OrchestratorPanel.cpp` | Attend de la base les étapes 6 et 7 du moteur et le composant de réponse. Réponse envoyée au mauvais agent : identifiant de demande, jamais une position dans la liste. |

- **Attendu de la base commune** : modèle et composant « demande en attente » ; bloc dépliable avec résumé des écarts ; valeurs d'orchestration par
  défaut dans `Settings` ; recherche des résultats dans tous les projets (dernière ligne du § 5).
- **Contrat `--panel`** (`SCREENS`), à revérifier à chaque tâche : `projets:fichiers` et `config:1` forcent l'ouverture de leur panneau ;
  `orchestrator:budget` et `orchestrator:execution` ouvrent l'onglet Réglages, groupe du même nom déplié et amené en haut ; l'accueil,
  `light`, `artefacts:un`, `dashboard`, `orchestrator`, `designer` et `comptes` gardent leur écran.
