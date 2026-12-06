# Modes locaux — B1 : plan adapté à ClaudeDesk

Base : `00-architecture-actuelle.md` et le benchmark de la partie A (`C:\llm\bench\RESULTS.md`).
Statut : **plan validé le 2026-12-06** avec les décisions du §9 (toutes les options recommandées).

## 1. Ce que l'architecture réelle change par rapport à la mission

| Mission | Réalité ClaudeDesk | Adaptation proposée |
|---|---|---|
| B2 « un `base_url` par rôle si ClaudeDesk utilise le SDK » | Pas de SDK : tout passe par des processus `claude -p` ; l'environnement des enfants est global (`ChildEnv`) | Le fournisseur `local` n'est **pas** un `base_url` : c'est un nouvel exécutant (le worker léger de B5) qui parle HTTP à llama-server. Le cerveau reste Claude ; le relecteur est un appel Claude ponctuel (`OneShot`). |
| Rôles orchestrateur / worker / reviewer | Cerveau (conversation Opus en lecture seule) + agents (conversations Claude Code) | Les rôles existent déjà, sauf le relecteur. Le « fournisseur par rôle » devient un **exécutant par tentative** : `local` (worker léger) ou `claude:<modèle>` (conversation d'agent existante). |
| B4 « l'orchestrateur écrit l'interface et les tests » | Le cerveau est en lecture seule (choix d'économie mesuré, `brainReadOnly`) | Il **délègue** l'écriture de l'interface et des tests d'acceptation à un agent Claude (tâche de type `write_tests`), jamais à Qwen. Il ne devient pas écrivain : ce serait plus cher. |
| B5 rapport compact | Les agents Claude rendent un compte rendu en Markdown (**Fait / Vérifié / Fichiers / Reste**) | Le rapport JSON de B5 sert pour **toutes** les tentatives de la voie locale, y compris les escalades Claude. Le cerveau reçoit ce JSON, pas les logs. |
| B6 script PowerShell ou Python | Appli C++ multiplateforme, `Process` déjà présent | Vérificateur **en C++** (`desk_core`), qui lance `cmake`/`ctest` via `Process`. Pas de dépendance Python, testable avec des faux processus. |
| B6 sanitizers | MinGW GCC : non ; clang UCRT64 présent mais ASan non garanti ; pas de MSVC, pas de WSL | Détection à l'exécution. Si rien ne marche, l'étape est **ignorée et signalée** dans le rapport. |
| B9 `max_slowdown` 1,5 | Bench : par appel brut, le local est 3 à 10× plus lent que Haiku (T3 : 98 s contre 10 s) | La durée cloud de référence = **durée réelle des tâches d'agents Claude Code mesurée par ClaudeDesk** (démarrage, lectures, builds : plusieurs minutes), pas un appel d'API nu. Sinon le mode slow n'enverrait presque rien en local. |
| B10 « Opus reviewer / effort réglé par le pacer » | Effort d'une conversation = relance `--resume` (pas de `set_effort`) | L'effort du cerveau ne change qu'**entre deux tours** et seulement si sa conversation est petite (sinon cache perdu) ; le pacer regroupe surtout les comptes rendus (`rollingReports` coupé au-dessus de la courbe). |
| B10 « source : usage_monitor » | `UsageTracker` : `rate_limit_event` + `/usage` gratuit, rafraîchi seulement si fenêtre au premier plan | Le pacer lit `UsageTracker` via l'hôte et **demande** un `/usage` quand sa mesure a plus de 3 min (gratuit, au plus 1/min), même fenêtre en arrière-plan. Il ne lit jamais le quota autrement. |
| B13 visual_check | ClaudeDesk a déjà `visualChecks` (captures PNG relues par Claude) | **Reporté** : à faire seulement si B2–B12 sont validés, comme prévu. |

Conséquence attendue, d'après les mesures A : l'économie viendra surtout de l'**ultra low** et de tâches petites et
testées ; le **slow** économisera peu (10–30 %) et coûtera du temps. Je le dis maintenant plutôt qu'au bilan.

## 2. Nouvelles abstractions (toutes dans `desk_core`, sans UI, testables)

```
                          Orchestrator (existant)
                 @@DELEGUER …  │  @@TACHE_LOCALE {json} (nouveau)
                               ▼
                    LocalLane  (voie locale : file, tentatives, escalade)
          ┌──────────────┬──────────┴──────────┬───────────────┐
     Router/Stats    QuotaPacer           Executors        Verifier → Reviewer
     (B9, B11)       (B10)         local │ claude:<modèle>  (B6)      (B7, OneShot)
                       │              │                     │
                UsageTracker (via hôte)  LocalScheduler (B8) → LocalServer (santé, start_script)
                                         └─ LocalHttp (client HTTP 127.0.0.1, thread)
```

| Fichier (nouveau) | Rôle | Lot |
|---|---|---|
| `src/claude/LocalHttp.{h,cpp}` | client HTTP/1.1 minimal, **127.0.0.1 uniquement**, sans TLS ; requête dans un thread, réponse relevée par `poll()` ; interface abstraite pour les tests | B2 |
| `src/claude/LocalModes.{h,cpp}` | réglages (`LocalLlmSettings`, `VerificationSettings`, `SlowSettings`, `UltraLowSettings`, `PacingSettings`), JSON, types de tâches, rapport B5 (schéma + validation) | B3, B5 |
| `src/claude/LocalWorker.{h,cpp}` | boucle d'agent minimale (chat completions + outils), machine à états pas à pas | B5 |
| `src/claude/Verifier.{h,cpp}` | empreintes SHA-256 des chemins figés, build strict, tests figés, tests cachés, sanitizers si dispo, résumé tronqué | B6 |
| `src/claude/LocalLane.{h,cpp}` | cycle de vie d'une tâche : tentative → vérif → tests cachés → relecture → succès / tentative suivante / escalade / re-découpage | B7, B9, B10 |
| `src/claude/LocalScheduler.{h,cpp}` | file GPU unique (`max_concurrency`), attente estimée, santé et démarrage du serveur, bascule | B8 |
| `src/claude/QuotaPacer.{h,cpp}` | une question : « cloud autorisé pour cette décision, et jusqu'à quel modèle ? » + courbe, réserve, mode prudent, estimation de coût | B10 |
| `src/claude/RoutingStats.{h,cpp}` | journal JSONL des tentatives, taux glissants (20 dernières), calibration depuis `results.json`, rapport de fin de run | B11 |
| `src/ui/LocalModesPanel.cpp` | réglages et état (page Orchestrateur : carte « Pilotage », voie locale, bilan) | B3, B10 |
| `tests/test_local_*.cpp`, `tests/test_pacer.cpp` | tests avec faux serveur, faux suivi, horloge simulée | B14 |

Fichiers existants modifiés (petites touches, derrière `mode != "standard"`) :
`Orchestrator.{h,cpp}` (réglages, directive `@@TACHE_LOCALE`, prompt du cerveau selon le mode, routage dans
`dispatch`, comptes rendus JSON), `OrchestratorPanel.cpp` (`AppOrchHost` : hooks HTTP, processus, `OneShot`,
`refreshUsage`), `App.{h,cpp}` (possède `LocalScheduler`, mesure d'usage forcée pendant un run piloté, options de
ligne de commande), `Settings.{h,cpp}` (`localLlm`), `Designer.{h,cpp}` + `DesignerPanel.cpp` (mode), `Process.cpp`
/ `Process_posix.cpp` (lancement **détaché** de `start_script`, voir risque 4), `CMakeLists.txt`, `CLAUDE.md`.

## 3. Format de configuration (le YAML de la mission, traduit en JSON existant)

Global, dans `settings.json` (un seul serveur local pour tous les projets) :

```json
"localLlm": {
  "model": "qwen3.8-27b", "baseUrl": "http://127.0.0.1:8080", "healthUrl": "http://127.0.0.1:8080/health",
  "startScript": "C:\\llm\\start-llm.ps1", "maxConcurrency": 1, "maxTaskContextTokens": 20000,
  "thinkingBudget": 8000, "benchResults": "C:\\llm\\bench\\results.json"
}
```

Par projet, dans `_orchestrateur.json` → `settings.localModes` (le mode « standard » = comportement actuel, défaut) :

```json
"localModes": {
  "mode": "standard | slow | ultra_low",
  "verification": { "frozenPaths": ["tests/"], "hiddenTestsDir": ".claudedesk/acceptance/",
                    "checks": ["build_werror", "unit_tests", "sanitizers_if_available"] },
  "slow": { "eligibleTaskTypes": "auto", "minLocalSuccessRate": 0.7, "maxSlowdown": 1.5, "localAttempts": 2,
            "reviewer": "haiku", "fallbackIfLocalDown": "default_routing" },
  "ultraLow": {
    "orchestrator": "opus", "workerDefault": "local", "reviewer": "haiku",
    "escalation": [ {"provider": "local", "attempts": 3}, {"model": "haiku", "attempts": 2},
                    {"model": "sonnet", "attempts": 1}, {"action": "replan_by_orchestrator"} ],
    "pacing": { "source": "usage_monitor", "targetUsagePct": 100, "horizon": "until_session_reset",
                "safetyMarginPct": 3, "orchestratorReservePct": 5,
                "onBudgetExhausted": "local_only_then_wait_for_reset", "weeklyLimitGuardPct": null },
    "fallbackIfLocalDown": "haiku" }
}
```

Les identifiants `claude-haiku-5-5`… de la mission deviennent les alias de ClaudeDesk (`haiku`…), comme partout dans
l'appli. **À chaud** : `targetUsagePct`, `horizon`, marge, réserve et garde hebdo se modifient dans la carte
« Pilotage » (effet à la décision suivante). **Au lancement** : mêmes valeurs dans la boîte « Lancer », et pour les
tests/démo `--orchestrate "<objectif>" --mode ultra_low --target 90 --horizon 4h`.

## 4. Lots (ordre des commits)

Chaque lot = 1 à 3 commits, build `debug` + `desk_tests` verts avant chaque commit, modes existants intacts
(les tests actuels doivent passer sans modification).

| # | Lot | Contenu | Tests |
|---|---|---|---|
| 1 | **B3** réglages | `LocalModes.h` : structures, JSON (défauts = mission), intégrées à `OrchestratorSettings` et `Settings` ; mode « standard » par défaut | aller-retour JSON, anciens fichiers relus à l'identique |
| 2 | **B2** client local | `LocalHttp` (Winsock / POSIX), refuse tout hôte ≠ 127.0.0.1/localhost ; `GET /health`, `POST /v1/chat/completions`, `/tokenize` | faux serveur sur port éphémère ; refus d'un hôte distant |
| 3 | **B8** ordonnanceur + serveur | file unique, `max_concurrency`, attente estimée (moyenne glissante par type) ; santé, lancement détaché de `start_script`, délai, bascule `fallbackIfLocalDown` + avertissement | concurrence, file, serveur arrêté → bascule |
| 4 | **B6** vérificateur | SHA-256 des chemins figés avant/après ; `cmake -DCMAKE_COMPILE_WARNING_AS_ERROR=ON` (ou `-Werror` injecté) ; `ctest` ; tests cachés compilés hors de l'arbre du worker contre ses sources ; sanitizers si une chaîne les accepte (sondage d'un mini-programme), sinon « ignoré » ; résumé : erreurs du compilateur dédupliquées + tests en échec, tronqué à ~1 500 jetons | chemin figé modifié → rejet ; résumé ; faux `cmake`/`ctest` |
| 5 | **B5** worker léger | prompt système court (~600 jetons) ; outils `read_file`, `list_dir` (périmètre), `write_file` (fichiers assignés seulement, jamais figés), `run_checks` ; plafond de réflexion par requête (`thinking_budget_tokens`, appris en A), réserve de sortie ; paquet de contexte ≤ `maxTaskContextTokens` compté par `/tokenize` ; rapport JSON B5 validé | conversation scriptée avec faux serveur ; écriture refusée ; schéma du rapport |
| 6 | **B7** relecteur | `OneShot` Haiku sans outils : spec + interface + diff (`git diff` des fichiers de la tâche) → `{"verdict":"approve|request_changes","issues":[…]}` ; `request_changes` = tentative échouée ; **jamais Qwen relit Qwen** (vérifié dans le code) | analyse de la sortie, garde « pas de local en relecteur » |
| 7 | **B4** découpage | prompt du cerveau en mode slow/ultra low : règles B4, tâches typées, directive `@@TACHE_LOCALE` (JSON : id, type, fichiers à écrire, fichiers de contexte, interface, tests figés, critère) ; ordre imposé : tâche `write_tests` (agent Claude) avant toute `impl_*` | analyse de la directive, refus d'une tâche sans critère objectif |
| 8 | **B11** statistiques | `RoutingStats` : JSONL `<data>/local-modes/attempts.jsonl` (mode, type, exécutant, n° de tentative, succès, durée, jetons, coût estimé, usage avant/après) ; calibration initiale depuis `results.json` ; seuil sur les 20 dernières | calibration, bascule d'éligibilité |
| 9 | **B9** mode slow | dans `dispatch` : test d'éligibilité (taux ≥ seuil, paquet ≤ 20K, critère objectif, durée locale + file ≤ 1,5 × durée cloud mesurée, hors chemin critique) → voie locale ; `localAttempts` puis retour au modèle du routage habituel avec résumé de l'échec ; bilan de fin de run | éligibilité, `max_slowdown`, retour au cloud |
| 10 | **B10** pacer + escalade | `QuotaPacer` (courbe linéaire, réserve, marge, sous/sur la courbe, près du plafond, épuisé, fin d'horizon, garde hebdo, mode prudent, coût estimé en % appris des jetons) ; chaîne d'escalade dans `LocalLane` ; effort/regroupement du cerveau ; mesure `/usage` forcée | **simulations** (§5) + chaîne d'escalade |
| 11 | UI | carte « Pilotage » (consommé / courbe / plafond, temps restant, part locale), voie locale (file, tentatives), bilan ; réglages dans la page Orchestrateur | captures `--panel orchestrator:pilotage` en instance isolée |
| 12 | **B12** designer | option de mode (défaut inchangé) ; prompt : rôles mappés, tâches B4 ; fichiers de départ : `tests/`, `.claudedesk/acceptance/CMakeLists.txt` (tests cachés compilés contre les sources), `.gitignore` | conception d'exemple, fichiers générés |
| 13 | **B14** démo | dossier jetable, spec T2 ; slow, puis ultra low (plafond = usage actuel + 5 %), puis standard si le budget le permet ; `03-demo.md` | — |
| 14 | **B15** doc | `02-utilisation.md`, mise à jour de `CLAUDE.md` et du README | — |
| — | B13 | seulement après validation de 1–14 | — |

## 5. Simulations du pacer (tests automatiques, horloge et suivi factices)

1. Activation à 60 % après 1 h de session, plafond 100 %, horizon 4 h → arrivée entre 95 et 100 %, jamais au-dessus.
2. Pic soudain (+15 points en 10 min, consommation extérieure) → tout en local, puis retour sur la courbe.
3. Plafond et durée personnalisés : 85 % en 2 h.
4. Suivi indisponible (mesures périmées, `/usage` en échec) → mode prudent : local seulement + réserve du cerveau, avertissement.
5. (en plus) granularité de 1 point et mesures dans le désordre : pas d'oscillation.

## 6. Démonstration et budget

- Instance **isolée** (`--data-dir` / `--workspace` temporaires, build `debug`), jamais les vraies données.
- Abonnement : le cerveau Opus et les escalades consomment **ton forfait**. Plafond de la démo : **5 % de la session**
  au total (ultra low : usage actuel + 5 %) ; si une clé API est utilisée à la place : **5 $**. Je m'arrête avant.
- Le GPU doit être libre (vérification des applis comme pour T5/T6).

## 7. Risques

1. **Peu de tâches éligibles en slow** : avec 1,5× de ralentissement maximal, seules les petites tâches testées
   passent. Économie attendue modeste (10–30 %). Réglage honnête plutôt que résultat gonflé.
2. **Coût des tests écrits par Claude** : en ultra low, le cerveau + l'écriture des tests + la relecture peuvent
   représenter 30–50 % de la consommation d'un run ; l'économie plafonne autour de 45–65 %.
3. **Mesure du quota** : pourcentages entiers, consommation des autres conversations comptée → estimation des coûts
   par tâche bruitée ; le pacer garde une marge et apprend sur plusieurs tâches.
4. **Lancement de llama-server depuis ClaudeDesk** : il hérite des tubes de `Process` (blocage vu en A sur le
   harnais Python). Lancement détaché sans héritage de handles, à écrire pour Win32 et POSIX.
5. **Robustesse des appels d'outils de Qwen** (JSON des arguments, fichiers entiers réécrits) : limites strictes,
   arguments validés, tentative comptée en échec si le protocole casse.
6. **Sanitizers** probablement indisponibles ici (pas de MSVC ni de WSL ; ASan sous clang UCRT64 à sonder).
7. **Projets non CMake** : le vérificateur v1 ne gère que CMake (+ ctest) ; un autre système = voie locale désactivée
   pour ce projet, avec un message clair.
8. **Auto-développement** : pas de build Release pendant que tu utilises ClaudeDesk ; tu recompiles toi-même.

## 8. Estimation

~5 000 lignes (≈ 3 700 de code + 1 300 de tests) : client HTTP 300, worker 550, vérificateur 550, voie locale +
escalade 600, ordonnanceur/serveur 300, pacer 350, statistiques 300, intégration orchestrateur 400, designer 200,
UI 600. Plusieurs sessions de travail ; démo réelle ≈ 1–2 h de calcul local.

## 9. Décisions (prises le 2026-12-06)

Réponses : 1. un commit par lot (utilisateur seul auteur, sans push) ; 2. référence = tâches d'agents réelles ;
3. tests écrits par un agent Claude délégué ; 4. vérificateur en C++.

Questions posées :

1. **Commits** : `CLAUDE.md` interdit tout commit sans demande explicite ; la mission demande « petits commits » sur
   `feature/local-modes`. Confirmes-tu que je committe à chaque lot (toi seul auteur, sans `Co-Authored-By`, sans push) ?
2. **Référence du `max_slowdown`** : durée réelle des tâches d'agents Claude Code mesurée par ClaudeDesk (recommandé),
   ou appel d'API nu comme dans le benchmark (le slow n'enverrait alors quasiment rien en local) ?
3. **Interface et tests d'acceptation** écrits par un agent Claude délégué (recommandé, cerveau toujours en lecture
   seule), ou cerveau autorisé à écrire dans `tests/` et `.claudedesk/` uniquement ?
4. **Vérificateur en C++** dans ClaudeDesk (recommandé, sans Python), ou script Python séparé ?
