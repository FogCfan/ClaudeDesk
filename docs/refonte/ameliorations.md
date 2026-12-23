# Améliorations de l'orchestration

## 2026-12-23 — mesure du 2026-12-22 au 2026-12-23

Source : `outils/audit_orchestrateur.py` (lecture seule, sans `--noter`), état enregistré par l'application ; journal et comptes rendus pour les causes.

**Mesuré**
- Étapes terminées dans l'état : 0, car l'état ne garde que l'étape en cours. Journal des étapes 1 à 14 : 26 réussies, 2 échecs (1 ligne non lue).
- Coût par étape et par modèle : indisponible pour les étapes passées. En cours au moment de la mesure :
  - une étape, sonnet médium : 5 appels, contexte final 49 634, coût non encore enregistré ;
  - une autre, sonnet médium : 4 appels, contexte final 28 978, idem ;
  - celle de la mesure, haiku médium : 7 appels, contexte final 29 424.
- Coût du cerveau : 6,06 $ cumulés depuis le début, non séparable par jour. Part du cerveau « 100 % » : artefact, les coûts des agents étant absents. Non conclusif.
- Parallélisme, jetons relus, part en cache : non mesurables (pas de données).

**Trois sources de gaspillage**
1. Relances de contexte : 23 (cerveau 9, une étape 6, une autre 5, autres 3). Seuil 100 k, relances à 119–153 k. Coût d'une relance : non mesuré.
2. Conflits de fusion : 3 conflits sur `CLAUDE.md` et `docs/refonte/00-plan.md` (trois étapes différentes), 2 corrections renvoyées, 1 conflit d'intégration avec « main ».
3. Préparation de worktree impossible : 2 (deux étapes), code 2. Cause non trouvée : le message n'affiche qu'un chemin Python.

**Améliorations proposées**
1. Conduite : mettre à jour `CLAUDE.md` et `00-plan.md` une seule fois, à la fusion, et non à chaque étape. Gain estimé : 0 conflit sur ces fichiers sur les 10 prochaines étapes (aujourd'hui 3).
2. Réalisé le 2026-12-23 : la mesure de chaque étape terminée est écrite en tête de son compte rendu (ligne « mesure »), et l'audit l'affiche par étape et par modèle. Les étapes antérieures restent comptées, sans chiffres.
3. Code : trouver la cause des préparations de worktree en échec. Gain estimé : 2 étapes sans blocage.
4. À décider par l'utilisateur : seuil de relance de contexte (100 k). Le relever réduit les relances mais alourdit chaque appel. Coût inconnu tant que les relances ne sont pas chiffrées.

**Bilan des propositions précédentes**
Aucune proposition enregistrée : pas de fichier `ameliorations.md` avant ce jour, et pas de mesure `--noter` (rien dans `_captures/amelioration/`). Rien à juger ; la mesure de référence reste à prendre.

## 2026-12-23 (second audit) — fusion de la version A, budget « Personnalisé », orchestrations multiples 7 et 8

Source : `outils/audit_orchestrateur.py --comptes=<comptes rendus du dépôt principal>`, sans `--noter`. Les chiffres marqués † viennent d'ailleurs (journal lu directement, comptes rendus, consigne d'audit).

**Coût et appels par modèle : non mesurables.**
Le script annonce 1 compte rendu mesuré (sonnet : 1,47 $, 31 appels, contexte 153 000, 540 s) et 37 sans mesure. Cette unique ligne † est un exemple cité dans le texte d'un compte rendu, pas une mesure écrite par l'application : **0 mesure réelle**. Cause † : la Release en service date d'avant l'ajout de la ligne de mesure, et le script la cherche n'importe où dans le fichier.
Seul coût lisible : cerveau 8,11 $ cumulés (6,06 $ à l'audit précédent).

**Tâches reprises ou sans résultat**
Le script donne 0 échec, 0 renvoi, 0 compte rendu vide, mais sur 0 tâche terminée conservée dans l'état : ces zéros ne prouvent rien. † Une correction d'affichage (lettres rognées, haiku) s'est terminée sans trouver la cause, tout en comptant comme réussie ; 62 appels selon la consigne, chiffre non retrouvé par le script.

**Contexte final au-delà de 100 k**
Aucun chiffre fiable par tâche dans la sortie du script. † Journal depuis l'audit précédent : 10 relances pour contexte, de 102 k à 217 k (cerveau compris), dont 139 k et 217 k pour un même agent. Le seuil de 100 k n'agit qu'à la relance : il ne borne pas la tâche en cours (garde-fou par tâche : 250 k).

**Améliorations proposées**
1. Mesure : ne lire la ligne « mesure » qu'en tête du compte rendu (code, script) ; recompiler la Release après fermeture de l'application (par l'utilisateur). Motif : 1 mesure annoncée, 0 réelle. Réussi si, au prochain audit, chaque compte rendu postérieur à la recompilation est chiffré et aucun antérieur ne l'est.
2. Conduite : découper les tâches sonnet longues en lots d'un seul livrable, avec ordre de rendre un état propre quand le lot grossit. Motif † : jusqu'à 217 k. Réussi si aucune ligne « mesure » des 10 tâches suivantes ne dépasse 150 000 de contexte.
3. Conduite : pour un défaut d'affichage, donner la capture et les conditions de reproduction ; sans reproduction, rendre la main vers 20 appels. Motif † : 62 appels sans cause. Réussi si aucun diagnostic sans cause ne dépasse 25 appels (champ « appels » ; le champ « état » ne signale pas l'absence de résultat).

**Effet des propositions précédentes**
| Proposition | Constat | Conclusion |
|---|---|---|
| Documents communs mis à jour une seule fois | † 0 conflit au journal depuis (3 auparavant), 11 tâches terminées | encourageant, lien non prouvé |
| Ligne de mesure par tâche | 0 mesure réelle | pas encore d'effet |
| Cause des préparations de worktree en échec | † aucun nouvel échec ; cause non recherchée | rien à conclure |
| Seuil de relance (à décider par l'utilisateur) | inchangé | — |
