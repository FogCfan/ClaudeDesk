# Architecture : détail par module

Comportements vérifiés, mises en garde ⚠ et réglages, rangés par dossier. Chercher par Grep un titre (`^## `, `^### `),
une classe ou une fonction ; inutile de tout lire. Consignes communes : `CLAUDE.md`. Historique : `docs/journal.md`.

## src/app — application et réglages

`src/app` — `App` (boucle, onglets, fenêtres), `AppMenus`, `Settings` (settings.json ; préréglages d'énergie
`applyEnergyPreset` / `energyPresetMatches`, mode automatique selon `SDL_GetPowerInfo` dans `App::tickEnergy`)

## src/claude — sessions, processus, comptes, usage

### ClaudeSession, Process, CommandLine, SessionConfig, Auth

`src/claude` — `ClaudeSession` (protocole stream-json), `Process`, `CommandLine`,
`SessionConfig`, `Auth` (connexion : `isAuthErrorText`, `claude auth status --json` → `AuthChecker`).

### ChildEnv — facturation abonnement ou clé API

`ChildEnv` (facturation abonnement / clé API : `Settings::authMode` "auto"|"subscription"|"api_key" →
`authEnvironment` → `setChildEnvironment`, appliqué par `Process`/`TerminalProcess` à TOUS les processus claude ;
`claude -p` prend toujours ANTHROPIC_API_KEY si présente, donc « Abonnement » la retire de l'environnement de
l'enfant. Clé enregistrée dans `<data>/api_key.bin` (DPAPI sous Windows, 0600 ailleurs) ; `App::drawApiKeyEditor`
(LoginPanel.cpp, Configuration › Général). Le CHOIX Abonnement | Clé API est dans la barre du cockpit
(`drawBillingSwitch`, src/ui/BillingPanel.cpp, visible si une clé existe) — l'utilisateur ne veut pas de fenêtre pour ça).

### ApiBudget — dépenses avec une clé API

`ApiBudget` (dépenses avec une clé API : une clé ordinaire ne donne AUCUN solde — seule l'Admin API, clé sk-ant-admin,
expose les coûts — donc ClaudeDesk compte lui-même `ClaudeSession::lastTurnCostUsd` + coût des OneShot, seulement si
`App::apiBilling()` (auth status = api_key). `ApiLedger` dans usage.json (crédit saisi + base → « 20 % de 50 $ »),
`ApiLimits` dans settings.json (jour, mois, alerte %, blocage). Au plafond : `apiSendAllowed` retient le message
(fenêtre « Limite de dépenses API » : abonnement / envoyer quand même jusqu'à minuit / plafonds) et l'orchestrateur
se met en pause (`OrchRun::pausedForApi`). Panneau Usage : `drawApiCreditSection`).

### History, Transcript, UsageTracker — usage et `/usage`

`History`, `Transcript`, `UsageTracker` (rate_limit_event + rapport de `/usage` : `claude -p "/usage"` est une commande locale,
gratuite (coût 0 vérifié), qui répond même limite atteinte.
⚠ Le CLI n'émet AUCUN événement `usage_report` (vérifié en 2.1.232) : `/usage` rend son rapport comme un simple TEXTE
d'assistant (« Current session: 40% used · resets Dec 8 at 3pm (Europe/Paris) »). D'où `onUsageText`, qui lit ce texte ;
`onUsageReport` reste essayé d'abord, au cas où une version future rétablirait le JSON. Tests : `tests/test_usage.cpp` (format verbatim).
⚠ Toujours lire `RateWindow::current(now)` et jamais `utilization` : une fenêtre dont `resetsAt` est passé est repartie
de 0).

### Limite d'usage atteinte

⚠ La limite de 5 h dit AUSSI « out of usage credits » (« You've hit your 5-hour limit · resets … · out of usage
credits ») : `isUsageLimitText` la distingue → `ClaudeSession::usageLimited` + `onUsageLimit` (tour non compté) →
`Orchestrator::limitReached` (pause jusqu'à `resetsAt`, tâche renvoyée avec « Reprise après interruption »).

### OneShot, Designer

`OneShot` (récaps),
`Designer` (conception projet + équipe d'agents à partir d'une description : prompts, JSON, validation, fichiers de départ).

### Models, CliCatalog — modèles et versions

`Models` (familles haiku/sonnet/opus/fable, accès selon l'abonnement : la CLI liste Fable pour tous, mais avec Pro
il demande des crédits d'usage — refus « out of usage credits », vérifié ; refus et réponses retenus dans
`Settings::modelAccess`, modèles bloqués jamais confiés par l'orchestrateur : `usableModels`, `blockedModels`).
L'affichage des versions suit la CLI installée (`CliCatalog`, réponse `initialize`, relue à chaque lancement et gardée
dans `Settings::cliCatalog`) : toujours `familyLabel` / `familyVersion`, jamais `ModelFamily::version`. Tout modèle
passé à la CLI passe par `cliModelArg` : une CLI trop ancienne pour la dernière version (`ModelFamily::since`) reçoit
l'identifiant complet au lieu de l'alias (vérifié : 2.1.351 accepte claude-opus-5-6, sorti avec la 2.1.354).

### CliUpdate — mise à jour de Claude Code

`CliUpdate` (mise à jour de Claude Code, spec `docs/etudes-features/mise-a-jour-claude-code.md`, UI
`src/ui/CliUpdatePanel.cpp`) : `Settings::cliUpdates` "auto" (défaut, après 60 s sans aucun travail) | "notify" | "off".
⚠ Sous WinGet, `claude update` n'installe rien (vérifié) → `winget upgrade` ; WinGet a souvent quelques versions de
retard.

## src/claude — Orchestrator (moteur)

### Directives et création d'agents

`Orchestrator` (moteur de l'orchestrateur, sans UI : directives `@@DELEGUER/@@HUMAIN/@@ATTENDRE/@@TERMINE/@@NOUVEL_AGENT`, comptes rendus au fil de l'eau, garde-fous ;
un nouvel agent n'est JAMAIS créé sans l'accord de l'humain : `pendingAgents` → question → `OrchestratorHost::createAgent`.

### Super agents et missions

super agents (`src/claude/SuperAgents.cpp`, `OrchestratorSettings::superAgents` = `SuperAgentDef{name, team}`) : une délégation à un super agent devient une MISSION (`OrchTask::mission`, pas de place dans maxParallel, pas de worktree, outils du cerveau via `SendOptions::coordinator`) ; son tour est lu par `collectMission` (ses @@DELEGUER → sous-tâches `parent`/`forParent`, ajoutées après le parcours via `spawned_` ; @@TERMINE ou @@HUMAIN = fin de mission), `pumpMissions` lui envoie les comptes rendus de sa sous-équipe (au fil de l'eau seulement si un membre n'a aucune tâche, ni en cours ni en file) (exclus de ceux du cerveau : `markReported`/`progressSection` sautent `forParent`), `releaseEndedMissions` rend au cerveau les sous-tâches d'une mission finie ou interrompue ; plafond `superMaxRounds`. Proposés par `@@NOUVEAU_SUPER_AGENT <nom> | equipe=a, b` (même accord que les agents : `NewAgent::super`), définis aussi par le Designer (`DesignAgent::leads` → `applyDesign`) ou dans Exécution › Super agents.

- `apres=` (`linkAfter`, commun avec `delegate`) : dans les délégations d'un chef d'équipe, il ne vise que les
  sous-tâches de la même mission ; la suite part si la tâche attendue réussit, sinon elle est annulée. Un simple relais
  ne réveille pas le chef d'équipe (`chainedFollowUp`). `ressource=`, `fichiers=` et `tests=` suivent la sous-tâche.
- Messages automatiques au chef d'équipe : même fin que ceux du cerveau (`liveNotes` : consignes permanentes au départ,
  à la reprise, sur une conversation neuve et après un changement, heure, « ne pas déranger »), jointe à l'envoi et
  hors de `superMsg` ; `OrchTask::rulesTold` retient les consignes reçues. Les consignes fixes (`superProtocol`) n'en
  contiennent rien (cache). Sa question remonte toujours à l'orchestrateur.

### Journal des frictions

`src/claude/Friction.{h,cpp}` (2026-12-23) : ce qui gêne l'orchestration, sans appel à un modèle. Une ligne JSON par
événement dans `_frictions.jsonl`, à côté de `_orchestrateur.json` : `date` (secondes Unix), `type`, `acteur` (« cerveau »
ou nom de l'agent), `cible` (directive ou outil concerné), `raison` (formule courte et stable, sur laquelle on regroupe),
`extrait` (une ligne, 160 caractères au plus). 256 Ko au plus : les plus anciennes lignes partent.

- Types : `directive` (refusée, ignorée, sans effet ou remplacée), `sans_directive`, `compte_rendu` (vide ou relancé),
  `conflit` et `verification` (renvoyés à l'agent, ou abandon), `contexte` (conversation trop chargée remplacée),
  `worktree` (préparation en échec), `outil_refuse` (outil ou commande refusé à un agent ou au cerveau).
- Moteur : `Orchestrator::friction` écrit les frictions du moteur (`refuseDirective` = note au cerveau + friction).
  `frictionFile` est posé par `OrchRuns` ; vide, ou dossier absent : rien n'est écrit. Un échec d'écriture est ignoré.
- Lecture : `readFrictions` (lignes abîmées ignorées), `summarizeFrictions` (par type et acteur sur une période) ;
  `outils/audit_orchestrateur.py` affiche le nombre par type et les trois raisons les plus fréquentes.
- Refus d'outils (2026-12-23) : `ClaudeSession` les relève à trois endroits, un seul par appel d'outil (`tool_use_id`) :
  réponse « deny » de l'application (`respondPermission`), résultat d'outil en erreur qui COMMENCE par une formule de
  refus du CLI (`refusalReason`), liste `permission_denials` du `result` (rattrapage). `App` les prend à la fin du tour
  (`takeRefusals`) et les passe à `Orchestrator::noteRefusals`, qui ignore les conversations étrangères.
  - `raison` : « règle du projet », « mode automatique », « lecture seule », « refus de l'utilisateur »,
    « autorisation non accordée » (aucune des précédentes).
  - Un échec ordinaire (code de sortie, fichier absent, « Permission denied » du système) n'est pas un refus ; une
    question (`AskUserQuestion`) ou un plan (`ExitPlanMode`) renvoyé non plus.
  - ⚠ Les formules du CLI ne sont pas un contrat : une formule inconnue n'est rattrapée que par `permission_denials`,
    avec une raison déduite du mode de permission.
  - `extrait` (`commandExcerpt`) : 8 mots et 100 caractères au plus, jetons, clés et mots de passe reconnus remplacés
    par « *** ». Heuristique : un mot de passe passé sans nom ni option reconnaissable reste visible.
  - Un tour qui ne finit jamais (processus tué) reporte ses refus au tour suivant de la même conversation ; ils sont
    perdus si elle n'en a plus.

### Git des agents, push, dépôt distant

`OrchestratorSettings::agentGit` ("" | "commit" | "push", réglage « Git des agents ») règle À LA FOIS le prompt du
cerveau et la consigne de fin des tâches — ne jamais les laisser se contredire ; défaut "commit" (pas de dépôt → pas de commit).

**Publication validée** (2026-12-23) : ClaudeDesk envoie lui-même sur le dépôt distant ; les agents ne poussent pas.
`OrchestratorSettings::publish` : `ask` (défaut, l'humain valide), `auto`, `never`. Anciens projets : `brainPush=false` →
`never`, `true` → `auto`, ou `ask` avec isolation. `brainPushes()` : `publish != never` et (isolation ou agents en
« commit »). `@@POUSSER <résumé> … @@FIN` prépare une `PublishRequest` (une par orchestration, enregistrée avec elle) :
états `Checking → Pending → Sending → Published | Failed | Refused`.

- Interface : `publishRequest()`, `publishBusy()`, `publishAccept(h)` (refusé s'il reste un avertissement ou un blocage),
  `publishAcceptDespiteWarnings(h)`, `publishRefuse(h)`, `publishRetry(h)`. Elles valent aussi orchestration terminée ou
  en pause et ne relancent pas une orchestration terminée ou en pause.
- **Rappel** (2026-12-26, `publicationSection`) : tant qu'une demande n'est pas conclue, ou que sa conclusion n'a pas été
  transmise, chaque MESSAGE au cerveau porte « Publication : … » (jamais `brainPrompt` ni `brainAllowRules` : cache).
  Une conclusion n'est dite qu'une fois (`PublishRequest::told`, `PublishCi::told`). Un nouveau démarrage garde ce qui
  n'est pas conclu ou pas dit ; un changement de « Dossier du dépôt » l'abandonne.
- **Contrôle après l'envoi** : `git ls-remote` relit la branche ; une autre version en ligne = échec. Relecture
  impossible alors que l'envoi a réussi : « envoyée, non confirmée », relue toutes les 60 s, 5 fois au plus (`tickConfirm`) ; une commande git qui ne démarre pas compte comme un essai.
  Si la branche a avancé, `fetch` (objets seuls, aucune référence déplacée) puis `merge-base --is-ancestor` : la
  version envoyée y est = publiée ; sinon elle reste « non confirmée », jamais « échec » (2026-12-26).
- **Distant** : celui de la branche courante, sinon `origin`, sinon le premier ; le dépôt cité au cerveau
  (`githubRepo`) suit le même choix, figé pour l'orchestration.
- **Tests en ligne** (`tickCi`) : si l'adresse configurée du distant est sur GitHub, `gh run list --commit <sha> -R …`
  toutes les 60 s, sans bloquer. Aucune exécution, ou toutes ignorées, après 5 min : « pas de tests en ligne » (un
  succès exige au moins un `success`, deux relevés identiques et 2 min depuis l'envoi ; un échec est dit aussitôt) ;
  abandon à 60 min. Suivi indisponible, avec sa raison, et publication toujours
  faite : `gh` absent ou non connecté (aussitôt), erreur définitive (3 de suite), réseau coupé (15 de suite). Un `gh`
  sans `--commit` liste tout et trie sur `headSha`. L'état (`PublishRequest::ci`) est enregistré, survit à la
  demande suivante jusqu'au prochain envoi, et l'orchestration reste chargée tant qu'il est suivi.
  ⚠ La première exécution terminée ne conclut pas : on attend que toutes celles listées le soient.
- **Réveil** (`publishWake_`) : échec d'envoi, refus, tests réussis, en échec ou non suivis, dans les limites de budget, de quota et
  d'étapes. Tant que les tests tournent et que le cerveau le sait, aucun compte rendu vide ne part.
  ⚠ Une orchestration terminée ou en pause n'est pas relancée : carte et journal seulement.
- **Attente** (2026-12-26) : tant que la publication peut avancer (`publishStage()` : préparation, accord, envoi, tests en
  ligne, relecture d'un envoi non confirmé) ou a une nouvelle non transmise (`publishNews()`), `@@ATTENDRE` sans
  `@@POUSSER` est admis : ni relance ni question. Équipe au repos et rien de neuf, aucun message ne part
  (`publishAwaited_`, enregistré, levé au message suivant) ; le résultat (envoi, refus, échec, confirmation, tests)
  le fait partir, l'accord seul non. État final transmis : `@@ATTENDRE` compte de nouveau comme sans effet.
  Texte d'état : `publishWaitLabel()`. `@@ACCES` en attente suit déjà la même règle (`access.hasPending()`).
- Carte (`src/ui/PublishCard.cpp`, `App::drawRunPublish`, 2026-12-23) : la même sur la page Orchestrateur, le volet
  « Voir » de « À vous » et le tableau de bord. Règles pures et testées dans `app/DashModel` (`publishChoices`,
  `publishAllowed`, `publishListed`). Un accord porte sur l'empreinte affichée (`publishStamp`) : si elle change, les
  boutons restent inertes un instant et la carte le dit. Aucun accord depuis la ligne « À vous » elle-même ; avec une
  alerte, « Publier quand même » demande une seconde confirmation. `--panel publier:<cas>` : demandes inventées (`ci` : tests en ligne en échec ; `nonconfirme` : relecture impossible ; `tableau-echec` : envoi refusé, au tableau de bord ; `attente` : équipe au repos, accord attendu). Titre d'une ligne : `requestTitle`, selon l'état. Carte `@@ACCES` dans la discussion : `--panel acces-discussion`.
- Après « distant en avance » ou « la branche a changé », l'accord est retiré : « Réessayer » refait la demande.
- Dépôt réglé : le « compte/dépôt » cité dans les consignes et les règles du cerveau est figé au démarrage (et relu si le
  réglage change) pour ne pas réécrire le cache ; il suit aussi un worktree (`gitdir:` puis `commondir`).
- Envoi : `git push <distant> <sha>:refs/heads/<branche>`, jamais forcé ; le sha est celui de la demande. Une nouvelle
  demande remplace la précédente ; la même redemandée seule fait attendre l'humain sans relancer le cerveau.
- Isolation : seul part ce qui est vérifié et arrivé sur la branche de l'humain ; sinon `blocked` (avec `targetNote`),
  réexaminé toutes les 10 s. Les fichiers non enregistrés sont signalés, jamais committés.
- Contrôle avant demande et avant envoi (`secretKindIn`, `sensitiveFileKind`) : messages, noms de fichiers et lignes
  ajoutées de tous les commits absents du distant (`ls-remote`). Un avertissement donne fichier, commit et type, jamais
  la valeur ; il bloque aussi le mode `auto`.
  ⚠ ProcessRunner coupe une sortie à 4 Mo : « contrôle incomplet » est alors un avertissement.
- Aucune question dans un terminal invisible (`quietGitEnv`, `CommandRunner::startWithEnv`). Échecs classés
  (`PublishFailure` : NoRemote, Auth, RemoteAhead, Network, Other), tous réessayables.
- Code : `tickPush` rejoue à chaque résultat la suite de commandes (`publishInspect` / `publishSend`, `PublishRun`) : tout
  effet de bord se place après la dernière commande.
- `createRemote` (défaut NON, action sur le compte de l'humain) : sans distant, l'envoi accepté fait
  `gh repo create <remoteRepoName> --private --source <dir> --remote origin` ; jamais public.
- `IsolationSettings::pushTarget` reste à part : `git push` après chaque avance, sans demande ni contrôle.

### Heure et consignes permanentes (`standingRules`, 2026-12-26)

- `sendBrain` est le seul point d'envoi des messages automatiques au cerveau : il y ajoute en fin de message l'heure
  locale (`clockLine`, en français sans dépendre de la langue du système, horloge `OrchestratorHost::now`). Un message
  écrit par l'humain dans la discussion n'est pas modifié.
- `standingRules` (réglages « Objectif et budget », une consigne par ligne) : section « # Consignes permanentes de
  l'utilisateur » jointe au premier message, à une conversation neuve ou résumée, au démarrage et à la reprise, puis une
  fois quand le texte change ; vidé, le message dit qu'elles sont levées.
- Heure et consignes ne sont pas gardées dans `lastBrainMessage_` (un renvoi reçoit celles du moment) et n'entrent
  jamais dans `brainPrompt` ni `brainAllowRules` (cache).
- `@@CONSIGNE … @@FIN` : ajoute les lignes au réglage, sans doublon exact (`noteStandingRules`, appelé par `tick`).
  Absent de `Directives::empty()` et `hasDirectives` : seul, ce bloc ne fait rien avancer. ⚠ Chaque réponse n'est lue
  qu'une fois (`rulesSeen_`), sinon une consigne retirée par l'utilisateur reviendrait.

### Prévision du quota dans les messages (2026-12-26)

- Rapport fenêtre / dollars (`windowPerUsd`) : mesures `ratioSamples` (Δ part de fenêtre, Δ coût), prises à l'arrivée
  d'un coût (`learnRatio`) et seulement à partir de 5 % de fenêtre et 0,5 $ (quota arrondi au pour cent, partagé) ; 40
  gardées. Rapport des sommes sans le cinquième extrême de chaque côté ; moins de 3 mesures : « estimation incertaine ».
  Une mesure à cheval sur une réinitialisation est abandonnée.
- Cause des écarts d'avant : un seul rapport cumulé, faussé par le coût connu en fin de tour (l'usage monte avant), sur
  quelques pour cent ; les moyennes ne portaient que sur la liste des tâches, purgée à chaque délégation.
- Coûts par « modèle/effort » : `costHistory` (tâches sorties de la liste, 200 par sorte) plus la liste. Fourchette à
  partir de 4 tâches (trois cinquièmes du milieu) et, pour la sorte la plus fréquente, nombre de tâches encore
  possibles avant la pause automatique. Cette pause, et « Marge faible », suivent le plafond réel (`pauseLimit` :
  réglage, plafond commun, mode ultra low).

### Rythme (`pace`, 2026-12-26)

- `OrchestratorSettings::pace` : `save` (Économiser), `balanced` (Équilibré, défaut, aussi pour un ancien enregistrement
  ou une valeur inconnue), `fast` (Au plus vite). Réglage « Rythme » de « Objectif et budget », modifiable en marche.
- ⚠ Il ne change que les messages (`budgetNotes`), jamais les plafonds : budget, pauses, modèles permis, effort maximal.
- `save` ajoute une phrase ; `fast` retire les phrases d'économie (dont « Marge faible ») et demande d'employer le quota
  avant sa réinitialisation. La note `fast` se tait dès la phase finale (75 % du budget) ; `save` se tait budget épuisé.
- Changement annoncé une fois avec le message suivant (`paceTold_`). `brainPrompt` ne dépend pas du rythme (cache) : une
  phrase fixe y donne la priorité au rythme indiqué dans les messages.
- Réglage distinct de la qualité (quels modèles) et des niveaux de budget (quels plafonds), qui ne disent pas s'il faut
  employer ou épargner le quota. En Excellence, `save` parle d'effort et non de modèles.

### Ne pas déranger (`quietUntil`, 2026-12-26)

- `OrchestratorSettings::quietUntil` : instant de fin (secondes Unix), 0 = inactif, propre à chaque orchestration.
  Réglages « Objectif et budget » : choix de l'heure (prochaine occurrence, `nextTimeOfDay`), « Arrêter ».
- Pendant le mode : pas de clignotement de la fenêtre (question, demande d'autorisation, fin de tour des conversations
  de cette orchestration). Demandes, notes dans l'application et journal restent visibles.
- `sendBrain` ajoute après l'heure la consigne de trancher seul. ⚠ Jamais dans `brainPrompt` ni `brainAllowRules`.
- Question `@@HUMAIN` (même posée avant le mode) sans tâche en cours ni en file : renvoyée au cerveau (`nudgeQuiet`).
  Jamais deux fois le même texte, et une seule relance tant qu'aucune tâche n'a fini (`quietNudged_`, `quietSpent_`) :
  sinon elle attend.
- ⚠ Le mode n'accorde rien : autorisations d'outils, `@@ACCES`, publication, nouvel agent ou super agent attendent.
  Une proposition d'agent en attente n'est pas renvoyée.
- Passé l'instant (`tickQuiet`), le mode s'efface et `OrchestratorHost::notifyUser` résume en une fois ce qui attend,
  s'il reste quelque chose. Un arrêt au bouton ne notifie pas.

### Dossier du dépôt (`repoDir`, 2026-12-26)
Réglage par projet pour un dossier de travail qui n'est pas le dépôt (projet ouvert sur un dossier parent). Relatif ou
absolu ; vide = le dossier du projet, consignes et règles inchangées.
- **Indications** : `orchpage::repoAdvice` (message et propositions, gardés 2 s en mémoire) sous le champ et sur la
  carte de départ. Dépôt parent utilisé alors qu'un sous-dossier a son propre `.git` : indication grise, réglage
  inchangé (sous-modules et copies liées ignorés).
- **Une seule résolution** : `resolveRepoDir`. Chemin introuvable : erreur affichée, jamais de repli sur le projet.
- Passent par le dépôt : intégrateur, publication, consultations du cerveau (`git -C <dépôt>`, `gh … -R compte/dépôt`
  lu dans `.git/config`, aucune règle `gh` sans dépôt GitHub) et consignes des agents. `_fond/`, `.claudedesk/` et les
  fichiers de contexte restent dans le projet.
- ⚠ `integ.repoSetting` est le réglage **appliqué** : `syncRepoDir` attend que les agents et l'envoi en cours aient fini
  (aucune nouvelle tâche isolée entre-temps), puis `Integrator::switchRepo` met l'état de l'ancien dépôt de côté
  (`integrator.parked`) au lieu de l'effacer. La publication en attente est abandonnée.
- ⚠ `brainPrompt` et `brainAllowRules` écrivent la même forme de commande ; toute nouvelle commande de consultation citée
  dans les consignes doit suivre (remplacements en fin de `systemPrompt`).
- Non vérifié avec le vrai CLI : la reconnaissance d'une règle dont le chemin est entre guillemets ou contient `(`.

### Orchestrations chargées (`OrchRuns`)

`OrchRuns` (`src/claude/OrchRuns.{h,cpp}`, dans `desk_core`) possède les orchestrations chargées, une par projet (identité :
chemin UTF-8), à des adresses stables ; `ownerOf` retrouve celle d'une conversation (cerveau, agent ou tâche). Le retrait
est différé (`requestRemove`, appliqué par `sweep()` au début de `tickOrchestrator`). `App::orch_` est un pointeur **non
propriétaire** vers l'orchestration affichée et `orchProject_` son projet : seul `showOrchestrator(project)` les modifie.
Plusieurs peuvent **travailler** à la fois (2026-12-23) : `tickOrchestrator` les avance toutes sous l'arbitre ; une pause ou
une erreur ne touche que la sienne. La liste des projets de la page change seulement l'affichage (choix appliqué à l'image
suivante, `orchPick_`) et donne l'état de chacun en un mot (`stateWord`, `savedStateWord` pour les non chargés).
« Arrêter » depuis la page ne touche que le projet affiché ; le menu général nomme les projets (`stopNames`).

- **Hôte** : `AppOrchHost(App&, OrchRun&)` — dossier, voie locale, journal et cerveau viennent de son orchestration, jamais de
  celle affichée ; la notification nomme le projet dès que deux sont chargées.
- **Conversation → orchestration** : tout ce qui part d'une conversation (modèle refusé, limite d'usage, envoi au cerveau,
  remplacement, demandes d'autorisation, clic sur une option, Excellence) passe par `orchRunOf(convId)`. Un nom d'agent ne
  suffit pas à désigner une tâche : toujours le couple (projet, agent).
- **Saisie** : le formulaire de réponse est dans `OrchRun::form` (`questionSeq` repart de zéro dans chaque projet) ; messages
  retenus et bandeau de rotation dans `App::OrchUiState`, rangé par projet.

#### Événements communs, fermeture et reprise (2026-12-23)

- **Reste chargée** (`OrchRun::retained`) : engagée (a travaillé dans cette session ou figure dans la liste), active, ou en
  attente d'une reprise. Toutes avancent à chaque image (`tickOrchestration`).
- **Compte** : connexion perdue et plafond API passent par `pauseAll` / `release` ; ne repart que celle dont le motif de
  pause est resté celui posé par l'événement. Limite d'usage : toutes celles qui travaillent si le compte par défaut a
  refusé, sinon la seule propriétaire.
- **Reprises** : `nextResume` en relance une par image parmi celles que l'arbitre laisse passer, sans changer
  l'affichage ; les autres disent ce qu'elles attendent et sont retentées. `retryRefused` fait de même après une pause
  d'usage pendant laquelle le dépôt a été pris.
- **Lancement** : la plus récente puis `Settings::openOrchestrations` (`planRestore`) ; `resumeOnLaunch` n'est lu que pour
  celles-là. La liste n'est réécrite qu'après ce rechargement (`orchRestored_`).
- **Fermeture** : `stopTargets` — seule chargée, elle ; à plusieurs, les actives et les pauses posées par un événement.
- **Interface des pages** (`src/ui/OrchControl.cpp`, 2026-12-23) : `orchList`, `orchPool`, `orchCanLaunch`,
  `orchLaunch`, `orchShow`, `orchPause`, `orchResume`, `orchStop`, `orchAnswer`, `orchInterrupt`, `orchClose`,
  `orchEngine`. Synthèses, tri et raisons de refus sont dans `OrchRuns` (testés sans fenêtre).
  ⚠ Garder l'`id` (chemin du projet) d'une image à l'autre, jamais un pointeur ; hors de la page Orchestrateur, ne pas
  lire `orch_`. `OrchRun::busy()` (au travail ou finissant ses tâches) garde la conception et le transfert.
  Tableau de bord, barre du haut, « À vous » et « Déléguer » passent par là et montrent plusieurs orchestrations ; leur
  formulaire de question est `App::drawRunQuestion(id)` (RequestBar.cpp), la saisie restant dans `OrchRun::form`.
  Captures : `--panel dashboard:plusieurs`, `a-vous:plusieurs[:voir]`, `orchestrator:plusieurs[:selecteur|:refus]`.
  ```cpp
  for (const OrchSummary& s : orchList()) {
      ImGui::TextUnformatted(s.name.c_str());  // toujours avec la question
      if (s.questions && ImGui::Button("Oui"))
          if (const OrchVerdict v = orchAnswer(s.id, s.questionSeq, "Oui"); !v.ok) toast(v.reason, true);
  }
  const OrchVerdict can = orchCanLaunch(id);  // bouton grisé, can.reason en infobulle
  ```

### Arbitre entre orchestrations (`OrchArbiter`)

`OrchArbiter` (`src/claude/OrchArbiter.{h,cpp}`, porté par `OrchRuns::arbiter`) répond « maintenant » ou « pas encore » à
partir d'une photo des moteurs, refaite à chaque question : aucun compteur à tenir. Seules les demandes de places et l'ordre
de service sont gardés (`beginFrame` au début de `tickOrchestrator` ; une demande non renouvelée est oubliée). Le moteur
l'interroge par `OrchestratorHost` (`agentSlot`, `slotReason`, `verifySlot`, `verifyReason`, `launchRefusal`), neutres par
défaut.

- **Places** : tâches envoyées non finies hors missions. Plafond `Settings::orchMaxAgents` (`orchMaxAgents` de settings.json,
  0 = automatique : rien avec une seule active, sinon le plus grand `maxParallel`, au moins une place par active). La place
  libre va à qui en a le moins, puis au plus anciennement servi. ⚠ Dans `dispatch`, elle se demande en dernier (avant la
  voie locale, ou avant rotation et envoi) ; `agentSlot(false)` évite de réveiller un cerveau qui ne pourrait rien lancer.
- **Vérification** : une seule à la fois ; `Integrator::tick` reçoit la raison d'attente, l'étape reste `Verifying`.
- **Dossiers** : lancement et reprise refusés si une autre active a un dossier identique, imbriqué ou dans le même dépôt
  git (`workspacesConflict`, lu dans `.git` / `commondir` sans lancer git). Une pause sans travail en cours libère.
  ⚠ En pause simple, le moteur ne relève les tâches qu'à la reprise : l'arbitre juge « au travail » sur la conversation,
  sinon une pause garderait places et dépôt.
- **Voie locale** : un seul projet à la fois en slow / ultra low.
- L'arbitre ne change jamais un modèle, un effort ni un réglage.
- **Session de 5 h** (2026-12-23) : `usageShare` répartit la hausse mesurée entre les équipes au travail (coût par défaut
  des modèles ; `windowBase + windowSpent` = usage pour chacune). `sessionGrant` fixe les accords à chaque événement quand
  au moins deux orchestrations ont une réserve ; entre deux, ils ne font que baisser. Sinon -1 : calcul normal
  (`normalAllowance`). Une pause demandée ou une fin rend la réserve. ⚠ Accords jamais enregistrés.
- **Plafond commun** `orchUsageCeiling` (settings.json, 0 = aucun) : le plus bas de lui et du plafond du projet, fenêtre
  de 5 h (`pauseLimit`). Mesures d'usage demandées par les pilotes : 60 s au moins entre deux (`refreshAllowed`).

### Qualité « Excellence »

- `OrchestratorSettings::quality` vaut `"balanced"` ou `"excellence"` : tout modèle de l'orchestration passe par
  `qualityModel` / `Orchestrator::effectiveModel`, tout envoi du moteur par `sendTo`.
- En Excellence : Opus ou Fable, Claude seulement (`SendOptions::claudeOnly`), sous-agents forcés par
  `CLAUDE_CODE_SUBAGENT_MODEL` et `CLAUDE_CODE_SUBAGENT_MODEL_FORCE` ; incompatible avec les modes d'économie
  (`setQuality` / `setEconomyMode`).
- ⚠ Toute nouvelle consigne du cerveau citant haiku ou sonnet doit avoir son remplacement dans `excellencePrompt` (un test
  le vérifie). Capture : `quality` dans `_orchestrateur.json`, puis `--panel orchestrator:modeles`.

### Un seul agent (`soloAgent`) et outils des agents

- `OrchestratorSettings::soloAgent` (nom d'un agent, "" = équipe complète ; Exécution › Équipe › « Qui mène l'objectif ») :
  `startSolo` lui confie l'objectif sans tour du cerveau, `concludeSolo` termine sur son compte rendu. Échec, garde-fou,
  interruption ou « BLOQUÉ : … » en tête d'une ligne : le cerveau reçoit l'objectif et le compte rendu (`soloBrainIdle_`),
  puis l'orchestration est ordinaire. Ignoré, avec une ligne au journal : agent disparu, super agent, `suggest`.
  Garde-fous d'une tâche `solo` : appels × 3, ni limite ni avertissement de contexte.
- `autoLead` (« Automatique » ; faux dans le moteur, vrai pour un projet neuf ou enregistré avant ce réglage) : au départ, `startAuto`
  pose `leadPrompt` à Haiku (`OrchestratorHost::askQuick`, hors conversation), `parseLead` lit la réponse et `pollLead` l'applique.
  `LeadMode::Solo` : `startSolo`. `Split` : un lot par agent (`OrchTask::part`), puis `assembleParts` confie l'assemblage à celui dont
  le contexte est le plus court, comme tâche `solo`. Lot en échec ou « BLOQUÉ » : le cerveau reçoit tout.
- Objectif ouvert (`LeadMode::Open`, réponse « ouvert » de Haiku : choix de fond à faire, ou produit sans comportement décrit) : un
  agent seul aussi, qui se relit toujours (`openObjective_`). L'équipe ne démarre plus d'elle-même : seulement si on la choisit.
- Questions du départ (objectif ouvert) : Haiku propose trois questions au plus (`openQuestionsPrompt`, `parseOpenQuestions`), ou AUCUNE
  si l'objectif dit que personne ne répondra. `lead_` passe par `Questions` puis `Answers` (état `WaitingHuman`, formulaire habituel) ; la
  réponse rejoint l'objectif de l'agent (`openNotes_`, `ledObjective`), et celui du cerveau s'il est réveillé, sans tour d'orchestrateur.
  Sans réponse en `kOpenWaitSeconds` (10 min ; la saisie en cours repousse le délai) ou en « ne pas déranger » : l'agent commence seul.
- Relecture (`startReview`, `reviewMission` ; conduite automatique, projets de code) : après un objectif ouvert, ou à partir de
  `soloReviewTokens` jetons écrits (défaut `kSoloReviewTokens` = 80 000 ; 0 = jamais, même ouvert). L'auteur relit dans SA conversation :
  `dispatch` ne la renouvelle pas pour une tâche `review`, même longue. `soloReport_` garde le premier compte rendu : bilan final, ou
  message au cerveau si la relecture échoue. Arrêtée par l'utilisateur : l'objectif reste atteint. Une seule relecture par objectif.
- Réveil du cerveau (`sendBrain`, `soloBrainIdle_`) : il lève la difficulté, puis rend la main par `@@DELEGUER <agent> | jusquaubout=oui`
  (`OrchTask::handback`) ; `concludeSolo` termine alors sur ce compte rendu. ⚠ `concludeSolo` avance `brainTurnsAtSend_` : sinon
  `tickFinished` relit la dernière réponse du cerveau et relance le travail sans fin.
- Demandes successives : l'agent du domaine reprend sa conversation (`agentConv` survit à `start`). Froide, trop longue ou après 6 tâches,
  `rotationReason` la remplace. Pourquoi : `docs/journal.md`, « grouper les demandes ».
- `OrchestratorSettings::autoLead` vaut faux par défaut dans la structure : tout ce qui crée un `_orchestrateur.json` doit le mettre à vrai
  (`loadOrchestrator`, `delegatePreview`, `applyDesign`), sinon le projet part en équipe complète.
- Pas de choix automatique (`autoLeadApplies`) : agent désigné, propositions, super agents, voie locale, Excellence.
- Sans modèle d'agent réglé, ces tâches prennent Sonnet (`unledModel`) : la conversation garderait sinon le modèle le plus cher.
  Ni tri par difficulté, ni relecture par un autre modèle, ni consigne « test avant, test après », ni liste des cas écrite d'avance,
  ni consigne d'essai dans un navigateur, ni leçons des demandes passées : mesurés sans gain démontré
  (`docs/journal.md`, « vraies demandes rejouées »).
- Ni la taille (mesuré jusqu'à 8 300 lignes) ni un objectif flou ne justifient l'équipe : `docs/journal.md`, « gros projets » et
  « objectifs flous ».
- ⚠ Toute réponse douteuse retombe sur un seul agent. `kLeadPartLines` et le texte de `leadPrompt` vont ensemble : les changer
  demande de refaire le tri d'exemples et la mesure (`docs/journal.md`, « agent seul ou équipe »).
- `leanWorkerTools` : outils passés par `--tools` à une conversation d'agent **neuve** et allégée. Une liste choisie par
  l'utilisateur dans la conversation est gardée. ⚠ Un agent qui a besoin d'un autre outil doit y être ajouté ici.
- Coût d'une tâche : `costAtSend` ne bouge qu'à l'envoi ; ce qui est déjà dans `spentUsd` (mission, correction après un
  conflit) est dans `billed`. ⚠ Ne pas remettre `costAtSend` au coût courant : le compte rendu n'afficherait que la correction.
- Mesures (`docs/journal.md`, 2026-12-26) : lire avant de changer un modèle par défaut ou de chercher une économie.

### Consignes préparées (`_orchestrateur.suite.json`)

Consignes préparées pour la session suivante : `<projet>/_orchestrateur.suite.json`
(`{"settings":{…},"note":"…"}`) lu par `loadOrchestrator` → `applyPrepared` (fusion des réglages, note jointe une fois
au prochain message du cerveau, `preparedNote_`) puis renommé `_orchestrateur.suite.appliquee.json` — moyen sûr de
changer les réglages d'un orchestrateur pendant que la Release tourne (elle réécrit `_orchestrateur.json`).

### Cerveau en lecture seule, commandes permises

cerveau en lecture seule = Read/Glob/
Grep + Bash limité à `brainReadCommands()` (git status/log/diff --stat, gh run list/view) en mode `dontAsk` ;
vérifié (CLI 2.1.347) : `cd … && git log` et `git -C <d> log` y sont REFUSÉS même avec `Bash(cd:*)` autorisé,
`git log | head` passe — ses consignes le disent (il est déjà à la racine) ; exception d'écriture : documents de
coordination (`brainEditDocs`, défaut oui, `brainDocRules()` = `Edit(docs/**)`, `Write(docs/**)` : vérifié, docs/
modifiable, src/ et la racine refusés, redirection `git log > f` refusée ; inactif avec l'isolation, dont
l'avance rapide exige un arbre propre).

`brainReadCommands()` = liste exacte, reprise dans le prompt
(`brainCommandList`, consigne « UNE commande par appel », sans `;`/`&&`) : git status/log/diff --stat|--name-only/
show/ls-tree/worktree list/branch --list, gh run list/view, ls/tail/head/wc ; avec l'isolation, le cerveau lit les
worktrees des agents (`brainDirs()` → `--add-dir <dépôt>.agents`, 5e argument de `OrchestratorHost::openBrain`).
⚠ Tout appel à `openBrain` et `replaceConversation` donne les mêmes consignes (`brainPrompt(dossier du projet)`), outils,
règles et dossiers (`mergeBrainDirs`) : un écart relance la session et réécrit tout le contexte en cache.

### Lecture hors du projet (`@@ACCES`, `AccessRequests.{h,cpp}`)
`@@ACCES <chemin absolu>` / raison / `@@FIN`, plusieurs blocs par réponse. `AccessBook` (`Orchestrator::access`, clé
`access` d'`orchestrator.json`) résout liens et `..` (`canonical` ; Windows : `GetFinalPathNameByHandleW`, et à défaut tout lien est refusé) avant d'afficher et d'accorder, et re-vérifie au clic.
Chemin relatif, inexistant, déjà lisible ou déjà refusé : réponse directe au cerveau, sans rien demander. Jamais
d'accord automatique. Carte commune `ui/AccessCard.cpp` (page Orchestrateur, tableau de bord, « À vous », mode simplifié).
- **Dossier** accordé : `brainDirs()` → `--add-dir`. **Fichier seul** : règle `Read(//chemin)` dans `brainAllowRules()`
  (Windows : `//c/…`). Vérifié avec le CLI 2.1.358 en `dontAsk` : le fichier voisin reste refusé.
- ⚠ Le CLI découpe `--allowedTools` sur les virgules et les espaces hors parenthèses, sans compter leur profondeur : un
  fichier dont le nom ne tient pas dans une règle (`, [ ] * ?`, espace après `)`) est refusé d'office, le cerveau doit
  demander le dossier. Jamais de joker pour contourner : la règle s'élargirait.
- « Pour cet objectif » et les refus tombent à la fin de l'objectif (terminé, arrêté ou nouveau lancement) ;
  « toujours » reste, retirable dans Réglages › « Dossiers qu'il peut lire en plus du projet ».
- ⚠ `AccessBook::issued` garde tout ce qui a été donné au CLI : l'hôte le retire de la conversation du cerveau quand
  l'accord tombe (`syncAccess`, `openBrain`). Si le cerveau n'est pas en lecture seule, des règles `Edit(//…)` en
  interdit empêchent d'écrire dans ce qui est ouvert. Elles n'arrêtent pas un script : une commande Bash ou PowerShell du
  cerveau qui cite un chemin accordé (`commandCitesGrant`) n'est donc pas acceptée d'office. ⚠ Repérage sur le texte de
  la commande, pas un verrou : la carte ne promet rien de plus.
- Les agents au travail et les délégations continuent. Les réponses partent groupées, en tête du prochain message
  (`sendBrain`), dès que plus aucune demande n'attend ; rien d'autre à faire : « Attend votre accord de lecture ».
  ⚠ Une réponse **d'office** (chemin introuvable, déjà lisible ou refusé) ne réveille pas le cerveau tant qu'un compte
  rendu est à venir (`accessDecided_`, enregistré, distingue la décision de l'utilisateur), et respecte budget et étapes.
- ⚠ **Réponses sans effet** (`handleBrainAnswer`) : aucune tâche recevable, `@@INTERROMPRE` sans objet, `@@POUSSER` sans
  effet, proposition d'agent écartée, accès impossibles sans équipe au travail comptent dans `nudges_` ; à la troisième
  de suite, question à l'utilisateur. Ne remettre ce compteur à zéro que si quelque chose est réellement attendu.
  Un `@@POUSSER` en cours d'examen ne compte pas ; il compte s'il échoue ou n'a rien à envoyer. Le compte repart de
  zéro quand la demande attend l'utilisateur, quand l'envoi réussit, et quand l'utilisateur répond ou tranche.
- ⚠ Le prompt système (`accessPrompt`) est un texte fixe : un accord n'y figure jamais (cache).
- `--panel orchestrator:acces|dashboard:acces` : deux demandes inventées.

### Coûts, budget et comptes rendus

coût du cerveau suivi à part (`brainSpentUsd`, `addBrainCost`) et annoncé dans `budgetNotes` avec les coûts
observés par modèle/effort (`observedCostsNote`, part de fenêtre via `windowPerUsd`) ;
comptes rendus raccourcis par `clipReport` (réglage `reportMaxChars`, défaut 2 000) **seulement au-delà d'une fois et
demie ce plafond** ; les rubriques décisives (Reste, Vérifié, Décisions…) sont gardées, et ne sont coupées qu'à une fin
de phrase ou de ligne. Mesure du 2026-12-23 sur 49 comptes rendus : à la coupe stricte, 10 coupes d'environ
413 caractères chacune, pour une relecture d'environ 5 700 ; avec la tolérance, 2 coupes d'environ 1 100. Texte complet
enregistré par `saveFullReport` dans `<projet>/.claudedesk/comptes-rendus/` (mesure en tête, compte rendu, puis la
consigne), chemin donné au cerveau sous un extrait réellement raccourci ;
notes de budget abrégées sous les comptes rendus (`budgetNotes(true)`) ; `observedCostsNote` exclut les tâches des
comptes gratuits (`OrchTask::freeAccount`, coût fictif sans cache) ; `finalTurnText`/`lastTurnText` ignorent une
entrée d'erreur qui répète le texte final (passerelle → compte rendu en double « [Erreur] »).
Nom du fichier : `o<départ>-c<cycle>-<agent>-<fin>.md` (`runStartedAt` : le cycle repart à 1 à chaque orchestration ; les
anciens fichiers gardent leur nom, rien ne l'analyse).

### Suivi des tâches : titre, file d'attente, remise

- `titre="…"` dans `@@DELEGUER` (`takeTitle`, lu avant les autres paramètres) : `taskName` le substitue à `taskSummary`
  partout où la tâche est nommée. Guillemet jamais fermé : arrêt au paramètre suivant ; titre coupé à 100 octets.
- File d'attente : sous « Toujours en cours », « en file, position N : <`waitReason`> ».
- Remise : `markReported` marque, `logDeliveries` écrit au journal à l'envoi réel au cerveau (heure de fin, heure de
  remise, raison au-delà de 10 s, relevée à chaque passage par `noteDeliveryWait`).

### Réservations de fichiers et concurrence

Réservations : `fichiers=a,b/**` dans `@@DELEGUER` (`Delegation::reserve`, `OrchTask::reserve`) → une tâche dont un
motif recoupe celui d'une tâche en cours attend (`reservationConflict`, `pathPatternsOverlap`) ; l'agent est prévenu.
Écart signalé sous le compte rendu, sans blocage (`outsideReserveNote`) : fichiers modifiés par les outils et, en
isolation, ceux du commit de l'agent (`committed`), hors `_captures/` et `.claudedesk/`. Arbre partagé : une écriture
faite par une commande (Bash) n'est pas vue. Un fichier du commit peut aussi être réservé avec le dossier du dépôt
réglé en tête ; les noms accentués sont lus tels quels (`diff -z`).
Alerte de concurrence (`concurrentEditsNote`), arbre partagé : seulement les fichiers que la tâche a lus
(`readsSince` → `fileReadsSince`), modifiés ou réservés ; code modifié ailleurs en une ligne à part ; documents non lus
tus. Tâche en worktree (`OrchTask::isolated`) : seul un fichier modifié des deux côtés est signalé, comme risque de
conflit à la fusion. Dans les deux cas, un chemin absolu hors du dossier de travail (`/tmp`…) n'est jamais cité.

Interdits du projet (`deniedRulesNote`) : les règles `permissions.deny` de `.claude/settings.json` et
`settings.local.json` du dossier de travail sont jointes au prompt système du cerveau (20 règles et ~600 caractères au
plus ; rien si vide ou illisible). Lecture seule : aucune autorisation n'est modifiée.

### Tâches de fond

Tâches de fond : `@@TACHE_DE_FOND [<agent>] | delai=6h … @@FIN` (`JobRequest`, réglages `backgroundJobs`, défaut
oui, et `jobTimeoutHours`) → `startJob` lance la commande (Git Bash sous Windows, sinon cmd.exe ; `/bin/sh` ailleurs)
par `gitRunner()` dans le dossier de l'agent, sortie `<projet>/_fond/<n>-<agent>.log` ; `tickJobs` relève la fin
(code, 15 dernières lignes) ; `jobsSection` : en cours dans « Toujours en cours » et aux reprises, terminées au compte
rendu suivant ; @@ATTENDRE attend aussi les tâches de fond ; en isolation, l'agent qui l'héberge ne reçoit pas de
tâche avant sa fin. Une tâche de fond rechargée depuis le JSON n'est plus suivie (signalé au cerveau).
Commandes enchaînées par `;` ou retour à la ligne (`chainsCommands`, détection simple) : « code 0 de la dernière
commande » au journal, dans `jobsSection` et à l'écran. Dans la discussion, le bloc est un encadré (`TextSegment::Job`).
Affichage (carte d'agent, « Équipe », en-tête, tableau de bord, barre d'état, liste des projets) : textes et rattachement dans `app/DashModel`
(`backgroundStatus`, `runningJob`, `OutputTail` : fin du fichier seulement, au plus toutes les 2 s).
Les agents sont invités à rendre une commande de plus de ~15 min dans **Reste** au lieu de l'attendre.

### Comptes rendus au fil de l'eau

`partialReportUseful` envoie le compte rendu d'un agent terminé dès qu'il reste une place et un agent libre. Une
tâche en file ne le retient que si elle peut partir tout de suite : `dispatch` marque `OrchTask::held` celles qui
attendent une dépendance (`apres=`, tâches préalables), une réservation (`fichiers=`, `ressource=`), leur agent, leur
conversation ou une tâche de fond dans leur copie. Leur agent n'est pas compté libre. Une suite `apres=` retenue ne
masque plus le compte rendu préalable (`chainedFollowUp`).

### Taille des tâches et messages pendant un tour

La taille d'une tâche se juge en jetons de contexte (`kContextWarn` = 100 k, `kContextStop` = 150 k) : repère fixe dans
`brainPrompt`, « tâche trop grosse » sous le coût et sur la tâche en cours au-delà de 150 k. L'agent est averti une fois
par seuil (`warnContext`, `OrchTask::warned` ; pas les missions, ni les seuils déjà passés au départ).

⚠ Mesuré avec Claude Code 2.1.358 (2026-12-26) : un message écrit pendant qu'un outil tourne est lu dans le MÊME tour
(un seul `result`) ; écrit après le dernier outil, il ouvre un second tour. `ClaudeSession` suit chaque message par son
`uuid` et les événements `command_lifecycle` (`midTurn_`) : ne pas compter un `result` par message envoyé.
`steer` n'écrit que si un outil tourne, et `interrupt` annule le rappel non lu (`cancel_async_message`), qui relancerait
sinon un tour.

### Suites conditionnelles, ressources, produit propre

`apres=<agent>` (suite conditionnelle, `OrchTask::afterId`, sans tour du
cerveau : `chainedFollowUp`), `ressource=<nom>` (exclusive pour toute la tâche, dans `reservationConflict`),
`@@CERVEAU modele=… effort=…` (`brainSelfModel`), `brainExtraDirs` (--add-dir), « produit propre » (`cleanProduct` :
consignes, commits neutres `Integrator::commitMessage` (titre `commitTitle` : message proposé, sinon ligne conventionnelle,
sinon « Fait », la consigne en dernier ; au-delà de 72 caractères, coupé entre deux mots et entier dans le corps), `scanTraces` sur `addedTextsSince` (rien dans
un dossier nommé `ClaudeDesk` : agents et cycles y sont le sujet) → renvoi une fois à
l'agent, `steeringAllowed`), ce renvoi garde le premier compte rendu (`priorReport`, sous `kRetouchTitle`, coupé à part par
`clipReport`), sauf si la réponse en redit chaque ligne, et le message de commit vient toujours du premier
(`OrchTask::titleReport`), `noAttribution` (--settings includeCoAuthoredBy/attribution), compte rendu vide relancé
(`retryEmptyReport`, compte gratuit sans commandes → `noShellAccounts_` → `SendOptions::avoidAccounts`), preuve
absente signalée (`reportHasProof`), `clipReport` garde Reste/Vérifié/Décisions entiers, alerte `contextFilesNote`
(`autoLoadedFiles` suit les imports `@`), état des tâches `doneLog_` dans `brainRefresher` :
réussie = titre livré et commit intégré (`deliveredSummary`), sinon sujet de la consigne (`taskSummary`)).

### Arrêt des agents (StopAgents)

`StopAgents` (arrêt propre des agents : fermer ClaudeDesk pendant qu'ils travaillent ouvre « Fermer ClaudeDesk »
— interrompre / laisser finir en arrière-plan / sauvegarder et reprendre au lancement ; mêmes choix dans
Fichier › Arrêter les agents et sur la commande de l'orchestrateur. Moteur : `Orchestrator::interruptAll`,
`finishThenPause` (pause, tâches relevées pendant la pause : `draining`), `suspend` (tâches renvoyées avec
« Reprise après interruption », `resumeOnLaunch`). Arrière-plan : fenêtre cachée, `<données>/arriere-plan.lock`
rafraîchi toutes les 2 s ; une instance lancée sur le MÊME dossier de données dépose `arriere-plan.reveil` et se
ferme (l'autre rouvre sa fenêtre). Conversations coupées par « Sauvegarder » : `Settings::resumeConversations`.

### Interrompre un agent

Interrompre UN agent : bouton « Arrêter » de sa carte (équipe), menu du panneau Projets, Fichier › Arrêter les agents ›
Interrompre un agent → fenêtre `drawAgentStopDialog` (raison facultative) → `Orchestrator::interruptAgent` ; le cerveau
le peut aussi par `@@INTERROMPRE <agent> [| raison] … @@FIN` (réglage `brainInterrupts`, défaut oui). Tâche marquée
`stopNote`/`stopBy`, relevée par `collectStopped` dès que le tour s'arrête (processus arrêté par `forceStop` après 30 s
sans effet), JAMAIS intégrée (`integ.finish` → sauvegarde orch/rejet/…) ; tâches en file annulées. Une tâche coupée
depuis sa conversation (Échap) est reconnue par `ClaudeSession::interruptCount` et traitée de même.

### Demandes d'autorisation des agents

Demandes d'autorisation des agents (ce que leur mode, même « auto », renvoie à `can_use_tool`) :
`OrchestratorSettings::agentApprovals` "ask" | "edits" (Edit/Write/MultiEdit/NotebookEdit accordés) | "all"
(défaut : tout, sortie du mode plan et outils MCP compris). `_orchestrateur.json` version 5 : à la première lecture
d'un état plus ancien, "edits" ou l'absence devient "all" ; "ask" est gardé, et un "edits" choisi ensuite aussi.
Appliqué par `App::autoApproveAgents`, dès réception (avant notification et journal d'activité) puis avant
`orch_->tick`, aux agents au travail (`Orchestrator::agentAtWork` : tâche envoyée, en intégration ou renvoyée en
correction, sous-équipes et super agents compris) et, sous "all", aux outils du cerveau (pas à ses questions) ; chaque
accord au journal. Hors "ask", une AskUserQuestion d'agent est refusée avec `kAgentAloneAnswer` (décider seul, le
signaler au compte rendu).

Ce qui reste en attente se règle sans ouvrir la conversation : zone « À traiter » en tête de la page Orchestrateur
(`drawOrchestratorRequests`, sur `orchestrationConversations()`), et carte ouverte du tableau de bord (avec raccourcis Alt+A/T/R et commande affichée). Composant commun :
`App::drawPendingRequest` (PermissionPanel.cpp : autorisation, question, plan), réponse par `App::answerRequest` —
toute nouvelle présentation appelle ces deux fonctions. Le signal d'attente d'un participant fait clignoter la page
Orchestrateur, pas son onglet. Captures : `--panel orchestrator:demandes|dashboard:demandes` (demandes inventées).

**Source unique** des demandes en attente : `app::listRequests` (DashModel, testé), alimentée par `App::dashRequests` —
tableau de bord, compteur « ⚠ N » de la barre de titre et ligne « À vous » la lisent ; une ligne par demande, plus la
question du chef de projet.

**Page « Tableau de bord »** (`App::drawDashboard`, `ui/FeedPage.cpp` ; fonctions communes dans `ui/Dashboard.cpp`) :
une colonne centrée, aussi dans la fenêtre détachée. « Depuis … » (« Voir », « Masquer »), filtres « Tout · À traiter ·
En cours · Résultats », recherche, projet, « Activité », « Tout interrompre » ; puis les
demandes, les travaux délégués, les discussions et « Plus anciens » (travaux terminés ou au repos, discussions au-delà
de 8 ou de 3 jours) ; en bas le champ « Demander | Déléguer ».
- Une seule demande ouverte (celle que vise `DashQueue`), les autres sur deux lignes : clic ou Entrée les ouvre. Elle
  porte Alt+A/T/R, 1 à 9, Ctrl+Entrée, « Passer » et « Ouvrir » ; boutons inertes un instant après un changement.
- Un seul élément déplié : travail (`drawDashOrchestration`, sans répéter titre ni état) ou discussion (état, modèle,
  contexte, coût, « Ouvrir », puis `drawConversation` avec `feedEmbed_` : ni éditeur ni demandes).
- Clavier : flèches, Entrée, Échap, pris à la navigation d'ImGui (`SetKeyOwner`) hors saisie et menus ; Tab la rend.
- ⚠ Seule une discussion dépliée est tenue à sa place à l'écran : un travail déplié laisse voir les demandes en tête.
- ⚠ `feedCard_` replie « Précisions » dans le formulaire du chef de projet ; les autres pages ne changent pas.
- « Démarrer » passe par `delegateStart` (brouillon partagé avec le formulaire et la page Orchestrateur). Essai : `banc.py l`.
- Notifications (page Tableau de bord et fenêtre détachée) : bande réservée entre la liste et le champ, trois au plus, les erreurs d'abord ; celle qui annonce une demande affichée dans la page est omise (elle reste dans « Activité »). Reconnaissance par le texte du journal (`announces`, `app/DashModel.cpp`, testé par `tests/test_dashboard.cpp`) : à suivre si ces textes changent. Ailleurs : en haut à droite.

**Ligne « À vous »** (`ui/RequestBar.cpp`) : sous la barre de menus, hauteur fixe, sur toutes les pages sauf le tableau
de bord. `barRequests` écarte ce qui est déjà sous les yeux (conversation affichée ; page Orchestrateur). Réponse sur la
ligne (autorisation, choix court unique) ou volet « Voir », par identifiant ; boutons inertes 0,6 s après un changement
de demande ; suppression ou envoi en ligne (`commandRisk`) : pas de bouton orange. Captures :
`--panel a-vous[:voir|:clics]` (`clics` répond par événements ImGui et trace chaque clic sur la sortie d'erreur).

**Champ du bas** : une seule puce « modèle, réflexion, mode » (`drawSettingsChip`, `ui/PromptEditor.cpp`, la même que sous
une conversation). Sans discussion dépliée, les choix vont dans `feed_.next` (`NextChoices`, `app/DashModel`) et
s'appliquent à la discussion créée par `feedSend`, sans toucher `defaultConfig`. « Déléguer » : budget, équipe et modèles
du projet, « Modifier » (réglages de l'orchestrateur) et « Plus de réglages… » (la saisie passe au formulaire et revient
s'il est fermé sans démarrer : `handToForm` / `takeFromForm`).

**Formulaire « Déléguer »** (`ui/DelegateForm.cpp`, fenêtre modale du tableau de bord, ouverte par « Plus de réglages… » ou la palette) : projet, objectif, budget, puis
`loadOrchestrator` et `orchestratorStart`. ⚠ Avant « Démarrer », ne jamais appeler `loadOrchestrator` (il enregistre et
archive les consignes préparées) : l'aperçu passe par `delegatePreview` (DashModel, lecture seule). La raison de blocage
`launchBlock` sert aussi au bouton « Démarrer » de la page Orchestrateur. La saisie est gardée par projet pendant la
session. Captures : `--panel dashboard:deleguer[-saisi|-commencer|-perso]` (`-commencer` lance vraiment : `claudeExe` factice).
Budget « Personnalisé » (liste, et 5e carte des réglages) : `drawBudgetCustom` (barre de session + curseurs, $ en API) ;
logique dans `Orchestrator` (`BudgetChoice`, `applyBudgetMarkers`), retenue par projet en mémoire. Un repère posé à la main ne
correspond à aucun niveau. Dans « Déléguer », les valeurs restent dans le brouillon (`applyDraftBudget` au lancement).
Captures : `--panel orchestrator:perso`.

**Champ d'objectif** (2026-12-23 ; page, réglages et « Déléguer » : `drawObjectiveEditor`, règles pures
`objectiveView`, `lastRun` dans DashModel). Jamais lancé : vide, le texte type n'est qu'un exemple grisé
(`exampleObjective` ; celui qu'une version précédente enregistrait d'office est effacé). Arrêté avant la fin : texte du
dernier lancement, mention et « Effacer ». Terminé : champ vide et « Reprendre l'objectif précédent ».
⚠ `settings.objective`, `suggest` et `suggestFocus` décrivent le lancement en cours ou le dernier : seuls un lancement
(`setRunObjective`), le Designer et les consignes préparées les changent. La page écrit la saisie en attente dans
`nextSuggest`, `nextObjective`, `nextFocus`.
**« Me proposer des améliorations »** : la précision est facultative et le bouton devient « Proposer ». L'orchestrateur
reçoit `runObjective()` (`suggestionObjective` : lecture seule, 3 à 6 propositions, un `@@HUMAIN` chacune, rien modifié
avant la réponse) ; ce texte composé ne s'affiche jamais dans le champ. Lire `runObjective()` / `hasRunObjective()`,
pas `objective`, pour tout ce qui part à Claude.

Les hooks PreToolUse et les refus du classifieur du mode auto restent des refus. ⚠ « Auto mode is
unavailable » (vérification du mode auto indisponible pour la session) = refus côté CLI, intermittent : aucun réglage
de ClaudeDesk n'y peut rien.

### Palette de commandes (Ctrl+K, Cmd+K sous macOS)

`app/PaletteModel.{h,cpp}` (sans ImGui, testé) : entrées, recherche (sans accents ni majuscules, mots dans n'importe
quel ordre, début de mot mieux classé, lettres oubliées à partir de trois tapées), entrées du champ vide (récentes de
la session puis suggestions, 9 au plus), replis « Poser cette question » / « Déléguer ce travail » (préremplis, jamais
envoyés). `ui/CommandPalette.cpp` : contenu (`buildPaletteItems`, construit à l'ouverture seulement) et fenêtre modale.
Chaque entrée appelle la fonction de l'application déjà utilisée par les menus ; une action impossible est grisée avec
sa raison. Réglages d'orchestration : catalogue `OrchSettingsModel`, ouverts par le champ « Chercher un réglage ».
⚠ La palette ouverte, les raccourcis globaux sont suspendus ; elle ne s'ouvre pas par-dessus une autre fenêtre modale.
⚠ Les noms des sections de la Configuration y sont recopiés (même rang que `kSections`, `ConfigPanel.cpp`).
Captures : `--panel palette`, `palette:<saisie>`.

### Worktrees (Integrator) — isolation des agents

`Worktrees` (`Integrator` : isolation des agents, `OrchestratorSettings::isolation` — un worktree git par agent dans
`<dépôt>.agents/<agent>` (branche `orch/<agent>`), fusion squash + vérification (commande du projet, sinon `Verifier`
CMake, filtre `tests=` des délégations) dans `<dépôt>.agents/_integration` (branche `orch/integration`), avance
rapide de la branche de l'humain seulement si son arbre est propre. Commande de préparation
(`IsolationSettings::setupCommand`) lancée une fois par worktree neuf, agents et `_integration`. Dossiers partagés
(`IsolationSettings::sharedDirs`, défaut `_captures`) : `linkSharedDirs` pose dans chaque worktree d'agent un lien
vers le dossier du projet principal (`util::linkDirectory` : jonction NTFS sans droit particulier, lien symbolique
ailleurs) et l'exclut par `/<chemin>` dans info/exclude (sans « / » final ; vérifié : git voit la jonction comme un
dossier). ⚠ Ne jamais `remove_all` un dossier qui contient une jonction : retirer le lien d'abord (`fs::remove`). Branches
d'expérience : `branche=exp/x` dans une délégation (`Delegation::branch`, `validTaskBranch`) fait travailler l'agent
sur cette branche (créée depuis l'intégration ou reprise), committée sans fusion (`AgentStage::Branched`, ligne
**Branche** du compte rendu) ; l'adoption passe par une tâche normale qui `git merge --squash` la branche. Une tâche isolée n'est « done » qu'après
l'intégration (`OrchTask::integrating`) ; conflit / tests rouges renvoyés à l'agent (`tickIsolation`). États sur les
cartes : `App::agentView` (`detail`, `since`), ligne `drawIntegrationLine`. Spec `docs/worktrees/00-spec.md`, banc
`docs/worktrees/banc/creer_banc.py` (+ `--orchestrate -` : objectif et réglages enregistrés))

## src/claude/Artifacts, src/ui — Résultats (aperçus)

**Résultats (aperçus)** : `src/claude/Artifacts` (détection : outils d'écriture, chemins cités et vérifiés sur le disque,
images rendues par les outils ; `freezeTurnArtifacts` fige la liste dans `Entry::artifacts` en fin de tour ;
`Entry::media` = images jointes ou rendues, dans `<data>/images/<conversation>`), `src/util/DocText` (Word, Excel,
PowerPoint, notebook, CSV, SVG), `src/ui/Preview` (`PreviewStore` : deux fils, textures bornées, conversions gardées 14 j
dans `<data>/apercus`), `src/ui/ShellThumb.cpp` (vignettes de l'Explorateur, navigateur sans fenêtre et SANS réseau : ne
pas lever ce blocage, la page exécute du code produit par un modèle), `src/ui/ArtifactsView.cpp` (bande sous chaque tour,
visionneuse, galerie, onglet « Résultats » de l'orchestrateur, `drawInlineImage` pour `![…](fichier)`). Pendant un tour (et toujours dans la
discussion d'orchestration) : une ligne « N résultats » seulement ; la bande vient à la fin, en ordre d'arrivée, puis ne change plus.
L'onglet « Résultats » montre « À voir » et « Historique » (par tâche de `_taches.jsonl`, sinon par jour) à partir de
`sortArtifacts` / `artifactHistory` ; `src/app/OrchResults` lit les conversations fermées (fichiers et réponses `@@HUMAIN` /
`@@TERMINE`) et `<projet>/_choix-resultats.json` (choix au clic droit). Tri refait seulement quand ses entrées changent. Dans la
discussion d'orchestration, les compteurs ne comptent que « À voir » et ouvrent cet onglet (le menu « Résultats » de
l'arbre aussi). Une autre conversation est triée de même, la réponse de chaque tour tenant lieu de bilan : galerie (« À voir » puis
« Fichiers de travail » replié), compteur du lien « Résultats » et bande de fin de tour (vignettes « À voir », puis une
ligne « Fichiers de travail · N » qui ouvre la galerie). `src/ui/VideoPlayer` : lecture des vidéos ET des sons dans la visionneuse
(`App::drawPlayer`) par le décodeur du système — AVFoundation (`VideoPlayer_mac.mm`), Media Foundation (mfplat.dll chargée à la
demande : ne pas l'ajouter aux bibliothèques liées, elle manque aux Windows « N ») ; format refusé → « Lecteur du système ». Réglages
`artifactPreviews`, `webPreviews`. `third_party/stb/stb_image.h` : domaine public.
Tri et historique, sans interface ni disque : `sortArtifacts` (« À voir » / « Fichiers de travail » : choix de
l'utilisateur, puis cité dans @@HUMAIN / @@TERMINE, dossier de travail, puis ce qui est remis : format à remettre,
dossier de livraison, mode d'emploi à la racine ou dans `docs/`, page web ; les dossiers d'essai restent au travail ;
une seule copie par fichier)
et `artifactHistory` (par tâche, sinon par jour). Choix enregistrés : `ArtifactChoices` (chemins relatifs au projet).
`src/claude/TaskHistory` : une ligne par tâche finie dans `<projet>/_taches.jsonl` (1000 dernières, réécriture atomique),
écrite par `Orchestrator::traceDoneTasks` avant que la tâche soit retirée ; `readTaskHistory` la relit pour
`artifactHistory`. ⚠ Ne relire que si `taskHistoryRevision()` a changé.

## src/ui — panneaux

### Panneau « Projets », Icons et autres panneaux

`src/ui` — panneaux ImGui : `ConversationView`, `PromptEditor`, `ConfigPanel`,
`WorkspacePanel` (panneau « Projets » — l'ancien « Espace de travail » / « mode cowork », renommé : ne plus écrire
« cowork » dans l'interface ; arbre à icônes, explorateur du dossier de travail, fichiers de référence
`Folder::files`, dépôt de fichiers `dropOnProjects` ; projet orchestré : nœud « Orchestrateur » › agents › discussions ;
une discussion = suite de sessions reliées par `ConversationMeta::continues` (rotation de contexte, « Repartir du
récap »), regroupées par `ws::conversationChains` — liens déduits des dates pour les anciennes conversations), `Icons` (icônes vectorielles dessinées à la main : les emoji
ne s'affichent pas dans les libellés ; `ui::iconTreeNode`, `ui::icon`, `ui::fileIcon`), `Dashboard`, `UsagePanel`, `PermissionPanel`, `Markdown`, `Theme`, `Anim`, `Tutorial`.

### Importer des discussions (ResumePanel)

Fenêtre « Importer » (`src/ui/ResumePanel.cpp`) : la SEULE entrée d'import, toujours par `App::openImport(ImportView, intoFolder)` ;
écran de choix `drawImportHome` → discussions du poste, export claude.ai, ou projet ClaudeDesk (`drawProjectImportForm`,
TransferPanel.cpp). `importArchive` reconnaît un .zip (glissé ou choisi au mauvais endroit). Destination « Un dossier
existant » : `importAll` avec `fullOutputs`, jamais de doublon (`knownConversations`). Ne pas recréer de fenêtre d'import
à part.

### OrchestratorPanel — page Orchestrateur

`OrchestratorPanel` (page 2 « Orchestrateur », Ctrl+3, + `AppOrchHost`, l'adaptateur moteur ↔ conversations ; état dans
`<projet>/_orchestrateur.json`). La discussion du cerveau est exclue des onglets (`isOrchBrain`) et rendue en cartes
(`drawBrainEntry`) ; le tableau de bord en fait une ligne, détail et équipe dépliés dessous (`drawDashOrchestration`) ; l'ordre et la sélection des demandes sont dans `app/DashModel` (testé sans fenêtre) ; `dashCollect` est le seul passage vers orchestrations et conversations.
**Arrêter depuis le tableau de bord** : ligne repliée en cours (« Interrompre ») et, quand la discussion visée par le champ
travaille, bouton d'arrêt à côté d'« Envoyer » (`drawFeedComposer`) : il reste visible quelle que soit la position dans le
fil. ⚠ Échap n'y interrompt pas : il replie la discussion. ⚠ Le bouton « ↓ » du fil remonté replace le curseur sans rien
poser : la carte dépliée ajoute un élément vide après `drawConversation`, sinon ImGui s'arrête en Debug.
Orchestrations non chargées : `app/DashSaved` (testé) n'extrait que les champs affichés, en tâche de fond, et ne relit un fichier que si sa date ou sa taille change
(attendu au démarrage seulement) ; ⚠ une règle de `fromJson` qui change état, étape, plafond ou journal se reporte dans `dashRecord`.

### LoginPanel — connexion à Claude

`LoginPanel` (fenêtre « Connexion à Claude » : `claude auth login` lancé dans une fenêtre de terminal via
`TerminalProcess`, connexion détectée par `auth status` toutes les 2 s, puis renvoi des messages refusés
(`ClaudeSession::resendLast`) ; l'orchestrateur est mis en pause à l'échec et repris après ; un tour refusé
faute de connexion ne compte pas dans `stats.turns`). Carte d'erreur : `drawAuthErrorCard`.

### Relire les modifications, commit et envoi (`ReviewPanel`, `claude/ChangeReview`, 2026-12-26)

Fenêtre « Modifications » (puce de l'en-tête, « … », menu Session, palette) : différences du dépôt, « Cette conversation »
ou « Tout le dépôt » ; un clic sur une ligne ouvre une remarque, et « Envoyer à Claude » les envoie en un seul message
(`reviewMessage`). Hors d'un dépôt git, les différences viennent des appels Edit / Write (`filesFromEntries`).
« Commit et envoi… » : commit seul, avec push, ou avec pull request (`gh`). `Sender` s'arrête à la première erreur et ne
force JAMAIS un push ; seuls les fichiers cochés partent, ce que l'utilisateur a déjà préparé (`git add`) reste préparé.
`secretWarnings` signale clés et `.env` sans afficher leur valeur ; les commits déjà faits ne sont pas contrôlés.
Rien ne part sans clic. Tests : `tests/test_change_review.cpp` (vrais dépôts temporaires, distant local).

### Dupliquer, revenir avant un message (`ConversationActions.cpp`, 2026-12-26)

Dupliquer : `claude::duplicateSession` copie aussitôt le fichier de session et `file-history` sous un nouvel identifiant.
⚠ Pas `--fork-session` : il ne copie qu'au premier message, avec ce que l'originale a reçu ou perdu entre-temps.
Revenir : `ClaudeSession::previewRewind` → fenêtre → `applyRewind`. Les fichiers suivis sont ceux des outils Edit / Write,
pas ceux d'une commande. Session impossible à raccourcir : elle est abandonnée et le fil restant est réinjecté (`contextFor`).
⚠ `rewindFinish` peut arrêter le processus pendant la lecture de ses lignes : `update` teste `process_` après chaque ligne.
Interdit pendant une réponse et pour les conversations de l'orchestrateur (`conversationActionBlocked`).

### Tâches planifiées (`app/Schedule`, `ui/SchedulePanel.cpp`, 2026-12-26)

Fichier › « Tâches planifiées… », `<data>/taches-planifiees.json`. Chaque départ ouvre une conversation ; il attend (note
sur la tâche) sans connexion ou au plafond de dépenses. ClaudeDesk doit tourner : plusieurs échéances manquées ne font
qu'un départ, ou aucun sans « Rattraper ».

### Zone de notification (`app/Tray.cpp`, 2026-12-26)

Réglage `closeToTray` (désactivé par défaut) : la croix cache la fenêtre, tout continue. À ne pas confondre avec
`backgroundQuit_` (StopAgents), qui ferme ClaudeDesk quand les agents ont fini. Même fichier de présence : relancer
ClaudeDesk rouvre la fenêtre. Une nouvelle demande la ramène dans la barre des tâches, sans prendre le focus.

### Attention — signaux

`Attention` (signaux : bouton de page / onglet qui clignote puis reste teinté quand sa section change d'état hors
de la vue — `flash`, `flashColor`, `tickAttention`).

### Onglets et conversations des agents

Fermer l'onglet d'un agent suivi par l'orchestrateur ne coupe PAS sa tâche : `OpenConversation::hiddenTab`
(`orchKeepsAlive`, libéré par `releaseHiddenTabs`) ; les autres processus s'arrêtent en arrière-plan (`stop(false)`).
Les conversations que l'orchestrateur ouvre lui-même (`openAgent`, `ensureOpen`, rotation) démarrent SANS onglet
(`AppOrchHost::background`) : elles n'apparaissent dans le cockpit que sur « Ouvrir » (→ `focusConversation`) —
demande de l'utilisateur, fermer les onglets un à un l'agaçait. Une décision attendue fait clignoter la page Orchestrateur.

### DesignerPanel

`DesignerPanel` (page 3 « Designer », Ctrl+4 : Décrire → Clarifier → Ajuster → Créer ; brouillon `designer.json`).

### Dictée

**Dictée** (`src/ui/Dictation`) : celle du système, jamais d'accès au micro par ClaudeDesk. macOS : `[NSApp startDictation:]` par
le runtime Objective-C ; Windows : Win+H par `SendInput` ; Linux : boutons masqués. Un nouveau champ de texte libre se dessine
dans `ui::withMic(id, largeur, …)` ; ⚠ l'élément ImGui suivant est alors le GROUPE (relever `IsItemFocused` dans la fonction).

### Barre de titre intégrée (Windows)

Barre de titre intégrée (Windows) : fenêtre `SDL_WINDOW_BORDERLESS`, la barre de menus en tient lieu. Zones de
déplacement géométriques (`titleDrag_`, relevées par `drawMenuBar` : icône + vide entre les pages et la droite) lues
par `App::titleHitTest` (SDL_SetWindowHitTest, bords de redimensionnement) ; boutons `drawWindowControls`. Un nouvel
élément dans la barre de menus doit rester hors de ces zones, sinon il ne reçoit plus la souris (clic = déplacement).
La fenêtre détachée du tableau de bord garde sa barre native.

### Mode simplifié (`ui/StepPage.cpp`, `ui/StepFlows.cpp`, `app/StepModel.h`)
Écrans à un seul choix ou un seul contenu, dessinés à la place du dockspace (menu, barre d'état et « À vous » masqués,
raccourcis globaux coupés ; avec la barre de titre intégrée, seuls le déplacement et les boutons de fenêtre restent).
Réglage `simpleMode` (`settings.json`, désactivé par défaut) : case dans Configuration › Apparence, menu Affichage,
palette ; `setSimpleMode` agit à l'image suivante et garde la discussion ouverte. Sortie : Accueil › Régler ›
« Revenir à l'interface complète » (rappelée par F1).
Chiffres : `stepDigit` (jamais pendant une saisie) ; 9 choix au plus, puis « Page suivante ».
La discussion est `drawConversation(oc, true)` : fil et demandes, sans saisie. ⚠ Échap est lu avant le champ de saisie,
sinon ImGui annule le texte. Les parcours non repris ouvrent la page complète (`leaveStepPage`), Échap ramène.
Autorisations et départs : `requestSummary`, `requestAlways`, `delegateBlockFor`, communs à l'interface complète.
⚠ Tailles : `step::textSize` donne la taille ImGui d'un corps en pixels (24 au moins), d'après la capitale mesurée.
Les notifications ont une bande réservée au-dessus du pied d'écran (la dernière seule).
`--panel etape:[accueil|projet|ecrire|lecture|options|modele|aide|repondre|confier|retrouver|regler]` ouvre le mode sans
modifier les réglages ; les autres `--panel` ouvrent l'interface complète. Essais au clavier : scénarios `m`, `n`, `o`
de `docs/refonte/banc-multi/banc.py`.

### Pages plein écran (`beginPage`)

Pages 1 à 3 (fenêtres plein écran) : un clic dans la page ou son retour à l'écran la passait DEVANT les fenêtres
flottantes (« Échange avec Claude », guide, notifications…), perdues derrière elle. `beginPage` (App.cpp) la renvoie
au fond à chaque image, juste devant l'hôte du dockspace. Ne pas recréer de fenêtre plein écran sans passer par là.

### Configuration, zones redimensionnables, panneaux

- Cockpit : seuls Projets et la conversation sont ouverts par défaut ; l'état des quatre panneaux est retenu
(`Settings::panel*`), sauf pendant la visite guidée, qui les ouvre puis les remet. Sous 900 px (`App::narrow`), Projets
n'est plus dessiné à son ancrage (`imgui.ini` intact) et s'ouvre en volet (`drawProjectsOverlay`) ; la barre de titre
réunit ses menus sous « ≡ » si la place manque.
- Configuration : sections (`configTab_`) 0 Modèle · 1 Mode · 2 Outils · 3 Instructions · 4 Avancé · 5 Général ·
6 Performances · 7 Apparence ; liste à gauche si le panneau est large, sélecteur déroulant sinon. Les préférences
s'enregistrent seules (`App::autosaveSettings`, comparaison de `Settings::dump()` toutes les 3 s).
- Composants cliquables (Theme.h) : `ui::cardButton` (carte dessinée à la main, atteinte au clavier : jamais un
  `InvisibleButton` nu), `ui::smallButton` / `ui::iconButton` (24 px au moins, au lieu de `SmallButton`),
  `ui::pushAccentButton` (fond `accentFill`, texte `onAccent`). Une zone de mise en page (`BeginChild`) porte
  `ImGuiChildFlags_NavFlattened`, sinon Tab n'y entre pas. Couleurs : `ui/ThemeColors.h`, contrastes vérifiés par
  `tests/test_theme.cpp`.
- Curseurs : `ui::sliderInt` / `ui::sliderFloat` (jamais ceux d’ImGui) : valeur à droite de la barre, place fixe (`SliderText.h`), largeur demandée = barre + valeur ; `IsItemHovered` & co. visent la barre.
- Zones redimensionnables : `ui::splitter` (Theme.h ; glisser, double-clic = taille par défaut), tailles en fractions
dans Settings (page Orchestrateur : `orchLeftFrac`).
- Page Orchestrateur au repos (avant le départ, `drawOrchestratorRest`) : choix du projet, objectif, budget (« Détail »
  déplie la carte « Budget »), équipe, réglages résumés, « Démarrer ». Terminée : en-tête, bilan
  (`drawOrchestratorBilan`), puis le même formulaire avec « Relancer ». Champs, règle de blocage et lancement sont
  ceux de « Déléguer » (`launchObjectiveField`, `launchBudgetCombo`, `launchCheckFor`, `launchOrchestration`,
  DelegateForm.cpp). Discussion masquée tant qu'aucune conversation « Orchestrateur » n'existe.
- En-tête : orchestration lancée (état autre que « Prêt »), une seule ligne (`drawOrchestratorHeaderLine` : projet,
  état, cycle, jauge, commandes, « Arrêter ▾ », « … » → journal). La jauge ou sa valeur déplie la carte « Budget » ;
  équipe et dernier événement sont en haut de l'onglet « Équipe ».
- Captures : `--panel orchestrator:encours[:budget]|pause|termine|bloque|detail` (exemples, rien n'est lancé).
- En-tête, barre de budget : en abonnement, `drawSessionBar(..., compact)` (mêmes calculs que la carte ; aucune barre sans
  mesure valable) ; en API, `drawBudgetGauge` seulement avec une limite. Capture : `--panel orchestrator:jauge:<cas>[:detail]`
  (`sanslimite`, `limite`, `repere`, `depasse`, `plafond`, `expiree`, `absente`, `api`, `apisanslimite`).
- Mesure d'usage : avec une orchestration en route, `autoRefreshUsage` relance `/usage` après 2 min sans mesure, même si des
  conversations travaillent (fenêtre au premier plan ou tableau de bord détaché).
- Réglages : une page (`drawOrchestratorSettings`) de groupes repliés (Objectif et budget, Modèles, Exécution en six
  sous-groupes, Économie) avec résumé des écarts au défaut et recherche. Liste, aides, recherche et résumés sans ImGui
  dans `app/OrchSettingsModel` : ⚠ tout nouveau réglage s'y déclare et se dessine sous `show("id")`, sinon la recherche
  l'ignore. `orchSettingsTab_` 1 à 4 ouvre un groupe, 5 Exécution › Suivi. Captures : `--panel
  orchestrator:budget|modeles|execution|economie`, `orchestrator:chercher:<mots>`.
L'éditeur d'une conversation ne dépasse jamais 35 % de la hauteur (fil toujours lisible, ConversationView.cpp).
- Panneaux : un seul × (sur l'onglet) — drapeaux `NoWindowMenuButton | NoCloseButton` sur le dockspace.

### Essai de bout en bout (`docs/refonte/banc-multi/`, `src/app/Scenario.cpp`)
- `python3 docs/refonte/banc-multi/banc.py [a…g]` : application `mac-debug` réelle, `faux_claude.py` désigné par
  `claudeExe`, dépôts, projets, données et `HOME` temporaires. Scénarios : deux à la fois, question pendant que l'autre
  finit, même dépôt refusé, « sauvegarder » puis relance, « laisser finir », arrêt forcé puis relance, budget
  « Personnalisé ». `--capture <f.png>` : les deux au travail. Le verdict est lu dans les fichiers produits.
- ⚠ Le banc refuse de démarrer si `claudeExe` n'est pas le faux ou si un dossier n'est pas temporaire, et s'arrête si
  un autre `claude` apparaît parmi les processus de l'instance.
- `--scenario <f.json>` : étapes `lancer`, `attendre`, `repondre`, `reprendre`, `pause`, `fin`, par les fonctions
  d'`OrchControl.cpp` ; résultats dans `<f.json>.journal`. Exige `--data-dir` et `--workspace`.
- « Laisser finir » : les tâches parties se terminent, celles en file ne partent pas, chaque orchestration reste en
  pause et ne repart pas seule.

## Modes d'économie slow / ultra low (modèle local)

**Modes d'économie slow / ultra low** (branche `feature/local-modes`, docs `docs/local-modes/` : 00 architecture,
01 plan, 02 utilisation, 03 démo et banc) : modèle local Qwen via llama-server (`C:\llm`, 127.0.0.1 seulement).
`LocalModes` (réglages), `LocalHttp`/`LocalScheduler` (client, serveur, file GPU), `Verifier` (chemins figés SHA-256,
build -Werror, ctest filtré par `tests`, tests cachés `.claudedesk/acceptance/`), `LocalWorker` (boucle d'outils,
rapport JSON), `Reviewer` (relecture Claude, jamais locale), `LocalTask` (`@@TACHE_LOCALE`, consignes du cerveau),
`RoutingStats` (journal `<data>/local-modes/attempts.jsonl`), `LocalLane` (tentatives, vérification), `QuotaPacer`
(courbe du forfait), `LocalRuntime` (assemblage pour l'App) ; UI `src/ui/LocalModesPanel.cpp` (carte Pilotage, onglet
Économie). Démo : `--mode ultra_low --target N
--margin --reserve --horizon --budget`. Banc sans quota : `CLAUDEDESK_LANE_BENCH=<modèle> desk_tests -tc="banc de la voie*"`.
⚠ Avec `ANTHROPIC_API_KEY` dans l'environnement et la facturation sur « auto », une instance de test facture la clé
API (pas de fenêtre de 5 h) : `"authMode": "subscription"` dans son settings.json.

## src/providers — comptes d'IA multiples

`src/providers` — **comptes d'IA multiples** (spec `docs/multi-fournisseurs/00-spec.md`, inspiré de free-claude-code) :
`Catalog` (fournisseurs, niveaux haiku/sonnet/opus, prix de référence), `Accounts` (`AccountBook` : comptes,
abonnements, `RoutingPolicy` ; `<data>/accounts.json`, clés `<data>/accounts/<id>.key` en DPAPI), `Ledger` (usage par
compte, pauses, quotas ; `<data>/accounts-usage.json`), `Translate` (Messages ⇄ Chat Completions, flux SSE),
`Upstream_win` (WinHTTP) / `Upstream_curl` (macOS), `Gateway` (passerelle 127.0.0.1 : routes, secours, pauses ;
plus aucun compte → 400 marqué `[ClaudeDesk]`), `Router` (politique, niveaux, confidentialité, voies), `Hub` (façade :
environnement d'un processus, usage des autres comptes Claude, journal). Environnement par processus :
`ClaudeSession::envProvider`, `OneShot::extraEnv` → `Process::extraEnv`. App : `src/ui/AccountsPanel.cpp` (page 4
« Comptes », Ctrl+5 ; `sessionEnvironment`, `onProviderUnavailable` → renvoi sur Claude différé dans `tickAccounts`,
`accountTurnFinished` : coût d'un tour passé par la passerelle = équivalent Claude, JAMAIS compté dans ApiBudget ;
`routeOneShot` pour les récaps (servis ailleurs : `OneShot::fallbackAfterSec` 90 s puis `moveOneShotToClaude` ; récap attendu par une rotation de contexte ou du cerveau = toujours sur Claude, `requestRecap(id, true)` ; délai d'inactivité amont 90 s, `UpstreamRequest::idleTimeoutMs`) ; `orchPrepareAccount`/`orchLanesNote` pour l'orchestrateur, `voie=` dans
`@@DELEGUER`). `SessionConfig::account` ("" = auto), `Folder::confidential` (menu du projet). Banc sans quota : faux fournisseur
`docs/multi-fournisseurs/banc/faux_fournisseur.py` + compte `ollama` pointé dessus dans une instance isolée.

## src/workspace — espace de travail

### Workspace

`src/workspace` — `Workspace` : vrais dossiers + `_dossier.json` + `*.conv.json`, corbeille, `buildContext`

### ProjectResume — reprise d'un projet Claude

`workspace/ProjectResume` (reprise d'un projet Claude, même fenêtre, spec
`docs/etudes-features/reprise-projet-claude.md`) : discussions de `~/.claude/projects` avec les titres de l'application
(`%APPDATA%/Claude/claude-code-sessions/**/local_*.json`, `cliSessionId`) et export claude.ai (format non documenté : lecture
tolérante, jamais essayée sur un vrai export) → thème « Historique » (`Folder::archive`), résumés puis HISTORIQUE.md, puis
Designer avec `DesignerDraft::targetProject` (l'équipe s'ajoute au projet existant). ⚠ Tout sous-dossier d'un projet est un
agent SAUF les archives : pour l'équipe, toujours `Folder::agents()`, jamais `children`. Vrais messages de l'utilisateur :
toujours `claude::humanPrompt` (messages `<wake>` des projets, rappels, `origin.kind`). Appels toujours sur le compte Claude
par défaut, texte passé par `redactSecrets`.

### ProjectKind — types de projets

`ProjectKind` (types de projets — logiciel, idées et concept, analyse de données, rapport/audit, hybride, auto, question :
ClaudeDesk n'est PAS réservé aux développeurs. Le type règle le Designer, le prompt de l'orchestrateur (« Nature du
projet »), les consignes et le « Vérifié » des tâches d'agents, la mémoire injectée et les libellés. Enregistré dans
`_dossier.json` (`projectKind`) et `OrchestratorSettings::projectKind` ; défaut « software » pour l'existant).

### ProjectTransfer — transfert entre machines

`ProjectTransfer` (transfert de projets entre machines : `planExport` → `writeExport` = archive .zip `util/Zip`
(zlib, sans ZIP64) avec manifeste `claudedesk-projet.json`, `projet/`, `travail/` (fichiers modifiés par les agents =
`fileEditsSince` des conversations + `git status` + `.claudedesk/` ; ou tout le dossier via `git ls-files -co
--exclude-standard`), `agents/<agent>/` (worktrees), `claude/<dossier encodé>/` (sessions .jsonl + mémoire, pour
`--resume`), `git/depot.bundle` ; `importProject` : `PathMap` réécrit les chemins des JSON (sauf "entries") et le
"cwd" des sessions (rangées sous le dossier encodé du NOUVEAU dossier), orchestration mise en pause, rien d'écrasé
(fichier différent → `<Projets>/.corbeille/import …/`, session plus complète ici gardée), extraction dans
`<Projets>/.import-xxxx` puis `App::finishProjectImport` (ancien projet à la corbeille si « Remplacer », copie =
nouveaux identifiants). UI `src/ui/TransferPanel.cpp` (threads + `transfer::Progress`), Fichier › Exporter /
Importer…, menu du projet, archive glissée sur la fenêtre. Tests `tests/test_transfer.cpp` (dont un vrai
dépôt git).
Gros fichiers (au-delà de `largeThreshold`, 512 Mo par défaut, réglable dans la fenêtre ; ou les plus gros tant que
l'archive dépasse `archiveLimit` 3,5 Gio) : `ExportPlan::large`, carte `drawLargeFilesCard` → `pushLargeFiles` :
`git init` si pas de dépôt, distant `origin` existant sinon `gh repo create --private` (ou adresse donnée), commit
par Git LFS sur la branche `claudedesk/transfert` construit avec un INDEX TEMPORAIRE (`GIT_INDEX_FILE`) et des
attributs temporaires (`core.attributesFile`, filtres LFS passés en `-c`) : index, branches et `.gitattributes` de
l'utilisateur intacts ; parent = branche du distant (jamais de push forcé) ; copie locale des objets LFS supprimée
après l'envoi. Manifeste `largeFiles` (distant, branche, commit, liste). Import : `fetchLargeFiles` clone la branche
dans `<corbeille>/import …/_git-transfert` puis place les fichiers. `--panel export:<zip>` n'envoie JAMAIS par git
(créerait un vrai dépôt GitHub).

## outils — refonte de l'interface, audit, vérification Windows

**Refonte de l'interface** (docs `docs/refonte/` : 00 feuille de route, 01 amélioration continue) : versions en parallèle sur les
branches `exp/ui-a|b|c`. `outils/versions.py` (menu `versions.command` / `versions.bat`) compile chaque version en Debug dans
`<dépôt>.versions`, l'ouvre avec des données d'essai (`--titre` : nom affiché dans le titre) et fabrique la page de comparaison
`_captures/refonte/index.html` (pilote SDL `dummy` : aucune fenêtre ; les `--panel` de `SCREENS` sont un contrat).
`outils/audit_orchestrateur.py` : audit chiffré d'une orchestration, sans quota. `outils/verif_windows.py` : compile les
sources modifiées pour Windows depuis macOS (sans édition de liens).

## Lanceur et bascule

`outils/lanceur.sh` (double-clic : `ClaudeDesk.command` / `ClaudeDesk.bat`) propose et installe les mises à jour. Essais :
`bash outils/lanceur_test.sh` (dépôts jetables, fausse compilation). Deux commandes sans fenêtre ni question, pour
l'application ouverte :

- `lanceur.sh --preparer` : version visée = `main` local s'il est en avance sur `origin/main`, sinon `origin/main`
  (branches divergentes : rien). Compile en priorité basse dans `build/lanceur/source` (worktree git détaché, visible dans
  `git worktree list`, compilation incrémentale), essaie sans fenêtre (`SDL_VIDEO_DRIVER=dummy`, rendu logiciel, données
  jetables : le rendu GPU n'est donc pas essayé), puis range la version dans `build/lanceur/prete`. Ni les fichiers ni la
  branche du dossier de l'utilisateur ne changent, `build/<preset>` non plus.
- `lanceur.sh --basculer <pid>` : attend la fin du processus sans le tuer (120 s), installe la version prête, l'ouvre.
  Dossier propre, sur `main` et en retard : avancé par `merge --ff-only`. En cas d'échec, l'exécutable qui tournait est
  rouvert. À lancer détaché (ni groupe de processus ni « job » tué à la fermeture) ; l'application se ferme ensuite.
  `<pid>` est celui du système (sous Windows : le PID Windows, pas celui de MSYS).

| Code | Sens |
|---|---|
| 0 | préparée, rien à faire, ou bascule faite |
| 1 | `--basculer` sans version prête (l'application est rouverte) |
| 2 | échec (`--basculer` : version précédente rouverte) |
| 3 | un autre lanceur travaille (`--basculer` : après 30 s, attend la fermeture puis rouvre la version en place) |
| 4 | l'application ne s'est pas fermée : rien n'a changé |
| 64 | mauvais usage |

**`build/lanceur/bascule.txt`** (UTF-8, remplacé d'un coup : jamais lu à moitié), une ligne `cle=valeur` par clé :
`etat` = `rien` · `preparation` · `prete` · `echec` ; `commit` (peut être vide) ; `message` (phrase en français, à
afficher) ; `date` (`2026-12-23T14:05:00+0100`). Proposer le redémarrage sur `etat=prete` seulement ; le résumé des
changements est dans `build/lanceur/nouveautes.txt`. Un `preparation` resté après une coupure est repris par le
`--preparer` suivant. Détail : `journal.log` (compilation, essai) et `fond.log` (modes sans fenêtre).

**Côté application** (`app/VersionSwitch.{h,cpp}`, dessin dans `AppMenus.cpp`) : présente seulement si l'exécutable est
dans un dépôt avec `outils/lanceur.sh`, jamais en Debug ni avec `--data-dir`. Un élément à droite de la barre du haut
(« Préparer », « Préparation… », « Redémarrer », « Réessayer » ; rien sinon). Le commit qui tourne est lu dans le fichier
`commit` voisin de l'exécutable ; compilation faite à la main : date du commit de `main` comparée à celle de
l'exécutable. Détection sans réseau, hors du fil d'interface, au démarrage puis toutes les 5 min ; `bascule.txt` relu au
plus toutes les 2 s. « Redémarrer » avec des agents au travail : « Quand ils auront fini » (10 s sans aucun travail) ou
« Maintenant » (« Sauvegarder l'état et fermer »). `--basculer` non lancé : l'application reste ouverte. Réglage
`prepareUpdates` (désactivé ; jamais sur batterie). Captures : `--panel
version:disponible|preparation|prete|echec|agents|attente|reglage` ; `version:redemarrer:<dépôt jetable>` lance pour de
bon son `outils/lanceur.sh` (essai avec un faux lanceur).

## src/util, tests

- `src/util` — chemins, chaînes, fichiers
- `tests/` — doctest (`desk_tests`) : protocole, workspace, chaînes, modèles

## assets, cmake — polices et icône

- Caractères (`ui/FontFallbacks.h`) : DejaVu Sans et Noto Emoji (sous-ensembles) fusionnées avant les secours système, `IMGUI_USE_WCHAR32` pour les emoji ; `tests/test_glyphs.cpp` échoue si un texte de `src/` n'a pas de dessin (ajouter un remplacement à `kGlyphRemaps`).
- Bloc dépliable : `ui::beginDisclosure` / `endDisclosure` (Theme.h), ligne « titre · résumé », état gardé par ImGui, `forceOpen` pour `--panel`.
- `assets/fonts` — polices fournies (IBM Plex Sans, Noto Sans, Inter, JetBrains Mono ; licence SIL OFL), copiées
dans `fonts/` à côté de l'exe ; `Settings::uiFont` ("plex"/"noto"/"inter"/"system"), `monoFont`, `fontWeight`
(RasterizerMultiply, 1,15). Style de VS Code (polices v3) : Segoe UI ("system") par défaut sous Windows, 17 px
(≈ 13 px CSS), texte gris clair (206, 202, 196) au lieu de presque blanc. Rendu par défaut : `fontRenderer` 3 = hinting de la police. Le rendu « sans grille » (1)
rend le texte FLOU (traits à cheval sur deux pixels) : l'utilisateur l'a rejeté. Migrations : `fontsVersion`
- `cmake/CopyRuntimeDeps.cmake` — copie des DLL à côté des exécutables
- `assets/icon` — icône : `make_icon.py` régénère `claudedesk.ico` (rendu agrandi jusqu'à 32 px) et
`src/ui/AppIconData.h` (PNG embarqué : barre de menus, icône de fenêtre hors Windows)

## Compilation : macOS et code propre à un système

**macOS** : presets `mac-debug` / `mac-release`, script `./mac.sh [release] [build]` (Homebrew) ;
`release.command` = équivalent de `release.bat` (double-clic dans le Finder).
Code spécifique isolé : `Process.cpp` (Win32) / `Process_posix.cpp`, `#ifdef _WIN32` dans
`util/Paths.cpp`, `util/Strings.cpp`, `CommandLine.cpp`, `ChildEnv.cpp` (stockage de la clé) et les listes de polices de `App.cpp`.
Le workflow `.github/workflows/macos.yml` compile et teste sur macOS à chaque push.

## Protocole CLI (vérifié)

`claude -p --input-format stream-json --output-format stream-json --verbose
--include-partial-messages --permission-prompt-tool stdio`. Contrôles disponibles : `initialize`,
`set_model`, `set_permission_mode`, `interrupt`, `rewind_files` (`user_message_id`, `dry_run`) et `rewind_conversation`
(`target_message_uuid`), vérifiés en 2.1.358 avec `CLAUDE_CODE_ENABLE_SDK_FILE_CHECKPOINTING=1` ; permissions via `control_request can_use_tool`.
**`set_effort` n'existe pas** → changer l'effort = relancer avec `--resume`.
`--append-system-prompt-file` fonctionne.

## Vrais clics dans les essais (`src/app/ClickProbe`, `docs/refonte/banc-clics/`)

Étapes de `--scenario` (instance isolée) : `cliquer` (`dans`, `rang`, `echec`), `saisir`, `touche`, `voir`, `absent`,
`capture` ; `delai` borne l'attente (5 s). Les éléments sont repérés par les points d'accroche de test d'ImGui
(`IMGUI_ENABLE_TEST_ENGINE`, **Debug seulement** : rien dans la Release) et les clics passent par sa file
d'événements, jamais par le système. Un clic échoue si l'élément est absent, grisé, hors de l'écran ou recouvert.

- Libellé : la partie visible (avant `##`) ; `##id` pour un champ sans libellé ; `Début*` pour un préfixe.
- Un élément dessiné à la main ou un texte simple n'est vu que s'il est nommé par `app::probe::name("…")`, juste
  après son dessin (lignes de la palette, texte de la carte de publication).
- ⚠ Pendant un scénario, la vraie souris et le vrai clavier sont ignorés par la fenêtre. La fenêtre détachée et les
  fenêtres de dialogue du système ne sont pas couvertes. `Ctrl` vaut Cmd sous macOS.
- `python3 docs/refonte/banc-clics/banc.py [--captures <dossier>]` : palette, réponse depuis « À vous », carte de
  publication (jamais « Oui, publier »), et la preuve qu'un clic impossible échoue.

## Texte sélectionnable à la souris (`src/ui/Markdown`)

- Tout ce qui passe par `ui::renderMarkdown` est sélectionnable d'office (bilan, question, plan, guide, résumés…).
- Texte simple qui se lit (compte rendu, erreur, chemin, journal) : `ui::plainText` au lieu de `TextUnformatted`,
  `TextWrapped` ou `TextColored`. Il compte pour un seul élément (`IsItemHovered`, `SameLine` marchent). Les libellés
  cliquables, eux, restent des éléments ImGui ordinaires.
- Plusieurs lignes à prendre d'un même glisser (journaux) : ouvrir un `ui::SelScope` autour de la boucle. Un texte qui change
  à chaque image (compte à rebours) en demande un aussi : sans lui, le repère est le texte lui-même et la sélection se perd.
- Les conversations gardent leur propre sélection (`OpenConversation::textSel`, un bloc par message).
- ⚠ Échap efface la sélection : `ui::selHandlesEscape()` empêche qu'il interrompe aussi Claude.
- Essai : `--panel selection` et `--panel orchestrator:termine:selection` (glisser simulé, le texte pris est écrit sur
  la sortie d'erreur : `SELECTION=[…]` ; prévoir `--after 5`).

## Captures (`--panel`) : liste complète

- `python3 outils/balayage_ecrans.py [--clair] [--ecrans <motifs>] [--tailles <l>x<h>,…]` : ouvre chaque valeur de
  `--panel` (lue dans le code) en mac-debug isolé, à quatre tailles ; signale les écrans figés, arrêtés ou vides (code
  de sortie 1). Un balayage complet écrit liste et images dans `_captures/balayage/` et garde la liste précédente en
  `debordements-precedent.md` ; restreint par `--ecrans` ou `--tailles`, il écrit dans `_captures/balayage-partiel/` et
  ne touche pas au complet. `--liste` donne les valeurs sans rien lancer. Il signale
  aussi ce qui est **coupé à droite** (`debordements.md`), grâce à l'option `--debordements <fichier.json>`
  (`src/ui/OverflowProbe`) : au moment de la capture, contenu, barre de menus ou colonne de tableau dépassant de plus de
  2 px la zone visible sans défilement horizontal ; l'élément n'est nommé qu'en Debug et s'il a un identifiant.

Valeurs sans rubrique ci-dessous : `dashboard|detached|light|welcome|newproject|history|selection|shortcuts|reminder|synthesis`,
`gfx|usage:mesure|projets`, `config[:1|:2|:3|:4|:5|:6|:7]`, `tour[<N>]`, `guide[<N>]`, `comptes:apercu`, `maj:cours`,
`version:disponible|version:preparation|version:attente|version:agents|version:echec|version:reglage`,
`artefacts[:doc|:galerie|:inspecteur|:page|:plusieurs|:tableau|:un|:visionneuse]`, `reprise!<N>`,
`orchestrator:reglages|orchestrator:detail|orchestrator:pause|orchestrator:termine|orchestrator:termine:selection|orchestrator:bloque|orchestrator:rotation`,
`orchestrator:glisser:<repère>:<0..1>`, `artefacts:lire:<fichier>`, `artefacts:piloter:<fichier>`.

Une démonstration (`app/DemoPanels.h` : `orchestrator:*`, `dashboard:*`, `publier:*`, `a-vous*`, `consigne`…) ne peut pas
appeler le modèle : `Process::start` refuse le CLI, « auth status » excepté. Sans effet avec `--send`, `--orchestrate`
ou `--design`, ni sur les pages seules (`orchestrator`, `dashboard`). Une nouvelle famille de démonstrations s'y ajoute.

`--panel autorisation` : deux demandes d'autorisation inventées (une dans la conversation ouverte, une dans « À vous ») pour contrôler leurs boutons ; rien n'est lancé. Banc de clics, parcours `d`.

`--panel consigne` : demande d'autorisation avec une « consigne permanente » notée pour la suite (exemple, rien n'est lancé).

`--panel orchestrator:ouvert` : questions posées avant un objectif ouvert (exemple ; il faut un projet dans `--workspace`).

`--panel orchestrator:absence` : orchestration d'exemple, « Ne pas déranger » actif et son choix ouvert (puces « rythme » et « Ne pas déranger… » de l'en-tête).

Syntaxe d'une instance isolée : `CLAUDE.md`, « Vérification visuelle ». Les `--panel` généraux y sont aussi.

Projets : `--panel projets:legende|projets:fichiers|projets:sessions|projets:clic` (légende des icônes, explorateur du dossier de travail déplié, agents à plusieurs sessions dépliés, clics simulés sur une conversation avec badge d'état).

Polices : `--panel police:systeme` (bascule à chaud vers les polices du système). Modèles : `--panel config:0`.

Cockpit : `--panel puce` ouvre la puce des réglages de la conversation (avec `example` dans un premier lancement).

Connexion : `--panel login|login:attente|login:ok|login:conv` (fenêtre ou carte de conversation, sans rien lancer).

Designer : `--panel designer[:questions|:demo|:doc|:echange|:echange-cache|:echange-long|:type-<id>|:creer|:creer!]` (`echange` = fenêtre « Échange avec
Claude » remplie d'un exemple ; `echange-cache` = même fenêtre puis autre page, retour et clic dans la page (elle doit
rester visible) ; `echange-long` = ~150 Ko de texte (fluidité) ; la conception réelle passe `--include-partial-messages --thinking-display summarized` :
résumé de réflexion en direct → ligne d'activité `thinkingHeadline` ; `doc` = conception d'audit ; `type-data`… =
étape 1, type présélectionné ; `creer!` crée le projet d'exemple dans `<ws>/../depot-test`),
`--design "<description>"` lance une vraie conception (mettre `{"model":"haiku","request":{"kind":"data"}}` dans
`<tmp>\data\designer.json`) — SANS `--nowait`, sinon la capture n'attend pas la fin de la conception.

Orchestrateur : `--panel orchestrator[:budget|:modeles|:execution|:discussion]` ouvre la page ; `--panel orchestrator:glisser:budget|tol|plafond:<0..1>` glisse un repère de la barre de session (carte Budget, `drawSessionBar` + `SessionBarEdit`) par les événements d'ImGui — ne jamais simuler la vraie souris (les clics peuvent tomber sur une autre fenêtre) ; un repère glissé ANCRE la fin du budget et de la tolérance en part absolue de la session (`OrchestratorSettings::budgetEnd/toleranceEnd`, `Orchestrator::allowanceFor/toleranceFor`) : ils ne suivent plus l'usage hors orchestration ; un niveau de budget ou la part des réglages les effacent ; `--orchestrate "<objectif>"` la lance sur le premier
projet à thèmes de l'espace de test (la capture attend la fin de l'orchestration, 2 min max après `--after`).

### Par module

- **Dépenses API** — test `--panel apilimit`.
- **Importer** — Captures : `--panel importer[:claude|:dossier|:chat[:<export>]]`, `importer!:dossier` (importe la plus récente),
  avec un faux HOME (USERPROFILE/APPDATA sous Windows).
- **Reprise d'un projet Claude** — Captures : `--panel reprise`, `reprise!1`…`reprise!5` (enchaîne import, historique,
  équipe : seulement avec un faux USERPROFILE/APPDATA et un faux claude.exe).
- **Mise à jour de Claude Code** — Captures : `--panel maj|maj:echec|maj:attente|maj:reel` (`reel` = vraie vérification, sans installation).
- **Arrêt des agents** — Tests : `--panel quitter` (capture), `--close interrompre|fond|sauver` (choix appliqué sans souris).
- **Interrompre un agent** — Capture :
  `--panel orchestrator:arreter`.
- **Résultats (aperçus)** — Captures (fichiers d'exemple attendus
  dans `--cwd` : courbe.svg, anim.gif, page.html, ventes.csv, rapport.md, doc.pdf, note.docx, film.mp4, photo.jpg) :
  `--panel artefacts[:lire:<fichier de --cwd, son coupé>|:piloter:<fichier> (clic à 75 % puis pause)|:visionneuse|:doc|:tableau|:page|:galerie|:plusieurs|:un|:inspecteur]`, `orchestrator:resultats`.
- **Dictée** — Essai sans micro : `--panel dictee[:accueil|:designer]`.
- **Modes d'économie** — Captures : `--panel orchestrator:pilotage|orchestrator:economie`.
- **Comptes d'IA** — Captures :
  `--panel comptes[:comptes|:abonnements|:routage|:journal|:ajout|:fiche]`.
- **Relecture des modifications** — `--panel relecture[:envoi|:git]` (exemple ; `:git` lit le dépôt de `--cwd`).
- **Tâches planifiées** — `--panel planifiees[:nouvelle]`. **Revenir avant un message** — `--panel retour`.
- **Signaux d'attention** — test `--panel attention`.
- **Transfert de projets** — captures `--panel export[:<zip>]` (avec chemin : export lancé seul), `import:<zip>`, `import!:<zip>`
  (import lancé avec les choix proposés) — sur un projet ARTIFICIEL seulement.
