# Isolation des agents : un worktree git par agent

Origine : audit de l'orchestrateur de Harvest (06/12). Tous les agents travaillaient dans le même arbre :
builds concurrents dans `build/` (cibles des autres en échec, exécutable verrouillé), tests rouges à cause du travail
inachevé d'un autre agent, `git add data/` qui embarquait le travail d'un voisin.

Décisions de l'humain (07/12) :
1. ClaudeDesk avance la branche cible (ex. `main`) lui-même, **seulement quand l'arbre de l'humain est propre**.
2. Chaque fusion est **vérifiée automatiquement** (build + tests correspondants) avant d'être acceptée.
3. Mise au point sur un **projet banc** dédié, observé pour en tirer les correctifs (`docs/worktrees/01-banc.md`).
4. Tous les états d'un agent sont **visibles dans l'interface** (carte de l'agent : attente et sa raison, travail,
   commit, file de fusion, fusion, vérification, conflit, intégré, en attente de `main`…).

## Vue d'ensemble

```
dépôt de l'humain (branche cible, ex. main)          <dépôt>.agents/
  ▲ avance rapide quand l'arbre est propre             _integration/   branche orch/integration (+ son build)
  │                                                    01-zones/       branche orch/01-zones
  └── orch/integration ◄── fusion squash + vérif ◄──── 02-mine/        branche orch/02-mine …
```

- **Worktree par agent**, permanent, à un chemin stable `<parent>/<dépôt>.agents/<agent>` : la conversation de
  l'agent y a son dossier de travail (Claude Code range les sessions par dossier : `--resume` et le cache suivent), et
  son build reste incrémental. Hors du dépôt : un `GLOB_RECURSE` ou un `rg` lancé depuis le dépôt de l'humain ne voit
  pas les copies.
- **Branche d'intégration** `orch/integration`, dans son propre worktree `_integration` : c'est là que les tâches sont
  fusionnées puis vérifiées. On ne touche jamais au dossier de l'humain, sauf pour l'avance rapide de la cible.
- Au début de chaque tâche, la branche de l'agent est **recalée** sur `orch/integration` (`reset --hard`) : chaque
  tâche part de l'état intégré le plus récent et reste petite à fusionner.

## Cycle d'une tâche

| Étape | Ce que fait ClaudeDesk | État affiché |
|---|---|---|
| En file | attend une place, sa tâche précédente, le quota, un récap | « En file » + la raison |
| Préparation | crée le worktree si besoin, ou le recale sur `orch/integration` | « Prépare son worktree » |
| Travail | l'agent travaille dans son worktree (il ne committe pas) | « Au travail » |
| Commit | `git add -A` + commit dans SON worktree (sûr : personne d'autre n'y écrit) | « Enregistre son travail » |
| File de fusion | une fusion à la fois | « En file de fusion (2ᵉ) » |
| Fusion | `git merge --squash orch/<agent>` dans `_integration`, puis commit | « Fusion » |
| Vérification | build + tests (filtre de la tâche, sinon toute la suite) dans `_integration` | « Vérification · 40 s » |
| Intégré | la tâche est rapportée au cerveau | « Intégré » puis « Dans main » |

- **Pas de modification** : tâche terminée sans fusion (« Terminé, aucune modification »).
- **Conflit** : la fusion est annulée (`reset --hard`), l'agent reçoit une tâche de correction (« intègre
  `orch/integration` dans ta branche, résous, vérifie »), puis la tâche repasse par la file. État « Corrige un conflit ».
- **Tests rouges après fusion** : le commit de fusion est retiré (`reset --hard` sur la tête vérifiée), l'agent
  reçoit le résumé des échecs. État « Corrige les tests ».
- Au-delà de 2 renvois, la tâche est rapportée en échec au cerveau ; la branche de l'agent est sauvegardée
  (`orch/rejet/<agent>-<n>`) avant le recalage suivant.
- Le compte rendu n'arrive au cerveau **qu'après l'intégration** : une tâche suivante qui dépend de celle-ci part donc
  de l'état intégré. « Terminée » = « intégrée ou abandonnée ».

## Avance de la branche cible

Quand `orch/integration` est en avance sur la cible :
- arbre de l'humain propre (`git status --porcelain --untracked-files=no` vide) et sur la branche cible →
  `git merge --ff-only orch/integration`, puis `git push` si l'option est cochée ;
- l'humain a committé sur la cible entre-temps → `orch/integration` est rebasée sur la cible (worktree
  `_integration`) ; en cas de conflit, on s'arrête et on le signale (intervention humaine) ;
- sinon on attend, en l'affichant (« main : 3 intégrations en attente — votre arbre a des modifications »).

## Vérification

- Commande personnalisée du projet si elle est renseignée (lancée par le shell, code de sortie 0 = réussite).
- Sinon, projet CMake : `Verifier` des modes locaux (configure, build, `ctest`), sans `-Werror` ni tests cachés ;
  build dans `_integration/.claudedesk/build` (incrémental d'une fusion à l'autre).
- « Tests correspondants » : le cerveau peut ajouter `tests=<regex ctest>` à une délégation ; sinon toute la suite.
- Aucune vérification possible (ni commande, ni CMake) : fusion acceptée, signalée « non vérifiée ».

## Ce que voient le cerveau et les agents

- Agent : « tu travailles dans ton worktree, sur ta branche ; ne committe pas, ne change pas de branche, ne touche
  pas aux autres worktrees ; ClaudeDesk committe, fusionne et vérifie ». Le réglage « Git des agents » ne s'applique
  plus aux agents (ClaudeDesk s'en charge) ; « Commit + push » devient « pousser la cible après l'avance ».
- Cerveau : le fonctionnement ci-dessus, le filtre `tests=`, et l'état intégré (`git log orch/integration`) ;
  compte rendu enrichi d'une ligne **Intégration** (commit, vérification, conflit…).

## Préparation d'un worktree neuf

`IsolationSettings::setupCommand` (champ « Préparation d'un worktree neuf ») : lancée une fois dans chaque worktree
neuf, agents (`runPrepare`, étape 18, drapeau `AgentLane::setupDone` sauvegardé) et `_integration` (`runRepo`,
étape 11), dans le dossier du projet. Pour ce que git ne recrée pas : environnement, liens vers des données ou des
modèles non versionnés, fichiers locaux. En échec : le worktree passe en erreur, la tâche n'est pas envoyée.

## Branches d'expérience

- `@@DELEGUER agent | branche=exp/<sujet>` : la tâche travaille sur `exp/<sujet>` dans le worktree de l'agent —
  créée depuis `orch/integration` si elle n'existe pas, reprise telle quelle sinon (aucun recalage). Nom validé par
  `validTaskBranch` (pas de `orch/…`, ni la cible, ni `..`).
- Fin de tâche : commit sur la branche, **pas de fusion** (`AgentStage::Branched`) ; compte rendu avec une ligne
  **Branche** (commit, « NON fusionné »).
- Tâche suivante sans `branche=` : `checkout -f -B orch/<agent> orch/integration` (retour sur sa branche, recalée).
- Adoption : une tâche normale dont la consigne est `git merge --squash exp/<sujet>` ; elle suit le circuit habituel
  (fusion, vérification, conflits renvoyés à l'agent). Abandon : la branche reste.
- Une branche n'est extraite que dans un worktree à la fois (git) : le cerveau ne la confie pas à deux agents en même
  temps ; sinon la préparation échoue avec un message clair.

## Hors du premier lot

- Agents en lecture seule (relecture) sans worktree.
- Détection précoce des fichiers touchés par deux branches.
