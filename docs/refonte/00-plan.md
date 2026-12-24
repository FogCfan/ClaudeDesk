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

### 2026-12-24

**Décisions de l'humain**
- L'interface A est gardée ; le fil de D devient le contenu du tableau de bord ; E devient un mode simplifié, désactivé par défaut.

**Fait**
- Tableau de bord en colonne unique (`c8f5e2b6`) ; « Plus anciens » se distingue comme ligne à déplier (`19a16143`).
- Mode simplifié (`86abb4ea`, `ab4e859e`).
- Notifications qui ne recouvrent plus le tableau de bord (`de69d98d`).
- « Orchestrateur » à la place de « Chef » (`b61c711c`, `da56f05b`).
- Appels et outils sur les cartes (`19399e74`).
- Guide et visite (`b31d7b60`), README (`4d948d90`).
- Tâches de fond visibles (`66759bdb`, `01bbc99a`).

**Vérifications**
- Balayage complet du 2026-12-24, avant l'ajout des tâches de fond : 0 échec, 0 cas coupé, 0 défaut sur 812 cas, en thème sombre et en thème clair.
- Banc de bout en bout : 0 scénario échoué.

**À faire**
- Essais réels non faits : « Me proposer des améliorations » ; Release et effet réel des corrections du moteur ; Windows ; « Préparer » puis « Redémarrer » ; première publication depuis la carte ; deux vraies orchestrations en même temps.
- Essai du mode simplifié et du nouveau tableau de bord par l'utilisateur, après compilation de la Release.

### 2026-12-23

**État**
- Version retenue : A « Épurée », choisie par l'humain après essai et fusionnée dans la base commune (`65ce5e6`). Elle comprend A-02, A-03, A-06, A-07, A-09, B-03, B-04, C-01, C-02, C-07.
- Versions B et C arrêtées ; branches `exp/ui-b` et `exp/ui-c` conservées pour mémoire.
- Budget « Personnalisé » (barre et curseurs) ajouté à la demande de l'humain : page Orchestrateur, « Déléguer » et réglages (`5e2f7a4`).
- Orchestrations multiples : étapes 1 à 8 intégrées (`9c22e71`, `7113e13`). Banc de bout en bout `banc-multi/` : 11 scénarios réussis sur 11 avec un faux `claude`.
- Limites connues : l'arbitre `OrchArbiter` a été essayé dans l'application avec un faux `claude`, pas encore avec le vrai ; une orchestration mise en pause par une déconnexion puis quittée ne reprend pas seule au lancement suivant (la cause de la pause n'est pas enregistrée), sauf si elle a été fermée par « Sauvegarder ». Lu dans le code, non couvert par un test.
- Versions expérimentales D et E : prototypes terminés sur `exp/ui-d` (`45b1546`) et `exp/ui-e` (`696497d`) ; suite décidée au 2026-12-24.
- Barre de session dans l'en-tête d'une orchestration, visible même sans limite (`802771c`).
- Lanceur : préparer une version pendant que l'application tourne, puis basculer (`6d97b57`).
- Annonce « Nouvelle version prête » et redémarrage en un clic ; préparation automatique désactivée par défaut (`861cb85`).
- Publication validée : moteur `ask` par défaut, `auto`, `never` (`1d82676`) ; carte de validation sur la page (`f79f750`).
- Serveur MCP intégré : mesuré, non retenu (`d48f85a`, détail dans `mcp.md`).
- Publication de `main` faite : `d394f36`, vérifiée sur le dépôt distant, compilation macOS réussie.

- Palette de commandes (Ctrl+K, Cmd+K sous macOS) ; journal des frictions ; champ d'objectif sans texte périmé, avec le choix « Me proposer des améliorations » ; banc de clics `docs/refonte/banc-clics/banc.py` (les clics essayés ne révèlent aucun défaut sur trois parcours).
- Corrections du moteur : avertissement « code modifié ailleurs » limité aux vrais risques de conflit ; comptes rendus coupés seulement au-delà de 1,5 fois le plafond (49 comptes rendus : 2 coupes au lieu de 10) ; interdits du projet (`permissions.deny`) transmis à l'orchestrateur. Effet à constater après la prochaine compilation de la Release.
- Vocabulaire, lot 1 (réglages et guide) : 583 → 389 textes à revoir.
- Raccourcis affichés justes sous macOS (`src/util/Shortcuts.cpp`).
- Vocabulaire des mots de tous les jours : page Orchestrateur (`f64a741`), autres panneaux (`fb2d3ba`), messages du moteur (`856025b`). Le libellé du curseur « Compte rendu transmis (max) » indique la marge de 1,5 (`f64a741`).
- Aperçu et essai au clic des demandes d'autorisation (`43e8eed`).
- Journal des refus d'outils et de commandes, secrets masqués (`d36c5e5`). Total des coûts par lancement dans l'audit (`d753f1f`).
- Compte rendu conservé quand une retouche est redemandée avant la fusion (`cb7b136`).
- Curseurs : valeur affichée à côté de la barre, jamais dessous (`c07922a`). Ligne « Réglages » lisible en entier, à la ligne au besoin (`c07922a`).
- Tableau de bord : ouverture immédiate, orchestrations relues en tâche de fond (`bbb94e1`).
- Écrans coupés à droite : 372 coupés et 34 défauts avant ; 2 coupés et 1 défaut après (`565cc94`, `721f162`, `a36b915`) ; balayage complet du 2026-12-23, thème sombre : 0 coupé, 0 défaut, 0 écran figé sur 768 cas. Balayage partiel écrit à part, dans `_captures/balayage-partiel/` (`a36b915`).
- Outil de balayage de tous les écrans à quatre tailles, avec détection de ce qui est coupé à droite (`ad3e0e7`, `46b1c71`).
- Liste des tâches terminées : titre et commit de ce qui a été livré (`db2f51a`).
- Titre de commit tiré du message proposé ; un titre trop long est raccourci entre deux mots, jamais au milieu d'un mot (`1d450e8`).
- Petit texte des cartes : plus de lettres effacées ; arbre des projets juste après un changement de police (`f34f8fe`).
- Page Outils en fenêtre étroite : raccourcissement de texte sans blocage (`89b209a`).

**En cours**
- Aucun.

**Décisions de l'humain**
- Version A « Épurée » retenue (2026-12-23).
- Budget « Personnalisé » ajouté (2026-12-23).
- Bascule de ClaudeDesk vers une version préparée par les agents : semi-automatique. L'application annonce « Nouvelle version prête » avec le résumé des changements ; un clic redémarre. Jamais automatique pour l'instant. Réalisée (`861cb85`) ; essai réel à faire.
- Lanceur pour les utilisateurs : macOS et Windows, mises à jour prises sur `main` à chaque push, recompilation sur place, retour à la version précédente en cas d'échec.
- Mode de qualité « Excellence » : nom retenu à titre provisoire, réglage indépendant du niveau de budget, développé dans la base commune. Chaque agent tourne en Opus au minimum, avec un effort ajustable.
- Versions expérimentales : accord pour des prototypes totalement expérimentaux s'ils servent l'ergonomie et l'accessibilité ; commencer par D et E seulement, pour ménager le quota.
- « Orchestration » et « contexte » sont gardés (2026-12-23).

#### Choix qui attendent l'humain
- Le nom « Excellence », à confirmer.
- Quels autres concepts prototyper : F « Satellite », G « Cahier », H « Chronologie », I « Carte » (`03-concepts-experimentaux.md`).
