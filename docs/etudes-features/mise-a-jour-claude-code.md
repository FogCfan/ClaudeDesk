# Mise à jour de Claude Code depuis ClaudeDesk

Étude et spec du 22/12/2026. Besoin : les nouveaux modèles (Opus 5.6, Sonnet 5.6) n'apparaissaient pas, parce que la
CLI installée était plus ancienne qu'eux.

## Constats (vérifiés sur la machine)

- Opus 5.6 et Sonnet 5.6 arrivent avec la CLI 2.1.354. La 2.1.351 installée ne les liste pas ; `opus` y donne 5.5.
- La 2.1.351 accepte pourtant `--model claude-opus-5-6` et `claude-sonnet-5-6` (réponse normale, contexte de 1 M),
  avec un simple avertissement sur stderr.
- Installation WinGet : `claude update` n'installe rien, il affiche la commande `winget upgrade`.
- WinGet publie en retard : 2.1.351 encore proposée le lendemain de la 2.1.354.

## Outils étudiés (niveau 1, sources publiques, consultées le 22/12/2026)

| Outil | Vérification | Installation | Réglage |
|---|---|---|---|
| [Claude Code](https://code.claude.com/docs/en/setup) | au démarrage puis régulièrement | automatique avec l'installateur officiel ; pas par défaut avec WinGet et Homebrew | canal `latest` ou `stable`, variables pour couper |
| [GitHub CLI](https://cli.github.com/manual/gh_help_environment) | une fois par 24 h | jamais, simple avis | variable pour couper l'avis |
| [Docker Desktop](https://docs.docker.com/desktop/release-notes/) | automatique | au choix : avis, ou téléchargement d'office | cases dans les réglages |
| [VS Code](https://code.visualstudio.com/docs/enterprise/updates) | en arrière-plan, au démarrage, à la main ou jamais | selon le mode | un seul réglage à plusieurs niveaux |

- **On garde** : une vérification par jour, un avis qui ne bloque rien, un seul réglage à trois niveaux.
- **On fait mieux** : la commande adaptée à l'installation, le cas « publiée mais pas encore proposée » expliqué, et
  aucune installation pendant qu'un agent travaille.
- **On écarte** : la fenêtre qui interrompt, et l'installation forcée.

## Comportement

1. Au lancement : lire la version installée et la liste de ses modèles (`initialize`, gratuit). Une fois par jour :
   lire aussi la dernière version publiée (toutes les 3 h si WinGet est en retard).
2. **Automatiques** (défaut, choix de Thomas) : installation après 60 s sans conversation, agent ni récap en cours, puis
   avis avec les modèles disponibles. **Me prévenir** : carte « Mettre à jour » / « Plus tard ». **Jamais** : aucune
   requête réseau, sauf « Vérifier maintenant ».
3. Mise à jour demandée pendant une réponse : elle attend la fin.
4. Échec (souvent `claude.exe` ouvert ailleurs) : message de l'installateur, commande à copier, « Réessayer » ; plus
   d'essai automatique pour cette version.
5. `DISABLE_UPDATES` et `DISABLE_AUTOUPDATER` de Claude Code sont respectés, ainsi que son canal.
6. Fermer ClaudeDesk n'interrompt pas une installation en cours.

## Modèles

- L'affichage suit la CLI installée : un futur modèle apparaît sans recompiler ClaudeDesk.
- CLI trop ancienne pour la dernière version connue de ClaudeDesk : l'identifiant complet est envoyé à la place de
  l'alias (`cliModelArg`), sauf version imposée (`ANTHROPIC_DEFAULT_*_MODEL`, Bedrock, Vertex, Foundry, Enterprise).
