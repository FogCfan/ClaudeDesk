# Essai de bout en bout : plusieurs orchestrations

`python3 docs/refonte/banc-multi/banc.py` (macOS, après `cmake --build --preset mac-debug`). Vraie application, faux
`claude` : aucun quota, aucune donnée réelle, aucune souris. Capture : `banc.py --capture <f.png>`.

## Résultats du 2026-12-23
| Scénario | Résultat | Valeur lue |
|---|---|---|
| a. deux à la fois | réussi | les deux `finished`, 2+2 tâches finies, agents des deux projets ensemble 3,0 s |
| b. question d'un côté | réussi | Beta `finished` alors qu'Alpha a `questions=1` ; réponse dans `qaHistory` d'Alpha seul |
| c. même dépôt | réussi | refus « Alpha travaille déjà dans ce dépôt. […] » ; Gamma sans tâche |
| d. « sauvegarder » puis relance | réussi | `paused` + `resumeOnLaunch` ×2, `openOrchestrations`=2 ; reprise sans clic, `finished` ×2 |
| e. « laisser finir » | réussi | sortie seule (code 0), 3 tâches parties = 3 finies ; `paused` ×2 |
| f. arrêt forcé puis relance | réussi | tuée en `working` ×2 ; relues `paused` avec raison ; *Reprendre* mène à `finished` ×2 |
| g. budget « Personnalisé » | réussi | `sessionShare` 0,35, `usagePause` 0,8, `maxCycles` 7, `maxParallel` 2 |

Aucun défaut de l'application relevé par ces scénarios.

## Limites
- Le faux `claude` répond ce qu'on lui dicte : ni erreur réseau, ni limite d'usage, ni autorisation demandée.
- Non couverts : isolation par worktrees, clics, infobulles, menu « Arrêter », Windows en exécution.
