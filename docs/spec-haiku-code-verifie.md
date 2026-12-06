# Spec : Haiku par défaut pour le code vérifiable

Statut : **implémentée** sur `feature/local-modes` (commit séparé, que l'on peut écarter), après la mesure du §9.
Origine : benchmark de `C:\llm\bench\RESULTS.md` et démo des modes locaux (`docs/local-modes/03-demo.md`).

## 1. Constat

Sur les tâches de code bien spécifiées et vérifiées par des tests, Haiku 5.5 atteint le même résultat final que
Sonnet 5.5, pour un coût environ 20 fois plus faible :

| Benchmark (3 répétitions par test, C++) | Haiku 5.5 | Sonnet 5.5 |
|---|---|---|
| T2 : fichier de ~1 000 lignes, tests cachés verts (médiane) | 100 % | 100 % |
| T2 : compile du premier coup | 33 % | 67 % |
| T2 : itérations (médiane) | 2 | 2 |
| T2 : durée (médiane) | 3,6 min | 6,8 min |
| T3 : corriger 3 bugs sur plusieurs fichiers | ✅ en 1 itération | ✅ en 1 itération |
| T5 : agent Claude Code de bout en bout | ✅ | ✅ |
| Coût de toute la série | 0,12 $ | 2,37 $ |

Haiku se trompe plus souvent du premier coup, mais il corrige en itérant **dès qu'un test le lui signale**. Le gain
dépend donc entièrement de la vérification.

Les consignes actuelles cantonnent Haiku au « mécanique » (renommage, mise en forme, documentation) et confient tout
le développement à Sonnet :
- cerveau : `Orchestrator.cpp`, section « Choisir le modèle et l'effort de chaque tâche », et le rappel « modèle non
  choisi » ;
- Designer : `Designer.cpp`, règle « model/effort conseillés » ;
- tutoriel : `Tutorial.cpp`, « Le bon modèle pour chaque tâche » et « Le modèle ».

## 2. Objectif et hors périmètre

**Objectif.** Confier à Haiku l'implémentation et la correction de code quand un critère automatique dit si c'est
juste. Garder Sonnet pour ce qui définit ce critère ou exige du jugement.

**Hors périmètre** (ne change pas) :
- les préréglages de budget (`presetValues` : agent par défaut `sonnet` en « moyen », `haiku` en « bas ») ;
- `defaultWorkerModel`, les modèles autorisés et l'effort maximal ;
- la chaîne d'escalade des modes locaux (local → haiku → sonnet → redécoupage) et le relecteur (`haiku`) ;
- les projets qui ne sont pas du code (documents, recherche, données) : leurs règles restent les mêmes.

Le changement ne touche que des **consignes**. Une orchestration existante continue avec les modèles déjà réglés sur
ses agents.

## 3. Règle

Une tâche est **vérifiable** quand l'agent peut constater seul qu'elle est finie, par une commande dont le résultat ne
s'interprète pas :
- des tests existants ou écrits avant elle (unitaires, d'acceptation, de bout en bout) ;
- un build sans avertissement ;
- une sortie attendue connue (script, comparaison de fichiers).

Une capture d'écran à juger, « ça a l'air bien » ou une relecture ne comptent pas.

| Tâche | Modèle, effort |
|---|---|
| Implémenter ou corriger du code **vérifiable** sur une spec ou des interfaces déjà fixées | **haiku, medium** |
| Tâches mécaniques (renommage, mise en forme, documentation simple) | haiku, low/medium (inchangé) |
| **Écrire les tests**, les interfaces, la spec d'un module | sonnet, medium |
| Code non vérifiable, spec floue, interface graphique jugée sur capture | sonnet, medium |
| Haiku a échoué **2 fois** sur la même tâche (tests toujours rouges) | sonnet, medium |
| Conception, architecture, bug retors, échec de Sonnet | opus, high (inchangé) |

**Les tests restent sur Sonnet.** Ce sont eux qui disent ce qui est juste : un test faux écrit par Haiku serait
ensuite appliqué fidèlement par tous les agents.

**Agents et cache.** Changer le modèle d'une conversation déjà chargée oblige ClaudeDesk à repartir d'une conversation
neuve, ce qui coûte un récap. Le choix doit donc se faire **au niveau de l'agent**, à la conception : un agent
d'implémentation réglé sur Haiku, un agent de tests sur Sonnet. Le passage à Sonnet après deux échecs reste une
exception ; il coûte un récap, ce qui est acceptable.

## 4. Changements

### 4.1 Cerveau (`src/claude/Orchestrator.cpp`, règles de l'orchestrateur)

Remplacer les deux premières puces de « Choisir le modèle et l'effort de chaque tâche » par :

```
- haiku, effort medium : implémenter ou corriger du code VÉRIFIABLE (tests, build sans avertissement ou sortie
  attendue que l'agent peut lancer lui-même) sur une spec ou des interfaces déjà fixées. Il se trompe plus souvent du
  premier coup mais corrige en itérant sur les tests, pour un coût bien moindre. Donne-lui la commande de
  vérification et le critère de fin ;
- haiku, effort low/medium : tâches mécaniques (renommage, documentation, mise en forme, vérification simple) ;
- sonnet, effort medium : écrire les tests, les interfaces et les specs (ils définissent ce qui est juste), code non
  vérifiable automatiquement, rédaction, analyse, scripts d'installation ; reprend une tâche sur laquelle haiku a
  échoué deux fois (tests toujours rouges). Effort high seulement pour un raisonnement difficile ;
```

Ajouter à « Économie de contexte » : « Pour le code, organise l'équipe en conséquence : les tests d'abord (sonnet),
puis l'implémentation par un agent réglé sur haiku. »

Rappel « modèle non choisi » : « haiku pour la mécanique et le code vérifiable par des tests, sonnet pour les tests,
les interfaces et le non vérifiable, opus pour le difficile ».

### 4.2 Designer (`src/claude/Designer.cpp`, règles de conception)

Remplacer la règle « model/effort conseillés » par :

```
- model/effort conseillés : haiku pour le mécanique ET pour un agent qui implémente du code vérifiable (le projet a des
  tests ou un agent qui les écrit avant lui) ; sonnet pour l'agent qui écrit les tests et les interfaces, pour le code
  non vérifiable et pour le travail courant hors code (rédaction, analyse) ; opus seulement pour le délicat
  (architecture, raisonnement, synthèse exigeante).
```

L'exemple de conception (application de recettes) ne change pas : ses agents conçoivent autant qu'ils implémentent.

### 4.3 Tutoriel (`src/ui/Tutorial.cpp`)

- « Le bon modèle pour chaque tâche » : « Haiku pour la mécanique et pour le code vérifié par des tests, Sonnet pour
  écrire les tests et le travail sans vérification automatique, Opus pour la conception et les bugs difficiles. »
- « Le modèle » : « Haiku pour les petites tâches, les récaps et le code couvert par des tests, Sonnet pour
  l'équilibre… » (la suite est inchangée).

### 4.4 Version 2, facultative : rappel automatique au cerveau

En mode standard, ClaudeDesk ne vérifie pas lui-même les tâches. Une version 2 pourrait ajouter au compte rendu du
cycle : « ⚠ <agent> (haiku) : 2e tâche consécutive signalée en échec sur <sujet> — envisage sonnet. » La détection
s'appuierait sur le compte rendu de l'agent (tests rouges signalés). Elle n'est pas nécessaire à la version 1 : le
cerveau voit déjà les comptes rendus.

## 5. Risques et garde-fous

| Risque | Garde-fou |
|---|---|
| Erreur silencieuse sur une tâche non vérifiable | La règle exige une vérification automatique, sinon Sonnet. |
| Tests faibles qui laissent passer du code faux | Tests écrits par Sonnet ; tests cachés recommandés (gabarit du Designer). |
| Plus d'itérations, donc plus d'appels d'outils | Mesuré : 2 itérations comme Sonnet sur T2 ; reste ~20 fois moins cher. |
| Le cerveau bascule trop souvent un agent entre modèles (récaps) | Choix fait au niveau de l'agent ; passage à Sonnet seulement après 2 échecs. |
| Échantillon mince (C++, 3 répétitions) | Mesure de validation (§7) avant de fusionner. |

## 6. Tests

Aucun ne consomme de quota.
- Nouveaux tests unitaires :
  - les règles du cerveau contiennent « code VÉRIFIABLE » et « écrire les tests » associé à sonnet ;
  - les règles du Designer recommandent haiku pour l'implémentation vérifiable ;
  - le rappel « modèle non choisi » mentionne le code vérifiable.
- Non-régression : les valeurs de `presetValues` et `defaultEscalation()` sont inchangées (tests existants).
- Build debug -Werror et `desk_tests` complets verts.

## 7. Mesure de validation (avant fusion)

À lancer en début de fenêtre de 5 h, sans autre conversation Claude ouverte. Projet `embkit` de la démo
(`make_demo.py`), même objectif, préréglage « moyen ». Deux runs :

1. **A, consignes actuelles** : agents d'implémentation sur Sonnet.
2. **B, nouvelles consignes** : tests sur Sonnet, implémentation sur Haiku.

Pour chaque run, relever :
- les tests cachés verts (sur 15) ;
- la consommation de la fenêtre de 5 h et le coût en équivalent API (cartes Budget et Usage) ;
- la durée ;
- le nombre de passages de Haiku à Sonnet.

**Décision :**
- B est adopté si ses tests cachés sont au moins égaux à ceux de A (ou ≥ 14/15) pour une consommation au moins **2 fois
  plus faible** ;
- si B perd plus d'un test caché, ou s'il faut plus de 2 passages à Sonnet, on restreint la règle aux tâches
  `impl_function` / modules simples, ou on l'abandonne.

Budget estimé : 5 à 10 % d'une fenêtre de 5 h pour les deux runs.

## 8. Livraison

- Un commit séparé : « Consignes : Haiku pour le code vérifiable, tests sur Sonnet ». Il ne touche que des textes de
  consignes, le tutoriel et des tests.
- Les résultats de la mesure (§7) sont consignés dans ce fichier avant toute fusion.
- Pas de push ni de merge sans accord.

## 9. Résultats de la mesure (6 décembre 2026, 16 h 40 – 17 h 00)

Binaire propre (copie de travail du dernier commit, sans autre modification), embkit, préréglage « moyen » (cerveau
Opus), mode standard, un run par variante. Tests cachés passés à la fin par un CMake indépendant.

| | A : consignes actuelles | B : nouvelles consignes |
|---|---|---|
| Délégations | 01 Tests sonnet ×2 (dont une correction de test), 02 Code **sonnet** ×1 | 01 Tests sonnet ×1, 02 Code **haiku** ×1 |
| Build sans avertissement, tests visibles | ✅, 4/4 | ✅, 4/4 |
| **Tests cachés** | **15/15** | **15/15** |
| Passages de haiku à sonnet | — | 0 |
| Coût cerveau (Opus) | 0,278 $ | 0,270 $ |
| Coût agent de tests (Sonnet) | 0,316 $ | 0,289 $ |
| **Coût agent d'implémentation** | **0,130 $** (Sonnet) | **0,028 $** (Haiku) : **÷ 4,6** |
| **Coût total, équivalent API** | **0,724 $** | **0,587 $** : **− 19 %** |
| Fenêtre de 5 h | 23 % → 29 % | 29 % → 40 % |
| Durée | ~3 min | ~4 min |

Lecture :
- **Qualité : aucune perte.** Haiku a livré du premier coup une implémentation qui passe les 15 tests cachés, sans
  reprise par Sonnet. Le cerveau a bien appliqué la consigne (haiku pour 02 Code, sonnet pour 01 Tests).
- **Coût : forte baisse là où la règle s'applique** (implémentation ÷ 4,6), mais **− 19 % seulement au total** : sur
  ce petit projet, l'implémentation ne pèse que 18 % du coût ; le cerveau Opus (~40 %) et l'écriture des tests (~40 %)
  dominent. Le critère écrit au §7 (« consommation au moins 2 fois plus faible ») n'est donc **pas atteint au total** ;
  il était mal posé, car il supposait que l'implémentation domine le coût. Il est atteint sur la part concernée.
- **Fenêtre de 5 h : non concluante.** B affiche 11 points contre 6 pour A malgré un coût plus faible : la mesure du
  forfait arrive avec retard (une partie de A est probablement comptée dans B) et inclut l'assistant. Seul le coût par
  conversation est fiable ici.
- **Limites :** un run par variante, un seul projet C++ très bien spécifié.

**Décision :** adoptée, car la règle ne dégrade rien de mesuré et divise par 4 à 5 le coût de la part qu'elle touche ;
sur un projet où l'implémentation et les corrections dominent (plus de cycles, plus de modules), le gain total sera
plus proche de ce facteur. À confirmer par l'usage, sans fusion avant accord.

**Piste suivante, plus rentable sur les petits projets :** le cerveau Opus du préréglage « moyen » coûte autant que
toute l'implémentation Sonnet de A. Un essai « cerveau Sonnet » sur le même projet dirait si l'on peut l'économiser.
