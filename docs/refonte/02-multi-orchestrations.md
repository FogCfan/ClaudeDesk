# Plusieurs orchestrations à la fois : plan technique
Exigences : `00-plan.md`, section du même nom. Relevé fait le 2026-12-22 sur la version 46ac272. Conception seulement.

**En bref.** L'application possède une liste d'orchestrations (`OrchRuns`), une par projet. `orch_` et `orchProject_` gardent leur nom
mais ne désignent plus que l'orchestration **affichée**. Un arbitre commun sans interface (`OrchArbiter`) partage les places d'agents, la
session de 5 h et les ressources uniques. La possibilité d'en lancer deux n'est ouverte qu'à la dernière étape de code, quand tout le
reste sait déjà en traiter plusieurs.
## 1. Relevé
Commandes (occurrences, pas lignes) :
```
grep -rnow 'orch_' src | cut -d: -f1 | sort | uniq -c          # 290 au total, sur 222 lignes, 16 fichiers
grep -rnow 'orchProject_' src | cut -d: -f1 | sort | uniq -c   # 17 au total, 6 fichiers
```

La « portée » dit ce que chaque usage doit devenir : **A** l'orchestration affichée, **T** toutes, **P** celle qui possède la conversation
ou le projet concerné.
| Fichier | `orch_` | `orchProject_` | Nature | Portée |
|---|---|---|---|---|
| `src/ui/OrchestratorPanel.cpp` | 131 | 3 | cycle de vie, `AppOrchHost`, tick, page, réglages, équipe | A (dessin), T (tick), P (hôte) |
| `src/app/App.cpp` | 45 | | options de lancement, modèle refusé, limite d'usage, rotation, envoi au cerveau, capture | A, T, P |
| `src/ui/StopAgents.cpp` | 18 | | bilan du travail en cours, arrêt, arrière-plan, reprise | T (fermeture), P (un agent) |
| `src/ui/WorkspacePanel.cpp` | 14 | 5 | nœud du projet, état, arrêt d'un agent, type du projet | P |
| `src/ui/Dashboard.cpp` | 13 | | carte d'orchestration, conversations de l'équipe exclues de la liste | T |
| `src/ui/LoginPanel.cpp` | 12 | | `orchManages`, pause et reprise autour de la connexion | P, T |
| `src/ui/LocalModesPanel.cpp` | 9 | | mode d'économie, pilotage | A |
| `src/ui/Attention.cpp` | 8 | | signal au changement d'état | T |
| `src/ui/BillingPanel.cpp` | 8 | | pause au plafond de dépenses, reprise | T |
| `src/ui/TransferPanel.cpp` | 8 | 5 | enregistrer avant export, remplacer un projet importé | P |
| `src/app/AppMenus.cpp` | 7 | | barre d'état | T |
| `src/ui/ConversationView.cpp` | 6 | | options cliquables d'une question du cerveau | P |
| `src/ui/DesignerPanel.cpp` | 6 | 1 | refus si une orchestration tourne, chargement du projet créé | P |
| `src/ui/AccountsPanel.cpp` | 2 | | cache long du cerveau | P |
| `src/ui/CliUpdatePanel.cpp` | 2 | | mise à jour seulement si rien ne travaille | T |
| `src/ui/ArtifactsView.cpp` | | 2 | cache des résultats de la page | A |
| `src/app/App.h` | 1 | 1 | déclarations | |

`AppOrchHost` est construit à 27 endroits de `OrchestratorPanel.cpp` et relit partout `orchProjectFolder()` : l'hôte ignore de quelle
orchestration il est l'hôte. C'est le vrai couplage, plus que le nombre d'usages.

**Autres états qui supposent une seule orchestration**
| État | Problème à plusieurs | Réponse |
|---|---|---|
| `orchPausedForAuth_`, `orchPausedForApi_`, `orchLastSave_`, `orchSeenQuestion_`, `prevOrchState_` | une valeur pour toutes : l'une masque les autres | un par orchestration |
| `orchFormSeq_`, `orchAnswerSel_`, `orchAnswerOther_`, `orchAnswerExtra_` | `questionSeq` commence à 0 dans chaque projet : une réponse préparée pour A s'afficherait dans B | un formulaire par orchestration |
| `orchQuickAnswer_`, `orchHeldChat_`, `orchBrainShown_`, `orchRotateSince_`, `orchBrainSwitchedAt_` | message envoyé au mauvais cerveau, fausse « nouvelle conversation » en changeant de projet | un par orchestration |
| `agentStopTarget_` | deux projets ont souvent un agent « 01 … » du même nom | couple (projet, agent) |
| `localRt_` | un serveur, un GPU ; tâches rangées par `localId`, identiques d'un projet à l'autre | bail exclusif (§ 3.4) |
| `gitRunner_`, `pendingGit()` (`Worktrees.cpp`, indexé par l'adresse de l'opération) | partage correct ; reste orphelin si l'on décharge en pleine opération | ne décharger que si `integ.idle()` et sans tâche de fond ni push |
| `autoLoadOrchestrator` | ne charge que le `_orchestrateur.json` le plus récent | § 4 |
| `Orchestrator::trackUsage` | toute hausse d'usage pendant que l'équipe travaille lui est imputée : comptée deux fois | § 3.3 |
| `settings.maxParallel` (`dispatch`, `partialReportUseful`, `pumpMissions`) | plafond par projet : 3 + 3 agents sur la même machine | § 3.2 |
| dossier des worktrees et branche d'intégration (`Integrator`) | un seul jeu par dépôt | § 3.5 |

**Déjà indépendant** : `Orchestrator` n'a aucun état global (réglages, tâches, `Integrator`, `QuotaPacer`, journal sont des membres), son
fichier est dans le dossier du projet, `rotating_`, `jobs_` et la passerelle sont indexés par conversation.

## 2. Architecture
### 2.1 Propriétaire : `OrchRuns` (`src/claude/OrchRuns.{h,cpp}`, dans `desk_core`)
```cpp
struct OrchRun {
    std::string project;             // chemin UTF-8 : identité de l'orchestration
    Orchestrator engine;
    bool pausedForAuth = false, pausedForApi = false;
    bool engaged = false;            // lancée, reprise ou restaurée dans cette session : reste chargée
    double lastSave = 0;
    int seenQuestion = -1, prevState = -1;
};
class OrchRuns {                     // vecteur de unique_ptr : adresses stables
    OrchRun* find(const std::string& project);
    OrchRun* ownerOf(const std::string& convId);    // cerveau, agentConv ou tâche
    OrchRun& add(const std::string& project);
    void requestRemove(const std::string& project); // appliqué par sweep(), jamais pendant un parcours
    bool anyRunning() const;
};
```
L'état de saisie (formulaire, message retenu, bandeau de rotation) va dans `OrchUiState`, dans `App.h`, rangé par projet : il contient des
images jointes et des choix d'interface qui n'ont rien à faire dans le moteur.

**Raison.** Le moteur est déjà réentrant : il suffit d'en avoir plusieurs. Écartés : un processus par orchestration (mémoire, données
partagées à verrouiller) et un « super moteur » multi-projets (tout le format de fichier et 128 tests à reprendre).
### 2.2 Affichée ou active
- **Affichée** : celle de la page Orchestrateur. `App::orch_` devient un pointeur **non propriétaire** (`claude::Orchestrator*`),
  `orchProject_` son projet. Les usages de portée A compilent sans changement ; les trois versions d'interface ne subissent pas des
  centaines de lignes de conflits. Seul `showOrchestrator(project)` les modifie.
- **Active** : `running()`, ou des tâches encore au travail (`draining`), ou une intégration ou une tâche de fond en cours. Une
  orchestration active avance à chaque image, affichée ou non.
- Changer d'affichage n'arrête, ne met en pause et n'enregistre de force rien d'autre. L'orchestration quittée est déchargée seulement si
  elle n'est ni active ni `engaged` : parcourir d'anciens projets se comporte comme aujourd'hui.
### 2.3 Hôte lié à son orchestration
`AppOrchHost(App&, OrchRun&)`. Dossier du projet, `onEvent`, `localLane`, `projectDir` viennent de l'`OrchRun`. Le constructeur sans
`OrchRun` est supprimé : le compilateur désigne ainsi les 27 endroits à traiter. Les notifications portent le nom du projet dès que deux
orchestrations sont chargées (« Boutique : … » au lieu de « Orchestrateur : … »).
### 2.4 Boucle
`App::tickOrchestrator()` : photo commune (usage, places, dossiers) → `arbiter_.refresh(...)` → `tickOrchestration(run)` pour chacune →
`sweep()`. Tout reste dans le fil principal : aucun verrou, et `usage_` ne change pas pendant une boucle, donc toutes voient la même
mesure. `localRt_->tick` est appelé une fois par image. Une exception ou un projet disparu ne touche que l'orchestration concernée.

## 3. Arbitrage commun : `OrchArbiter` (`src/claude/OrchArbiter.{h,cpp}`)
### 3.1 Principes
- Fonctions pures sur une photo de l'état, recalculée à chaque image. Aucun compteur incrémenté puis décrémenté : une tâche perdue ou un
  projet déchargé ne peut pas laisser une place occupée.
- L'arbitre répond « maintenant » ou « pas encore », avec la raison. Il ne change **jamais** un modèle, un effort ou un réglage.
- Une seule orchestration active et pas de plafond commun réglé : toutes ses réponses sont neutres (part 1, aucune limite).
- Le moteur l'interroge par de nouvelles méthodes de `OrchestratorHost`, dont le défaut est neutre : les tests actuels ne changent pas.
```cpp
virtual bool agentSlot(bool wanted) { return true; }  // une place est-elle libre pour moi ? wanted : j'ai une tâche prête
virtual double usageShare() { return 1.0; }           // ma part de la hausse d'usage mesurée
virtual double sessionGrant() { return -1; }          // budget de session accordé (part de fenêtre), -1 : calcul normal
virtual double commonCeiling(const std::string& window) { return 0; }  // plafond commun, 0 : aucun
virtual bool verifySlot() { return true; }            // une vérification (build, tests) à la fois
```
### 3.2 Places d'agents
- Occupe une place : une tâche envoyée, non finie, hors mission (la définition actuelle de `dispatch`), intégration et voie locale
  comprises. Cerveaux et super agents n'en prennent pas : s'ils en prenaient, des agents en attente de leur cerveau pourraient bloquer
  tout le monde.
- Plafond : `Settings::orchMaxAgents`, 0 = automatique. Automatique : le `maxParallel` de l'orchestration si elle est seule ; sinon le
  plus grand `maxParallel` des actives, et au moins une place par orchestration active. Deux projets réglés à 3 font donc 3 agents en
  tout, pas 6 : la machine et l'abonnement sont les mêmes. `maxParallel` reste le plafond propre de chaque projet.
- **Équité** : une place libre va à l'orchestration qui a une tâche prête et le moins de places ; à égalité, à celle servie il y a le plus
  longtemps. Une orchestration seule à demander prend tout. Rien n'est repris à un agent qui travaille.
- **Pas de blocage mutuel** : la place se demande en dernier, juste avant la rotation de contexte et l'envoi, une fois levées les autres
  attentes (suite, réservation, conversation occupée, worktree). Personne ne garde donc une place en attendant autre chose qu'une fin de
  travail. La demande est notée à chaque image et disparaît si elle n'est pas renouvelée.
- `partialReportUseful` et `pumpMissions` comparent aujourd'hui à `maxParallel` pour savoir si un compte rendu partiel est utile : ils
  consultent aussi `agentSlot(false)`, sinon un cerveau serait réveillé, donc payé, sans pouvoir lancer personne.
- Raison affichée sur la carte : « attend une place (3 agents au travail, dont 2 pour Boutique) ».
### 3.3 Session de 5 h
**Attribution.** La hausse `d` est mesurée pour tout le compte. Chaque orchestration dont l'équipe travaille reçoit une part `p`, avec une
somme de 1 ; `p` est proportionnelle au coût par défaut (`QuotaPacer`) des modèles de ses participants occupés, comptes gratuits exclus, à
parts égales si tout est nul. `trackUsage` fait `windowSpent += d·p` et `windowBase += d·(1 − p)`. L'invariant `windowBase + windowSpent =
usage mesuré` tient pour chacune ; avec `p = 1`, c'est le calcul actuel. L'attribution reste une estimation : le compte ne fournit pas
mieux.
**Réservation.** Sans réserve, un projet au budget « tout le reste » affamerait l'autre. À chaque événement (départ, reprise, pause, fin,
réglage de budget modifié, nouvelle session) :
```
demande_i   = max(0, budget normal_i − dépensé_i)       # budget normal : allowanceFor, inchangé
reste       = plafond le plus haut − usage actuel
facteur     = min(1, reste / somme des demandes)
accordé_i   = dépensé_i + min(demande_i × facteur, plafond_i − usage actuel)
```
Entre deux événements, l'accord ne peut que baisser, si l'usage hors orchestration mange le reste. `sessionAllowance()` rend l'accord
quand il existe. Exemple : usage 30 %, plafond 90 %, A et B demandent chacun la moitié du reste → 30 % chacun ; A demande tout (60 %) et B
la moitié (30 %) → 40 % et 20 %. Chaque changement d'accord de plus d'un point est noté au journal.
- Une pause demandée par l'humain ou une fin **libère** sa réserve ; une question en attente ou une pause d'usage la garde.
- Les plafonds durs restent vérifiés par `usageOk` avant chaque envoi. `Settings::orchUsageCeiling` (0 = aucun) s'y ajoute : le plus bas
  des deux s'applique, sur la fenêtre de 5 h. Le quota hebdomadaire garde les plafonds de chaque projet.
- Limite signalée par le compte (`onUsageLimit`) : toutes les actives sous abonnement se mettent en pause, si la conversation refusée
  utilisait le compte Claude par défaut. Un refus sur un autre compte ne touche que sa propriétaire.
- Clé API : budgets en dollars déjà propres à chacune ; `ApiLimits` est le plafond commun et les met toutes en pause.
- Mode ultra low : un `QuotaPacer` par orchestration sur la même mesure. Ils freinent ensemble, jamais au-delà de la courbe.
  `refreshUsage` écarte déjà une seconde mesure en cours ; on y ajoute 60 s au moins entre deux mesures demandées par des pilotes.
### 3.4 Ressources uniques
- **Voie locale** : une seule orchestration à la fois en slow ou ultra low. Un second lancement est refusé avec le nom de la première. Un
  repli silencieux sur Claude dépenserait le quota que ce mode doit épargner ; deux modèles locaux ne tiennent pas dans la mémoire d'une
  machine modeste. Bail rendu quand la voie est vide et l'orchestration inactive.
- **Vérification après fusion** : une seule compilation à la fois, tous projets confondus. Son titulaire n'attend jamais une place : pas
  de cycle d'attente possible. L'`Integrator` reste en `Verifying`, détail « attend la vérification de Boutique ».
### 3.5 Dépôts partagés : refus
Deux projets sont en conflit si leurs dossiers de travail sont identiques, si l'un contient l'autre, ou s'ils appartiennent au même dépôt
git. Le dépôt est reconnu par son dossier `.git` commun, lu dans les fichiers `.git` et `commondir` sans lancer git : deux worktrees d'un
même dépôt sont ainsi vus comme un seul. Comparaison par `fs::equivalent`, donc insensible à la casse là où le système l'est, et liens
suivis.
- Le lancement ou la reprise est **refusé** tant que l'autre est active : « Boutique travaille déjà dans ce dépôt. Mettez-la en pause, ou
  donnez à ce projet un clone séparé. » Un clone séparé est accepté.
- Une orchestration en pause sans travail en cours libère le dossier, comme aujourd'hui où l'on peut alors charger un autre projet. Le
  contrôle est refait à **chaque** reprise, y compris automatique (connexion retrouvée, plafond relevé, lancement).
- **Pourquoi ne pas isoler** : le worktree d'intégration, sa branche et l'avance de la branche de l'humain sont uniques par
  dépôt. Les dédoubler donnerait deux intégrations concurrentes vers la même branche, pour un besoin rare.
### 3.6 Réglage de qualité « Excellence »
Il appartient à `OrchestratorSettings`, donc à chaque projet : A peut l'exiger pendant que B reste en standard. Conséquences :
- l'arbitre fait **attendre** une tâche Excellence, il ne l'abaisse jamais ;
- `onModelRefused` lit les modèles permis de l'orchestration **propriétaire** ; si aucun modèle conforme ne reste, elle seule se met en
  pause ;
- son poids dans l'attribution suit ses modèles réels : elle paie ce qu'elle consomme ;
- aucun réglage de qualité ne va dans `Settings` ni dans l'arbitre. Les étapes ci-dessous ne touchent pas à la carte des réglages, ce qui
  limite les conflits avec ce développement parallèle.

## 4. Fichiers existants et reprise
- `_orchestrateur.json` : même nom, même place, mêmes champs. **Rien** n'y est ajouté : accords, parts et places se recalculent. Un
  fichier d'avant se relit sans perte, et une version antérieure relit un fichier d'après.
- `settings.json` : `orchMaxAgents`, `orchUsageCeiling`, `openOrchestrations` (chemins des orchestrations `engaged`, réécrit quand la
  liste change, donc à jour après un plantage).
- Lancement : la plus récente est chargée et affichée, exactement comme aujourd'hui, puis celles de `openOrchestrations`. Un projet
  introuvable est ignoré et signalé une fois.
- Reprise automatique : seules les orchestrations ainsi chargées **et** marquées `resumeOnLaunch` repartent. Les autres fichiers ne sont
  pas ouverts : un vieux `resumeOnLaunch` oublié ne relance donc rien par surprise.
- `fromJson` laisse actives une question en attente et une pause décidée par le cerveau. Si deux projets ainsi relus partagent un dossier,
  le second est mis en pause avec la raison.
**Fermeture**
- `workSummary()` additionne toutes les orchestrations et donne le détail par projet à la fenêtre de fermeture. Le choix (interrompre,
  laisser finir, sauvegarder) vaut pour toutes. Depuis la page Orchestrateur, il ne vaut que pour l'affichée.
- « Laisser finir » : ClaudeDesk se ferme quand la dernière a fini. Une autorisation attendue par n'importe laquelle rouvre la fenêtre et
  affiche son projet.
- « Sauvegarder » : `suspend(h, true)` marque aussi `resumeOnLaunch` une orchestration déjà en pause. Avec plusieurs chargées, elle n'est
  appelée que sur les actives : une pause voulue par l'humain ne repart pas au lancement. Avec une seule, rien ne change.

## 5. Interface de programmation pour les trois versions
Dans `App` (`src/ui/OrchControl.cpp`), sans dépendance à une présentation. `id` = chemin du projet.
```cpp
struct OrchSummary {
    std::string id, name;                     // projet : toujours fourni, à afficher avec toute question
    claude::OrchState state;  bool shown, active, draining, brainBusy;
    int cycle, maxCycles, working, queued, agents;   // maxCycles 0 : sans limite ; tâches en cours, en file ; équipe
    int questions, questionSeq, approvals;  std::string questionTitle;   // approvals : autorisations attendues
    double budget;  std::string budgetLabel;  // part consommée, -1 : illimité
    std::string pauseReason, waitReason;      // waitReason : place, quota, vérification d'un autre projet
    int64_t startedAt, lastEventAt;  std::string lastEvent;
};
struct OrchPool { int maxAgents, working, waiting; bool automatic; double usage, ceiling, reserved; };
struct OrchVerdict { bool ok; std::string reason, conflictId; };   // reason : phrase prête à afficher
const std::vector<OrchSummary>& orchList();   // questions d'abord, puis actives, puis les autres ; refait une fois par image, sans lire le disque
OrchPool    orchPool() const;
OrchVerdict orchCanLaunch(const std::string& id);            // sans effet : griser un bouton, expliquer
OrchVerdict orchLaunch(const std::string& id, const std::string& objective);  // charge au besoin ; objectif vide = l'enregistré
void        orchShow(const std::string& id, bool discussion);
void        orchPause(const std::string& id);
OrchVerdict orchResume(const std::string& id);
void        orchStop(const std::string& id, AgentStop mode);  // id vide : toutes
OrchVerdict orchAnswer(const std::string& id, int questionSeq, const std::string& answer);
void        orchInterrupt(const std::string& id, const std::string& agent, const std::string& reason);
void        orchClose(const std::string& id);                 // retire de la liste, si inactive ; le fichier reste
claude::Orchestrator* orchEngine(const std::string& id);      // lecture détaillée (équipe, journal, questions)
```
- `orchAnswer` refuse si `questionSeq` a changé : une réponse ne part jamais à une autre question ni à un autre projet.
- Garder l'`id` d'une image à l'autre, jamais un pointeur. Ne pas lire `orch_` hors de la page Orchestrateur.

## 6. Étapes
Dans cet ordre. Chaque étape s'intègre seule et laisse l'application utilisable ; le verrou « une seule à la fois » tient jusqu'à la 7.
Preuve commune : `python3 outils/versions.py verifier`, suite au complet. Taille : lignes (code et tests), appels d'outils estimés.
**1. Conteneur à une orchestration** — ~300 lignes, 40 appels
- Fichiers : `src/claude/OrchRuns.{h,cpp}`, `CMakeLists.txt`, `App.h`, `OrchestratorPanel.cpp` (`loadOrchestrator`, `saveOrchestrator`),
  `TransferPanel.cpp` (déchargement).
- Tests `tests/test_orch_runs.cpp` : `find`, `ownerOf` (cerveau, agent, tâche, inconnue), adresses stables après `add`, retrait différé,
  `fromJson` → `toJson` identique pour un fichier d'une version précédente.
- Fini quand : `orch_` est un pointeur, aucun changement visible, captures « orchestrateur » et « tableau » inchangées.
**2. Hôte et saisie liés à leur orchestration** — ~350 lignes, 50 appels
- Fichiers : `OrchestratorPanel.cpp`, `App.h`, `App.cpp`, `ConversationView.cpp`, `StopAgents.cpp`, `LoginPanel.cpp`, `AccountsPanel.cpp`,
  `WorkspacePanel.cpp` (usages P : `isOrchBrain`, `isOrchConversation`, `orchManages`, `orchKeepsAlive`, `onModelRefused`,
  `replaceConversation`, message retenu, réponse rapide, arrêt d'un agent).
- Tests : même nom d'agent dans deux projets, `conversationReplaced` n'atteint que la propriétaire, `questionSeq` égaux dans deux projets
  sans mélange des formulaires (la partie testable de l'état de saisie est une structure sans ImGui).
- Fini quand : `AppOrchHost(App&)` n'existe plus.
**3. Arbitre des places, des dossiers et des ressources uniques** — ~450 lignes, 50 appels
- Fichiers : `src/claude/OrchArbiter.{h,cpp}`, `Orchestrator.{h,cpp}` (`dispatch`, `partialReportUseful`), `SuperAgents.cpp`
  (`pumpMissions`), `Worktrees.{h,cpp}` (`verifySlot`), `Settings.{h,cpp}` (`orchMaxAgents`), `AppOrchHost`.
- Tests `tests/test_orch_arbiter.cpp`, deux moteurs et deux `FakeHost` reliés au même arbitre : jamais plus que le plafond ; alternance
  équitable ; une seule qui demande prend tout ; demande non renouvelée oubliée ; plafond 1 et deux projets qui finissent tous deux ;
  mission sans place ; dossiers égaux, imbriqués, worktrees d'un même dépôt, clones séparés, liens symboliques ; bail local ; une
  vérification à la fois.
- Fini quand : un scénario complet joué avec et sans arbitre donne le même JSON (non-régression d'une seule orchestration).
**4. Partage de la session de 5 h** — ~300 lignes, 40 appels
- Fichiers : `OrchArbiter.{h,cpp}`, `Orchestrator.{h,cpp}` (`trackUsage`, `sessionAllowance`, `usageOk`), `Settings.{h,cpp}`
  (`orchUsageCeiling`), `AppOrchHost`, `App.cpp` (`refreshUsage`).
- Tests : somme des parts égale à 1, invariant base + dépensé = usage, les deux exemples chiffrés du § 3.3, consommation extérieure qui
  réduit les accords, réserve libérée à la pause et à la fin, nouvelle session, repères ancrés (`budgetEnd`), budgets en dollars non
  touchés, Excellence jamais abaissée ; un seul moteur : mêmes nombres qu'avant.
- Fini quand : la non-régression de l'étape 3 couvre aussi `windowBase` et `windowSpent`.
**5. Événements communs, fermeture et reprise** — ~350 lignes, 50 appels
- Fichiers : `App.cpp` (limite d'usage, capture), `LoginPanel.cpp`, `BillingPanel.cpp`, `Attention.cpp`, `CliUpdatePanel.cpp`,
  `StopAgents.cpp`, `Settings.{h,cpp}` (`openOrchestrations`), `OrchRuns.{h,cpp}` (choix de ce qui est chargé et repris).
- Tests : fichiers à reprendre selon la liste et `resumeOnLaunch`, projet disparu, vieux fichier non repris ; « sauvegarder » avec une
  active et une en pause ; « laisser finir » attend la dernière ; seules les orchestrations mises en pause par la connexion repartent
  après elle.
- Fini quand : `--close interrompre|fond|sauver` se comporte comme avant sur une instance isolée, et plus aucun usage de portée T ne lit `orch_`, sauf l'affichage de `Dashboard.cpp` et `AppMenus.cpp` (étape 6).
**6. Interface de programmation** — ~350 lignes, 40 appels
- Fichiers : `src/ui/OrchControl.cpp`, `App.h`, `CMakeLists.txt`, `WorkspacePanel.cpp`, `DesignerPanel.cpp`, `TransferPanel.cpp`,
  `Dashboard.cpp` et `AppMenus.cpp` (passent par ces fonctions).
- Tests : ordre de la liste, `questionSeq` périmé refusé, raisons de refus ; la fabrication d'`OrchSummary` et le tri sont dans
  `OrchRuns`, donc testables sans fenêtre.
- Fini quand : l'interface actuelle n'utilise plus que ces fonctions hors de la page Orchestrateur. Les versions peuvent s'y brancher.
**7. Ouverture à plusieurs** — ~300 lignes, 55 appels
- Fichiers : `OrchestratorPanel.cpp` (boucle sur toutes, sélecteur de projet jamais verrouillé), `Dashboard.cpp` (une carte par
  orchestration, questions en tête), `AppMenus.cpp` (compte et projet de la question), `StopAgents.cpp` (détail par projet), `App.cpp`
  (`--panel orchestrator:plusieurs|dashboard:plusieurs` avec deux projets inventés).
- Présentation minimale : chaque version fera la sienne. Les noms de `SCREENS` existants ouvrent toujours les mêmes écrans.
- Tests : deux orchestrations complètes jusqu'à `@@TERMINE` sous un plafond commun ; l'une en pause ou en erreur n'arrête pas l'autre.
- Fini quand : les captures montrent deux projets dont un pose une question nommée, et un lancement refusé avec sa raison.
**8. Essai de bout en bout et documentation** — ~200 lignes, 35 appels
- Fichiers : `docs/refonte/banc-multi/` (faux `claude` et deux dépôts d'essai : aucun quota), `CLAUDE.md`, `README`, tutoriel.
- Scénarios : deux orchestrations, fermeture « sauvegarder », relance ; même dépôt refusé ; fermeture en arrière-plan ; plantage simulé
  puis relance ; `python3 outils/verif_windows.py`.
- Fini quand : tous les scénarios passent et les fichiers produits se relisent.

## 7. Risques
| Risque | Parade |
|---|---|
| Un usage de portée T oublié lit l'affichée : erreur silencieuse | tableau du § 1 repris ligne à ligne ; à l'étape 5, chaque `orch_` restant hors de la page est justifié |
| Conflits avec « Excellence » et les versions d'interface | nom `orch_` gardé, carte des réglages non touchée, étapes courtes |
| Régression avec une seule orchestration | défauts neutres de l'hôte, scénario comparé avec et sans arbitre |
| Mémoire sur 8 Go : chaque cerveau est un processus de plus | plafond commun d'agents, une vérification à la fois |
| Projet renommé ou supprimé en cours de route | comme aujourd'hui : pause avec raison ; les autres continuent |

## 8. Décisions
Déjà motivées plus haut : `orch_` garde son nom (§ 2.2), même dépôt refusé (§ 3.5), voie locale exclusive (§ 3.4), rien de nouveau dans
`_orchestrateur.json` (§ 4). S'y ajoutent :
1. **Plafond automatique égal au plus grand des projets, pas à leur somme** : même machine, même abonnement. L'humain peut le lever.
2. **Aucune préemption** : interrompre un agent gaspille ce qu'il a déjà coûté.
3. **Pas de priorité entre projets** : le budget de chacun en tient lieu. À ajouter seulement si l'usage le réclame.
4. **Une pause humaine libère quota et dossier** : sinon un projet oublié en pause bloquerait les autres sans se faire voir.
5. **Pas de limite au nombre d'orchestrations** : le plafond d'agents et le quota suffisent, un nombre arbitraire surprendrait.
