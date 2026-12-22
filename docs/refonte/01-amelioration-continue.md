# Amélioration continue de l'orchestrateur

L'orchestrateur s'examine régulièrement : où partent les crédits, qu'est-ce qui l'a freiné, les agents sont-ils bien employés ?
Chaque changement est une expérience mesurée, gardée ou annulée.

## La boucle
**Quand** : à la fin de chaque étape de la feuille de route, ou après une dizaine de tâches. Pas plus souvent : moins de cinq
tâches ne prouvent rien.

1. **Mesurer, sans quota.** `python3 outils/audit_orchestrateur.py --noter` lit l'état enregistré par ClaudeDesk : coûts par agent et par
   modèle, tâches perdues, garde-fous, relectures de contexte, parallélisme réel, blocages. Il compare avec la mesure précédente.
2. **Chercher la cause** des deux ou trois plus gros écarts dans les comptes rendus et dans le code. Un chiffre est une piste.
3. **Proposer** trois changements au plus dans `ameliorations.md` : constat chiffré, hypothèse, changement, mesure attendue, risque.
4. **Essayer** sur une branche `exp/orch-<sujet>` si c'est du code, avec un test qui reproduit le problème.
5. **Juger** : même mesure avant et après. Adopter, ou annuler et noter pourquoi. Un essai raté reste écrit pour ne pas être refait.

## Bancs d'essai
- **Gratuits, à chaque changement** : `desk_tests`, et de préférence un test qui rejoue un scénario avec un hôte simulé.
- **Réels, avec du quota** : `docs/worktrees/banc/creer_banc.py` crée un petit dépôt jetable et son orchestration, lancée par une instance
  Debug isolée (`--data-dir`, `--workspace`, `--orchestrate -`). Garder `"authMode": "subscription"`. Seulement si les bancs gratuits
  ne tranchent pas, un par étape au plus, Haiku par défaut, quota de la session vérifié avant. Au-delà, demander à l'humain.
  Un seul passage varie beaucoup : ne conclure que sur un écart net.

## Limites : lever ou garder ?
Le but est un orchestrateur aussi peu bridé que possible. Pour chaque limite rencontrée, dire à laquelle de ces familles elle appartient :

| Famille | Exemples | Règle |
|---|---|---|
| Principe | le cerveau délègue et n'écrit pas le code ; accord de l'humain pour un nouvel agent, une dépense, une publication | On garde |
| Sécurité | quota, plafonds, autorisations, isolation, vraies données | On garde ; assouplir = question à l'humain |
| Technique | commande refusée, attente inutile, compte rendu coupé, garde-fou trop bas, travail en série sans raison | On cherche à la lever |

L'amélioration continue n'augmente jamais seule un budget, un plafond ou une autorisation. Un changement de réglages accepté par
l'humain est déposé dans `<projet>/_orchestrateur.suite.json` et s'applique au lancement suivant.

## À intégrer dans ClaudeDesk
Le script est un point de départ. Le module doit exister dans l'application, pour **tous** les projets orchestrés :
- mesure locale en fin d'orchestration et toutes les N tâches, sans appel à un modèle, gardée d'une fois sur l'autre ;
- affichage dans l'onglet Bilan : tendance, puis trois constats au plus, en langage simple ;
- réglage proposé applicable en un clic et annulable, avec son effet mesuré ensuite ;
- constats joints brièvement au contexte du cerveau, pour qu'il choisisse mieux ses modèles et son découpage ;
- analyse approfondie ou banc réel en option, coût annoncé, désactivés par défaut.

La logique va dans `src/claude`, testée sans interface. Une fois le module livré, le script devient inutile.
