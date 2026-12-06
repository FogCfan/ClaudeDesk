# Modes d'économie (slow / ultra low) : utilisation

Les modes **slow** et **ultra low** confient une partie de l'implémentation à un modèle **local** (Qwen3.8-27B servi par
llama.cpp, `C:\llm`) pour économiser le forfait Claude. Le mode **standard** (défaut) ne change rien au fonctionnement
habituel. Plan et choix de conception : `01-plan.md`.

## 1. Prérequis

- Le serveur local : `C:\llm\start-llm.ps1` (127.0.0.1:8080, contexte 32K, 1 slot). ClaudeDesk le démarre lui-même si
  le script est renseigné dans Orchestrateur › Réglages › Économie › « Script de démarrage ». Il n'écoute que sur
  127.0.0.1 ; ClaudeDesk refuse toute autre adresse.
- Le GPU libre : un jeu ouvert fait déborder la VRAM et rend le modèle ~25 fois plus lent (`C:\llm\README.md`).
- Un projet **CMake + CTest** (seul système de build vérifié en v1), avec `cmake` et `ninja` dans le PATH ou dans
  `C:\msys64\ucrt64\bin` (trouvés automatiquement).
- Des tests : le modèle local ne travaille que sur des tâches vérifiables par la machine.

## 2. Choisir le mode

Orchestrateur › Réglages (page simple ou onglet « Économie ») › **Économie de forfait** : Standard | Slow | Ultra low.
Le choix est figé pendant une orchestration. Le Designer propose le même choix (Préférences) pour les projets
logiciels : il prévoit alors un agent de tests, des modules courts et crée `tests/`, `.claudedesk/acceptance/` (gabarit
CMake des tests cachés) et `.gitignore`.

| | Slow | Ultra low |
|---|---|---|
| Qui implémente | Claude, sauf les tâches où le local est rentable | le local d'abord, Claude en escalade |
| Décision | par tâche : taux de réussite local mesuré ≥ seuil (70 %) et ralentissement ≤ ×1,5 (réglable) | chaîne fixe : local ×3 → haiku ×2 → sonnet ×1 → redécoupage par le cerveau |
| Quota | non piloté (plafonds habituels) | **piloté** par une courbe de consommation (§5) |
| Économie attendue | modeste (10–30 %) | la plus forte, plus lent |

## 3. Tâches typées

En mode slow / ultra low, le cerveau reçoit des consignes supplémentaires et émet des **tâches typées** :

```
@@TACHE_LOCALE
{"id": "fixed", "type": "impl_module", "agent": "02 Code",
 "goal": "Implémenter Fixed (section 2 de spec.md) dans src/fixed.cpp",
 "interface": "voir src/fixed.hpp", "write": ["src/fixed.cpp"], "read": ["spec.md", "src/fixed.hpp"],
 "criterion": "test_fixed vert, compilation sans avertissement", "tests": "_fixed",
 "depends_on": ["tests"]}
@@FIN
```

- Types : `impl_function`, `impl_module`, `fix_bug`, `refactor_local`, `write_tests`, `visual_check`.
- `write_tests` va **toujours** à un agent Claude (interfaces + tests visibles + tests cachés). Une tâche
  d'implémentation sans tests préalables est refusée.
- `tests` : expression régulière des noms ctest (visibles et cachés) de la tâche. Sans elle, toute la suite doit passer,
  donc des modules implémentés en parallèle s'empêchent mutuellement de réussir. C'est une **sous-chaîne** : `ring`
  attrape aussi `to_string`, préférer `_ring` (constaté au banc).
- Une tâche refusée (champ manquant, chemin figé, regex invalide…) revient au cerveau avec la raison.

## 4. Vérification (identique pour le local et pour Claude)

Chaque tentative, locale ou Claude (en ultra low), passe par le vérificateur de ClaudeDesk :

1. **Chemins figés** (`tests/` par défaut) : empreintes SHA-256 avant / après ; toute modification = rejet.
2. **Build** CMake, avertissements = erreurs (`-Wall -Wextra`).
3. **Tests unitaires** (`ctest`, filtrés par `tests`).
4. **Tests cachés** (`.claudedesk/acceptance/`, configurés avec `-DPROJECT_DIR=<projet>`) : l'exécutant ne voit que
   le **nom** des tests en échec, jamais leur contenu.
5. Sanitizers si disponibles (sinon « ignoré », signalé).
6. **Relecture** par Claude (haiku par défaut, jamais le modèle local) ; si elle échoue, la tentative est acceptée avec
   une note.

Le cerveau reçoit un compte rendu JSON compact : `{task_id, status, model, attempts, files_changed, diff_stat,
failing_checks, summary}`.

## 5. Pilotage du forfait (ultra low)

Réglages : **plafond visé** (% de la fenêtre de 5 h), **horizon** (jusqu'à la réinitialisation, ou 1 à 4 h), **marge de
sécurité** (3 points), **réserve du cerveau** (5 points), **garde hebdomadaire**.

- Plafond = visé − marge (au-delà : l'orchestration entière se met en pause jusqu'à la réinitialisation).
- Plafond des tâches = plafond − réserve (la moitié de la réserve est libérée sur les 10 derniers % de l'horizon).
- **Courbe** : de l'usage au démarrage jusqu'au plafond des tâches, linéaire sur l'horizon. Sous la courbe, les
  escalades Claude sont permises ; au-dessus, la tâche retente en local (2 tours de plus) puis attend le quota.
- La mesure vient du suivi de ClaudeDesk (`/usage`, gratuit), redemandée quand elle a plus de 5 min. Mesure absente ou
  périmée = mode prudent (aucune escalade).
- Le coût d'une tentative (points de quota) est appris des mesures.

Carte **Pilotage** (onglet de la page Orchestrateur) : barre de consommation avec la courbe (bleu) et le plafond (rouge),
état du pilote et sa raison, serveur local, part locale, tâches typées et leur état, bilan en fin d'orchestration.

## 6. Journal et statistiques

- `<données>/local-modes/attempts.jsonl` : une ligne par tentative (exécutant, type, réussite, durée, jetons).
- Taux de réussite et durées par (exécutant, type) sur les 20 dernières tentatives, complétés au départ par le
  benchmark (`localLlm.benchResults` = `C:\llm\bench\results.json`). Le mode slow s'en sert pour décider.
- Bilan en fin d'orchestration : tentatives, réussites, temps et coût par exécutant, part locale.

## 7. Ligne de commande (tests, démonstrations)

```
build\debug\ClaudeDesk.exe --data-dir <tmp>\data --workspace <tmp>\ws ^
    --orchestrate "<objectif>" --mode ultra_low --target 80 --horizon 2h --budget low ^
    --screenshot <tmp>\fin.bmp --after 5 --max-wait 6000
```

- `--mode slow|ultra_low`, `--target <pct>` (plafond visé ET plafond dur de la fenêtre de 5 h ; toute la part restante
  sous ce plafond est allouée), `--horizon`, `--budget low|medium|high|max`, `--max-wait <s>`.
- `--panel orchestrator:pilotage` / `orchestrator:economie` : captures des panneaux (pilote simulé).
- `--panel usage:mesure` : une mesure `/usage` puis sortie (dans `<data>/usage.json`).
- ⚠ Si `ANTHROPIC_API_KEY` est définie et la facturation sur « auto », les processus Claude passent par la clé API (pas
  de fenêtre de 5 h : le pilote reste prudent). Mettre `"authMode": "subscription"` dans le `settings.json` de test.
- Banc de la voie locale (sans quota Claude) :
  `CLAUDEDESK_LANE_BENCH=C:/llm/bench/lane/template LANE_OUT=<dossier> LANE_CTX=32768 desk_tests.exe -tc="banc de la voie*"`.

## 8. Limites connues

- CMake seulement ; un autre système de build = voie locale inutilisable pour ce projet.
- Un slot GPU : les tâches locales passent une par une (file d'attente).
- Le quota mesuré est celui du compte entier : toute autre conversation Claude (y compris l'assistant qui développe
  ClaudeDesk) compte dans la courbe.
- `visual_check` (B13) n'est pas confié au local (reporté).
