# ClaudeDesk — consignes pour Claude Code

Interface de bureau pour Claude Code : pilote `claude -p` en stream-json, usage en direct,
panneaux de configuration, mode cowork (projets › thèmes › conversations).
**Ce logiciel est développé depuis lui-même** : la session en cours tourne très probablement
dans `build\release\ClaudeDesk.exe`.

## Pile
C++20 · SDL3 · Dear ImGui (docking 1.92.9b, récupéré par FetchContent) · nlohmann_json ·
doctest · FreeType. Chaîne MSYS2 UCRT64 (gcc, cmake, ninja), presets dans `CMakePresets.json`.
Code, commentaires et textes d'interface en **français**.

## Carte du code
Une ligne par module. **Détail, mises en garde ⚠ et réglages : `docs/architecture.md`** — avant de modifier un module,
y chercher (Grep) sa section et la lire. **Pourquoi d'un choix, incidents passés : `docs/journal.md`** — avant de
revenir sur un comportement qui paraît étrange.
- `src/app` — `App` (boucle, onglets, fenêtres), `AppMenus`, `Settings` (settings.json).
- `src/claude` — `ClaudeSession` (stream-json), `Process`, `Auth`, `ChildEnv` (facturation), `ApiBudget`,
  `UsageTracker`, `OneShot`, `Designer`, `Models`, `CliUpdate`, `Artifacts`.
- `src/claude` (orchestration) — `Orchestrator` (moteur sans UI, directives `@@…`), `SuperAgents`, `Worktrees`, `StopAgents`.
- `src/ui` — panneaux ImGui : `ConversationView`, `WorkspacePanel` (« Projets »), `OrchestratorPanel`, `DesignerPanel`,
  `ReviewPanel` (relecture, commit), `ConversationActions` (dupliquer, revenir), `SchedulePanel`, `FeedPage` (tableau de bord), `StepPage` (mode simplifié), `ResumePanel` (import), `TransferPanel`, `AccountsPanel`, `LoginPanel`, `Preview`, `Dictation`, `Theme`, `Icons`.
- `src/ui/LocalModesPanel.cpp` et classes `Local*` — modes d'économie avec modèle local.
- `src/providers` — comptes d'IA multiples, passerelle locale.
- `src/workspace` — projets sur disque, reprise (`ProjectResume`), types (`ProjectKind`), transfert (`ProjectTransfer`).
- `src/util` — chemins, chaînes, fichiers · `tests/` — doctest (`desk_tests`).
- `outils/` — `versions.py`, `audit_orchestrateur.py`, `verif_windows.py` · `assets/` — polices, icône.

## Compiler et tester
Mettre `C:\msys64\ucrt64\bin` dans le PATH, puis :
```
cmake --build --preset debug      # (cmake --preset debug la première fois)
ctest --preset debug              # ou build/debug/desk_tests.exe
```
`debug.bat build` fait les deux. Toujours compiler + tester après une modification.
Contenus coupés ou écrans figés, toutes tailles : `python3 outils/balayage_ecrans.py` (environ 12 min ; `--ecrans` pour un balayage partiel).
Orchestration de bout en bout sans quota (macOS) : `python3 docs/refonte/banc-multi/banc.py` (faux `claude`).

**macOS** : presets `mac-debug` / `mac-release`, script `./mac.sh [release] [build]`. `Process_posix.cpp` et les branches
`#else` de `_WIN32` ne sont PAS compilés sous Windows : les relire, puis `python3 outils/verif_windows.py` depuis macOS.

## ⚠ Auto-développement : ne pas casser l'outil en cours d'utilisation
- **Ne jamais compiler la Release** (`release.bat`, `release.command`, `cmake --build --preset release`) pendant une
  session : l'exécutable est verrouillé et c'est lui qui fait tourner la conversation.
  Travailler en preset `debug` ; l'utilisateur recompile la Release lui-même après avoir fermé l'appli.
- Ne jamais tuer le processus `ClaudeDesk.exe` en cours.
- Ne jamais lancer une instance de test sur les vraies données (`%APPDATA%\ClaudeDesk`,
  `Documents\ClaudeDesk`).

## Vérification visuelle (instance isolée)
```
build\debug\ClaudeDesk.exe --data-dir <tmp>\data --workspace <tmp>\ws ^
    [--cwd <dossier>] [--panel history|light|dashboard|detached|guide|welcome|example|tour<N>|config[:<onglet>]] ^
    [--size 900x600] [--send "message"] --nowait --screenshot <tmp>\capture.bmp --after 3
```
`--size` réduit la fenêtre pour vérifier les panneaux étroits (helpers `ui::sameLineIfFits`, `ui::fitItemWidth`,
`ui::sideNote` dans `Theme.h` : les boutons passent à la ligne au lieu de sortir du panneau).
Panneaux courants : `--panel projets:sessions`, `orchestrator[:budget|:modeles|:execution|:discussion]`,
`designer[:questions|:demo]`, `config:0`, `login`, `artefacts`. Liste complète : `docs/architecture.md`, « Captures ».
Ne jamais simuler la vraie souris (les clics peuvent tomber sur une autre fenêtre). Une vraie conception (`--design`) se
lance SANS `--nowait`.
La capture ne contient que la fenêtre ; la lire ensuite pour vérifier. Pour tester un vrai
échange à moindre coût : `{"defaultConfig":{"model":"haiku"}}` dans `<tmp>\data\settings.json`.

## Style de l'interface (épuré, à la VS Code)
- Peu de texte à l'écran, le détail dans les infobulles ou replié (`TreeNode` « Détails »). Pas de compteur à 0.
- Survols neutres ; l'orange (`pal.accent`) est réservé à la sélection et à l'action principale.
- Composants communs (`ui/Theme.h`) : `usageBar` (barre fine, valeur À CÔTÉ — jamais par-dessus le remplissage),
  `ringGauge`, `miniRing`, `meterRow`, `levelColor`, `sliderInt`/`sliderFloat` (valeur à droite), `chip` (bouton plat, cadre au survol : actions secondaires),
  `segmented` (choix exclusifs en boutons, à la place des boutons radio), `checkboxWrapped` (libellé qui passe à la
  ligne au lieu d'être coupé), `shortPath`, `helpMarker` (petit « ? » cerclé) ; `ui::fitText` (`Theme.h`, implémenté dans `ui/FitText.h` : raccourcit un texte à une largeur) ; `ui/NarrowFit.h` (libellés raccourcis avec infobulle pour les volets étroits : `fitButton`, `fitChip`, `fitTreeNode`, `fieldLabel`) ; cartes de choix
  `SelectCard`/`drawSelectCard` (ConfigPanel.cpp, modèles et modes). Densité « compacte » : `Settings::compactUi`.
- Rien ne doit déborder d'un panneau étroit : mesurer la place (`ui::sameLineIfFits`, `fitItemWidth`), raccourcir
  (`truncateUtf8` ajoute déjà « … »), ou passer à la ligne. Hauteurs variables mesurées (ex. `oc.quickBarHeight`).

## Pièges connus
- ImGui : `BeginDragDropSource`, `BeginDragDropTarget`, `OpenPopupOnItemClick` portent sur le DERNIER élément dessiné : les
  appeler juste après la ligne, avant tout badge ou texte. Un `Text` n'a pas d'ID → assert (arrêt en Debug, muet en Release).
- ImGui : une fenêtre `NoBringToFrontOnFocus` passe derrière l'hôte du dockspace.
- Pas d'accès disque à chaque image dans un panneau : garder le résultat (`folderState` du Designer : 1 s, `dirCache_`).
- Écrire les scripts (Python, etc.) avec l'outil Write, pas en heredoc bash : les `"\n"` cassent
  les chaînes C++ générées. Dans un script Python qui génère du C++, doubler les antislashs (`'\\\\'`) ou utiliser
  une chaîne brute `r'''…'''`.
- `Process_posix.cpp` et les branches `#else` de `_WIN32` ne sont PAS compilés sous Windows : une erreur n'y apparaît
  qu'au build macOS de la CI. Les relire avec soin après modification.
- Pages plein écran et barre de titre intégrée : lire leur section de `docs/architecture.md` avant d'y toucher.
- ⚠ Ne jamais `remove_all` un dossier qui contient une jonction : retirer le lien d'abord (`fs::remove`).
- ⚠ Les vignettes web (`src/ui/ShellThumb.cpp`) sont rendues SANS réseau : ne pas lever ce blocage.
- ImGui : toute taille de police passée à `AddText` ou `CalcTextSizeA` passe par `ui::fontPx` (taille entière) ; une taille fractionnaire efface des lettres fines dans le rendu logiciel des captures.

## Git
Dépôt public `FogCfan/ClaudeDesk`, branche `main`. `gh.exe` : `"/c/Program Files/GitHub CLI/gh.exe"`
(absent du PATH de bash).
- **Aucun commit, push ou PR sans demande explicite** de l'utilisateur.
- Quand il le demande : il est **seul auteur** — pas de ligne `Co-Authored-By`, pas de mention
  « Generated with Claude Code ». Sinon, lui donner les commandes git à enchaîner.
