# Comptes d'IA multiples : passerelle, routage, budgets, abonnements

Inspiré de [free-claude-code](https://github.com/alishahryar1/free-claude-code) : un proxy local qui fait parler
Claude Code à d'autres fournisseurs. ClaudeDesk en reprend l'idée et l'intègre à ses conversations, à
l'orchestrateur et à son suivi d'usage.

## But

- Se connecter à **plusieurs comptes**, sur **plusieurs fournisseurs** (y compris plusieurs comptes d'un même
  fournisseur, dont les quotas s'additionnent).
- Suivre **l'usage de chaque compte** : débit, quotas du jour, budget du mois, pauses après un refus.
- Confier **automatiquement** les tâches qui le permettent aux comptes **gratuits** ou **locaux** (récaps, tâches
  d'agents bien bornées), et garder les forfaits payants (Claude d'abord) pour ce qui en a besoin.
- Montrer **l'économie réalisée** : ce qu'aurait coûté sur Claude, au tarif public, le travail fait ailleurs.
- Gérer les **abonnements** : prix, échéances, statut, total mensuel, valeur tirée de chacun.

## Principe : Claude Code reste le moteur

Le CLI `claude -p` fait toujours tourner la boucle d'agent (outils, permissions, reprise de session). Seul son
**environnement** change selon le compte :

| Compte | Environnement de l'enfant |
|---|---|
| Claude par défaut | inchangé (`Settings::authMode`, `claude::setChildEnvironment`) |
| Autre abonnement Claude (`claude_sub`) | `CLAUDE_CODE_OAUTH_TOKEN` = jeton de `claude setup-token` ; clé API et URL retirées |
| Autre clé API Claude (`claude_api`) | `ANTHROPIC_API_KEY` = la clé ; jeton OAuth et URL retirés |
| Tout autre fournisseur | `ANTHROPIC_BASE_URL` = route de la passerelle locale, `ANTHROPIC_AUTH_TOKEN` = secret de la passerelle, `CLAUDE_CODE_DISABLE_NONESSENTIAL_TRAFFIC=1` |

Il est appliqué par `Process::extraEnv`, processus par processus (`ClaudeSession::envProvider`, `OneShot::extraEnv`).
Changer de compte relance le processus avec `--resume` : l'historique est local, il suit.

## Passerelle locale (`src/providers/Gateway`)

- Serveur HTTP sur `127.0.0.1`, port libre, jeton secret tiré à chaque lancement.
- Routes : `/r/<route>/v1/messages` (une conversation ou un appel), `/a/<compte>/v1/...` (accès direct).
- **Traduction** Anthropic Messages ⇄ OpenAI Chat Completions, flux SSE compris (`Translate`) : système, outils,
  appels d'outils (arguments en morceaux, avec ou sans index), résultats d'outils, images, `tool_choice`, usage.
  Les messages utilisateur consécutifs sont fusionnés (alternance exigée par les gabarits Qwen/Mistral).
- **Relais** tel quel vers les fournisseurs compatibles Anthropic (DeepSeek, GLM, Kimi, MiniMax), modèle renommé.
- La réflexion de l'amont n'est jamais renvoyée, et les blocs `thinking` sont retirés : une conversation peut ainsi
  repasser sur Claude (sinon leur signature serait refusée). Les ids d'outils sont réécrits en `toolu_…`.
- **Chaîne de secours** par route : en cas de refus, le compte suivant est essayé. Un secours qui a servi est gardé
  10 min (cache, cohérence).
- **Pauses** : 429 → `Retry-After` (60 s par défaut), seule pause qu'une requête peut attendre (45 s au plus) ;
  401/403 → 1 h ; 404 → 10 min ; panne réseau ou 5xx → 20 s, compte écarté sans attente (un serveur local arrêté ne
  bloque pas la conversation) ; 400 → compte exclu pour cette requête seulement.
- Plus aucun compte disponible : **erreur 400 marquée `[ClaudeDesk] Aucun compte disponible…`**. Claude Code ne
  réessaie pas ; `ClaudeSession` reconnaît le marqueur (`providerUnavailable`, `onProviderUnavailable`, tour non
  compté) et l'application **renvoie le message sur Claude** (`App::onProviderUnavailable`, appliqué hors de la lecture
  du processus dans `tickAccounts`), sauf si le secours Claude est désactivé.
- Le CLI calcule `total_cost_usd` au tarif de Claude pour le nom de modèle Claude que la passerelle renvoie : ce coût
  est donc l'**équivalent Claude**, enregistré comme économie (`Ledger::addEquivalent`) et **exclu** des dépenses de la
  clé API (`App::accountTurnFinished`, `oneShotFinished`).

## Routage (`src/providers/Router`)

Entrée : rôle (`Chat`, `Agent`, `Brain`, `Recap`, `Designer`), modèle demandé (→ niveau haiku/sonnet/opus), effort,
voie demandée, projet confidentiel, taille du contexte.

- **Politique** (`RoutingPolicy`) : *Claude seulement* (rien ne part ailleurs automatiquement) · *Économie* (récaps et
  tâches de niveau Haiku sur les gratuits) · *Économie max* (jusqu'au niveau que chaque compte sait remplacer).
  Options : récaps sur les gratuits, conversations « Automatique » sur les gratuits, cerveau de l'orchestrateur sur
  Claude, secours Claude, équilibrage de plusieurs comptes Claude (le moins entamé sur 5 h, sous un plafond), réserve
  sur les quotas du jour.
- **Ordre** : gratuits < locaux < abonnements < payants avec budget, puis priorité. Un compte à l'usage n'est jamais
  choisi automatiquement sans budget mensuel.
- **Projet confidentiel** (menu du projet) : jamais vers une offre qui peut entraîner ses modèles, ni vers un compte non
  marqué « de confiance ». Seulement Claude, les comptes locaux et les comptes de confiance.
- **Voie explicite** : `""`/`auto`, `claude`, `gratuit`, `local`, ou l'id / le nom d'un compte.

## Intégration

- **Conversations** : `SessionConfig::account` ("" = automatique). Puce sous le fil (`drawAccountChip`) : choix du compte,
  comptes inutilisables grisés avec le motif.
- **Récaps et synthèses** : `App::routeOneShot` (rôle `Recap`).
- **Orchestrateur** : `Delegation::lane` (`voie=` ou `compte=` dans « @@DELEGUER agent | modele=haiku voie=gratuit »),
  `SendOptions::lane`/`brain`, `AppOrchHost::send` → `App::orchPrepareAccount` (relance si le compte change),
  `ParticipantStatus::account`/`freeAccount` → compte rendu (« Servie par le compte… ») et journal (« via … »). Le coût
  d'une tâche faite par un compte gratuit ou local n'entame pas le budget en dollars. Un `voie=` explicite passe outre la
  politique de routage (même « Claude seulement ») : le cerveau décide seul d'envoyer une tâche Sonnet à un compte gratuit. Le cerveau reçoit la liste des
  comptes et la syntaxe dans ses notes de budget (`OrchestratorHost::lanesNote`), seulement s'il existe d'autres comptes.
- **Usage des autres comptes Claude** : un `UsageTracker` par compte (`<data>/accounts/<id>.usage.json`), alimenté par
  les `rate_limit_event` de ses conversations et par « Mesurer l'usage » (`/usage` lancé avec son environnement).

## Données

- `<data>/accounts.json` : comptes, abonnements, politique, port de la passerelle (`AccountBook`).
- `<data>/accounts/<id>.key` : clé ou jeton, chiffré (DPAPI sous Windows, 0600 ailleurs) — jamais transmis à Claude Code,
  seulement au fournisseur (par la passerelle) ou dans l'environnement du seul processus concerné (comptes Claude).
- `<data>/accounts-usage.json` : journal d'usage (`Ledger`) — détail sur 2 jours, totaux par jour sur 400 jours, santé.

## Interface : page « Comptes » (Ctrl+5, `src/ui/AccountsPanel.cpp`)

- **Vue d'ensemble** : abonnements / mois, dépensé, économisé, mode de routage ; jauge de chaque compte ; travail
  confié aux autres comptes sur 14 jours ; prochaines échéances.
- **Comptes** : carte de chaque compte (formule, état, usage du jour, économie du mois), Tester, Mesurer l'usage
  (comptes Claude), fiche (nom, clé, adresse, formule, budget, prix, abonnement payeur, modèles par niveau avec
  découverte des modèles, niveau maximal, limites, confiance, priorité). Ajout depuis le catalogue.
- **Abonnements** : liste, prix, période, jour de prélèvement, statut (actif, essai, pause, résilié), renouvellement,
  valeur tirée ce mois.
- **Routage** : trois cartes de politique, options, **aperçu** (où partirait un récap, une tâche Haiku/Sonnet/Opus, le
  cerveau, une conversation), état de la passerelle.
- **Journal** : décisions de routage, requêtes de la passerelle (succès, bascules, échecs).
- Panneau **Usage** : section « Comptes d'IA » ; bouton de page « Comptes ◌ n » (comptes en pause ou à compléter).

Captures : `--panel comptes[:comptes|:abonnements|:routage|:journal|:ajout|:fiche]`.

## Bancs

- Tests : `tests/test_providers.cpp` (catalogue, carnet, abonnements, journal, traduction, routeur, passerelle avec faux
  amont, hub), `tests/test_models.cpp` (marqueur dans le protocole), `tests/test_orchestrator.cpp` (`voie=`).
- Faux fournisseur compatible OpenAI : `python docs/multi-fournisseurs/banc/faux_fournisseur.py [port]` (« LIS:<chemin> »
  → appel d'outil Read ; « QUOTA » → 429 ; sinon « Bonjour depuis le faux fournisseur »).
- Bout en bout avec le vrai CLI : `CLAUDEDESK_GATEWAY_E2E=http://127.0.0.1:18765/v1 desk_tests -tc="*e2e*"`.
- Dans l'application, sans quota : instance isolée avec un compte `ollama` dont l'adresse est celle du faux fournisseur
  et `"defaultConfig":{"account":"<id>"}`, puis `--send`.

## Limites connues

- Les limites des offres gratuites sont indicatives (elles changent souvent) : à ajuster dans la fiche du compte.
- Les modèles des autres fournisseurs suivent moins bien les consignes de Claude Code que Claude : le routage ne leur
  confie par défaut que des tâches de niveau Haiku.
- La reprise d'une conversation sur un autre compte relit tout l'historique : le cache de prompt est perdu à chaque
  changement de compte.
