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
| h. isolation par worktrees | réussi | 2 fichiers dans l'`orch/integration` de chaque dépôt, aucun croisé ; 4 vérifications de 4 s à la suite (0,0-4,0 ; 4,1-8,1 ; 8,1-12,1 ; 12,2-16,2) |
| i. limite de 5 h | réussi | `usagePause` ×2, reprise seule 30 s après la réinitialisation, `finished` ×2 ; Gamma, mise en pause à la main, reste `paused` |
| j. autorisations | réussi | une demande par projet, avec sa commande ; après accord à Alpha, Beta attend encore (4,1 s, jusqu'à son propre accord) |
| k. refus d'outil | réussi | un seul `outil_refuse` dans le journal des frictions, outil `Bash`, secret absent du fichier ; échoue si l'on coupe le branchement dans `App.cpp` |

## Résultats du 2026-12-26 (suite complète : 22 réussis, 0 échec, 5 min 46 s)
| Scénario | Résultat | Valeur lue |
|---|---|---|
| q. dépôt en sous-dossier | réussi | 2 tâches commitées et fusionnées dans `projet-parent/depot` ; parent sans `.git` ; échoue sans `repoDir` |
| r. publication | réussi | dépôt nu local : CI verte puis rouge (faux `gh`) dites une fois au cerveau ; envoi refusé, raison dans la carte |
| s. message glissé | réussi | un avertissement « 100 k jetons », un seul `result`, l'agent reprend une tâche ; échoue sans `command_lifecycle` |
| t. `@@ACCES` | réussi | rien avant le clic ; refus transmis ; accord : `Read` du seul fichier en `dontAsk` |
| u. `@@CONSIGNE` | réussi | réglage enregistré, rappelé à 2 conversations neuves ; seule, elle ne fait rien avancer |
| v. compte rendu intermédiaire | réussi | remis dès la fin de l'agent, 12 s avant celle de l'autre, suite `apres=` en attente |

Aucun défaut de l'application relevé par ces scénarios.

À savoir (vu avec h) : une orchestration passe `finished` dès que le cerveau le dit, même si une fusion est encore en
file. La fusion continue ; si l'application est fermée entre-temps, elle reprend à la relance et la vérification est
rejouée (essai fait à part, non rejoué par le banc).

## Limites
- Le faux `claude` répond ce qu'on lui dicte : ni erreur réseau, ni limite hebdomadaire ; le message de limite imite
  celui du CLI, il n'en vient pas.
- Non couverts : conflits de fusion, infobulles, menu « Arrêter », Windows en exécution.
- `gh` et `git` sont enfermés : faux `gh`, `GIT_ALLOW_PROTOCOL=file`, configuration `gh` vide. L'application place devant
  le PATH le premier dossier qui contient `cmake` et `ninja` : le banc y met deux leurres, sinon le vrai `gh` passe.
- t vérifie les droits passés au CLI, pas leur application par le vrai `claude`. Un dossier accordé (`--add-dir`),
  « toujours pour ce projet », « Publier » au clic et les consignes modifiées ou levées ne sont pas joués.
