# Journal

Retours datés, incidents et mesures. Les règles qui en découlent sont dans `docs/architecture.md` : ce fichier
sert à comprendre pourquoi, avant de revenir sur un choix.

## 2026-12-23 — conversation de l'orchestrateur « introuvable »

`_orchestrateur.json` avait un `brainConvId` vide alors que les conversations étaient sur le disque (origine du vidage non
reproduite ; seul le repli de `loadOrchestrator` pouvait écrire un identifiant vide). Un identifiant vide n'était jamais
réparé, et chaque « Reprendre » retombait en pause. D'où la règle : le chargement répare aussi l'identifiant vide et ne
l'efface jamais ; `Orchestrator::resume` ouvre une conversation neuve (rappel et plan de reprise compris) s'il n'y en a plus.

## 2026-12-22 — consignes allégées

`CLAUDE.md`, relu à chaque conversation, pesait 39544 octets. Il ne garde que les règles communes ; le détail par
module est passé dans `docs/architecture.md`, l'historique ici.

## 2026-12-21 — retours de l'audit d'AIDGE

Ajouts : `apres=<agent>`, `ressource=<nom>`, `@@CERVEAU`, `brainExtraDirs`, « produit propre » (`cleanProduct`),
`noAttribution`, relance des comptes rendus vides (`retryEmptyReport`), preuve absente signalée (`reportHasProof`),
alerte `contextFilesNote`, état des tâches `doneLog_`. Détail : « Suites conditionnelles, ressources, produit propre ».

## 2026-12-19 — récap servi ailleurs, orchestration bloquée

Incident: NVIDIA NIM muet 5 min a bloqué l'orchestration d'AIDGE. Depuis, un récap attendu par une rotation de contexte ou du cerveau est toujours demandé à Claude
(« src/providers »).

## 2026-12-17 — retours de l'orchestrateur d'AIDGE

Ajouts : liste exacte de `brainReadCommands()` reprise dans le prompt, lecture des worktrees par le cerveau,
réservations `fichiers=`, alerte de concurrence restreinte, tâches de fond.

## Incidents non datés

### Usage figé sans erreur (CLI 2.1.232, pas d'événement `usage_report` ; repli : `onUsageText`)

Sans ce repli, l'actualisation
tournait sans jamais rien mettre à jour, et EN SILENCE (le chemin automatique passe `silent`) : l'usage restait figé des
heures.

### Budget nul sur une fenêtre expirée

`AppOrchHost::utilization` prenait la valeur brute — l'orchestrateur se croyait à 90 % d'une fenêtre expirée depuis
la veille et n'allouait plus aucun budget, pendant que le panneau affichait 0 %. D'où la règle : lire `RateWindow::current(now)`.
