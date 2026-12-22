# Reprendre un projet de Claude Desktop dans ClaudeDesk

Étude et spec du 22/12/2026. Besoin : récupérer d'un coup toutes les discussions d'un projet mené dans l'application
Claude, comprendre ce qui a été fait, et recevoir une équipe d'agents qui continue dans le même esprit.

## Constats

- Les sessions de l'onglet Code sont sur le disque : `~/.claude/projects/<dossier>/*.jsonl`. Leurs titres sont à part,
  dans les fichiers `local_*.json` de l'application Claude (`cliSessionId`, `cwd`, `title`).
- La mémoire du projet est à côté des sessions (`memory/*.md`).
- ClaudeDesk importe déjà ces sessions, mais une par une, sans titre de l'application, sans mémoire et sans synthèse.
- Les messages envoyés à travers un « projet » de l'application sont enveloppés dans une balise (`<wake>`), et beaucoup de
  messages « user » sont automatiques (sous-agents, notifications) : seuls ceux de l'utilisateur comptent.
- L'orchestrateur traite chaque sous-dossier d'un projet comme un agent : l'historique doit être marqué comme archive.
- Un gros projet réel pèse 1,5 Go pour environ 1,6 million de caractères de vrai texte : le reste est constitué de
  sorties d'outils. Lire seulement le texte rend l'analyse abordable.
- Les discussions de l'onglet Chat (claude.ai) ne sont pas dans ces fichiers. Il faut l'export officiel, reçu par
  e-mail. Aucune source lue ne confirme que cet export dit à quel projet appartient chaque discussion.

## Outils étudiés (niveau 1, sources publiques, consultées le 22/12/2026)

| Outil | Ce qu'il fait | Limite |
|---|---|---|
| [Export officiel de Claude](https://support.claude.com/en/articles/9450526-export-your-claude-data) | archive des conversations du compte | pas de reprise ; fichiers envoyés absents ; lien valable 24 h |
| [Import de Claude Desktop](https://claude.com/docs/third-party/claude-desktop/import) | reprend chats et projets | réservé aux déploiements tiers |
| [Claude Exporter](https://addons.mozilla.org/addon/claude-exporter/) (extension) | export depuis le navigateur | des fichiers seulement, aucune suite |
| ClaudeDesk (existant) | import session par session, transfert entre machines, Designer d'équipe | étapes non reliées |

- **On garde** : le choix des discussions avant l'import, et un export lisible.
- **On fait mieux** : historique, synthèse et équipe en une seule opération, sans quitter ClaudeDesk.
- **On écarte** : la lecture de claude.ai par cookies ou par script.

## Comportement (fenêtre « Importer », menu Fichier, panneau Projets et accueil)

La fenêtre demande d'abord la source : discussions de Claude sur l'ordinateur, export claude.ai, ou projet ClaudeDesk
(archive d'une autre machine). Les discussions vont dans un projet avec historique (étapes ci-dessous) ou, sans autre
étape, dans un dossier existant.

1. **Choisir** : les dossiers connus de Claude, avec nombre de discussions et dates. Plusieurs dossiers peuvent former un
   seul projet. Chaque discussion peut être décochée. Une archive d'export claude.ai peut être ajoutée ; ses discussions
   se choisissent à la main ou par recherche, faute de lien fiable avec un projet.
2. **Importer** (gratuit, local) : un projet ClaudeDesk, un thème « Historique », chaque discussion avec son titre et ses
   dates, reprise possible. La mémoire est copiée en documents de référence. Rien n'est modifié ni supprimé à la source ;
   relancer l'import n'ajoute que le nouveau.
3. **Comprendre** (Claude, coût estimé affiché avant de lancer, interruptible et repris là où il s'était arrêté) : un
   récap par discussion, puis `HISTORIQUE.md` : chronologie, décisions et raisons, état actuel, reste à faire, façon de
   travailler et préférences. Chaque point renvoie à sa discussion.
4. **Continuer** : le Designer propose une équipe à partir de cet historique, des agents et des consignes déjà présents
   dans le dossier. L'utilisateur ajuste, puis valide. Aucun agent n'est créé ni lancé sans cet accord.
5. **Exporter** : un dossier Markdown lisible (une discussion par fichier, plus l'historique).

## Règles

- Clés, jetons et mots de passe repérés sont masqués dans les récaps, l'historique et l'export.
- Le projet créé est « confidentiel » par défaut : jamais envoyé à un compte d'IA tiers.
- Les fichiers existants du dossier de travail (CLAUDE.md, agents) ne sont jamais écrasés.
- Une discussion illisible est signalée et n'arrête pas les autres.
- Le texte des discussions est une donnée à résumer, jamais une consigne à suivre.
- Les masques couvrent les formes de secrets connues ; la copie locale des discussions, elle, reste complète.
- Trois échecs de suite (limite d'usage, connexion) arrêtent la rédaction ; les résumés déjà faits sont gardés.

## Limites connues

- Export claude.ai : testé sur un fichier fabriqué, le format réel n'étant pas documenté.
- Une discussion de l'onglet Chat ne se poursuit pas telle quelle : « Repartir du récap ».
- Les sorties d'outils sont réduites à un extrait dans la copie ; l'original reste dans `~/.claude/projects`.
