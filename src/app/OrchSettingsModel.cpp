#include "app/OrchSettingsModel.h"

#include <algorithm>
#include <cmath>

#include "claude/SessionConfig.h"
#include "util/Paths.h"
#include "util/Strings.h"

namespace app::orchpage {

const std::vector<Entry>& entries() {
    static const std::vector<Entry> list = {
        {"objective", Group::Goal, Sub::None, "Objectif",
         "Un objectif vérifiable donne de meilleurs résultats : « … avec les tests qui passent ».",
         ""},
        {"standingRules", Group::Goal, Sub::None, "Consignes permanentes",
         "Ce que l'orchestrateur doit toujours respecter, une consigne par ligne. Elles survivent au résumé de\n"
         "sa conversation. Modifiables à tout moment ; il peut aussi noter celles que vous lui dites.",
         ""},
        {"quietUntil", Group::Goal, Sub::None, "Ne pas déranger",
         "Jusqu'à l'heure choisie, aucune notification. L'orchestrateur est prié de trancher seul avec\n"
         "prudence ; une question sans équipe au travail lui est renvoyée. Rien n'est autorisé à votre place.",
         ""},
        {"level", Group::Goal, Sub::None, "Niveau de budget",
         "Le budget est la contrainte principale d'une orchestration : chaque niveau règle d'un coup\n"
         "la dépense autorisée, les modèles permis, la réflexion maximale, le nombre d'agents en parallèle\n"
         "et le nombre d'étapes. L'orchestrateur est prévenu à 75 % du budget et doit conclure\n"
         "quand il est épuisé. Les réglages avancés permettent d'ajuster chaque paramètre.",
         ""},
        {"pace", Group::Goal, Sub::None, "Rythme : Économiser, Équilibré ou Au plus vite",
         "Ne change que le ton des messages à l'orchestrateur, jamais les plafonds. « Au plus vite » sert à\n"
         "employer le quota avant sa réinitialisation.",
         ""},
        {"budgetMode", Group::Goal, Sub::None, "Type de budget",
         "Abonnement : part du forfait. API : dollars.",
         ""},
        {"share", Group::Goal, Sub::None, "Part de ce qui reste (limite de 5 h)",
         "Part du restant, forfait, sans limite, repères, relancer le budget.",
         ""},
        {"usagePause", Group::Goal, Sub::None, "Pause sur la limite de 5 h",
         "Au-delà, l'orchestration se met en pause et reprend seule à la réinitialisation\n"
         "de cette limite : vous gardez de la marge pour travailler à côté.",
         ""},
        {"weeklyPause", Group::Goal, Sub::None, "Pause sur la semaine",
         "Forfait de la semaine : au-delà, pause.",
         ""},
        {"maxCost", Group::Goal, Sub::None, "Budget en $",
         "Dollars, clé API, coût cumulé ; 0 = illimité.",
         ""},
        {"tolerance", Group::Goal, Sub::None, "Marge de dépassement",
         "Marge au-delà de la cible, pour que l'orchestrateur ne bâcle pas la fin :\n"
         "- en approchant de la cible, il sait qu'il peut finir sans se précipiter (il réduit\n"
         "  le périmètre plutôt que la qualité) ;\n"
         "- une fois la cible atteinte, il termine proprement ce qui est en cours, sans lancer\n"
         "  de nouveau chantier ;\n"
         "- l'arrêt ferme n'intervient qu'à cible + marge.",
         ""},
        {"strict", Group::Goal, Sub::None, "Obtenir un résultat dans ce budget",
         "Activé : à 75 % du budget, l'orchestrateur passe en « phase finale » (l'essentiel,\n"
         "des modèles économiques) ; une fois le budget épuisé, plus aucune tâche n'est\n"
         "envoyée et il doit conclure avec un bilan de ce qui marche et de ce qui manque.\n"
         "Ce dernier tour de conclusion peut dépasser légèrement le budget.\n\n"
         "Désactivé : l'orchestration se met simplement en pause à la limite.",
         ""},
        {"quality", Group::Models, Sub::None, "Qualité : Équilibré ou Excellence",
         "Excellence : Opus au minimum pour tous, réflexion ajustée à chaque tâche.\nConsomme le forfait nettement plus vite.",
         ""},
        {"allowedModels", Group::Models, Sub::None, "Modèles autorisés",
         "Haiku, Sonnet, Opus, Fable.",
         ""},
        {"maxEffort", Group::Models, Sub::None, "Réflexion maximale",
         "Limite de la réflexion avant d'agir (terme technique : effort).",
         ""},
        {"workerModel", Group::Models, Sub::None, "Modèle et réflexion des agents",
         "Si l'orchestrateur ne précise rien. En conduite automatique, c'est Sonnet.\n\n"
         "Mesuré sur 8 vraies demandes de code, rejouées plusieurs fois :\n"
         "- Haiku, réflexion élevée : 72 % de réussite, 4 fois moins cher que Sonnet ;\n"
         "- Sonnet : 79 %, environ 1 % de la limite de 5 h (Pro) par demande ;\n"
         "- Opus : 87 %, 2 fois plus cher. Utile quand une demande délicate a déjà échoué.",
         ""},
        {"brain", Group::Models, Sub::None, "Modèle et réflexion de l'orchestrateur",
         "L'orchestrateur relit toute sa discussion à chaque tour. Opus se justifie pour un projet\n"
         "flou ou une architecture à trancher ; une fois le plan et les contrats posés, Sonnet\n"
         "suffit souvent pour confier les tâches et contrôler, pour bien moins de forfait.",
         ""},
        {"selfModel", Group::Models, Sub::None, "Il change lui-même de modèle selon la phase",
         "L'orchestrateur peut se mettre sur Sonnet pour les phases mécaniques (synchroniser,\n"
         "committer, pousser, relayer) et revenir sur Opus pour concevoir ou diagnostiquer\n"
         "(consigne @@CERVEAU), dans les modèles autorisés. Chaque changement est noté au journal.\n\n"
         "Audit d'AIDGE : sur Opus du début à la fin, l'orchestrateur pesait ~25 % du coût total.",
         ""},
        {"soloAgent", Group::Exec, Sub::Team, "Qui mène l'objectif",
         "Automatique : ClaudeDesk choisit au départ, et l'écrit au journal.\n"
         "- Un seul agent, le plus souvent : 2 à 4 fois moins de forfait, pour le même résultat.\n"
         "- Des lots en parallèle, sans orchestrateur, s'ils sont gros et indépendants : plus rapide.\n"
         "- Un objectif encore ouvert (tout est à définir) : trois questions au plus, puis un\n"
         "seul agent, qui relit ensuite son travail.\n"
         "L'orchestrateur ne se réveille que si un agent échoue ou se dit bloqué, puis lui rend la main.\n\n"
         "Équipe complète : l'orchestrateur découpe et répartit toujours. Un agent seul : toujours lui.\n"
         "Super agents, voie locale et qualité Excellence passent toujours par l'orchestrateur.",
         ""},
        {"soloReview", Group::Exec, Sub::Team, "L'agent relit son travail (gros objectif, ou ouvert)",
         "Conduite automatique : quand un agent seul a fini un gros objectif de code, ou un objectif resté\n"
         "ouvert (« je te laisse tout imaginer »), il relit son travail à la place de la personne qui s'en\n"
         "servira, cherche les défauts par des essais et les corrige, avec un test pour chacun.\n\n"
         "Dans nos essais : 5 à 8 défauts sur 10 corrigés, pour 50 à 130 % de dépense en plus, soit\n"
         "toujours moins de la moitié du prix d'une équipe. Jamais sur un petit objectif bien défini.",
         "soloAgent"},
        {"maxParallel", Group::Exec, Sub::Team, "Agents en parallèle",
         "Nombre d'agents au travail en même temps.",
         ""},
        {"newAgents", Group::Exec, Sub::Team, "L'orchestrateur peut proposer de nouveaux agents",
         "Quand un besoin durable n'est couvert par aucun agent (une interface graphique distincte, un\n"
         "nouveau sous-système…), l'orchestrateur peut proposer un nouvel agent avec sa fiche de rôle.\n"
         "Rien n'est créé sans votre accord : chaque proposition vous est soumise comme une question\n"
         "(Créer / Ne pas créer / Autre : vos précisions, qu'il intègre avant de la soumettre de nouveau).\n"
         "Accepté, l'agent devient un nouveau thème du projet, sa fiche dans les notes.",
         ""},
        {"maxAgents", Group::Exec, Sub::Team, "Agents au plus",
         "0 = sans limite.",
         "newAgents"},
        {"interrupts", Group::Exec, Sub::Team, "L'orchestrateur peut interrompre un agent",
         "Activé : l'orchestrateur peut arrêter la tâche d'un agent (@@INTERROMPRE) quand elle est\n"
         "devenue inutile, part dans une mauvaise direction ou s'emballe (durée, appels, coût).\n"
         "Le travail partiel n'est pas intégré ; le journal note chaque interruption et sa raison.\n"
         "Vous pouvez toujours interrompre un agent vous-même : bouton « Arrêter » de sa carte.",
         ""},
        {"browserAgents", Group::Exec, Sub::Team, "Agents équipés du navigateur",
         "Claude in Chrome : ouvrir une page, cliquer, console, capture.",
         ""},
        {"superAgents", Group::Exec, Sub::Team, "Chefs d'équipe",
         "Choisissez un agent dont le rôle est de coordonner (sa fiche dans les notes de son\n"
         "thème), puis cochez sa sous-équipe. Il ne garde pas de fichiers à lui : ses tâches\n"
         "passent à sa sous-équipe. Sans sous-équipe, il reste un agent ordinaire.\n(terme technique : super agent)",
         ""},
        {"superRounds", Group::Exec, Sub::Team, "Chefs d'équipe : séries de comptes rendus, modèle par défaut",
         "Au-delà, le chef d'équipe doit conclure sa mission (garde-fou contre une boucle sans\n"
         "fin entre lui et sa sous-équipe). L'orchestrateur peut lui confier la suite.",
         "superAgents"},
        {"jobs", Group::Exec, Sub::Follow, "Tâches de fond (commandes longues)",
         "Activé : l'orchestrateur peut confier une longue commande (entraînement, évaluation…) à\n"
         "ClaudeDesk (@@TACHE_DE_FOND), qui la lance dans le dossier d'un agent, écrit sa sortie dans\n"
         "_fond/ et lui rend le résultat à la fin. Aucun agent n'attend des heures.\n"
         "La commande tourne sans demande d'autorisation : chaque lancement est noté au journal.",
         ""},
        {"rolling", Group::Exec, Sub::Follow, "Comptes rendus au fil de l'eau",
         "Activé : dès qu'un agent termine alors que d'autres travaillent encore, l'orchestrateur reçoit\n"
         "son compte rendu et peut aussitôt confier une nouvelle tâche aux agents libres (ou répondre\n"
         "@@ATTENDRE). L'équipe reste occupée, au prix de quelques tours de plus pour l'orchestrateur.\n"
         "Désactivé : il attend que toute l'équipe ait fini avant de décider de la suite.",
         ""},
        {"visual", Group::Exec, Sub::Follow, "Vérification visuelle (captures d'écran)",
         "Tout changement visible (interface, page web, graphique) est livré avec une capture PNG dans\n"
         "_captures/ à la racine du dépôt (ignoré par git). L'agent l'examine lui-même, et l'orchestrateur\n"
         "peut l'ouvrir pour juger — même en lecture seule : Claude lit les images avec Read.\n"
         "Coût : environ 1,5 k jetons par image regardée.",
         ""},
        {"maxCycles", Group::Exec, Sub::Follow, "Étapes maximum",
         "0 = illimité.",
         ""},
        {"retry", Group::Exec, Sub::Follow, "Relancer d'office un compte rendu vide",
         "Un agent qui finit sans aucun compte rendu est relancé une fois, sans passer par\n"
         "l'orchestrateur ; sur Claude si un compte gratuit l'avait servi. Un compte gratuit qui ne\n"
         "lance aucune commande n'est plus choisi d'office pour les tâches qui en demandent.\n"
         "Toujours vide ensuite : la tâche est comptée en échec.",
         ""},
        {"warnKb", Group::Exec, Sub::Follow, "Alerte : consignes chargées (CLAUDE.md…)",
         "CLAUDE.md, CLAUDE.local.md et les fichiers qu'ils importent (« @AGENTS.md ») sont relus\n"
         "par chaque agent à chaque appel. Au-delà de ce poids, ClaudeDesk prévient l'orchestrateur\n"
         "(au départ, puis s'ils grossissent) pour qu'il sépare les faits stables du journal.\n\n"
         "Audit d'AIDGE : un AGENTS.md devenu journal de mesures (51 Ko) chargé partout.",
         ""},
        {"reportMax", Group::Exec, Sub::Follow, "Compte rendu transmis (max)",
         "Longueur en caractères. Un compte rendu passe entier jusqu'à 1,5 fois ce réglage ;\n"
         "au-delà, il est raccourci.",
         ""},
        {"maxCalls", Group::Exec, Sub::Follow, "Garde-fou : appels par tâche",
         "Une tâche qui dépasse ce nombre d'appels API (boucle d'essais, exploration sans fin) est\n"
         "interrompue ; l'orchestrateur reçoit le travail partiel et redécoupe la suite.",
         ""},
        {"taskContext", Group::Exec, Sub::Follow, "Garde-fou : contexte d'une tâche",
         "Jetons.",
         ""},
        {"readOnly", Group::Exec, Sub::Rights, "Orchestrateur en lecture seule (Read, Glob, Grep)",
         "L'orchestrateur est le modèle le plus cher et son contexte vit toute l'orchestration :\n"
         "en lecture seule, il ne lance ni tests ni build lui-même et confie les vérifications à un\n"
         "agent économique. Il garde quelques commandes de consultation (git status, git log,\n"
         "git diff --stat, gh run list/view) pour voir lui-même l'état du dépôt et de la CI ; toute\n"
         "autre commande est refusée (mode « Ne pas demander »). S'applique à son prochain message.",
         ""},
        {"editDocs", Group::Exec, Sub::Rights, "Il tient lui-même les documents de coordination (docs/)",
         "Edit et Write limités au dossier docs/ : cocher un jalon du plan, préciser une fiche\n"
         "d'agent, corriger un contrat, noter une mesure de référence, sans tâche d'agent (qui\n"
         "relirait CLAUDE.md, sa fiche et les contrats). Le code, les tests et le build restent\n"
         "confiés aux agents ; tout autre chemin est refusé.\n\n"
         "Sans effet quand chaque agent a sa copie de travail : ses modifications non commitées\n"
         "empêcheraient d'avancer votre branche.",
         "readOnly"},
        {"extraDirs", Group::Exec, Sub::Rights, "Dossiers qu'il peut lire en plus du projet",
         "Un second dépôt à contrôler, des données de référence… Sans cela, Read, Glob et Grep\n"
         "y sont refusés à l'orchestrateur (audit d'AIDGE : il n'avait pas pu relire le README du\n"
         "nouveau dépôt qu'il venait de faire créer). S'applique à son prochain message.",
         ""},
        {"worktree", Group::Exec, Sub::Isolation, "Une copie de travail par agent",
         "Chaque agent travaille dans sa propre copie du dépôt, à côté de celui-ci\n"
         "(<dépôt>.agents/<agent>), sur sa branche : il ne voit pas le travail inachevé des autres et\n"
         "son build lui est propre. À la fin de chaque tâche, ClaudeDesk committe son travail, le\n"
         "fusionne dans orch/integration et lance la vérification (build + tests) ; un conflit ou des\n"
         "tests rouges sont renvoyés à l'agent. Votre branche avance seule quand votre arbre est propre.\n"
         "Projets git seulement. S'applique aux tâches suivantes.\n(terme technique : worktree)",
         ""},
        {"verify", Group::Exec, Sub::Isolation, "Vérification après fusion",
         "Commande lancée dans la copie de fusion après chaque fusion (shell ; code 0 =\n"
         "réussite), ex. « npm test » ou « python -m pytest -q ». Vide : un projet CMake est\n"
         "configuré, compilé et testé (ctest) ; l'orchestrateur peut ne lancer que les tests de la tâche\n"
         "(tests=… dans la tâche confiée). Sans commande ni CMake, la fusion est acceptée « non vérifiée ».",
         "worktree"},
        {"setup", Group::Exec, Sub::Isolation, "Préparation d'une copie neuve",
         "Commande lancée une fois dans chaque copie de travail neuve (agents et fusion), juste\n"
         "après sa création (shell ; code 0 attendu), pour ce que git ne recrée pas : environnement\n"
         "Python, liens vers des données ou des modèles non versionnés, réglages locaux (ex. « python\n"
         "scripts/dev/preparer_worktree.py »). En échec, la tâche n'est pas envoyée et l'erreur est\n"
         "remontée.",
         "worktree"},
        {"shared", Group::Exec, Sub::Isolation, "Dossiers partagés",
         "Dossiers non versionnés communs au projet et aux copies des agents (un lien dans\n"
         "chaque copie, une jonction sous Windows) : captures, documents générés… se lisent\n"
         "alors à la racine du projet, par vous comme par l'orchestrateur. Exclus de git.\n"
         "Pris en compte à la préparation suivante de chaque copie.",
         "worktree"},
        {"fixRounds", Group::Exec, Sub::Isolation, "Corrections renvoyées à l'agent",
         "Conflit ou tests rouges.",
         "worktree"},
        {"autoResolve", Group::Exec, Sub::Isolation, "Résoudre les conflits simples (fusion union, vérifiée)",
         "Deux agents qui ajoutent des lignes au même endroit (liste, table, README) : ClaudeDesk\n"
         "garde les lignes des deux côtés, puis lance la vérification. Si elle échoue, le conflit\n"
         "est renvoyé à l'agent comme d'habitude.",
         "worktree"},
        {"pushTarget", Group::Exec, Sub::Isolation, "Pousser la branche après chaque avance (git push)",
         "Dépôt distant.",
         "worktree"},
        {"workerMode", Group::Exec, Sub::Approvals, "Mode des agents",
         "Ce que les agents font sans demander (terme technique : mode de permission).",
         ""},
        {"approvals", Group::Exec, Sub::Approvals, "Demandes des agents",
         "Quand un agent demande une autorisation (ce que son mode n'a pas décidé seul : un fichier\n"
         "hors de son dossier, une commande jugée à confirmer…) :\n"
         "  • Me demander : l'agent attend votre décision (zone « À traiter » de cette page,\n"
         "    tableau de bord, conversation).\n"
         "  • Accepter les modifs : les modifications de fichiers sont accordées d'office ;\n"
         "    les commandes attendent encore votre décision.\n"
         "  • Tout accepter : toute demande est accordée d'office.\n"
         "Hors « Me demander », une question d'agent lui est renvoyée : il décide seul et la signale\n"
         "dans son compte rendu. Chaque accord est noté au journal. Les refus du mode auto et des\n"
         "hooks du projet (garde-fous) restent des refus.",
         ""},
        {"brainMode", Group::Exec, Sub::Approvals, "Mode de l'orchestrateur",
         "« Auto » : Claude exécute seul ce qui est sûr et ne demande que pour le reste.\n"
         "Les demandes restantes apparaissent dans la conversation concernée et le tableau de bord ;\n"
         "l'orchestration attend votre décision.\n"
         "Orchestrateur en lecture seule : toujours « Ne pas demander » (seules ses commandes de\n"
         "consultation passent).",
         ""},
        {"repoDir", Group::Exec, Sub::Git, "Dossier du dépôt",
         "Le dépôt git du projet, quand ce n'est pas le dossier de travail lui-même (projet ouvert sur un\n"
         "dossier parent). Chemin relatif au dossier du projet, ou absolu. Isolation, publication et\n"
         "commandes git passent par ce dossier ; le reste (_fond/, .claudedesk/) reste dans le projet.\n"
         "Un changement attend que les agents au travail aient fini.\n\n"
         "Défaut : vide, le dossier du projet.",
         ""},
        {"agentGit", Group::Exec, Sub::Git, "Git des agents",
         "Ce que les agents peuvent faire de leur propre travail dans ce projet. Les consignes de\n"
         "l'orchestrateur et celles de chaque tâche suivent ce réglage : jamais de contradiction\n"
         "entre les deux (un agent suit toujours la plus restrictive).\n"
         "Commit : chaque agent committe ses fichiers, ajoutés nommément (jamais git add -A),\n"
         "sans ligne Co-Authored-By. Commit + push : il pousse aussi ; un seul agent suit la CI.\n"
         "S'applique aux tâches suivantes.\n\n"
         "Défaut : Commit, et la publication vous est proposée (choix ci-dessous).",
         ""},
        {"publish", Group::Exec, Sub::Git, "Publication",
         "À la fin d'un objectif, l'orchestrateur propose de publier (consigne @@POUSSER). ClaudeDesk\n"
         "contrôle ce qui partirait (clés, fichiers .env), puis envoie lui-même, jamais forcé.\n"
         "Me demander : rien ne part sans votre accord. Sans me demander : envoi direct, sauf avertissement.\n"
         "Ne jamais publier : rien ne part.",
         "agentGit"},
        {"createRemote", Group::Exec, Sub::Git, "Créer un dépôt GitHub privé s'il n'y en a pas",
         "Au premier @@POUSSER, si le projet n'a aucun dépôt distant, ClaudeDesk crée un dépôt\n"
         "GitHub PRIVÉ sur ton compte (gh repo create --private), le relie sous « origin »\n"
         "puis pousse. Nécessite GitHub CLI (gh) connecté. Rien n'est jamais rendu public.",
         "publish"},
        {"remoteName", Group::Exec, Sub::Git, "Nom du dépôt",
         "Nom du dépôt GitHub créé.",
         "createRemote"},
        {"clean", Group::Exec, Sub::Git, "Aucune trace du pilotage dans le produit",
         "Les agents datent par date ou version (jamais par étape) et écrivent des messages de commit\n"
         "neutres au format conventionnel ; les commits de fusion ne portent plus le nom de\n"
         "l'agent. ClaudeDesk relit ce que chaque tâche a ajouté : une mention d'agent numéroté, de\n"
         "numéro d'étape, de ClaudeDesk ou d'une branche orch/ est renvoyée une fois à l'agent, puis signalée\n"
         "à l'orchestrateur si elle reste.\n\n"
         "Audit d'AIDGE : 757 traces à effacer à la fin, en 7 tâches de nettoyage.",
         ""},
        {"steering", Group::Exec, Sub::Git, "Chemins où ces mentions sont permises",
         "Chemins où nommer les agents est normal (fiches, plan).",
         "clean"},
        {"noAttr", Group::Exec, Sub::Git, "Commits sans « Co-Authored-By »",
         "Réglage de Claude Code passé aux agents et à l'orchestrateur (includeCoAuthoredBy,\n"
         "attribution) : il ne leur demande plus d'ajouter une ligne Co-Authored-By ni « Generated\n"
         "with Claude Code ». Pris en compte au prochain démarrage de chaque conversation.",
         ""},
        {"economy", Group::Economy, Sub::Local, "Économie de forfait : Standard, Slow, Ultra low",
         "Modes d'économie avec modèle local.",
         ""},
        {"llmScript", Group::Economy, Sub::Local, "Script de démarrage",
         "Serveur local, tous les projets.",
         ""},
        {"llmContext", Group::Economy, Sub::Local, "Contexte d'une tâche locale",
         "Serveur local, jetons.",
         ""},
        {"llmThinking", Group::Economy, Sub::Local, "Réflexion par requête",
         "Sans limite, Qwen remplit son contexte de réflexion (mesuré dans le benchmark) : 8 000 jetons\nlaissent la place d'écrire le code.",
         ""},
        {"frozen", Group::Economy, Sub::Local, "Chemins figés",
         "Séparés par des virgules. Aucun exécutant ne peut les modifier : leurs empreintes SHA-256 sont\ncomparées avant et après chaque tentative, toute modification est un rejet.",
         ""},
        {"hiddenTests", Group::Economy, Sub::Local, "Tests cachés",
         "Vérification des tâches locales.",
         ""},
        {"checkWerror", Group::Economy, Sub::Local, "Avertissements = erreurs",
         "Vérification des tâches locales.",
         ""},
        {"checkUnit", Group::Economy, Sub::Local, "Tests unitaires",
         "Vérification des tâches locales.",
         ""},
        {"checkSan", Group::Economy, Sub::Local, "Sanitizers si disponibles",
         "Vérification des tâches locales.",
         ""},
        {"slowRate", Group::Economy, Sub::Local, "Réussite locale minimale",
         "Mode Slow.",
         "economy"},
        {"slowdown", Group::Economy, Sub::Local, "Ralentissement maximal",
         "Mode Slow. Durée locale estimée (file du GPU comprise) rapportée à la durée réelle des tâches d'agents.",
         "economy"},
        {"slowAttempts", Group::Economy, Sub::Local, "Tentatives locales",
         "Mode Slow.",
         "economy"},
        {"slowReviewer", Group::Economy, Sub::Local, "Relecture (Slow)",
         "Mode Slow.",
         "economy"},
        {"target", Group::Economy, Sub::Local, "Usage visé",
         "Mode Ultra low, pilotage du forfait.",
         "economy"},
        {"horizon", Group::Economy, Sub::Local, "Horizon",
         "Mode Ultra low, pilotage du forfait.",
         "economy"},
        {"margin", Group::Economy, Sub::Local, "Marge de sécurité",
         "Mode Ultra low, pilotage du forfait.",
         "economy"},
        {"reserve", Group::Economy, Sub::Local, "Réserve de l'orchestrateur",
         "Mode Ultra low, pilotage du forfait.",
         "economy"},
        {"weeklyGuard", Group::Economy, Sub::Local, "Garde hebdomadaire",
         "Mode Ultra low, pilotage du forfait.",
         "economy"},
        {"ultraReviewer", Group::Economy, Sub::Local, "Relecture (Ultra low)",
         "Mode Ultra low. Escalade vers Claude.",
         "economy"},
        {"rotation", Group::Economy, Sub::Context, "Alléger régulièrement le contexte (résumé + nouvelle conversation)",
         "Comme dans le reste de ClaudeDesk : plutôt que de laisser une conversation grossir (chaque tour\n"
         "relit tout son contexte, ce qui consomme du forfait), ClaudeDesk la résume, ouvre une\n"
         "conversation neuve dans le même dossier et y injecte la mémoire du projet (notes, synthèse,\n"
         "résumés). Vaut pour les agents et pour l'orchestrateur.",
         ""},
        {"recap", Group::Economy, Sub::Context, "Résumés de l'équipe en fin de phase",
         "Quand l'orchestrateur conclut (@@TERMINE) ou se met en pause jusqu'à la prochaine limite de 5 h\n"
         "(sa pause ou celle du budget), ClaudeDesk résume les conversations de l'équipe (modèle\n"
         "des résumés, 3 à la fois), sans les fermer. La mémoire du projet suit le travail fait, et à la\n"
         "reprise, cache expiré, une conversation trop lourde repart aussitôt de ce résumé au lieu de\n"
         "l'attendre. Pas lors d'une pause sur la limite du compte, pour préserver le forfait.",
         ""},
        {"rotateAt", Group::Economy, Sub::Context, "Seuil de contexte",
         "Au-delà, la prochaine tâche part dans une conversation neuve (avec le résumé).\n"
         "Chaque appel d'outil relit tout le contexte : 100 k plutôt que 300 k, c'est ~3× moins\n"
         "de jetons relus à chaque appel. Le contexte fixe de départ d'un agent est d'environ 35 k.",
         "rotation"},
        {"rotateTasks", Group::Economy, Sub::Context, "Ou après N tâches par conversation",
         "Rotation des conversations.",
         "rotation"},
        {"rotateCold", Group::Economy, Sub::Context, "Repartir du résumé quand le cache a expiré",
         "Le cache de Claude expire (≈ 1 h sous abonnement, 5 min en API). Reprendre une grosse\n"
         "conversation froide réécrit TOUT son contexte au prix fort (≈ 2× le prix normal) : après une\n"
         "pause ou une longue attente, mieux vaut repartir d'une conversation neuve avec le résumé.",
         "rotation"},
        {"longCache", Group::Economy, Sub::Context, "Clé API : cache d'1 h pour l'orchestrateur",
         "En clé API, le cache ne dure que 5 min. L'orchestrateur attend ses agents plus longtemps que\n"
         "ça : sans cette option, presque chaque compte rendu le relance depuis un résumé. Avec, son cache\n"
         "tient 1 h (écriture 2× au lieu de 1,25× le prix d'entrée, relecture toujours à 0,1×).\n"
         "Pris en compte au prochain démarrage de sa conversation. Sans effet sous abonnement (déjà 1 h).",
         "rotation"},
        {"rotateSwitch", Group::Economy, Sub::Context, "Repartir du résumé avant de changer de modèle ou de réflexion",
         "Le cache est propre à chaque modèle : passer une conversation de 160 k de Sonnet à Haiku\n"
         "relit les 160 k sans cache — la « petite tâche Haiku » coûte alors plus cher que sur Sonnet.",
         "rotation"},
        {"lean", Group::Economy, Sub::Context, "Conversations allégées (outils utiles seulement, sans skills ni serveurs MCP)",
         "Chaque conversation Claude Code reçoit la liste de tous vos skills, des sous-agents du dépôt et\n"
         "les instructions des serveurs MCP — relue à chaque appel. Les agents de l'orchestrateur n'en\n"
         "ont pas besoin, ni de la plupart des outils : ils gardent fichiers, commandes et web. Mesuré le\n"
         "26/12/2026 : une conversation neuve part de 11 k jetons au lieu de 35 k.\n"
         "S'applique aux conversations neuves (après une rotation), pour ne pas casser le cache des autres.",
         ""},
    };
    return list;
}

const Entry& entry(std::string_view id) {
    for (const Entry& e : entries())
        if (id == e.id) return e;
    static const Entry none{"", Group::Goal, Sub::None, "", "", ""};
    return none;
}

std::string fold(std::string_view s) {
    // Lettres latines accentuées en UTF-8 : C3 80..BF (À..ÿ) ; '\0' = gardée telle quelle.
    static const char kLatin[] = "aaaaaa\0ceeeeiiii\0nooooo\0ouuuuy\0\0aaaaaa\0ceeeeiiii\0nooooo\0ouuuuy\0y";
    std::string out;
    for (size_t i = 0; i < s.size(); ++i) {
        const auto c = (unsigned char)s[i];
        const auto n = i + 1 < s.size() ? (unsigned char)s[i + 1] : 0;
        if (c == 0xC3 && n >= 0x80 && n <= 0xBF && kLatin[n - 0x80]) {
            out += kLatin[n - 0x80];
            ++i;
        } else if (c == 0xC5 && (n == 0x92 || n == 0x93)) {  // Œ œ
            out += "oe";
            ++i;
        } else if (c == 0xE2 && n == 0x80 && i + 2 < s.size() && (unsigned char)s[i + 2] == 0x99) {  // ’
            out += '\'';
            i += 2;
        } else {
            out += c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : (char)c;
        }
    }
    return out;
}

std::string searchText(const Entry& e) {
    // Mots remplacés dans les textes (2026-12-23) : les taper doit toujours trouver le réglage.
    static const std::pair<std::string_view, const char*> former[] = {
        {"level", "effort cycle"},
        {"budgetMode", "quota"},
        {"share", "quota session"},
        {"usagePause", "plafond fenêtre"},
        {"weeklyPause", "quota plafond"},
        {"tolerance", "tolérance toléré"},
        {"quality", "quota effort"},
        {"maxEffort", "effort plafond"},
        {"workerModel", "effort"},
        {"brain", "quota effort déléguer"},
        {"selfModel", "directive"},
        {"superRounds", "super agent"},
        {"maxCycles", "cycle"},
        {"editDocs", "worktree délégués"},
        {"worktree", "worktree"},
        {"verify", "cerveau worktree intégration délégation"},
        {"setup", "intégration"},
        {"shared", "worktree"},
        {"workerMode", "permission"},
        {"publish", "directive"},
        {"clean", "cycle intégration"},
        {"target", "plafond"},
        {"reserve", "cerveau"},
        {"rotation", "quota récap"},
        {"recap", "quota plafond récap session"},
        {"rotateAt", "récap"},
        {"rotateCold", "récap"},
        {"longCache", "récap"},
        {"rotateSwitch", "effort récap"},
    };
    std::string text = std::string(e.label) + " " + e.help;
    for (const auto& [id, words] : former)
        if (id == e.id) text += std::string(" ") + words;
    return text;
}

std::set<std::string> search(std::string_view query) {
    std::vector<std::string> words;
    for (auto& w : util::split(fold(query), ' '))
        if (!w.empty()) words.push_back(w);
    std::set<std::string> found;
    if (words.empty()) return found;
    for (const Entry& e : entries()) {
        const std::string text = fold(searchText(e));
        if (std::all_of(words.begin(), words.end(), [&](const std::string& w) { return text.find(w) != std::string::npos; }))
            for (const Entry* p = &e; *p->id; p = &entry(p->parent)) found.insert(p->id);
    }
    return found;
}

namespace {

using Parts = std::vector<std::string>;

std::string percent(double f) { return std::to_string((int)std::lround(f * 100)) + " %"; }
bool differs(double a, double b) { return std::abs(a - b) > 1e-6; }
std::string tokens(int64_t n) { return std::to_string(n / 1000) + " k"; }
std::string join(const Parts& p, const char* sep = ", ") {
    std::string s;
    for (auto& x : p) s += (s.empty() ? "" : sep) + x;
    return s;
}

std::string modelName(const std::string& v) {
    std::string n = v;
    if (!n.empty() && n[0] >= 'a' && n[0] <= 'z') n[0] = (char)(n[0] - 'a' + 'A');
    return n;
}
std::string effortName(const std::string& v) {
    for (auto& c : claude::effortChoices())
        if (v == c.value) return c.label;
    return v;
}
// « réflexion » est féminin : les libellés d'effortChoices() (masculins) ne conviennent pas ici.
std::string reflection(const std::string& v) {
    static const std::pair<std::string_view, const char*> words[] = {
        {"", "par défaut"}, {"low", "faible"},           {"medium", "moyenne"},
        {"high", "élevée"}, {"xhigh", "très élevée"},    {"max", "maximale"}};
    for (auto& [value, word] : words)
        if (v == value) return std::string("réflexion ") + word;
    return "réflexion " + effortName(v);
}
// « agents : Sonnet, réflexion moyenne » ; vide si rien ne diffère du défaut.
std::string modelAndEffort(const char* who, const std::string& model, bool showModel, const std::string& effort,
                           bool showEffort) {
    Parts p;
    if (showModel) p.push_back(modelName(model));
    if (showEffort) p.push_back(reflection(effort));
    return p.empty() ? std::string() : who + std::string(" : ") + join(p);
}
std::string modeName(const std::string& v) {
    for (auto& c : claude::permissionModeChoices())
        if (v == c.value) return c.label;
    return v;
}
std::string approvalName(const std::string& v) {
    return v == "ask" ? "me demander" : v == "all" ? "tout accepter" : "accepter les modifs";
}

// Ce qui s'écarte du défaut dans un groupe sans sous-groupe (Goal, Models) ou dans un sous-groupe.
Parts changes(const claude::OrchestratorSettings& s, const claude::LocalLlmSettings& llm, Group g, Sub sub,
              bool subscription = true) {
    const claude::OrchestratorSettings d;
    const claude::LocalLlmSettings dl;
    Parts p;
    auto add = [&](bool c, const std::string& text) {
        if (c) p.push_back(text);
    };
    auto toggle = [&](bool v, bool def, const char* on, const char* off) { add(v != def, v ? on : off); };

    switch (sub) {
        case Sub::None:
            if (g == Group::Goal) {
                add(!util::trim(s.objective).empty(), "objectif : " + util::firstLine(s.objective, 40));
                add(s.budgetMode != d.budgetMode, s.budgetMode == "api" ? "budget en dollars" : "budget en part du forfait");
                add(subscription && differs(s.sessionShare, d.sessionShare),
                    s.sessionShare <= 0 ? std::string("sans limite de part") : "part " + percent(s.sessionShare));
                add(s.budgetEnd >= 0 || s.toleranceEnd >= 0, "repères posés à la main");
                add(differs(s.usagePause, d.usagePause), "pause 5 h à " + percent(s.usagePause));
                add(differs(s.weeklyPause, d.weeklyPause), "pause semaine à " + percent(s.weeklyPause));
                add(!subscription && differs(s.maxCostUsd, d.maxCostUsd),
                    s.maxCostUsd <= 0 ? std::string("dollars illimités") : util::formatUsd(s.maxCostUsd));
                add(differs(s.budgetTolerance, d.budgetTolerance), "marge +" + percent(s.budgetTolerance));
                toggle(s.strictBudget, d.strictBudget, "résultat garanti", "pause à la limite");
            } else if (g == Group::Models) {
                add(s.quality != d.quality, "Excellence");
                if (auto a = s.allowedModels, b = d.allowedModels;
                    std::sort(a.begin(), a.end()), std::sort(b.begin(), b.end()), a != b) {
                    Parts names;
                    for (auto& m : s.allowedModels) names.push_back(modelName(m));
                    p.push_back(join(names));
                }
                add(s.maxEffort != d.maxEffort, s.maxEffort.empty() ? std::string("réflexion libre")
                                                                     : reflection(s.maxEffort) + " au plus");
                const std::string agents =
                    modelAndEffort("agents", s.defaultWorkerModel, s.defaultWorkerModel != d.defaultWorkerModel,
                                   s.defaultWorkerEffort, s.defaultWorkerEffort != d.defaultWorkerEffort);
                add(!agents.empty(), agents);
                const std::string brain = modelAndEffort("orchestrateur", s.brainModel, s.brainModel != d.brainModel,
                                                         s.brainEffort, s.brainEffort != d.brainEffort);
                add(!brain.empty(), brain);
                toggle(s.brainSelfModel, d.brainSelfModel, "modèle selon la phase", "modèle fixe");
            }
            break;
        case Sub::Team:
            add(!s.soloAgent.empty(), "un seul agent : " + s.soloAgent);
            add(s.soloAgent.empty() && s.autoLead, "conduite automatique");
            add(s.soloAgent.empty() && s.autoLead && s.soloReviewTokens <= 0, "sans relecture");
            add(s.maxParallel != d.maxParallel, std::to_string(s.maxParallel) + " en parallèle");
            toggle(s.allowNewAgents, d.allowNewAgents, "nouveaux agents", "pas de nouvel agent");
            add(s.maxAgents != d.maxAgents,
                s.maxAgents == 0 ? std::string("agents sans limite") : std::to_string(s.maxAgents) + " agents au plus");
            toggle(s.brainInterrupts, d.brainInterrupts, "interruptions", "sans interruption");
            add(!s.browserAgents.empty(), std::to_string(s.browserAgents.size()) + " avec navigateur");
            add(!s.superAgents.empty(), "chefs d'équipe : " + std::to_string(s.superAgents.size()));
            toggle(s.allowSuperAgents, d.allowSuperAgents, "chefs d'équipe proposés", "aucun chef d'équipe proposé");
            add(s.superMaxRounds != d.superMaxRounds, std::to_string(s.superMaxRounds) + " séries par mission");
            add(s.superModel != d.superModel, "chefs d'équipe " + modelName(s.superModel));
            break;
        case Sub::Follow:
            add(s.maxCycles != d.maxCycles,
                s.maxCycles == 0 ? std::string("étapes illimitées") : std::to_string(s.maxCycles) + " étapes");
            toggle(s.backgroundJobs, d.backgroundJobs, "tâches de fond", "sans tâche de fond");
            add(s.jobTimeoutHours != d.jobTimeoutHours, "délai " + std::to_string(s.jobTimeoutHours) + " h");
            toggle(s.rollingReports, d.rollingReports, "comptes rendus au fil de l'eau", "comptes rendus groupés");
            toggle(s.visualChecks, d.visualChecks, "captures", "sans captures");
            toggle(s.retryEmptyReports, d.retryEmptyReports, "relance des comptes rendus vides", "compte rendu vide non relancé");
            add(s.contextFileWarnKb != d.contextFileWarnKb, "alerte consignes " + std::to_string(s.contextFileWarnKb) + " Ko");
            add(s.reportMaxChars != d.reportMaxChars, "compte rendu " + std::to_string(s.reportMaxChars) + " car.");
            add(s.maxCallsPerTask != d.maxCallsPerTask, std::to_string(s.maxCallsPerTask) + " appels par tâche");
            add(s.taskContextLimit != d.taskContextLimit, "contexte d'une tâche " + tokens(s.taskContextLimit));
            break;
        case Sub::Rights:
            toggle(s.brainReadOnly, d.brainReadOnly, "lecture seule", "écriture permise");
            toggle(s.brainEditDocs, d.brainEditDocs, "tient les documents", "ne tient pas les documents");
            add(!s.brainExtraDirs.empty(), "dossiers lisibles : " + std::to_string(s.brainExtraDirs.size()));
            break;
        case Sub::Isolation: {
            const auto& a = s.isolation;
            const auto& b = d.isolation;
            toggle(a.enabled, b.enabled, "une copie par agent", "sans copie séparée");
            add(a.verifyCommand != b.verifyCommand, "vérification propre");
            add(a.setupCommand != b.setupCommand, "préparation");
            add(a.sharedDirs != b.sharedDirs, "dossiers partagés modifiés");
            add(a.maxFixRounds != b.maxFixRounds, std::to_string(a.maxFixRounds) + " corrections");
            toggle(a.autoResolve, b.autoResolve, "conflits simples résolus", "conflits renvoyés");
            toggle(a.pushTarget, b.pushTarget, "git push à chaque avance", "sans push");
            break;
        }
        case Sub::Approvals:
            add(s.workerMode != d.workerMode, "agents : " + modeName(s.workerMode));
            add(s.agentApprovals != d.agentApprovals, "demandes : " + approvalName(s.agentApprovals));
            add(s.brainMode != d.brainMode && !s.brainReadOnly, "orchestrateur : " + modeName(s.brainMode));
            break;
        case Sub::Git:
            add(s.repoDir != d.repoDir, "dépôt : " + s.repoDir);
            add(s.agentGit != d.agentGit, s.agentGit == "push"     ? "agents : commit + push"
                                          : s.agentGit == "commit" ? "agents : commit"
                                                                   : "agents : ni commit ni push");
            add(s.publish != d.publish, s.publish == claude::kPublishAuto    ? "publication sans demander"
                                        : s.publish == claude::kPublishNever ? "jamais de publication"
                                                                             : "publication sur accord");
            toggle(s.createRemote, d.createRemote, "dépôt privé créé", "sans création de dépôt");
            add(s.remoteName != d.remoteName, "dépôt « " + s.remoteName + " »");
            toggle(s.cleanProduct, d.cleanProduct, "produit sans traces", "traces permises");
            add(s.steeringAllowed != d.steeringAllowed, "chemins permis modifiés");
            toggle(s.noAttribution, d.noAttribution, "sans co-auteur", "avec co-auteur");
            break;
        case Sub::Local: {
            const auto& m = s.localModes;
            const auto& n = d.localModes;
            add(m.mode != n.mode, claude::economyModeLabel(m.mode));
            add(llm.startScript != dl.startScript || llm.maxTaskContextTokens != dl.maxTaskContextTokens ||
                    llm.thinkingBudget != dl.thinkingBudget,
                "serveur local réglé");
            add(m.verification.frozenPaths != n.verification.frozenPaths ||
                    m.verification.hiddenTestsDir != n.verification.hiddenTestsDir ||
                    m.verification.checks.size() != n.verification.checks.size(),
                "vérification locale modifiée");
            const auto& a = m.slow;
            const auto& b = n.slow;
            add(differs(a.minLocalSuccessRate, b.minLocalSuccessRate) || differs(a.maxSlowdown, b.maxSlowdown) ||
                    a.localAttempts != b.localAttempts || a.reviewer != b.reviewer,
                "Slow réglé");
            const auto& u = m.ultraLow.pacing;
            const auto& v = n.ultraLow.pacing;
            add(differs(u.targetUsagePct, v.targetUsagePct) || u.horizon != v.horizon ||
                    differs(u.safetyMarginPct, v.safetyMarginPct) ||
                    differs(u.orchestratorReservePct, v.orchestratorReservePct) ||
                    differs(u.weeklyLimitGuardPct, v.weeklyLimitGuardPct) || m.ultraLow.reviewer != n.ultraLow.reviewer,
                "Ultra low réglé");
            break;
        }
        case Sub::Context:
            toggle(s.contextRotation, d.contextRotation, "rotation", "sans rotation");
            toggle(s.recapOnPhaseEnd, d.recapOnPhaseEnd, "résumés de phase", "sans résumé de phase");
            add(s.rotateAtTokens != d.rotateAtTokens, "seuil " + tokens(s.rotateAtTokens));
            add(s.rotateAfterTasks != d.rotateAfterTasks, "après " + std::to_string(s.rotateAfterTasks) + " tâches");
            toggle(s.rotateWhenCold, d.rotateWhenCold, "résumé à froid", "pas de résumé à froid");
            add(s.coldRotateTokens != d.coldRotateTokens, "à froid dès " + tokens(s.coldRotateTokens));
            toggle(s.brainLongCache, d.brainLongCache, "cache 1 h", "cache 5 min");
            toggle(s.rotateOnSwitch, d.rotateOnSwitch, "résumé au changement de modèle", "sans résumé au changement");
            add(s.switchRotateTokens != d.switchRotateTokens, "changement dès " + tokens(s.switchRotateTokens));
            toggle(s.leanAgents, d.leanAgents, "conversations allégées", "conversations complètes");
            break;
    }
    return p;
}

std::string orDefault(const Parts& p) { return p.empty() ? "tout est au défaut" : join(p); }

}  // namespace

std::string summary(const claude::OrchestratorSettings& s, const claude::LocalLlmSettings& llm, Group g, bool subscription) {
    std::vector<Sub> subs = {Sub::None};
    if (g == Group::Exec) subs = {Sub::Team, Sub::Follow, Sub::Rights, Sub::Isolation, Sub::Approvals, Sub::Git};
    if (g == Group::Economy) subs = {Sub::Local, Sub::Context};
    Parts all;
    for (Sub sub : subs)
        for (auto& x : changes(s, llm, g, sub, subscription)) all.push_back(x);
    // Modèles : les parties contiennent elles-mêmes des virgules.
    if (g == Group::Models && !all.empty()) return join(all, " · ");
    return orDefault(all);
}

std::string summary(const claude::OrchestratorSettings& s, const claude::LocalLlmSettings& llm, Sub sub) {
    if (sub == Sub::Approvals)  // toujours montré : mode réellement appliqué au chef de projet
        return "agents : " + modeName(s.workerMode) + " · demandes : " + approvalName(s.agentApprovals) +
               " · orchestrateur : " + modeName(s.brainReadOnly ? "dontAsk" : s.brainMode);
    return orDefault(changes(s, llm, sub == Sub::Local || sub == Sub::Context ? Group::Economy : Group::Exec, sub));
}

RepoAdvice repoAdvice(const std::string& projectDir, const std::string& setting) {
    RepoAdvice a;
    if (projectDir.empty()) return a;
    const std::string set = claude::repoDirSetting(setting);
    std::string error;
    const std::string dir = claude::resolveRepoDir(projectDir, set, error);
    const bool found = error.empty();
    if (!set.empty() && found && claude::insideGitRepo(dir)) return a;
    const bool projectInGit = claude::insideGitRepo(projectDir);
    for (const std::string& name : claude::repoSubfolders(projectDir)) {
        // Projet déjà versionné : un « .git » fichier est un sous-module ou une copie liée, pas un autre code.
        std::error_code ec;
        const auto git = util::pathFromUtf8(projectDir) / util::pathFromUtf8(name) / ".git";
        if (name != set && (!projectInGit || std::filesystem::is_directory(git, ec))) a.choices.push_back(name);
    }
    if (set.empty() && projectInGit) {
        if (!a.choices.empty())
            a.message = "Le dépôt utilisé est le dossier du projet. Si le code est dans un sous-dossier, choisissez-le :";
        return a;
    }
    a.warning = true;
    if (set.empty()) {
        a.message = std::string("Le dossier du projet n'est pas un dépôt git. ") +
                    (a.choices.empty() ? "Indiquez dans « Dossier du dépôt » celui qui contient le code."
                                       : "Choisissez le sous-dossier qui en est un :");
        return a;
    }
    if (projectInGit) a.choices.insert(a.choices.begin(), std::string());
    a.message = "« " + set + " » " + (found ? "n'est pas un dépôt git. " : "est introuvable. ") +
                (a.choices.empty() ? "Corrigez « Dossier du dépôt », ou videz-le." : "Choisissez un dépôt :");
    return a;
}

std::string repoChoiceLabel(const std::string& choice) {
    return choice.empty() ? std::string("Utiliser le dossier du projet") : "Utiliser « " + choice + " »";
}

bool setRepoDir(claude::OrchestratorSettings& s, const std::string& value) {
    const std::string v = claude::repoDirSetting(value);
    if (v == s.repoDir) return false;
    s.repoDir = v;
    return true;
}

}  // namespace app::orchpage
