# Refonte de l'interface : feuille de route

ClaudeDesk est amélioré depuis ClaudeDesk : l'application **Release** pilote les agents, qui ne compilent et ne lancent que des
versions **Debug** isolées. Document de coordination : l'orchestrateur le tient à jour, l'humain décide aux étapes marquées ✋.

## But
1. Une interface plus belle et cohérente, presque instinctive, accessible à quelqu'un qui n'a jamais ouvert l'application.
2. Des options rangées sur chaque page (Cockpit, Tableau de bord, Orchestrateur, Designer, Comptes, Configuration) : aujourd'hui
   beaucoup sont posées en vrac.
3. Plusieurs orchestrations en même temps, lancées et suivies depuis le tableau de bord.
4. Une amélioration continue de l'orchestrateur lui-même (`01-amelioration-continue.md`).

À la fin : **une seule** interface, choisie par l'humain, nourrie des meilleures idées de toutes les versions.

## Trois versions en parallèle, et des versions expérimentales

| Version | Branche | Parti pris | Question à laquelle elle répond |
|---|---|---|---|
| A « Épurée » | `exp/ui-a` | Même organisation qu'aujourd'hui, débarrassée du superflu ; l'avancé se déplie sur demande | Jusqu'où simplifier sans dépayser ? |
| B « Guidée » | `exp/ui-b` | Navigation et pages organisées par intention (discuter, déléguer, suivre, régler), une action principale par écran | Peut-on s'en servir sans rien apprendre ? |
| C « Poste de pilotage » | `exp/ui-c` | Tableau de bord au centre, palette de commandes, clavier, plusieurs travaux suivis d'un coup d'œil | Quel est le plus efficace pour un habitué ? |

| D « Fil unique » (expérimentale) | `exp/ui-d` | Ni cockpit ni pages : une seule colonne, ce qui attend en haut, un champ pour tout faire | Le cockpit et ses panneaux servent-ils encore ? |
| E « Une chose à la fois » (expérimentale) | `exp/ui-e` | Un seul choix par écran, grands caractères, réponses numérotées, tout au clavier | Peut-on tout faire sans souris ni effort de mémoire ? |

Les versions doivent être franchement différentes : trois variantes de couleur n'apprennent rien.

**Versions expérimentales.** Elles vivent sur `exp/ui-d`, `exp/ui-e`…, une lettre par concept, en prototypes ciblés : 2 ou 3 écrans, le
reste garde sa page actuelle. Mêmes règles que les autres : jamais fusionnées dans la base avant le choix final, base reprise au début
de chaque tâche, contrat `--panel` respecté, fiches d'idées à leur code (`D-01`, `E-01`…). Concepts, classement et cahiers des charges :
`03-concepts-experimentaux.md`.

## Ce qui va où
- **Base commune** (`orch/integration`, tâches sans `branche=`) : ce dont toutes les versions ont besoin. Composants, jetons de style,
  moteur multi-orchestrations, corrections, outils. Aucun choix de goût.
- **Versions** (`branche=exp/ui-a|b|c`, puis `d`, `e`… pour les expérimentales) : disposition, navigation, apparence. Jamais fusionnées dans la base avant le choix final.
- La base avance ? Chaque version la reprend au début de sa tâche suivante : `git merge orch/integration`.

## Étapes
1. **Inventaire** (Ergonomie). Chaque option de chaque page : à quoi elle sert, sa fréquence d'usage probable, sa place
   souhaitable (visible, dépliée, Configuration, supprimée). Parcours clés chiffrés en clics. → `inventaire.md`
2. **Base commune** (Socle), en même temps que les fondations du multi-orchestrations.
3. **Tour 1** : les trois versions traitent les mêmes écrans, d'abord Cockpit, Tableau de bord et Orchestrateur.
   Relecture par Ergonomie, puis captures.
4. ✋ **Avis de l'humain** : il ouvre les versions et répond avec les codes des idées.
5. **Tours suivants** : garder, transférer, abandonner selon ses réponses ; puis Designer, Comptes, Configuration. Une version peut
   s'arrêter quand ses bonnes idées sont passées ailleurs. ✋ à la fin de chaque tour.
6. ✋ **Choix final**, puis fusion de la version retenue dans la base, README, tutoriel et CLAUDE.md mis à jour.

## Les idées, monnaie d'échange entre versions
Chaque idée visible a une fiche `_captures/refonte/idees/<code>.json`, dans le dossier `_captures` partagé par tous :
```json
{"code": "A-03", "page": "Orchestrateur", "idee": "Budget réduit à une barre, détail au clic",
 "pourquoi": "7 réglages visibles pour 1 utilisé", "etat": "proposée", "fichiers": ["src/ui/OrchestratorPanel.cpp"]}
```
`etat` : proposée, gardée, transférée vers X, abandonnée. Un code n'est jamais réutilisé. Pour transférer une idée, l'agent de la
version d'arrivée lit `git diff orch/integration...exp/ui-<x> -- <fichiers>` et la **réécrit** dans son style ; il ne fusionne pas
les deux branches entre elles.

## Regarder et comparer
- `versions.command` (Mac) ou `versions.bat` (Windows) : ouvrir une ou plusieurs versions, chacune dans sa fenêtre.
- `python3 outils/versions.py captures` : mêmes écrans dans chaque version, page `_captures/refonte/index.html`.
- Agents, avant le commit : `python3 outils/versions.py captures --ici a`, puis lire les images produites.
- Les valeurs de `--panel` listées dans `SCREENS` (`outils/versions.py`) sont un contrat : si un écran change de place, son nom
  doit continuer à l'ouvrir. Sinon la comparaison devient impossible.

## Critères de jugement
- Parcours : lancer une discussion, déléguer un objectif, répondre à une question d'agent, changer de modèle, retrouver un
  résultat. Compter les clics et les options affichées, avant et après.
- Chaque écran a une action principale évidente. Pas de réglage avancé visible par défaut. Rien de supprimé sans le dire.
- Accessibilité : contraste du texte ≥ 4,5:1, zones cliquables ≥ 24 px, tout atteignable au clavier, jamais la couleur seule, thèmes
  sombre et clair, fenêtre de 820 px sans rien de coupé.
- Règles de style de CLAUDE.md. Une version peut en proposer d'autres : elle l'écrit dans une fiche d'idée.

## Plusieurs orchestrations à la fois
Aujourd'hui `App::orch_` et `orchProject_` n'en permettent qu'une. À obtenir : une par projet, indépendantes (pause, budget, questions,
état dans leur propre `_orchestrateur.json`), un plafond commun d'agents simultanés et de quota, des questions dont on voit
toujours le projet, deux projets sur le même dossier refusés ou isolés, une fermeture qui les traite toutes. Une seule
orchestration doit se comporter exactement comme avant. Moteur dans la base commune ; présentation propre à chaque version.

## Interdits
- Compiler la Release, arrêter le ClaudeDesk en service, lancer une instance sur les vraies données.
- `git push`, pull request, fusion dans `main`.
- Casser Windows : tout code propre à un système est relu, puis `python3 outils/verif_windows.py`.
- Mettre dans le dépôt des données personnelles : captures et essais utilisent seulement des données inventées.

## Avancement
_(tenu par l'orchestrateur : étape, décisions de l'humain, état de chaque version)_

### 2026-12-22

**État**
- Étape 1 terminée : inventaire (`inventaire.md`) et plan du moteur (`02-multi-orchestrations.md`).
- Base commune : palette lisible, cartes utilisables au clavier et mode « Excellence » intégrés ; multi-orchestrations, étapes 1 et 3 faites (conteneur, une seule orchestration ; arbitre `OrchArbiter`). Polices de symboles embarquées contre les caractères manquants, bloc dépliable `ui::beginDisclosure`.
- Multi-orchestrations, étape 4 : suivante. Limites : l'arbitre n'a pas été essayé avec deux projets réels ; si l'on change de projet pendant une déconnexion, l'orchestration quittée ne reprend pas seule à la reconnexion.
- En cours : demandes d'autorisation des agents (moins fréquentes, réponse sans ouvrir la conversation), lanceur avec mises à jour.
- Versions expérimentales D et E : cahiers des charges écrits, prototypes non commencés.
- Premier écran des trois versions prêt et comparé (`_captures/refonte/index.html`).
- Version A (Épurée) : version de travail. Versions B et C : en pause, branches `exp/ui-b` et `exp/ui-c` conservées.
- Idées de A : A-02, A-03, A-09 faites sur `exp/ui-a` ; A-06, A-07, A-08 à faire. A-05 remplacée par B-03.
- Idées de B : B-03 à écrire ; B-04 à transférer.
- Idées de C : C-01, C-02 retenues ; C-07 en cours de transfert.
- Écartées, car une autre idée répond au même besoin : A-01 et C-04 (par B-04) ; A-04 et B-05 (par C-01) ; A-05 et C-08 (par B-03) ; B-06 et C-10 (par A-07). B-01 : la barre du haut de A est gardée.
- À décider plus tard : C-03 (palette Ctrl+K), B-09 (mots de tous les jours). Les autres idées restent en réserve.
- Ordre de la suite : transfert de C, puis B-04, puis B-03, puis A-06, A-07 et A-08 ; en parallèle, étape 4 des orchestrations multiples.

**Décisions de l'humain**
- Bascule de ClaudeDesk vers une version préparée par les agents : semi-automatique. L'application annonce « Nouvelle version prête » avec le résumé des changements ; un clic redémarre et reprend le travail. Jamais automatique pour l'instant. À faire après le lanceur, dont elle réutilisera les fonctions.
- Lanceur pour les utilisateurs : macOS et Windows, mises à jour prises sur `main` à chaque push, recompilation sur place, retour à la version précédente en cas d'échec.
- Version de travail : A (Épurée). B et C en pause.

**Consignes de l'humain pendant son absence (levées : il est de retour)**
- Aucune question. Aux étapes ✋, décider seul et noter ici la décision et sa raison.
- Poursuivre A, B et C sur leurs branches, avec captures et comparatif à chaque tour.
- Ne choisir, fusionner ni abandonner aucune version.
- Budget, plafonds et autorisations inchangés. Aucun push.

**Demande ajoutée : un mode de qualité**
Chaque agent tourne en Opus au minimum, avec un effort ajustable.
- Décision : il s'appelle « Excellence ». « Ultra » se confondrait avec le mode d'économie « ultra low » ; « Opus only » serait
  inexact, puisque Fable reste permis.
- Décision : réglage indépendant du niveau de budget, développé dans la base commune.

**Versions expérimentales**
- Accord de l'humain : des versions totalement expérimentales sont permises (sans cockpit, fenêtres nouvelles…) si elles servent
  l'ergonomie et l'accessibilité.
- Décision : commencer par deux prototypes seulement, D et E, pour ménager le quota. D a le moins de clics et se passe du cockpit ;
  E place l'accessibilité d'abord et coûte le moins cher.

#### Choix qui attendent l'humain
- Le nom « Excellence », à confirmer.
- Quels autres concepts prototyper : F « Satellite », G « Cahier », H « Chronologie », I « Carte » (`03-concepts-experimentaux.md`).
