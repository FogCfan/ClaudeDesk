# Journal

Retours datés, incidents et mesures. Les règles qui en découlent sont dans `docs/architecture.md` : ce fichier
sert à comprendre pourquoi, avant de revenir sur un choix.

## 2026-12-30 — trois idées de harnais mesurées, aucune ajoutée

Idées tirées de ce qui se fait ailleurs. Les deux qui concernent les demandes ordinaires sont jugées sur les huit du 29, mêmes contrôles
cachés, avec les mêmes références. Coût en équivalent API.

**1. Liste des cas à couvrir, écrite avant de commencer** (Haiku la tire de la demande seule, moins de 0,001 $, puis l'agent la reçoit).

| Demandes difficiles | Sonnet | Sonnet + liste | Sonnet écrit sa liste | Haiku élevé | Haiku élevé + liste |
|---|---|---|---|---|---|
| File d'attente | 0 sur 3 | 2 sur 3 | 1 sur 1 | 0 sur 4 | 0 sur 2 |
| Titres dans un texte libre | 1 sur 3 | 2 sur 3 | 0 sur 2 | 0 sur 4 | 0 sur 3 |
| Lecture de l'usage | 3 sur 3 | 2 sur 3 | 2 sur 2 | 3 sur 4 | 1 sur 3 |
| Coût moyen, huit demandes | 0,57 $ | 0,83 $ | non mesuré | 0,13 $ | 0,60 $ |

Avec Sonnet, 6 réussites sur 9 contre 4 sur 9 : écart compatible avec le hasard, pour 45 % de coût en plus certain. Les cinq autres
demandes réussissent avec ou sans liste. Avec Haiku, la liste allonge le travail au-delà de 100 000 jetons, quatre fois plus cher sans
réussir mieux. Écartée pour Haiku ; non démontrée pour Sonnet, à reprendre avec davantage d'essais avant tout réglage.

**2. Essayer le résultat comme un utilisateur** : deux petites applications web, 21 défauts connus, contrôlés dans un navigateur sans
fenêtre. Sans rien demander, les agents ouvrent déjà un tel navigateur et y rejouent les gestes. Consigne ajoutée : Sonnet 21 sur 21 avec
ou sans (0,28 contre 0,20 $), Haiku 18 contre 17 (deux essais chacun). Écartée.

**3. Mémoire des erreurs** : des leçons courtes tirées d'oublis signalés sur d'AUTRES demandes du projet, jointes à la consigne.
Haiku moyen : 2 sur 6 contre 4 sur 10 sans. Sonnet : 0 sur 3 contre 1 sur 6. Une leçon d'une demande n'aide pas une demande différente.
Écartée. Pas mesuré : la même erreur qui revient à l'identique.

**Relu ensuite, code contre conclusions.** Un écart : `applyDesign` n'activait pas la conduite automatique. Un projet créé par le Designer
partait donc en équipe complète, 2 à 6 fois plus chère, sans que personne l'ait choisi. Corrigé pour les projets à venir ; un projet déjà
enregistré garde son réglage, car rien ne le distingue d'un vrai choix (« Qui mène l'objectif » › Automatique le corrige). Le guide, le
README et l'aide de la page présentaient encore l'équipe comme la norme.

⚠ Banc : tuer ClaudeDesk de force laisse ses agents en vie, et ils écrivent dans la copie de l'essai suivant (six essais écartés, ceux de
Sonnet refaits sauf un). Une fermeture normale arrête bien tout l'arbre (`Process::shutdown`).

## 2026-12-29 — vraies demandes rejouées : quel modèle, quelle conduite

Huit corrections réelles de ClaudeDesk, redemandées en langage courant sur la version d'avant le correctif. L'agent travaille dans
l'application, puis des tests qu'il n'a jamais vus vérifient son résultat (au départ ils échouent ; avec le vrai correctif ils passent
tous). « Réussi » = tous ces contrôles passent. Moyennes à poids égal entre les demandes, coût en équivalent API.

| Conduite | Essais | Réussi | Coût moyen |
|---|---|---|---|
| Haiku, réflexion moyenne | 24 | 62 % | 0,05 $ |
| Haiku, réflexion élevée | 32 | 72 % | 0,13 $ |
| Haiku + consigne « le test échoue avant, passe après » | 16 | 69 % | 0,14 $ |
| Haiku, relu par Sonnet, puis complété par Haiku | 8 | 62 % | 0,33 $ |
| Haiku, relu par Opus, puis complété par Haiku | 8 | 75 % | 0,70 $ |
| **Sonnet (conduite automatique)** | 19 | 79 % | 0,57 $ |
| Sonnet + même consigne | 14 | 79 % | 0,69 $ |
| Opus | 12 | 87 % | 1,29 $ |

- Aucun test existant cassé par une correction. Six demandes sur huit sont à la portée de tous les modèles ; les deux autres font presque
  tout l'écart : une file d'attente où il faut penser à tous les états (Opus 3 sur 3, Sonnet 0 sur 3), et des titres à reconnaître dans un
  texte libre (Opus 0 sur 2, Sonnet 1 sur 3, à un contrôle près le plus souvent). ⚠ Peu d'essais par case : 79 et 72 % ne sont pas
  départagés.
- **Équipe** (cinq des demandes, 1 essai) : 4 réussies sur 5, comme Sonnet seul, pour 7,88 $ contre 3,01 $. L'orchestrateur confie une seule
  tâche à un seul agent, puis relaie son compte rendu.
- **La relecture par un autre modèle** trouve des défauts plausibles, rarement ceux qui manquent, et ne répond jamais « rien à dire ».
- **La consigne de preuve** est suivie (25 comptes rendus sur 27 montrent le test avant et après) sans améliorer le résultat.
- **Comptes rendus** : aucun « les tests passent » mensonger sur 108. Mais les essais ratés disent presque tous « rien de bloquant » :
  l'agent ignore ce qu'il a oublié.
- **Trier les demandes par difficulté** : Haiku et Sonnet classent les huit « difficile » ; leur estimation du risque ne distingue pas les deux
  qui le sont. Pas de choix automatique du modèle.
- **Durée** : 33 demandes à la suite dans une même orchestration, 6,17 $, tous les contrôles valables passés, consigne donnée au début
  tenue jusqu'à la fin. Coût moyen par tranche de huit : 0,31, 0,15, 0,17, 0,14 $ : aucune dérive.
- **Limite de 5 h (Pro)** : 1,5 à 2,1 points par dollar d'équivalent API, quel que soit le modèle. Une demande : environ 1 point avec
  Sonnet seul, 2,5 en équipe, 0,2 avec Haiku.

**Conséquences** : Sonnet seul reste le choix automatique. Le réglage du modèle des agents donne ces chiffres.
« Bas budget » donne désormais aux agents Haiku en réflexion élevée (elle était faible) ; un niveau enregistré avant est mis à jour au
chargement (`upgradeLowBudget`), un budget personnel ne change pas.

| Haiku, six demandes ordinaires | Réussi | Coût moyen |
|---|---|---|
| Réflexion faible (2 essais) | 75 % | 0,12 $ |
| Moyenne (3 essais) | 83 % | 0,05 $ |
| Élevée (4 essais) | 96 % | 0,15 $ |

⚠ Au-delà de 100 000 jetons de contexte, Haiku coûte cinq fois plus : une tâche qui s'étire revient alors au prix de Sonnet
(0,6 $, vu deux fois).

**Défauts trouvés en chemin.** La détection des « traces de pilotage » (`scanTraces`) renvoyait l'agent pour rien quand le projet est
ClaudeDesk lui-même ; dans un essai, il a pour cela réécrit des tests justes et en a cassé trois. Et deux tests de la passerelle lisaient
un compteur avant son inscription.

Limites : demandes sur le moteur seulement (rien sur l'interface), un seul projet, en C++.

## 2026-12-28 — objectifs flous, blocages et relecture : l'agent seul suffit

**Objectifs flous** (Sonnet, équivalent API). L'équipe démarrait encore d'elle-même dans ce cas, sans mesure pour le justifier.

| Objectif | Agent seul | Équipe | Qualité |
|---|---|---|---|
| Base SQL lente, « à toi de décider » (1 essai) | 1,73 $, 47 min | 10,02 $, 146 min | Aucun défaut des deux côtés ; jointures × 1,2 contre × 2,1, le reste proche |
| Outil de dépenses, « tout imaginer » | 0,54 $, 5 min | 4,45 $, 26 min | Équipe préférée nettement, 2 jugements sur 2 |
| Le même, l'agent seul se relit | 0,92 $, 1,00 $ et 1,29 $ | 4,45 $ | À égalité : agent seul préféré 3 fois sur 4, toujours de peu |

- Contrôles de la base : vitesse, 12 coupures en pleine écriture, 60 séries de requêtes au hasard comparées à l'ancienne version, tests
  cachés du projet. Outil de dépenses : Opus compare à l'aveugle deux copies anonymes, en alternant l'ordre.
- La consigne compte : « mets-toi à la place de la personne qui s'en servira » a fait la différence. Avec la relecture ordinaire, le juge
  préférait encore l'équipe, de peu (1 essai).
- **Conséquence** : un objectif flou va à un agent seul, qui se relit toujours. L'équipe ne démarre que si on la choisit. Tri par Haiku :
  65 réponses justes sur 66.

**Qui relit ?** Deux langages de 5 000 lignes, dix défauts réels connus dans chacun, 2 essais par case.

| Relecteur | Défauts connus corrigés sur 10 | Coût |
|---|---|---|
| L'auteur, dans sa conversation | 8, 5, 8, 5 | 1,2 $ (1,6 à 2,0 $ si elle est froide) |
| Un second agent, conversation neuve | 3, 4, 7, 5 | 1,1 $ |
| Haiku, conversation neuve (1 essai) | 3 défauts trouvés en tout | 0,75 $ |

L'avantage de l'auteur est modéré, mais il va dans le même sens sur les deux projets. La relecture par un second agent, ajoutée plus tôt
dans la journée, est donc remplacée. ⚠ Un compte rendu ne prouve rien : deux relectures annonçaient une fuite de mémoire corrigée alors
qu'elle restait dans une boucle `for`.

**Questions avant de commencer.** Une personne simulée a huit préférences cachées ; on compte celles que trois questions font connaître
(3 essais par case) :

| Objectif | Questions de Haiku | Questions de Sonnet |
|---|---|---|
| Outil de dépenses | 3, 1, 4 | 2, 4, 2 |
| Boutique en ligne | 4, 4, 5 | 6, 6, 4 |

Haiku suffit (moins de 0,001 $, contre 0,007 $). Sans question, l'agent n'en connaît aucune : elles sont donc posées avant un objectif
ouvert, et l'agent commence seul au bout de dix minutes pour qu'un lancement du soir ne reste pas bloqué.

Effet sur le résultat, dans l'application (outil de dépenses, relecture comprise) : **6 et 4,5 préférences respectées sur 8 avec les
questions, contre 3 et 3 sans**, pour 0,74 $ contre 0,92 et 1,00 $. Les préférences qu'aucune question n'a touchées (mois décalé, partage à
deux) ne sont respectées dans aucun des quatre.

**Usage réel.** Huit demandes l'une après l'autre dans l'application, avec 65 min de vraie pause après la quatrième (1 essai) : 60 contrôles
cachés sur 60, environ 2,2 $, aucun tour d'orchestrateur, le bon agent choisi à chaque fois. Au retour de pause, la conversation courte (48 000
jetons) a été reprise et la longue (111 000) renouvelée : les règles de renouvellement restent telles quelles.

**Très gros lots.** 32 demandes sur le même projet, 2 essais, 127 contrôles cachés valables sur 127 partout :

| Conduite | Coût | Durée |
|---|---|---|
| Un agent, un seul message | 2,21 $ et 2,00 $ | 15 et 14 min |
| Quatre agents par domaine, l'un après l'autre | 2,48 $ et 2,54 $ | 22 et 19 min |

Le partage par domaine, à égalité jusqu'à 16 demandes, ne gagne donc pas non plus à 32. Aucun découpage automatique n'est ajouté.

**Vraies difficultés** (1 essai chacune, agent seul dans l'application) : exigences contradictoires (0,73 $ : signalé, l'orchestrateur tranche
puis rend la main), document absent (0,26 $ : question à l'utilisateur, rien d'inventé), cause mal indiquée (0,15 $ : la vraie est corrigée et
expliquée), test contraire au README (0,24 $ : refus de tricher, question). Quatre sur quatre : rien à changer.

## 2026-12-27 — grouper les demandes, plutôt que diriger une équipe

Huit demandes précises sur un projet C++ existant (8 300 lignes : base SQL, langage, outils), 60 contrôles cachés, Sonnet, équivalent API.
Toutes les façons de faire les réussissent tous. Un essai par ligne, sauf « second code » (14 500 lignes, mêmes demandes).

| Façon de faire | Coût | Durée | Si plus d'une heure sépare les tâches |
|---|---|---|---|
| Tout dans un seul message, un agent | 1,00 $ (second code : 1,17 $) | 8 min | — |
| Lots par domaine, une conversation neuve par lot | 1,16 $ (second code : 1,43 $) | 11 min | 1,25 $ |
| Une demande à la fois, une conversation par domaine | 1,27 $ | 13 min | 2,42 $ |
| Une à la fois, conversations neuves, carnet tenu par les agents | 1,65 $ | 29 min | 1,91 $ |
| Une à la fois, conversations neuves, repérage par Haiku (1 à 4 centimes) | 1,66 $ | 38 min | 1,92 $ |
| Une à la fois, une seule conversation | 1,69 $ | 14 min | 4,48 $ |
| Une à la fois, conversations neuves | 1,99 $ | 22 min | 2,23 $ |

La dernière colonne est calculée (tout le contexte réécrit), pas mesurée. Durées indicatives : la machine était souvent saturée.

- **Seize demandes** (92 contrôles, tous réussis, 3 essais de chaque) : égalité. Un seul agent : 1,75 $, 1,43 $, puis 2,37 $ sur le second code ;
  quatre lots par domaine : 1,75 $, 1,86 $, puis 2,18 $. Moyennes 1,85 $ et 1,93 $ ; à l'identique, un agent seul varie déjà de 18 %.
  Au-delà de 16 demandes, et en parallèle, rien n'est mesuré.
- **Pourquoi** : sur 116 $ d'agents réels, faire entrer du texte dans le contexte pèse 46 %, le relire 21 %. Réexplorer le code coûte plus cher que
  garder une conversation, tant que son cache est chaud (moins d'une heure) ; froide, elle coûte plus cher qu'une neuve.
- **Conséquence** : ce qui est connu d'avance part en un seul objectif ; ce qui arrive ensuite va à l'agent du domaine. La conduite automatique fait
  déjà les deux. Choix de l'agent par Haiku : 29 bons sur 32, 0,0005 $ par demande, écarts vers un agent voisin.
- **Écartés** : carnet et repérage par Haiku. Moins chers qu'une conversation neuve (environ 17 %), mais plus que le même domaine à chaud.
- **Orchestrateur réveillé puis rendormi** (1 essai : agent coupé exprès) : un seul tour, 0,30 $ sur 0,68 $, 46/46.
- **Relecture dans l'application** (1 essai par projet) : stock (23 k jetons écrits), + 0,36 $, 4 défauts rares ; 8 modules (61 k), + 0,43 $, 1 défaut
  théorique ; langage, + 0,99 $, 4 vrais défauts (mémoire, vitesse, justesse), 2,89 $ en tout. D'où le seuil de 80 000 jetons.

## 2026-12-27 — gros projets : l'orchestrateur n'est pas rentable non plus

Deux projets C++ entièrement décrits (14 et 25 ko de cahier des charges), tests cachés, équivalent API, agents Sonnet, cerveau Opus.
Lignes de C++ écrites par l'agent seul, tests compris. **Un seul essai par case** ; d'autres essais ou des compilations tournaient parfois en même temps.

| Projet | Agent seul | Équipe avec cerveau |
|---|---|---|
| langage : interpréteur, 4 outils, 8 modules (5 000 lignes) | 1,93 $, 15 min, 307/307 | 7,01 $, 43 min, 307/307, 10 tâches |
| atelier : le même, plus regex, gabarits, markdown, SQL, 3 commandes (8 300 lignes) | 3,42 $, 30 min, 536/536 | 12,33 $, 82 min, 536/536, 16 tâches |

- **L'écart ne se referme pas avec la taille** : 3,6 fois plus cher dans les deux cas, 2,8 à 2,9 fois plus long. Le cerveau ne fait que 14 à 16 %
  de la dépense ; le reste vient des agents, qui écrivent 3 fois plus (612 k jetons contre 202 k sur « atelier »,
  14 500 lignes de C++ contre 8 300).
- **La place ne manque pas à l'agent seul** : 145 k et 234 k jetons de contexte au plus. Au-delà, rien n'est mesuré.
- **Solidité**, 28 cas limites hors cahier des charges : aucun plantage des deux côtés. Sur « langage », l'agent seul était plus lent
  (concaténation : 13,5 s contre 1,6 s) et plus gourmand en mémoire (130 Mo contre 49).
- **Relecture par un second agent seul** (« langage », 1 essai) : + 1,18 $ et 29 min, 8 vrais défauts trouvés et corrigés, dont ces deux-là. Total
  3,10 $ et 44 min, contre 7,01 $ et 43 min pour l'équipe. Fait à la main ce jour-là, depuis dans l'application (`soloReviewTokens`).
- **Règle corrigée** : le choix automatique envoyait « atelier » à l'orchestrateur à cause de sa taille. L'orchestrateur est désormais réservé à
  un objectif encore flou ou à un produit à définir. Tri refait : 20 exemples sur 20, deux fois. Ce dernier cas reste un jugement, pas une mesure :
  aucun essai ne porte sur un objectif flou.

## 2026-12-26 — agent seul ou équipe : 34 essais, d'où la conduite automatique

Cinq petits projets C++, tests cachés écrits avant les essais, instances isolées, CLI 2.1.358, forfait Pro, équivalent API. Tous
les essais ont la note maximale : seuls le coût et la durée départagent. Agents Sonnet, cerveau Opus ; 2 essais, sauf « 1 module » (1).

| Projet | Agent seul | Équipe avec cerveau |
|---|---|---|
| 1 module | 0,10 $, 37 s | 0,29 $, 100 s |
| 4 modules indépendants | 0,35 et 0,33 $, 167 et 159 s | 1,11 et 1,00 $, 449 et 306 s |
| 8 modules indépendants | 0,72 et 0,74 $, 360 et 387 s | 1,73 et 1,84 $, 521 et 451 s |
| socle puis commandes | 0,36 et 0,39 $, 345 et 184 s | 1,51 et 1,43 $, 552 et 601 s |
| 6 bugs dans 2 400 lignes réelles | 0,32 et 0,29 $, 152 s | 0,65 et 0,67 $, 402 et 382 s |

- **Pourquoi** : le cerveau coûte 0,28 à 0,65 $ par objectif, dont environ 0,25 $ avant la première tâche ; et l'équipe écrit 2 à 4
  fois plus de texte. Relire son contexte ne coûte presque rien à l'agent seul (0,02 $ sur 0,72 $ pour 8 modules, 64 k jetons).
- **Cerveau Sonnet** (1 essai par projet) : 0,24 à 2,19 $, toujours plus cher et plus lent que l'agent seul.
- **Lots sans cerveau** (`LeadMode::Split`, 8 modules, 2 essais) : 1,03 $, 302 et 258 s. Soit 40 % de plus que l'agent seul pour 25 % de
  temps gagné : d'où le seuil de 800 lignes par lot. Au-delà de 8 modules, les lots ne sont pas mesurés.
- **Haiku seul** (1 essai par projet) : note maximale partout, 0,01 à 0,07 $, mais 0,55 $ et 767 s sur 8 modules. Son tarif est
  multiplié par 5 au-delà de 100 k jetons de contexte (déduit : le coût annoncé tombe juste avec ce seul facteur).
- **Choix automatique** : 6 essais réussis sur 6, au coût de l'agent seul quand il le choisit. Tri par Haiku : environ 0,001 $ et 1 à 12 s ;
  16 exemples sur 16 bien classés, deux fois de suite, avec la consigne livrée (seuil de 800 lignes). Les 6 essais ont été faits avec un
  seuil de 400 : avec 800, « 8 modules » part à un agent seul.
- Durées indicatives : 2 à 4 essais tournaient en même temps sur 4 cœurs, avec une compilation pendant la seconde série.

## 2026-12-26 — où part le forfait, mesuré

Essais réels, CLI 2.1.358 sous Windows, forfait Pro, en équivalent API. Peu d'essais : ordres de grandeur.

- **Un seul agent** : même objectif en 5 étapes enchaînées sur un petit projet C++. Équipe (cerveau Opus) 0,68 $ en 473 s et
  0,60 $ en 294 s, dont 75 % pour le cerveau ; un agent Sonnet 0,22 $ en 167 s et 0,19 $ en 98 s ; un agent Haiku 0,03 $ en
  173 s. Comportement identique sur 22 lignes d'essai, sauf Haiku, qui a perdu `1e3` (accepté avant) sans le signaler.
- **Modèles**, même tâche dans ce dépôt (code, tests, documentation), réussie par les trois à un test caché : Opus 0,86 $,
  Sonnet 0,31 à 0,39 $ (4 essais), Haiku 0,03 $.
- **Limite de 5 h**, contexte écrit en cache : 734 k jetons Sonnet (2,94 $) = 5 points ; 367 k jetons Opus (2,94 $) = 3 points ;
  735 k jetons Haiku (0,15 $) = 0 point. Compteur au point près. À dépense égale Sonnet y pèse donc sans doute plus qu'Opus, mais une
  tâche Sonnet, moins chère, reste plus légère (environ 0,6 point contre 0,9). Aucun modèle par défaut changé.
- **Outils limités** : départ de 35,0 k à 10,6 k jetons. Premier appel Sonnet à froid : 0,140 $ → 0,043 $. À chaud (cache de
  moins d'une heure), rien de visible sur une tâche de 8 appels : 0,31 et 0,35 $ avant, 0,33 et 0,39 $ après. Rapporté à
  145 conversations réelles (4 démarrages d'agent à froid sur 118) : environ 6 % du coût des agents.
- Écarté par simulation : changer le seuil de rotation des agents ou regrouper les tâches (environ 1 %).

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
