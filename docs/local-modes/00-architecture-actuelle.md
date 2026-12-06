# Modes locaux — B0 : architecture actuelle de ClaudeDesk

État lu le 2026-12-06 sur `main` (c57ecf8), branche de travail `feature/local-modes`. Lecture seule : rien n'a été
modifié dans le code. Build `debug` et `desk_tests` : OK (100 %).

## 0. Projet

- **Langage / dépendances** : C++20, SDL3, Dear ImGui docking (FetchContent), nlohmann_json, FreeType, doctest.
  Chaîne MSYS2 UCRT64 (gcc, cmake ≥ 3.24, ninja) sous Windows, Homebrew sous macOS.
- **Compiler / tester** : `cmake --build --preset debug` puis `ctest --preset debug` (`desk_tests.exe`, doctest).
  Jamais la Release pendant une session (l'exécutable tourne). Vérification visuelle par instance isolée
  (`--data-dir`, `--workspace`, `--panel …`, `--screenshot`), et `--orchestrate "<objectif>"` / `--design "<…>"`
  pour lancer un vrai run sans interface.
- **Configuration** : JSON partout. `settings.json` (préférences globales, `Settings`), `usage.json` (usage),
  `<projet>/_orchestrateur.json` (réglages + état de l'orchestration), `_dossier.json` (projet, thèmes, notes),
  `designer.json` (brouillon du designer).
- **Logs / coûts** : journal de l'orchestrateur (`Orchestrator::log`, dans `_orchestrateur.json`), mesures par tâche
  (`OrchTask` : appels, cache, sortie, coût équivalent API, durée), `SessionStats` par conversation, `ApiLedger` en
  clé API. Pas de journal global par tentative.

## 1. Couches

| Couche | Contenu | Testable sans UI |
|---|---|---|
| `src/claude` (`desk_core`) | protocole stream-json (`ClaudeSession`), processus (`Process`), options CLI (`SessionConfig`), environnement des enfants (`ChildEnv`), modèles (`Models`), usage (`UsageTracker`, `ApiBudget`), orchestrateur (`Orchestrator`), designer (`Designer`), appels ponctuels (`OneShot`) | oui (doctest) |
| `src/workspace` | projets › thèmes › conversations sur disque (`_dossier.json`, `*.conv.json`) | oui |
| `src/app`, `src/ui` | boucle SDL/ImGui, panneaux, `AppOrchHost` (adaptateur orchestrateur ↔ conversations) | non |

Le moteur de l'orchestrateur est de la logique pure : il ne parle au reste de l'appli qu'à travers
`OrchestratorHost` (`Orchestrator.h`). C'est le point d'insertion naturel des modes locaux.

## 2. Comment un agent travaille aujourd'hui

1. Le **cerveau** (une conversation `claude -p`, Opus/medium par défaut, lecture seule) répond par des directives
   `@@DELEGUER <agent> | modele=… effort=…` … `@@FIN` (`parseDirectives`).
2. `Orchestrator::delegate` crée des `OrchTask` ; `dispatch` les envoie (plafond `maxParallel`, un agent = une tâche à
   la fois), après `usageOk` (plafonds 5 h / semaine) et `exhausted` (budget).
3. Modèle et effort : demande du cerveau, sinon défauts, bornés par `clampModel(usableModels(...))` et
   `clampEffort`. Familles connues : haiku, sonnet, opus, fable (`Models.cpp`, `modelTier` 1..4).
4. `AppOrchHost::send` applique mode, modèle (à chaud), effort (relance `--resume`), allègement (`--disable-slash-commands`,
   `--strict-mcp-config`, sans `Agent`/`Task`) puis envoie le message (`taskMessage`) dans la conversation de l'agent.
5. `collectTasks` relève le tour fini, mesure la tâche (appels API, cache lu/écrit, sortie, coût équivalent API),
   applique les garde-fous (`maxCallsPerTask` 150, `taskContextLimit` 250 k → `interrupt`) et transmet au cerveau
   le compte rendu (`finalTurnText` : **Fait / Vérifié / Fichiers / Reste**), tronqué à `reportMaxChars`.
6. Rotation de contexte (`rotationReason`) : seuil en jetons, cache froid, changement de modèle → récap puis
   conversation neuve.

**Accès aux fichiers** : chaque agent est une conversation `claude -p` dont le dossier de travail est celui du thème
ou du projet (`effectiveCwd`) ; il lit et écrit avec les outils de Claude Code (Read, Edit, Write, Bash…), selon le
mode de permission (`workerMode`, « auto » par défaut). Rien ne borne ses écritures à une liste de fichiers, et rien
ne protège les tests : ClaudeDesk relève seulement après coup les fichiers modifiés (`fileEditsSince`).

**Choix du modèle de chaque agent aujourd'hui** : le cerveau l'écrit dans `@@DELEGUER … | modele=… effort=…` (son
prompt lui demande de choisir le plus petit modèle suffisant) ; à défaut `defaultWorkerModel` (Sonnet/medium par
défaut, réglé par le niveau de budget) ; toujours borné par `allowedModels` moins les modèles refusés au compte.

Tout agent est un processus `claude` : il n'existe **aucun client HTTP** dans le code, et **aucune notion de
fournisseur** autre que Claude (les « modèles » sont des alias passés à `--model`).

`ChildEnv::setChildEnvironment` modifie l'environnement de **tous** les processus `claude` lancés ensuite (choix
abonnement / clé API) : on ne peut pas s'en servir pour pointer un seul agent vers `ANTHROPIC_BASE_URL` local.

## 3. Suivi du forfait (le « programme de suivi existant »)

C'est **`claude::UsageTracker`** (`src/claude/UsageTracker.*`), possédé par `App` (`usage_`), enregistré dans
`<data>/usage.json`. Deux sources, aucune ne consomme de quota :

| Source | Où | Quand |
|---|---|---|
| `rate_limit_event` émis par le CLI avec chaque réponse | `App.cpp` : `s.onRateLimit → usage_.onRateLimitEvent` | à chaque tour de n'importe quelle conversation (cerveau, agents, cockpit) |
| commande locale `/usage` (`claude -p "/usage"` en stream-json, `usage_report.rate_limits`) | `App::refreshUsage` (un `OneShot`) | bouton « Mesurer maintenant », au lancement, et `App::autoRefreshUsage` : mesure de plus de 5 min **et** fenêtre au premier plan ou tableau de bord ouvert, ou réinitialisation passée |

Contenu : fenêtres `five_hour`, `seven_day` (+ `seven_day_opus`, `seven_day_sonnet` si présentes), chacune avec
`utilization` (0..1), `resetsAt` (Unix), `status` ; historique d'un point par mesure, gardé 8 jours ; état des
dépassements (`overageStatus`). En mode clé API, `ApiLedger` compte les dollars à la place (une clé ordinaire ne
donne aucun solde).

Utilisation par l'orchestrateur, via `OrchestratorHost::utilization(win)` / `resetsAt(win)` :
- `usageOk` : pause automatique (`UsagePause`) à `usagePause` 0,90 (5 h) ou `weeklyPause` 0,95 (semaine), reprise à
  la réinitialisation ; un refus « 5-hour limit » déclenche aussi `limitReached`.
- `trackUsage` : budget « abonnement » = part (`sessionShare`) de ce qui reste dans la session de 5 h ;
  seule la hausse mesurée pendant que l'équipe travaille lui est attribuée (`windowSpent`), le reste va dans
  `windowBase` ; détection de nouvelle session (`resetsAt` qui change, chute > 20 points).

Limites utiles pour le pacer :
- **granularité** : pourcentages entiers côté `/usage` ; une petite tâche Haiku est invisible → il faudra estimer en
  jetons et étalonner sur plusieurs mesures ;
- **fraîcheur** : sans conversation active et fenêtre en arrière-plan (la nuit), `autoRefreshUsage` ne mesure plus ;
  un mode qui tourne seul devra demander `refreshUsage(true)` lui-même (gratuit, au plus une fois par minute) ;
- **attribution** : la mesure est celle du compte entier (les autres conversations de l'utilisateur comptent).

## 4. Designer

`Designer` produit un `ProjectDesign` (agents avec `model`/`effort`, budget `low|medium|high|max`, objectif, jalons) ;
`applyDesign` le traduit en `OrchestratorSettings` (via `applyBudgetPreset`). Les modèles proposés sont les familles
Claude : aucune place aujourd'hui pour « local » ni pour un mode d'économie.

## 5. Ce qui existe déjà et servira

- Budget en part de la fenêtre de 5 h, plafonds, pauses et reprises automatiques, détection de nouvelle session.
- Mesures par tâche (jetons, coût équivalent API, durée) : base des statistiques de routage.
- Garde-fous par tâche, rotation de contexte, comptes rendus normalisés.
- `Process` (pipes + threads lecteurs, Win32 et POSIX) : réutilisable pour lancer `cmake`/`ctest` en vérification.
- Tests doctest du moteur (`tests/test_orchestrator.cpp`, `test_designer.cpp`…) avec des hôtes factices.

## 6. Ce qui manque pour les modes locaux

| Besoin | Constat |
|---|---|
| Fournisseur « local » (llama-server) | aucune abstraction : tout passe par `claude -p` |
| Client HTTP vers `127.0.0.1:8080` | absent (à écrire : sockets locales, sans TLS, dans un thread) |
| Worker local léger (read_file / list_dir / write_file / run_checks) | absent ; Claude Code complet échoue sur le template de Qwen (mesuré en A5), seul `--bare` passe |
| Vérification déterministe (hachage des chemins figés, tests cachés) | absente : la vérification repose sur le compte rendu de l'agent |
| Revue croisée | absente |
| Ordonnanceur GPU / cycle de vie du serveur | absent (scripts `C:\llm\start-llm.ps1` / `stop-llm.ps1`, état dans `C:\llm\logs\llama-server.state.json`) |
| Pacer de quota (ultra low) | les pauses existent, pas le rythme (consommer au plus près du plafond avant la réinitialisation) |
| Statistiques et routage adaptatif | mesures par tâche présentes mais non agrégées par type de tâche / modèle |

## 7. Contraintes du dépôt (CLAUDE.md)

- Ne jamais compiler la Release, ne jamais tuer `ClaudeDesk.exe`, ne jamais tester sur les vraies données
  (instances isolées `--data-dir` / `--workspace`).
- Interface et commentaires en français, style épuré ; code POSIX (`Process_posix.cpp`, `#else`) relu avec soin.
- Aucun commit, push ou PR sans demande explicite ; l'utilisateur est seul auteur (pas de `Co-Authored-By`).
