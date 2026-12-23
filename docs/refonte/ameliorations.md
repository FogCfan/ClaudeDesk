# Améliorations de l'orchestration

## 2026-12-23 — mesure du 2026-12-22 au 2026-12-23

Source : `outils/audit_orchestrateur.py` (lecture seule, sans `--noter`), état enregistré par l'application ; journal et comptes rendus pour les causes.

**Mesuré**
- Étapes terminées dans l'état : 0, car l'état ne garde que l'étape en cours. Journal des étapes 1 à 14 : 26 réussies, 2 échecs (1 ligne non lue).
- Coût par étape et par modèle : indisponible pour les étapes passées. En cours au moment de la mesure :
  - multi-orchestrations, sonnet médium : 5 appels, contexte final 49 634, coût non encore enregistré ;
  - version A, sonnet médium : 4 appels, contexte final 28 978, idem ;
  - amélioration continue, haiku médium : 7 appels, contexte final 29 424.
- Coût du cerveau : 6,06 $ cumulés depuis le début, non séparable par jour. Part du cerveau « 100 % » : artefact, les coûts des agents étant absents. Non conclusif.
- Parallélisme, jetons relus, part en cache : non mesurables (pas de données).

**Trois sources de gaspillage**
1. Relances de contexte : 23 (cerveau 9, multi-orchestrations 6, version A 5, autres 3). Seuil 100 k, relances à 119–153 k. Coût d'une relance : non mesuré.
2. Conflits de fusion : 3 conflits sur `CLAUDE.md` et `docs/refonte/00-plan.md` (ergonomie, multi-orchestrations, socle), 2 corrections renvoyées, 1 conflit d'intégration avec « main ».
3. Préparation de worktree impossible : 2 (ergonomie, multi-orchestrations), code 2. Cause non trouvée : le message n'affiche qu'un chemin Python.

**Améliorations proposées**
1. Conduite : mettre à jour `CLAUDE.md` et `00-plan.md` une seule fois, à la fusion, et non à chaque étape. Gain estimé : 0 conflit sur ces fichiers sur les 10 prochaines étapes (aujourd'hui 3).
2. Conduite : découper les étapes qui dépassent 4 appels. Cible : 2 relances au plus pour multi-orchestrations (aujourd'hui 6). Gain à mesurer.
3. Code : garder dans l'état l'historique des étapes terminées (coût, appels, contexte) et le coût de chaque relance. Sans cela l'audit ne mesure pas. Gain : mesure complète, pas de gain direct.
4. Code : trouver la cause des préparations de worktree en échec. Gain estimé : 2 étapes sans blocage.
5. À décider par l'utilisateur : seuil de relance de contexte (100 k). Le relever réduit les relances mais alourdit chaque appel. Coût inconnu tant que le point 3 n'est pas fait.

**Bilan des propositions précédentes**
Aucune proposition enregistrée : pas de fichier `ameliorations.md` avant ce jour, et pas de mesure `--noter` (rien dans `_captures/amelioration/`). Rien à juger ; la mesure de référence reste à prendre.
