# Banc de l'isolation des agents

Projet banc : `docs/worktrees/banc/creer_banc.py` crée de zéro un petit dépôt C++20/CMake/CTest sans dépendance
(CLI `banc`, mini cadre de tests) et un environnement ClaudeDesk isolé : projet « Banc worktrees », trois agents
(01 Texte, 02 Nombres, 03 Dates), orchestration réglée (isolation activée, agents haiku, cerveau sonnet, 35 % de la
session). Les trois modules sont indépendants, mais **trois fichiers sont partagés exprès** — `src/commandes.cpp`
(table des commandes), `tests/CMakeLists.txt`, `README.md` — pour provoquer des conflits réalistes.

```
python docs/worktrees/banc/creer_banc.py --force [--depot C:/Dev/BancWorktrees] [--env <dossier>]
build\debug\ClaudeDesk.exe --data-dir <env>\data --workspace <env>\ws --orchestrate -
```

## Passage 1 (07/12) — le mécanisme tient, deux défauts

Déroulé (≈ 3 min, 0,24 $ équivalent API, 4 % de la fenêtre de 5 h) :
- cycle 1 : 3 tâches en parallèle, 3 worktrees créés ; 01 intégré (1/1 test, filtre `texte`) puis `main` avancée ;
- 03 et 02 : **conflit** sur les trois fichiers partagés → correction renvoyée à chaque agent, puis intégrés ;
  02 a dû corriger **deux fois** (03 intégré pendant sa première correction) — limite de 2 atteinte de justesse ;
- `main` avancée seule après chaque intégration (arbre propre) ; résultat final : 3 modules, ctest vert, CLI complète.

Défauts observés, corrigés :
1. **Dossiers de build committés.** La consigne « donne à chaque agent son dossier de build » (utile en arbre partagé)
   a fait créer `build-dates/`, `build-nombres/` ; non ignorés, ils ont été committés par `git add -A`, fusionnés dans
   `main`, et le cerveau a dû consacrer un cycle à les retirer.
   → consigne retirée en isolation (chaque worktree a son `build/`) ; l'agent est prié de compiler dans le dossier
   habituel ; ClaudeDesk repère tout dossier de build ajouté (`CMakeCache.txt`, `CMakeFiles/`, `.ninja_log`), le
   retire du commit et l'ajoute à `info/exclude` (+ `build-*/`, `cmake-build-*/` d'office).
2. **Titres de commit illisibles** (« 03 Dates : Contexte : projet C++20/CMake/… ») → titre tiré de la ligne
   **Fait** du compte rendu de l'agent, sinon de la tâche sans son « Contexte : ».
3. **Conflits d'ajouts coûteux** : les trois conflits étaient des ajouts au même endroit d'une liste partagée ; chacun
   coûtait un tour d'agent. → fusion « union » tentée d'abord, **seulement si chaque bloc de conflit est un ajout pur
   des deux côtés** (marqueurs diff3, base vide), puis vérification ; échec → conflit renvoyé à l'agent comme avant.
   (Union sur des lignes *modifiées* garderait les deux versions : refusé — vu dans les tests.)

## Passage 2 (07/12) — corrections 1 et 2 validées

≈ 3 min, 0,16 $ équivalent API, 2 % de la fenêtre. Aucun dossier de build committé (`info/exclude` : `.claudedesk/`,
`build-*/`, `cmake-build-*/`), titres de commit lisibles (« 02 Nombres : module nombres en C++20 (est_premier, … »).
Aucun conflit : le cerveau (sonnet), voyant les fichiers partagés dans les notes des agents, les a **interdits** au
cycle 1 (chaque module expose `commandes_<module>()`) puis a confié l'assemblage à un seul agent au cycle 2. Stratégie
valable, mais elle coûte un cycle et laisse les tests des modules hors de ctest jusqu'à l'assemblage (vérifications
d'intégration à « 1/1 tests » au cycle 1).

L'interface montre bien les états : carte « Intégré dans « main » · commit d056d760 · 4/4 tests », ligne
« Intégration : « main » à jour ». Les états intermédiaires (file, fusion, vérification) durent moins d'une seconde
sur ce banc : trop courts pour une capture toutes les 15 s ; couverts par les tests de `agentView`.

## Passage 3 (07/12, `--conflits`) — fusion union validée

`creer_banc.py --conflits` impose que chaque agent écrive lui-même dans les trois fichiers partagés. Résultat : 01
intégré, puis 02 et 03 en conflit sur les trois fichiers — **résolus tous les deux par fusion union**, vérifiés,
intégrés, sans aucun tour d'agent (contre 3 corrections au passage 1). `main` finale : build propre, 4/4 tests, CLI
complète, table des commandes correctement concaténée.

Défaut observé, corrigé : la vérification après union utilisait le filtre de la tâche (« 1/1 tests (filtre
« nombres ») ») alors que l'union touche, par définition, des fichiers partagés. → après une union, **suite complète**.

## Bilan

| | passage 1 | passage 2 | passage 3 (`--conflits`) |
|---|---|---|---|
| conflits | 3 (02 deux fois) | 0 (évités par le cerveau) | 2 |
| tours d'agent pour conflits | 3 | 0 | 0 (union) |
| dossiers de build committés | 2 | 0 | 0 |
| cycles du cerveau | 2 | 3 | 2 |
| `main` finale verte | oui | oui | oui |

Reste ouvert (pas vu sur le banc) : conflit de *modifications* (union refusée → renvoi à l'agent, couvert par les
tests), arbre de l'humain sale pendant l'orchestration (couvert par les tests réels de `test_worktrees.cpp`), projets
sans CMake (commande de vérification à saisir dans les réglages).
