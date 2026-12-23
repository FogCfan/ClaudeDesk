# Lexique : des mots de tous les jours (B-09)

Règle fixée le 2026-12-23. Elle s'applique aux textes **affichés** ; le code, les réglages enregistrés, les commandes et les
messages envoyés aux modèles ne changent pas. Vérification : `python3 outils/vocabulaire.py [--detail]`.

## Principes
1. Un seul mot par chose, dans toute l'application.
2. Un mot déjà compris reste. « Orchestrateur », « agent » et « projet » restent : ce sont les mots de l'usage.
3. Les mots officiels de Claude Code qui servent à chercher de l'aide restent : `/compact`, MCP, skills, hooks, sous-agents,
   CLAUDE.md, commit, branche.
4. Le mot technique, quand il aide, est dit **une fois, dans l'infobulle**, sous la forme exacte
   « (terme technique : worktree) ». L'outil ignore cette mention ; partout ailleurs, l'ancien mot compte comme un reste.
5. Pas de mot plus long là où la place est comptée (onglet, colonne, puce) : utiliser la forme courte indiquée.
6. Accorder la phrase entière : plusieurs mots changent de genre (un quota → un forfait, un récap → un résumé, un effort → une réflexion).

## Changements
L'outil lit ce tableau. 1re colonne : les formes à remplacer, entre accents graves (pluriel en « s » automatique,
`*` = toute fin de mot). Une ligne dont le mot affiché est « *(gardé)* » n'est pas cherchée.

| Mot actuel | Mot affiché | Infobulle | Exemple | Pourquoi |
|---|---|---|---|---|
| `orchestration` | *(gardé)* | non | | mot de l'usage |
| `cerveau` | orchestrateur | non | « L'orchestrateur reste sur Claude » | deux mots pour la même chose |
| `chef de projet` | orchestrateur | non | « Droits de l'orchestrateur » | second nom de la même chose ; « chef d'équipe » reste l'agent qui en dirige d'autres |
| `super agent` | chef d'équipe | oui | « Cet agent devient chef d'équipe » | « super » ne dit pas ce qu'il fait : diriger d'autres agents |
| `cycle` | étape | oui | « Étape 4 sur 10 » | cycle de quoi ? |
| `contexte` | *(gardé)* | oui, courte, à sa première apparition (ex. une jauge) | « Contexte : 30 % » (la mémoire de travail de la discussion) | mot officiel de Claude Code (`/context`) |
| `token` | jeton | non | « 12 000 jetons » | un seul mot pour l'unité, déjà employé |
| `jeton (claude`, `jeton valable`, `jeton d'accès`, `collez le jeton`, `jeton secret` | code de connexion | oui (token) | « Code de connexion (claude setup-token) » | « jeton » désigne déjà l'unité |
| `worktree` | copie de travail (court : copie) | oui | « Prépare sa copie de travail » | terme de git inconnu hors développeurs |
| `intégration`, `intégrations` | fusion | non | « Vérification après fusion » | deux mots pour réunir le travail des agents |
| `effort` | réflexion | oui | « Réflexion maximale » | « effort » de qui ? l'aide dit déjà « réflexion » |
| `directive` | consigne | non | « Donnez vos consignes » | ton militaire ; « consigne » est courant |
| `délégation` | tâche confiée | oui | « 3 tâches confiées » | même chose, mot plus simple |
| `délégu*`, `délèg*` | confier | non | « Confier une tâche » | même chose, mot plus simple |
| `quota` | forfait | non | « Part du forfait » | « forfait » est déjà dans l'application |
| `session de 5 h`, `fenêtre de 5 h`, `fenêtre 5 h` | limite de 5 h | oui | « Limite de 5 h : 62 % » | trois noms ; « session » désigne aussi une discussion |
| `plafond` | limite | non | « Limite par semaine » | un seul mot pour « à ne pas dépasser » |
| `tolérance`, `dépassement toléré` | marge | non | « Marge de 15 % » | plus court, et l'aide dit déjà « marge » |
| `budget maximal` | limite de dépense | non | « Limite de dépense : 5 $ » | ce n'est pas le budget d'un travail |
| `budget mensuel` | limite par mois | non | « Limite par mois ($) » | même libellé que la facturation |
| `routage` | répartition | oui | « Répartition automatique » | terme de réseau |
| `récap`, `récapitulatif` | résumé | non | « Repartir du résumé » | un seul mot pour condenser |
| `compacter` | résumer le début | oui (/compact) | « Résumer le début de la discussion » | « compacter » ne dit pas qu'on résume |
| `prompt` | message type | non | « Messages types » | anglicisme ; « modèle » désigne déjà le modèle d'IA |
| `mode de permission`, `permission` | autorisation | oui | « Mode d'autorisation » | l'application dit déjà « autorisation » |
| `orchestrateur` | *(gardé)* | non | | mot d'usage |
| `agent`, `sous-agent`, `projet` | *(gardé)* | non | | compris ; « sous-agent » est officiel |
| `fusion`, `branche`, `commit` | *(gardé)* | non | | français courant, ou mot officiel de git |
| `budget` (d'un travail) | *(gardé)* | non | « Budget : moyen » | compris de tous dans ce seul sens |

## « Budget » et « mémoire » : un mot par sens
| Sens | Mot affiché |
|---|---|
| Dépense accordée à un travail, et son niveau (bas, moyen, élevé) | budget |
| Maximum d'une discussion, en dollars | limite de dépense |
| Maximum d'un compte, par mois | limite par mois |
| Réflexion d'un modèle local | réflexion maximale |
| Place occupée par une discussion | contexte |
| Notes et résumés d'un projet | mémoire du projet |
| Mémoire de l'ordinateur | mémoire vive |

## Choix tranchés le 2026-12-23
- **« orchestration » et « contexte » sont gardés.** Le contexte reçoit une courte infobulle d'explication.
- **« agent » est gardé** (la fiche B-09 proposait « équipier ») et **« super agent » devient « chef d'équipe »**.
- Tous les autres changements du tableau sont acceptés.

## Suivi
| Relevé au 2026-12-23 | Occurrences |
|---|---|
| Référence de départ (lexique tranché, textes d'origine) | 583 |
| Après la page des réglages et le guide | 389 |
| Après la page Orchestrateur | 269 |
| Avant les autres panneaux (relevé refait) | 278 |
| Après les autres panneaux (restent : moteur et fournisseurs, mots de recherche, textes envoyés aux modèles) | 113 |
| Dernier relevé de `python3 outils/vocabulaire.py` (sans `--detail`, 2026-12-23) : total indiqué par l'outil | 32 |

## Ce que l'outil ne voit pas
- Un mot seul, en minuscules et sans accent (`"quota"` d'une jauge) : il le prend pour une clé.
- Une forme abrégée (« la fenêtre » pour « limite de 5 h ») et un texte assemblé morceau par morceau.
- Dans `src/claude`, seuls le journal, les statuts, les refus, les erreurs et les libellés sont lus.
