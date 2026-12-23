# Serveur MCP intégré : mesure et verdict (2026-12-23)

**Verdict : ne pas l'ajouter.** C'est faisable sans port ni processus, mais aucun des outils envisagés ne passe la règle
« écarté s'il coûte plus que la directive actuelle sans éviter de relance ».

Refaire : `python3 outils/essai_mcp.py` (réaffiche `mcp-mesures.json`), `--mesurer` (29 lancements payants ; 30 avec la sonde initiale).

## Bénéfice possible (42 comptes rendus archivés du dépôt)

| Signe | Constaté |
|---|---|
| Comptes rendus sans aucune vérification citée | 0 / 42 |
| Comptes rendus vides, « Agent inconnu » | 0 / 42 |
| Directives refusées ou ignorées | non enregistré dans ces fichiers |
| Relances « aucune directive » | non enregistré dans ces fichiers |
| Comptes rendus renvoyés à l'agent | non enregistré dans ces fichiers |

Le dénominateur ne contient que des tâches qui ont rendu un compte rendu : il ne dit rien des directives refusées.

## Faisabilité (Claude Code 2.1.357, macOS)

- `--mcp-config '{"mcpServers":{"desk":{"type":"sdk","name":"desk"}}}'` : le CLI envoie `initialize`, `tools/list` et
  `tools/call` en `control_request` / `mcp_message` ; réponse dans `response.mcp_response`. C'est le mécanisme de l'Agent
  SDK ([documentation](https://code.claude.com/docs/en/agent-sdk/custom-tools)) ; le détail des messages vient des essais.
- Avec `--strict-mcp-config`, seul `desk` est chargé ; un serveur leurre posé dans `.mcp.json` est écarté.
- Outils différés par défaut : avec le jeu d'outils normal, le modèle appelle d'abord `ToolSearch` (3 requêtes au lieu
  de 2). `_meta: {"anthropic/alwaysLoad": true}` sur chaque outil l'évite. Avec `--tools Read,Glob,Grep,Bash`, pas de
  `ToolSearch` : visibles d'emblée.
- Autorisation : un `can_use_tool` par appel, sauf avec `--allowedTools mcp__desk` (aucun).
- Arrêt après l'appel : un crochet `PostToolUse` déclaré à `initialize`, répondu `{"continue": false}`, termine le tour
  sans nouvelle requête (3 / 3) ; le message suivant obtient la bonne réponse (3 / 3).

## Mesures (Haiku, effort low, moyennes, cache chaud)

| Cas | n | Requêtes | Prompt total | Sortie | Coût $ | Écart |
|---|--:|--:|--:|--:|--:|--:|
| a. sans serveur | 2 | 1 | 13 111 | 4 | 0,000893 | référence |
| a. serveur chargé, 3 outils inutilisés | 3 | 1 | 13 576 | 4 | 0,000899 | +465 jetons |
| b. compte rendu en texte | 2 | 1 | 13 651 | 374 | 0,001099 | référence |
| b. outil `rendre_compte` | 2 | 2 | 27 718 | 394 | 0,001330 | +21 % |
| b. outil puis arrêt du tour | 2 | 1 | 13 643 | 476 | 0,001148 | +4 % |
| c. mauvais nom, directive puis correction | 3 | 2 | 27 456 | 90 | 0,001125 | référence |
| c. outil `deleguer` qui liste les noms | 3 | 3 | 41 367 | 243 | 0,001364 | +21 % |
| d. `Read` | 3 | 2 | 28 668 | 123 | 0,001395 | référence |
| d. outil `lire_compte_rendu` | 3 | 2 | 28 614 | 95 | 0,001366 | −2 % |

Écartés des moyennes : les essais à cache froid, et 2 essais de b (1 texte, 1 outil) où le modèle a lancé `Bash` de
lui-même. Avec 2 ou 3 essais courts, un écart de quelques pour cent ne prouve rien ; le nombre de requêtes, si.

## À 100 000 jetons de contexte relus en cache (calculé, non mesuré)

Tarifs [publiés](https://platform.claude.com/docs/en/about-claude/pricing), $/million (lecture, écriture 1 h, sortie) :
Sonnet 5.6 0,10 / 4 / 10 ; Opus 5.6 0,20 / 8 / 20. Jetons écrits et produits : ceux mesurés sur Haiku.

| Effet | Calcul (Sonnet) | Sonnet | Opus |
|---|---|--:|--:|
| Requête de plus après `rendre_compte` | 100 000×0,10 + 430×4 + 4×10 | +0,0118 $ | +0,0235 $ |
| Requête de plus avec `deleguer` | 100 000×0,10 + 144×4 + 90×10 | +0,0115 $ | +0,0230 $ |
| `rendre_compte` avec arrêt | 102×10 (sortie en plus) | +0,0010 $ | +0,0020 $ |
| `lire_compte_rendu` | −90×4 (numéros de ligne) | −0,0004 $ | −0,0007 $ |
| Poids de 3 outils, à chaque requête | 465×0,10 | +0,00005 $ | +0,00009 $ |

## Par outil

- **`rendre_compte` : écarté.** +1 requête (+0,012 $ Sonnet) ; avec arrêt du tour, encore +4 % ; aucune relance à
  éviter (0 / 42 sans vérification, 0 vide).
- **`deleguer` à la place de `@@DELEGUER` : écarté.** 3 requêtes contre 2 sur un nom faux. Avec arrêt sur succès, on
  reviendrait à 2 (calculé) : égalité, sans relance évitée. Aujourd'hui l'erreur part avec le message suivant, qui
  existe souvent pour une autre raison. Cas du nom juste non mesuré : la structure donne 2 requêtes contre 1 sans arrêt.
- **`lire_compte_rendu` : écarté.** Gain de 90 jetons par lecture, repris par le poids de l'outil en une vingtaine de
  requêtes (20×465 lus contre 90 écrits, Sonnet) ; `Read` suffit.

Aucun outil retenu : rien à modifier en C++.

## Ce qui rouvrirait la question

Enregistrer d'abord, sans MCP, les directives refusées et les relances (rapportées au nombre de réponses). Si elles sont
fréquentes, remesurer `deleguer` avec arrêt sur succès, sur le modèle réellement utilisé. Il faudrait alors traiter
`mcp_message` et `hook_callback` dans `src/claude/ClaudeSession.cpp` (aujourd'hui : réponse d'erreur), déclarer le
serveur au lancement (`SessionConfig.cpp`) et garder les directives en repli si le serveur manque.

Non essayé : Sonnet et Opus, Windows, reprise `--resume`, `control_request` `interrupt`.
