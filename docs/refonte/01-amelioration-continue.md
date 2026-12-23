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

## Fin de session
Vaut pour tout projet travaillé avec l'orchestration, pas seulement celui-ci : rien ci-dessous ne dépend de son contenu.

**Quand** : à la fin d'une séance de travail, avant de lancer un nouvel objectif (l'état enregistré ne garde que l'objectif en cours). Avec moins de cinq tâches, noter les frictions sans conclure sur les chiffres.

**Sources**, en lecture seule et sans quota : le script d'audit sans `--noter`, avec `--comptes=<dossier des comptes rendus du projet>` ; les lignes « mesure » en tête des comptes rendus ; leurs rubriques « Reste / bloquant » ; les refus et erreurs d'outils ; ce que l'utilisateur a signalé.

**Écrire** dans `ameliorations.md` du projet, 50 lignes au plus, daté :
- les frictions classées par gêne réelle : combien de fois, quel coût, qui est gêné, quelle preuve ;
- 3 à 5 propositions : constat, hypothèse, changement, test qui peut la réfuter, fichiers, risque, famille ;
- les tests gratuits faits tout de suite, avec leur verdict ;
- ce qui est mesuré et ce qui est supposé. Ni donnée personnelle ni nom de projet privé si le dépôt est public.

**Juger la fois d'avant** : reprendre chaque proposition et son test. *Confirmée* : la mesure annoncée est atteinte. *Réfutée* : le test échoue ; annuler et noter pourquoi. *Indécise* : pas assez de cas ; garder, en disant combien il en manque. Une proposition non appliquée reste « pas faite », elle n'est ni l'une ni l'autre.

**Répartition des rôles** (décidée par l'utilisateur, 2026-12-23) :
- Un modèle économique (sonnet) relève les chiffres et les preuves : mesures, comptes, citations des sources.
- L'analyse (causes, hypothèses, priorités) est faite par l'agent qui coordonne, ou par un agent opus, à partir des sources et non du seul résumé.
- Le coordinateur ajoute les gênes vécues pendant la coordination des tâches (attentes, relances, consignes perdues).
