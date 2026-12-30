# ClaudeDesk

Interface de bureau C++ (SDL3 + Dear ImGui) pour **Claude Code**. Elle pilote le
vrai CLI `claude` en mode `-p --input-format stream-json --output-format stream-json` :
vos réglages, CLAUDE.md, MCP, skills, hooks et votre abonnement s'appliquent
exactement comme dans le terminal.

En plus d'un vrai éditeur et du suivi en direct de l'usage, ClaudeDesk range le travail en
**projets › thèmes › conversations** (panneau **Projets**) et peut mener un objectif à votre place (page 3), dans un
budget que vous fixez : un **agent** seul le plus souvent, l'**orchestrateur** et son équipe en secours.

Windows (MSYS2 UCRT64) et macOS (Homebrew) ; ClaudeDesk est lui-même développé depuis ClaudeDesk.

## Installer et mettre à jour

Toujours le même geste : **double-cliquer sur un fichier** du dossier ClaudeDesk.

| Votre ordinateur | Fichier à double-cliquer |
|---|---|
| Mac | `ClaudeDesk.command` |
| Windows | `ClaudeDesk.bat` |

**La première fois** (à faire une seule fois, au besoin avec quelqu'un qui vous aide) : installer les outils listés
dans [Lancer](#lancer), puis [Claude Code](https://claude.com/claude-code), puis télécharger ClaudeDesk en tapant dans
un terminal `git clone https://github.com/FogCfan/ClaudeDesk`. Aucun compte GitHub n'est nécessaire. Le premier
double-clic prépare l'application : comptez quelques minutes.

**Vous aviez déjà ClaudeDesk ?** Ouvrez un terminal dans son dossier et tapez **une dernière fois** `git pull` pour
recevoir ce fichier à double-cliquer. Ensuite, plus besoin de terminal.

**Les mises à jour** : quand une nouvelle version existe, une fenêtre « Nouvelle version disponible » la présente.

- « Installer » : la nouvelle version est préparée et essayée avant de remplacer l'ancienne. Si ClaudeDesk est ouvert,
  on vous demande d'abord de le fermer.
- « Plus tard » : la version actuelle s'ouvre ; la question reviendra au prochain lancement.
- Sans connexion à Internet, ou sans nouveauté, ClaudeDesk s'ouvre directement.

**Si l'installation échoue**, la version précédente s'ouvre. Envoyez le fichier `build/lanceur/journal.log` (dans le
dossier ClaudeDesk) à la personne qui vous aide. La question sera reposée au lancement suivant.

Si vous modifiez vous-même les fichiers de ClaudeDesk (développeurs), aucune mise à jour n'est faite : votre travail
n'est jamais touché.

## Lancer

```
release.bat          compile (Release, sans console) puis lance
release.bat build    compile seulement → build\release\ClaudeDesk.exe
debug.bat            compile en Debug, lance les tests, puis l'application (avec console)
```

Prérequis : MSYS2 UCRT64 avec `gcc cmake ninja sdl3 nlohmann-json freetype`
(`pacman -S mingw-w64-ucrt-x86_64-{gcc,cmake,ninja,sdl3,nlohmann-json,freetype}`) ; toutes les DLL
nécessaires sont copiées à côté de l'exécutable à la compilation, et Claude Code
installé (`claude.exe` est détecté automatiquement, sinon : Configuration › Application).

### macOS

```
brew install cmake ninja sdl3 nlohmann-json freetype
./release.command         compile en Release (seulement ce qui a changé) puis lance ; double-clic possible
./mac.sh                  compile en Debug, lance les tests, puis l'application
./mac.sh build            compile + tests seulement
./mac.sh release          compile en Release puis lance → build/mac-release/ClaudeDesk
```

`claude` est cherché dans le PATH du shell de connexion (récupéré au démarrage, même lancé
depuis le Finder), puis dans `~/.local/bin`, `/opt/homebrew/bin` et `/usr/local/bin`.
Réglages : `~/Library/Application Support/ClaudeDesk` ; projets : `~/Documents/ClaudeDesk`.

## Fonctionnalités

### Éditeur
- Texte multi-ligne avec retour à la ligne, souris (clic, glisser, double-clic = mot),
  et les raccourcis habituels : Ctrl+C/X/V, Ctrl+Z/Y, Ctrl+A, Ctrl+←/→, Maj+flèches,
  Ctrl+Retour arrière, Début/Fin…
- **Entrée** envoie, **Maj+Entrée** fait une nouvelle ligne (inversable dans les préférences).
- **Ctrl+↑ / Ctrl+↓** : rappel des messages précédents.
- **/** : autocomplétion des commandes (/compact, /context, skills, commandes des plugins…).
- Glisser-déposer : une image est jointe au message, un autre fichier est référencé (`@"chemin"`).
- Messages envoyés pendant que Claude travaille : mis en file.
- **Dictée** : bouton micro à côté d'Envoyer et des autres zones de texte, ou Ctrl+Maj+M (Cmd+Maj+M sur
  Mac) dans n'importe quel champ. C'est la dictée du système : ClaudeDesk n'écoute pas le micro.

### Conversation
- Réponses diffusées en direct, rendu Markdown (titres, listes, tableaux, `code`, liens,
  blocs de code avec bouton **Copier**).
- Appels d'outils repliables avec état (en cours / ok / erreur), **diff coloré** pour Edit,
  aperçu pour Write, commande pour Bash, liste de tâches pour TodoWrite, activité des sous-agents.
- **Résultats en aperçu** sous chaque réponse : images, GIF animés, SVG, pages web, PDF, vidéos, sons, Markdown, CSV, Word,
  Excel, PowerPoint, notebooks. Clic : visionneuse (zoom, source, copie, « Joindre » au prochain message) ; clic droit :
  ouvrir, afficher dans le Finder / l'Explorateur. « Résultats (n) » en haut de la conversation les rassemble, et la page
  Orchestrateur les classe par agent. Les pages web sont rendues par Chrome ou Edge, sans accès au réseau.
- Bouton **Sélectionner** sur chaque message (texte sélectionnable à la souris), clic droit :
  copier, réutiliser, copier toute la conversation en Markdown.
- **Relire les modifications** : les différences de la conversation, des remarques ligne par ligne renvoyées à Claude, puis
  commit, push ou pull request depuis la même fenêtre.
- **Revenir avant un message** (clic droit) : la suite est retirée et les fichiers modifiés par Claude sont remis en état.
- **Dupliquer** une conversation pour essayer une autre piste.
- **Tâches planifiées** (menu Fichier) : un message envoyé à heure fixe, tant que ClaudeDesk est ouvert.
- **Rester actif fenêtre fermée** : icône dans la zone de notification (Configuration, désactivé par défaut).
- Recherche dans la conversation (Ctrl+F), export Markdown.
- **Permissions** : panneau Autoriser / Toujours autoriser / Refuser (+ consigne), Alt+A/T/R.
  Les questions de Claude (AskUserQuestion) et la validation de plan (mode Plan) ont leur propre UI.
- Plusieurs conversations en parallèle (onglets), rouvertes au redémarrage.
- Repère discret « ── hh:mm ── » dans le fil à chaque changement de minute.
- La barre des tâches clignote quand Claude a fini ou attend une décision.
- **Modèles toujours à jour** : la liste suit la version de Claude Code installée, et ClaudeDesk met Claude Code à jour
  quand rien ne travaille (Configuration › Général : Automatiques, Me prévenir ou Jamais).

### Cinq pages : Cockpit, Tableau de bord, Orchestrateur, Designer, Comptes
- **Cockpit** (Ctrl+1) : la page principale décrite ci-dessus.
- **Tableau de bord** (Ctrl+2) : tout ce qui vous attend, sur une seule colonne. En haut, les nouvelles
  « Depuis hier » (quand il y en a), les filtres « Tout / À traiter / En cours / Résultats » et un filtre texte. La première demande est ouverte et se règle sur place :
  Alt+A (autoriser), Alt+R (refuser), « Passer » ou « Ouvrir ». Les travaux et les discussions sont des lignes à
  déplier ; « Plus anciens » regroupe le reste. En bas, un champ « Demander | Déléguer » : « Demander » choisit modèle, réflexion et mode d'une seule puce ;
  « Déléguer » confie un objectif aux agents d'un projet, avec « Plus de réglages… » pour le formulaire complet.
- **Fenêtre séparée** (Ctrl+Maj+D, ou menu Affichage) : le même tableau de bord dans sa propre fenêtre, avec en plus
  la jauge de la limite de 5 h (avec un abonnement), à poser sur un deuxième écran. Elle est rouverte au redémarrage.
- **Orchestrateur** (Ctrl+3) : l'orchestrateur et son équipe (voir plus bas). Leurs travaux apparaissent aussi sur
  le tableau de bord.
- **Designer** (Ctrl+4) : conçoit un projet et son équipe d'agents à partir d'une description (voir plus bas).
- **Comptes** (Ctrl+5) : comptes d'IA, budgets, abonnements et routage automatique (voir plus bas).

### Palette de commandes et mode simplifié
- **Palette** (Ctrl+K, Cmd+K sous macOS) : tapez quelques lettres pour retrouver une commande, un projet ou une
  discussion. Elle propose aussi de poser la question à Claude ou de déléguer le travail (texte prérempli, rien
  n'est envoyé sans vous).
- **Mode simplifié** : un choix par écran, réponses numérotées, tout au clavier, grands caractères. Désactivé par
  défaut ; il s'active dans Configuration › Apparence, le menu Affichage ou la palette. Pour revenir : Accueil ›
  « Régler » › « Revenir à l'interface complète ».

### Comptes d'IA : plusieurs fournisseurs, routage automatique, économie
Inspiré de [free-claude-code](https://github.com/alishahryar1/free-claude-code). Claude Code reste le moteur ;
ClaudeDesk change seulement le compte qui lui répond, conversation par conversation :
- **Plusieurs comptes**, sur plusieurs fournisseurs : votre compte Claude, d'autres abonnements Claude (jeton
  `claude setup-token`) ou clés API, offres **gratuites** (NVIDIA NIM, Groq, Cerebras, Gemini, OpenRouter,
  GitHub Models), modèles **locaux** (llama.cpp, Ollama, LM Studio), fournisseurs **payants** bon marché (DeepSeek,
  GLM, Kimi, MiniMax) ou un service compatible OpenAI / Anthropic de votre choix. Plusieurs comptes d'un même
  fournisseur cumulent leurs quotas.
- Une **passerelle locale** (127.0.0.1, jeton secret) traduit l'API de Claude vers celle du fournisseur, flux et
  appels d'outils compris, et bascule sur le compte suivant en cas de refus ; si plus aucun ne répond, le message
  repart sur Claude.
- **Routage** : *Claude seulement*, *Économie* (récaps et tâches simples sur les gratuits) ou *Économie max*.
  L'orchestrateur choisit aussi un compte par tâche (`voie=gratuit`, `voie=<compte>`), quel que soit le mode de routage. Un **projet confidentiel**
  ne part jamais vers une offre qui peut entraîner ses modèles.
- **Usage et budgets** de chaque compte (débit, quotas du jour, budget mensuel des comptes payants, pauses),
  **économie du mois** (ce que le travail fait ailleurs aurait coûté sur Claude), **abonnements** (prix, échéances,
  valeur tirée). Clés chiffrées sur le PC, jamais transmises à Claude Code. Détails : `docs/multi-fournisseurs/00-spec.md`.

### Usage en direct (équivalent de `/usage`)
- Limites du forfait : fenêtre de 5 h et semaine, % utilisé, heure de réinitialisation,
  historique sur 24 h (heures locales, session en cours surlignée, détail au survol). Mis à jour à chaque
  réponse (événements `rate_limit_event` du CLI) ; bouton **Actualiser** = commande locale `/usage` du CLI
  (`claude -p "/usage"` → `usage_report.rate_limits`) : aucun appel au modèle, donc gratuite, et elle répond
  même quand la limite est atteinte. Une date de réinitialisation dépassée s'affiche « réinitialisée » (0 %).
- **Actualisation automatique** (Configuration › Application) : au lancement si la mesure date de plus de 1 min,
  puis si elle date de plus de 5 min (fenêtre regardée, aucune session au travail), et dès qu'une limite s'est
  réinitialisée — au plus une fois par minute.
- Conversation active : coût équivalent API, jetons (dont cache), tours, temps API,
  **remplissage de la fenêtre de contexte**, coût par tour, tâches de Claude, serveurs MCP.

### Configuration (menu Configuration ou Ctrl+,)
- **Modèle** (liste fournie par le CLI), modèle de secours, **effort** (low → max), style de sortie.
- **Mode** de permission (Normal, Accepter les modifs, Auto, Plan, Ne pas demander, Sans permissions).
- **Outils** : disponibles / toujours autorisés / interdits, règles fines (`Bash(git *)`…).
- **Prompt système** : ajouter ou remplacer, modèles réutilisables, aperçu de la mémoire du projet injectée.
- **Avancé** : dossiers supplémentaires (`--add-dir`), budget max, options libres.
- **Application** : chemin de Claude Code, dossier des projets, thème, taille du texte…

Le modèle et le mode changent **à chaud**. Les autres réglages relancent la session en
arrière-plan avec `--resume` : l'historique est conservé.

### Graphismes et fluidité (Configuration › Graphismes)
- **Mode d'énergie** (aussi dans *Affichage › Mode d'énergie*), en un clic :
  - **Automatique** (défaut) : Performance sur secteur, Économie dès que le portable passe sur batterie
    (les deux réglables) ; une notification signale chaque bascule.
  - **Performance** : rendu continu à la fréquence de l'écran, toutes les animations.
  - **Équilibré** : ne redessine que s'il se passe quelque chose, 30 i/s en arrière-plan.
  - **Économie de batterie** : 30 i/s maximum, 10 i/s en arrière-plan ou fenêtre réduite, sans animations ni
    halos, rendu au repos (≈ 6 i/s quand rien ne bouge).
  Modifier un réglage de détail fait passer en **Personnalisé**. La barre d'état rappelle le mode économe.
- **Cadence** : synchronisée sur l'écran (VSync, défaut), limite personnalisée (30 → 480 i/s) ou illimitée.
  L'interface est redessinée en continu : les animations restent fluides même au repos (mode économie
  d'énergie optionnel, et 30 i/s en arrière-plan si souhaité). Une image coûte ~0,5 ms (≈ 2 000 i/s en illimité).
- **Animations** : défilement fluide (molette, Page préc./suiv., Début/Fin), apparition des messages en fondu,
  fondu entre les pages, barres d'usage qui se remplissent en douceur, indicateur d'activité en arc,
  curseur de rédaction pulsé, notifications qui glissent, halos lumineux sur les cartes actives et pendant la
  visite guidée. Vitesse réglable, tout désactivable.
- **Polices** : IBM Plex Sans pour l'interface (ou Noto Sans, Inter) et JetBrains Mono pour le code, fournies avec
  l'application (licence SIL OFL, `assets/fonts`), rendues avec leur propre hinting pour rester nettes ; la police du
  système et l'épaisseur du texte restent au choix (Configuration › Application).
- **Qualité** : texte rendu par **FreeType** (net, emoji en couleur, vraie police italique), courbes et coins
  arrondis haute définition.
- **Processeur graphique** : moteur de rendu au choix (Direct3D 12 / 11, Vulkan, OpenGL, SDL GPU, logiciel),
  relance automatique ; la carte graphique dédiée est demandée sur les portables hybrides. Compteur
  d'images/seconde optionnel dans la barre d'état.

### Pour tous les projets, pas seulement le code
ClaudeDesk sert aussi bien à un développeur qu'à quelqu'un qui organise des idées, analyse des données ou rédige un
audit. L'accueil propose deux entrées : **« Une question ? »** (Claude répond aussitôt, dans une conversation) et
**« Démarrer un projet »**, par type :

| Type | Livrable | Méthode de Claude |
|---|---|---|
| Idées et concept | documents structurés : options, décisions, plan | recherche, rédaction, relecture critique |
| Analyse de données | chiffres vérifiés, graphiques, rapport | scripts Python reproductibles, données d'origine jamais modifiées |
| Rapport, audit ou étude | document sourcé (Word/PDF) | plan validé d'abord, sources pour chaque fait, relecture croisée |
| Logiciel ou application | programme testé | build, tests, captures |
| Projet hybride | documents + réalisation | conception d'abord, puis réalisation |
| Laisser Claude choisir | selon le projet | Claude détermine le type |

Le type règle le **Designer** (équipe adaptée), l'**orchestrateur** (découpage, vérifications, livrables), les consignes
des agents, la mémoire injectée dans les conversations du projet et le vocabulaire de l'interface (« dossier du
projet » plutôt que « dépôt »…). Il se change dans l'Inspecteur du projet. Les actions de Claude s'affichent en clair
(« Lecture », « Modification », « Commande », « Recherche web »…), et les autorisations aussi (« Claude demande
l'autorisation de modifier un fichier »).

### Projets : projets › thèmes › conversations
Le panneau **Projets** montre une **vraie arborescence de dossiers** (par défaut `Documents\ClaudeDesk`) :

```
ClaudeDesk\
  Platformer2D\                  ← projet (dossier de travail : C:\Dev\Platformer2D)
    _dossier.json                ← notes + synthèse du projet
    Architecture du moteur [1a2b3c4d].conv.json   ← échange sur le projet en général
    Code\                        ← thème
      _dossier.json
      Physique\                  ← sous-thème
        Collisions pentes [5e6f7a8b].conv.json
    Infra\
    Docs\
  Divers\                        ← conversations rapides hors projet
  .corbeille\                    ← éléments supprimés
```

Chaque élément a son **icône**, comme dans l'explorateur de VS Code (légende : bouton **?** du panneau) : projet
(dossier orange), thème (dossier jaune), **agent** (robot : thème d'un projet orchestré), **orchestrateur**,
conversation (bulle ; un point orange quand Claude travaille), fichiers (couleur selon le type : code, données,
image, document).
- **Dossier de travail** : sous chaque projet, l'explorateur du code (dossiers lourds comme `.git` ou
  `node_modules` masqués) ; double-clic pour ouvrir un fichier, clic droit pour le **joindre à la conversation**,
  aperçu des fichiers texte dans l'inspecteur.
- **Fichiers de référence** : clic droit sur un dossier › *Ajouter des fichiers…*, ou glisser-déposer depuis
  l'Explorateur sur un projet ou un thème. Ils sont copiés dans le dossier, et leur chemin est donné à Claude dans
  les nouvelles conversations du dossier (« Documents de référence »).

- Chaque conversation enregistre son transcript, ses stats, son **récap** et l'identifiant
  de session Claude Code. **Reprendre** = votre prochain message continue la session (`--resume`).
- **Récap** (bouton, Ctrl+Maj+R, ou automatique à la fermeture) : objectif, ce qui a été fait,
  décisions, fichiers, reste à faire — généré par Haiku.
- **Synthèse de dossier** : condense les récaps d'un thème ; les récaps manquants ou périmés sont
  d'abord générés (3 en parallèle), l'inspecteur affiche « récaps x / n ».
- **Contexte injecté** : une nouvelle conversation reçoit dans son prompt système les notes et
  synthèses du projet et des thèmes parents, plus les récaps des échanges précédents du dossier.
  « ↻ Repartir du récap » (en-tête de conversation ou Inspecteur) génère le récap s'il manque, ouvre une
  conversation neuve, légère mais informée, avec les mêmes réglages, et range l'ancienne en « Terminée ».
  Sur la discussion de l'orchestrateur, le cerveau suit la nouvelle conversation (rappel de l'objectif inclus).
- Glisser-déposer pour ranger une conversation, statuts (Idée, En cours, Bloqué, Terminé),
  épingles, recherche dans les titres et récaps.
- **Importer** (Fichier › Importer…, panneau Projets ou accueil) : une seule fenêtre, qui demande d'abord ce que vous reprenez.
  - *Des discussions de Claude* : application Claude (onglet Code) et terminal, lues dans `~/.claude/projects`.
  - *Des conversations de claude.ai* : l'archive de l'export officiel (Réglages › Confidentialité).
  - *Un projet ClaudeDesk* : l'archive faite par « Exporter un projet » sur un autre ordinateur.

  Une archive glissée sur la fenêtre est reconnue toute seule. Les discussions vont au choix **dans un dossier existant**
  (celles du poste se reprennent telles quelles, sans doublon) ou **dans un projet avec son historique** : ClaudeDesk y range
  tout, mémoire comprise, fait rédiger un `HISTORIQUE.md` (état actuel, reste à faire, décisions, chronologie, façon de
  travailler), puis propose par le Designer l'équipe d'agents qui continue. Rien n'est créé sans votre accord. Export en
  fichiers Markdown lisibles. Relancer l'import n'ajoute que le nouveau ; ensuite : clic droit sur le projet ›
  Historique du projet….
- **Changer de machine** (Fichier › Exporter un projet, ou menu du projet › « Exporter le projet… ») :
  une archive `.zip` emporte le projet (thèmes, conversations, agents, état de l'orchestrateur), les
  fichiers du dossier de travail — ceux que les agents ont modifiés (outils Edit / Write) avec les
  changements non commités du dépôt, ou tout le dossier, ou rien —, les fichiers modifiés dans les
  worktrees des agents, l'historique de Claude Code (pour reprendre les conversations) et, au choix,
  tout l'historique git (`git bundle`). Sur l'autre machine : Fichier › Importer…, ou
  glisser l'archive sur la fenêtre. Les chemins sont réécrits (Windows ⇄ macOS compris), une
  orchestration en cours arrive en pause, et rien n'est écrasé : un fichier différent, comme
  l'ancien projet remplacé, part d'abord dans la corbeille de Projets.
  Les fichiers trop gros pour l'archive (seuil réglable, 512 Mo par défaut) peuvent partir **par
  git** : ClaudeDesk crée le dépôt s'il n'existe pas et, sans distant, un dépôt GitHub privé ;
  les fichiers sont envoyés par Git LFS sur une branche à part (`claudedesk/transfert`), sans
  toucher vos branches ni votre dossier. À l'import, ils sont récupérés automatiquement.

### Orchestrateur : un objectif mené par vos agents
**Chaque thème d'un projet est un agent**, les notes du dossier décrivent son rôle. Par défaut, un seul agent mène
l'objectif et l'orchestrateur ne se réveille qu'en cas de blocage (« Conduite automatique », plus bas). Ouverture : Ctrl+3,
le bouton de page *Orchestrateur*, ou **Orchestrer…** dans l'inspecteur d'un projet.

Quand il dirige, une conversation **« Orchestrateur »** (le cerveau), à la racine du projet, pilote celles des thèmes :

```
 cerveau ──@@DELEGUER agent | modele=… effort=…──▶ agents (en parallèle, limité)
    ▲                                                  │
    └───── comptes rendus (au fil de l'eau) ◀──────────┘   … jusqu'à @@TERMINE
```

- **Directives** en fin de réponse du cerveau : `@@DELEGUER <agent>` (une tâche, avec modèle et effort),
  `@@HUMAIN` (une question pour vous), `@@ATTENDRE` (attendre les agents encore au travail), `@@TERMINE` (bilan).
- **Conduite automatique** (Exécution › Équipe › « Qui mène l'objectif ») : au départ, ClaudeDesk choisit un agent seul (le plus souvent :
  2 à 6 fois moins cher qu'une équipe dans nos essais, pour la même réussite), ou des lots en parallèle s'ils sont très gros et indépendants. Le choix et
  sa raison sont écrits au journal. Après un objectif flou, ou un gros objectif de code, l'agent relit son travail et corrige ses
  défauts (réglage à côté). Avant un objectif flou, trois questions au plus ; sans réponse en dix minutes, l'agent choisit lui-même. Donnez en une fois les demandes que vous connaissez déjà : c'est le moins cher.
- **Un seul agent** (Exécution › Équipe › « Qui mène l'objectif ») : il mène l'objectif du plan au contrôle final, et
  l'orchestrateur ne se réveille que s'il échoue ou se dit bloqué, puis lui rend la main. Bien moins coûteux pour un travail qui s'enchaîne.
- **Plusieurs orchestrations à la fois**, une par projet : le sélecteur de la page donne l'état de chacune,
  « Arrêter » agit sur celle affichée. Elles partagent la session de 5 h et un plafond commun d'agents simultanés ;
  deux projets sur le même dépôt ne travaillent pas ensemble (lancement refusé, raison affichée).
- **Au fil de l'eau** : le cerveau n'attend pas toute l'équipe. Dès qu'un agent termine alors que d'autres
  travaillent encore (et qu'une place est libre), il reçoit un **compte rendu intermédiaire** et peut relancer
  aussitôt les agents libres ; une tâche confiée à un agent occupé part après la sienne. L'équipe continue
  aussi pendant qu'il réfléchit ou qu'une question vous attend (la réponse lui transmet ce qui a avancé).
  Désactivable : *Réglages avancés › Exécution › Comptes rendus au fil de l'eau*.
- **Équipe évolutive** : quand un besoin durable n'est couvert par aucun agent, le cerveau peut proposer un
  nouvel agent (`@@NOUVEL_AGENT <nom>`, avec « Pourquoi : … » et sa fiche de rôle). **Rien n'est créé sans votre
  accord** : la proposition vous est soumise comme une question (*Créer* / *Ne pas créer* / *Autre* : vos
  précisions, qu'il intègre avant de la soumettre de nouveau). Une fois accepté, l'agent devient un nouveau thème
  du projet, avec sa fiche dans les notes (et vos précisions éventuelles). Pendant que vous décidez, les autres
  agents continuent. Réglages : *Exécution › L'orchestrateur peut proposer de nouveaux agents*, plafond 12 par défaut.
- **Super agents** : un agent de l'équipe peut en diriger d'autres (sa sous-équipe). Le cerveau lui confie une
  *mission* (`@@DELEGUER <super agent>`) ; il la répartit entre ses membres, relit leurs comptes rendus, fait
  corriger, puis rend **un seul** compte rendu de mission. Le cerveau garde un contexte léger et les allers-retours
  se font sur un modèle moyen (Sonnet par défaut) au lieu du sien. Le super agent est en lecture seule, ne prend
  pas de place parmi les agents en parallèle (sa sous-équipe, si), et doit conclure après 8 séries de comptes
  rendus (réglable). Un seul niveau : un super agent ne dirige que des agents ordinaires, chacun n'a qu'un super
  agent. On les définit dans le Designer (« Super agent… » sur la carte d'un agent), dans *Exécution › Super
  agents*, ou le cerveau les propose (`@@NOUVEAU_SUPER_AGENT <nom> | equipe=a, b`) — **toujours avec votre
  accord**. Utiles pour une grande équipe dont un domaine enchaîne beaucoup d'allers-retours ; inutiles pour une
  petite équipe (une conversation et un tour de plus).
- **Budget** — la contrainte principale, toujours un **plafond** (le cerveau optimise : Haiku pour la
  mécanique, Sonnet pour le courant, Opus pour le difficile). Quatre niveaux simples :

  | Niveau | Abonnement (part de ce qui reste dans la session de 5 h) | API | Modèles permis | Agents |
  |---|---|---|---|---|
  | Bas | 25 % | 5 $ | Haiku, Sonnet | 2 |
  | Moyen (défaut) | 50 % | 20 $ | + Opus | 3 |
  | Élevé | 100 % | 60 $ | + Fable | 3 |
  | Max abonnement | sans limite (sessions enchaînées) | 200 $ | tous | 4 |

  Un cinquième choix, **Personnalisé**, se règle avec des barres et des curseurs.
  La part se renouvelle à chaque session de 5 h ; seule la consommation faite pendant que l'équipe travaille
  est comptée. Option **résultat dans le budget** : phase finale à 75 % (« réduis le périmètre plutôt que la
  qualité »), tolérance de +15 % pour finir proprement, puis conclusion obligatoire. Plafonds du compte (5 h et
  hebdomadaire) : pause puis reprise automatique à la réinitialisation. « ↺ Relancer le budget » remet le
  compteur à zéro. *Réglages avancés* : budget détaillé, modèles et efforts autorisés, défauts des agents et
  du cerveau, parallélisme, cycles maximum, modes de permission.
- **Questions** : un bloc `@@HUMAIN` devient un formulaire (questions numérotées séparées, options
  cliquables `- [ ]`, la recommandée présélectionnée, réponses suggérées, « Laisse-le décider », Ctrl+Entrée).
  La barre des tâches clignote.
- **Contexte et cache maîtrisés** (chaque appel d'outil relit tout le contexte ; c'est là que part le quota) :
  avant d'envoyer un message, une conversation est récapitulée puis remplacée par une conversation neuve du
  même thème (qui reçoit la mémoire du projet) si son contexte dépasse **120 k jetons** (seuil en jetons, pas en
  % d'une fenêtre de 1 M), après 6 tâches, si son **cache a expiré** (≈ 1 h sous abonnement : reprendre
  froid réécrirait tout le contexte au prix fort), ou si l'on s'apprête à **changer son modèle ou son effort**
  (le cache est propre au modèle). Idem pour le cerveau, dont le message attend la fin du récap.
  **En fin de phase** (`@@TERMINE`, pause de l'orchestrateur ou du budget jusqu'à la session suivante), les
  conversations de l'équipe sont récapitulées sans être fermées : la mémoire du projet suit le travail fait, et à
  la reprise (cache expiré), une rotation repart aussitôt du récap déjà prêt. Pas lors d'une pause sur le plafond
  du compte. Réglage : *Exécution › Récaps de l'équipe en fin de phase*.
- **Économie** : conversations **allégées** (`--disable-slash-commands`, sans sous-agents ni serveurs MCP :
  contexte fixe d'un agent de 29,7 k à 17,6 k jetons sur E7 Twin, appliqué aux conversations neuves) ;
  le cerveau est en **lecture seule** (Read, Glob, Grep) et délègue tests et builds ; les
  agents reçoivent des consignes d'économie et rendent un compte rendu de 15 lignes, transmis avec ses
  mesures (appels, contexte final, jetons relus/écrits) et tronqué par le début au-delà de 3 000 caractères ;
  **garde-fous** par tâche (150 appels, 250 k de contexte) : l'agent est interrompu et le cerveau redécoupe.
- **Vérification visuelle** (*Exécution*, activée par défaut) : tout changement visible est livré avec une capture
  PNG dans `_captures/` à la racine du dépôt (dossier auto-ignoré par git), que l'agent examine ; le cerveau, même en
  lecture seule, peut l'ouvrir avec Read (~1,5 k jetons par image). **Agents équipés du navigateur** : cochés dans
  *Exécution*, ils reçoivent `--chrome` (outils Claude in Chrome : ouvrir une page, cliquer, console, capture),
  compatible avec les conversations allégées ; marqués « 🌐 navigateur » pour le cerveau.
- **Publication sur GitHub** : quand l'équipe a du travail à publier, ClaudeDesk vous demande « Publier sur
  GitHub ? » et n'envoie qu'avec votre accord (réglage par défaut ; « sans me demander » ou « jamais » au choix).
  C'est ClaudeDesk qui envoie, jamais les agents, et jamais en forçant.
- **La page** : avant le départ, le choix du projet, l'objectif, le budget, l'équipe et « Démarrer ». Une fois lancée,
  une ligne d'en-tête (état, jauge de budget, « Arrêter »), des onglets (équipe, résultats, réglages, journal…) et la
  discussion du cerveau, rendue en cartes (tâches confiées, questions, bilan) : vous pouvez lui écrire. Onglet
  « Bilan ✓ » à la fin.
- **Persistance** : `<projet>/_orchestrateur.json`, rechargé au démarrage ; une orchestration interrompue par
  la fermeture reste en pause jusqu'à *Reprendre* (les tâches interrompues sont renvoyées) ; fermée avec
  « sauvegarder », elle repart seule au lancement suivant.
- **Modes d'économie (slow / ultra low)** : une partie de l'implémentation est confiée à un modèle **local**
  (llama.cpp sur 127.0.0.1), par tâches typées vérifiées (tests figés, build sans avertissement, tests cachés),
  avec escalade vers Claude ; en ultra low, un pilote dose les escalades selon une courbe de consommation du
  forfait (carte « Pilotage »). Guide : `docs/local-modes/02-utilisation.md`.

### Designer : de l'idée à l'équipe d'agents
Page 4 (Ctrl+4, ou *Fichier › Concevoir un projet avec le Designer…*), en quatre étapes :
1. **Décrire** : ce qu'on veut construire ; facultatif : un dossier (existant → Claude lit le code, en lecture
   seule, pour bâtir l'équipe sur l'existant), technologies imposées, contraintes, taille d'équipe, niveau de budget.
2. **Clarifier** (seulement si besoin) : jusqu'à 4 questions de Claude, réponses à cliquer, la recommandée
   présélectionnée ; « Laisser Claude trancher ».
3. **Ajuster** : projet (nom, résumé, pile, conventions), orchestrateur (objectif, jalons ordonnés, budget,
   vérification visuelle) et une carte par agent (nom, mission, modèle/effort conseillés, navigateur, fiche de
   rôle). Tout s'édite à la main ; **Demander un changement** fait affiner par Claude (il garde vos
   modifications) ; **Version précédente** annule une génération. Points bloquants en rouge, conseils en orange.
4. **Créer** : projet + un thème par agent (fiche en notes, mission + modèle conseillé en tête pour le
   résumé vu par l'orchestrateur), fichiers de départ dans le dépôt (`CLAUDE.md`, `docs/PLAN.md`,
   `docs/agents/*.md`, jamais d'écrasement), `_orchestrateur.json` réglé (niveau de budget, objectif + jalons,
   visuel, agents navigateur). Ouvre ensuite la page Orchestrateur ; démarrage immédiat en option.

Le designer est un appel `claude -p` (stream-json, fil d'activité en direct, annulable) en **mode Plan par
défaut** ; modèle (Opus par défaut), effort et mode réglables. Réponse attendue : un bloc JSON (`questions` ou
`design`) ; en mode plan, un plan rendu par ExitPlanMode est aussi accepté. Brouillon persistant :
`designer.json` dans le dossier de données. Moteur testé : `src/claude/Designer` (`tests/test_designer.cpp`).
Test réel : `--design "<description>"` (réglages lus dans le `designer.json` du dossier de données de test) ;
captures : `--panel designer[:questions|:demo|:creer]`, `designer:creer!` crée le projet d'exemple dans
`<espace de test>/../depot-test`.

### Prise en main
- **Premier lancement** : le guide s'ouvre sur sa page *Bienvenue*. **Lancements 2 à 11** : une bulle animée,
  accrochée au menu *Aide*, rappelle où trouver le guide ; elle disparaît au premier clic ailleurs ou sur
  « Non merci ». Ensuite plus rien — sauf *Configuration › Application › Accueil* (revoir l'accueil) ou
  *Réinitialiser les préférences* (conversations conservées).
- **Visite guidée** (Aide › Visite guidée) : 13 étapes qui surlignent chaque zone de l'interface,
  navigation au clavier (← →).
- **Guide de démarrage** (Maj+F1), en deux parties :
  - *Mode d'emploi* : premiers pas, écran, éditeur, suivi de Claude, autorisations, configuration, usage,
    reprise/import, raccourcis ;
  - *Comprendre et bien utiliser* : les fonctionnalités non triviales, expliquées par le problème qu'elles
    résolvent, quand elles servent et quand elles sont inutiles, avec exemples et pièges — les projets
    (pourquoi), organiser un projet, récaps/synthèses/contexte injecté, reprendre ou repartir, travailler en
    parallèle, doser l'autonomie et la réflexion (mode Plan, modes, effort, modèles, prompts), une journée type,
    FAQ. Chaque section a des boutons pour passer à la pratique.
- **Projet exemple** (Aide › Projet exemple) : une mini calculatrice C++ volontairement boguée
  (`%APPDATA%\ClaudeDesk\exemple\mini-calculatrice`) rangée en thèmes (Code › Parseur, Tests, Idées),
  avec 4 conversations pré-enregistrées (outils, diff refusé, liste de tâches, récaps, statuts) et une
  synthèse de dossier. Écrire dans une de ces conversations la poursuit avec le vrai Claude, qui reçoit le
  fil et le contexte du dossier.

## Raccourcis
F1 dans l'application affiche la liste complète.

| Touche | Action |
|---|---|
| Ctrl+N / Ctrl+W | Nouvelle conversation / fermer l'onglet |
| Ctrl+PgSuiv / PgPréc | Onglet suivant / précédent |
| Échap | Interrompre Claude |
| Ctrl+F | Rechercher dans la conversation |
| Ctrl+Maj+M | Dicter dans le champ actif (dictée de macOS ou de Windows) |
| Ctrl+Maj+C | Copier la dernière réponse |
| Ctrl+Maj+R | Générer le récap |
| Ctrl+1 / Ctrl+2 / Ctrl+3 / Ctrl+4 / Ctrl+5 | Cockpit / tableau de bord / orchestrateur / designer / comptes |
| Ctrl+Maj+D | Tableau de bord dans une fenêtre séparée |
| Ctrl+K | Palette de commandes |
| Alt+A / Alt+T / Alt+R | Autoriser / toujours autoriser / refuser une demande |
| Maj+F1 | Guide de démarrage |
| Ctrl+S | Tout enregistrer |
| Ctrl++ / Ctrl+- / Ctrl+molette | Taille du texte |

## Architecture

```
src/
  util/        Strings (UTF-8, base64, dates), Paths (fichiers, %APPDATA%)
  claude/      Process        processus Win32 (Process_posix : macOS) + threads de lecture
               CommandLine    échappement des arguments, détection de claude.exe
               SessionConfig  réglages → options du CLI
               ClaudeSession  protocole stream-json : messages, streaming, outils,
                              permissions (control_request can_use_tool), set_model,
                              set_permission_mode, interrupt, --resume
               Transcript     entrées affichées / sauvegardées, export Markdown
               UsageTracker   limites du forfait, stats par session
               OneShot        appels ponctuels (récaps, actualisation de l'usage)
               History        lecture des sessions de ~/.claude/projects
               Orchestrator   moteur de l'orchestrateur, sans UI : directives, file de
                              tâches, comptes rendus au fil de l'eau, budget, rotation
               Designer       conception projet + équipe : prompts, analyse JSON,
                              validation, fichiers de départ, réglages de l'orchestrateur
  providers/   Catalog, Accounts (comptes, abonnements, politique), Ledger (usage par compte),
               Translate (Messages ⇄ Chat Completions), Gateway (passerelle locale), Router, Hub
  workspace/   Workspace      arborescence des projets sur disque + contexte injecté
               ProjectTransfer export / import d'un projet entre machines (archive .zip, util/Zip)
  app/         App (boucle SDL, actions), AppMenus, Settings
  ui/          ConversationView, PromptEditor, PermissionPanel, UsagePanel,
               ConfigPanel, WorkspacePanel, FeedPage (page 2, tableau de bord), Dashboard (fonctions communes),
               RequestBar (ligne « À vous »), DelegateForm (« Déléguer »), CommandPalette (Ctrl+K),
               StepPage + StepFlows (mode simplifié), DesignerPanel, AccountsPanel,
               OrchestratorPanel (page 3 + AppOrchHost, l'adaptateur moteur ↔ conversations),
               Tutorial (bienvenue, visite, guide, projet exemple), Markdown, Theme, Anim
tests/         doctest : protocole rejoué, arborescence, échappement, utilitaires, orchestrateur
```

Données : `%APPDATA%\ClaudeDesk\` (settings.json, usage.json, layout.ini, prompts\).

Options de lancement (tests, instance isolée) : `--data-dir`, `--workspace`, `--cwd`, `--send "texte"`,
`--panel history|shortcuts|newproject|light|dashboard|detached|guide<N>|welcome|example|gfx|reminder|tour<N>|synthesis`,
`--panel orchestrator[:reglages|:budget|:modeles|:execution|:discussion]`,
`--panel etape:[accueil|projet|ecrire|lecture|options|modele|aide|repondre|confier|retrouver|regler]` (mode
simplifié, sans modifier les réglages), `--panel palette|a-vous|dashboard:deleguer`, `--orchestrate "objectif"` (lance
l'orchestrateur sur le premier projet à thèmes), `--screenshot capture.bmp --after 3 [--nowait]` (la fenêtre
détachée est capturée dans `capture_dash.bmp`).
`--scenario <f.json>` joue des étapes d'orchestration sans souris ; `python3 docs/refonte/banc-multi/banc.py`
(macOS) les enchaîne avec un faux `claude`, sans quota.

Tests unitaires : `cmake --build --preset debug` puis `build/debug/desk_tests.exe` (ou `ctest --preset debug`).
