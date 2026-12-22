# Inventaire des options de l'interface

État au 2026-12-22 (commit 46ac272). Cahier des charges de la base commune et point de départ des versions A (épurée),
B (guidée par intention) et C (poste de pilotage).

**Méthode et limites.** Relevé fait dans le code, sans lancer l'application : les fréquences sont des estimations (aucune mesure
d'usage), les comptes de clics et d'options sont déduits du code. Non vérifiés : rendu à l'écran, fenêtre de 820 px, thème
clair à l'œil, parcours réel au clavier. Les contrastes sont calculés à partir des couleurs de `src/ui/Theme.cpp`.

**Colonnes.** Fréquence : souvent / parfois / rare. Place : **visible** (à l'écran), **dépliée** (à un clic, sur la même page),
**Config.** (page de réglages), **supprimée** (justification dans la ligne). Une ligne peut regrouper un bloc d'options.

## Les 10 problèmes les plus gênants

| # | Gravité | Écran | Problème | Correction proposée |
|---|---|---|---|---|
| 1 | bloquant | Toutes | Les cartes et boutons dessinés à la main (`InvisibleButton`, 22 appels) ne reçoivent pas le focus clavier : ImGui 1.92 l'exige par `ImGuiButtonFlags_EnableNav`, jamais utilisé. Modèle, mode, énergie, niveau de budget, type de projet inaccessibles au clavier (`src/ui/ConfigPanel.cpp:113`, `src/ui/OrchestratorPanel.cpp:1941`, `src/ui/DesignerPanel.cpp:455`) | Composant carte commun, focusable, avec contour de focus visible |
| 2 | bloquant | Tableau de bord | Une question d'agent ne se traite pas sur place : « Répondre dans le cockpit » change de page (`src/ui/Dashboard.cpp:667`). Les agents n'ont pas d'onglet : on cherche qui demande quoi | File unique « À traiter » : projet, agent, question, réponse sur place |
| 3 | gênant | Orchestrateur | L'objectif et le budget sont sous l'onglet « Réglages » (`src/ui/OrchestratorPanel.cpp:3435`), « Démarrer » est dans l'en-tête (`src/ui/OrchestratorPanel.cpp:1393`) : l'action principale est coupée en deux | Orchestration neuve : objectif, budget et « Démarrer » réunis |
| 4 | gênant | Orchestrateur | Environ 60 réglages en 5 onglets, dont une trentaine à plat dans « Exécution » (`src/ui/OrchestratorPanel.cpp:2265`) | Sections repliées (équipe, mémoire, consignes, Git), recherche |
| 5 | gênant | Cockpit | Projets, Inspecteur, Usage et Configuration ouverts par défaut (`src/app/App.h:888`) autour d'une discussion | Configuration et Inspecteur à la demande |
| 6 | gênant | Thème clair, boutons | Contrastes sous 4,5:1. Clair sur fond : avertissement 3,0, accent 3,7, succès 4,05, texte secondaire 4,41 (3,84 sur champ). Blanc sur bouton accent : 3,9 (clair), 3,12 (sombre) | Jetons corrigés, dont une couleur « texte sur accent » |
| 7 | gênant | Toutes | Cibles sous 24 px : `SmallButton` n'a pas de marge verticale (hauteur = ligne de texte, police 17 px), y compris le sélecteur de pages (`src/ui/Dashboard.cpp:132`), « × » d'une pièce jointe (`src/ui/PromptEditor.cpp:239`), « x » d'une liste (`src/ui/ConfigPanel.cpp:31`) | Hauteur minimale commune à tout ce qui se clique |
| 8 | gênant | Configuration | Trois comportements d'enregistrement : la barre rapide applique à chaud, les sections de conversation attendent « Appliquer » (`src/ui/ConfigPanel.cpp:637`), les préférences s'enregistrent seules ; conversation et application mêlées | Séparer « cette conversation » et « l'application » ; un seul comportement par zone, annoncé |
| 9 | gênant | Plusieurs | « Budget » désigne cinq choses : part du quota d'une orchestration, plafonds API, budget d'une conversation (`src/ui/ConfigPanel.cpp:912`), budget d'un compte (`src/ui/AccountsPanel.cpp:860`), budget du Designer | Un nom distinct par notion, montré avec son unité et sa portée |
| 10 | détail | Barre de titre, menus | Doublons : fenêtre séparée du tableau de bord (3 accès), Journal du CLI (2), modèle / effort / mode (3). États des pages en glyphes seuls (● ⚠ ❓ ◌), expliqués par la seule infobulle (`src/ui/Dashboard.cpp:139`) | Une commande = un registre ; état en icône + texte ou compteur |

## Besoins communs aux trois versions

Aucun choix de goût ici : disposition, couleurs d'identité et navigation restent aux versions.

**Composants**
- Carte à choix focusable (remplace les `InvisibleButton` nus) ; bouton, puce et bouton icône à hauteur minimale de 24 px.
- Bloc dépliable « avancé » avec résumé de ce qui diffère du défaut ; ligne de réglage (libellé, aide, valeur, défaut).
- En-tête de page avec un emplacement pour une action principale.
- Demandes en attente : un modèle de données commun (projet, agent, type, réponse) et un composant de réponse, utilisable
  depuis n'importe quelle page ; indispensable avec plusieurs orchestrations.
- Indicateur d'état : icône + texte + couleur.
- Registre des commandes (nom, raccourci, condition, action) alimentant menus, aide des raccourcis et, au choix, une palette.

**Jetons de style**
- Couleurs par rôle : fond, surface, texte, texte secondaire, accent, texte sur accent, succès, alerte, erreur, lien, focus ;
  chaque couple texte/fond à 4,5:1 au moins (3:1 pour les contours et icônes), vérifié par un test sur les trois thèmes.
- Espacements, rayons, tailles de texte et hauteur minimale nommés, en fraction de la taille de police ; densité compacte.

**Accessibilité**
- Tout atteignable et activable au clavier, focus visible, Échap ferme, ordre de tabulation logique.
- Jamais la couleur ni un glyphe seuls ; toute infobulle porteuse d'information a un équivalent visible ou focusable.
- Rien de coupé à 820 px ; thèmes sombre, crépuscule et clair ; animations désactivables.

## Parcours clés

« Options » : contrôles affichés à l'écran de départ, ordre de grandeur lu dans le code (hors arbre des projets et messages).

| Parcours | Aujourd'hui (clics, hors saisie) | Options | Cible |
|---|---|---|---|
| Lancer une discussion | 1 : Entrée dans « Une question ? » à l'accueil (`src/ui/ConversationView.cpp:250`) ; sinon « + » ou Ctrl+N | ≈ 35 | 1 clic, champ toujours à portée, ≤ 12 |
| Déléguer un objectif (projet existant) | 4 à 6 : page, (projet : 2), onglet « Réglages », champ, « Démarrer » | ≈ 30 | 2 : « Déléguer », « Démarrer » ; ≤ 10 |
| Répondre à une question — orchestrateur | 2 à 3 : page, (option), « Envoyer la réponse » (`src/ui/OrchestratorPanel.cpp:1833`) | ≈ 20 | 2 depuis toute page |
| Répondre à une question — agent | 4 : tableau de bord, « Répondre dans le cockpit », choix, « Répondre » | ≈ 25 | 2, sans changer de page |
| Changer de modèle | 2 : puce de la barre rapide, modèle (`src/ui/PromptEditor.cpp:88`) ; 3 pour une version précise | 5 puces | 2, en un seul endroit principal |
| Retrouver un résultat (conversation ouverte) | 2 : « Résultats », vignette (`src/ui/ConversationView.cpp:394`) | ≈ 35 | 2 |
| Retrouver un résultat (conversation ancienne) | 4 et une recherche : la trouver dans Projets, « Reprendre », « Résultats », vignette | ≈ 35 | 2 : recherche des résultats tous projets |

## Menus et barre de titre

| Option | À quoi elle sert | Fréq. | Place | Référence |
|---|---|---|---|---|
| Fichier : nouvelle conversation, nouveau projet, Designer | Commencer | souvent | visible | `src/app/AppMenus.cpp:37` |
| Fichier : importer, exporter un projet, exporter en Markdown | Échanger des données | rare | dépliée (menu) | `src/app/AppMenus.cpp:40` |
| Fichier : tout enregistrer | Forcer l'écriture | rare | supprimée du menu : enregistrement automatique, Ctrl+S conservé | `src/app/AppMenus.cpp:52` |
| Fichier : ouvrir le dossier des projets | Accès disque | rare | Config. | `src/app/AppMenus.cpp:57` |
| Fichier : arrêter les agents, quitter | Arrêt propre | parfois | visible quand des agents travaillent | `src/app/AppMenus.cpp:61` |
| Session : interrompre, redémarrer | Reprendre la main | parfois | dépliée | `src/app/AppMenus.cpp:71` |
| Session : compacter, contexte, récap, copier, identifiant, terminal | Outils de session | rare | dépliée | `src/app/AppMenus.cpp:74` |
| Configuration : modèle, effort, mode, sections | Doublon de la barre rapide et du panneau | rare | supprimée : une entrée « Réglages… » suffit, les raccourcis restent | `src/app/AppMenus.cpp:101` |
| Affichage : panneaux Projets, Inspecteur, Usage, Configuration | Montrer / masquer | parfois | dépliée | `src/app/AppMenus.cpp:135` |
| Affichage : compte et connexion | Se connecter | rare | Config. (et carte d'erreur) | `src/app/AppMenus.cpp:139` |
| Affichage : les 5 pages | Naviguer | rare (onglets) | dépliée | `src/app/AppMenus.cpp:142` |
| Affichage : énergie, thème, taille, réflexion, outils, retour à la ligne | Préférences | rare | Config. | `src/app/AppMenus.cpp:155` |
| Affichage : réinitialiser la disposition | Réparer l'écran | rare | dépliée | `src/app/AppMenus.cpp:186` |
| Affichage : démo ImGui (debug) | Outil de développement | rare | supprimée des versions livrées : sans usage pour l'utilisateur | `src/app/AppMenus.cpp:190` |
| Aide : guide, visite, exemple, raccourcis, à propos | Apprendre | rare | dépliée | `src/app/AppMenus.cpp:203` |
| Journal du CLI (dans Affichage et dans Aide) | Diagnostic | rare | Aide seule ; l'autre entrée supprimée (doublon) | `src/app/AppMenus.cpp:208` |
| Sélecteur de pages (5) avec signaux d'état | Naviguer, voir ce qui attend | souvent | visible | `src/ui/Dashboard.cpp:136` |
| Bouton « ⧉ » fenêtre séparée | Second écran | rare | supprimé de la barre : déjà au menu et au tableau de bord | `src/ui/Dashboard.cpp:186` |
| Abonnement / clé API et jauge d'usage | Choisir qui paie, voir le quota | parfois | visible (jauge), choix si une clé existe | `src/ui/BillingPanel.cpp:102` |

## Cockpit

| Option | À quoi elle sert | Fréq. | Place | Référence |
|---|---|---|---|---|
| Onglets de conversation, « + », menu d'onglet | Passer de l'une à l'autre | souvent | visible ; menu au clic droit | `src/ui/ConversationView.cpp:154` |
| Accueil : question rapide | Démarrer sans rien régler | souvent | visible | `src/ui/ConversationView.cpp:245` |
| Accueil : cartes de type de projet | Ouvrir le Designer | parfois | visible | `src/ui/ConversationView.cpp:274` |
| Accueil : conversation, projet, importer ; visite, guide, exemple | Autres départs, aide | rare | dépliée | `src/ui/ConversationView.cpp:281` |
| En-tête : résultats, recherche | Retrouver | souvent | visible | `src/ui/ConversationView.cpp:394` |
| En-tête : récap, repartir du récap, exporter | Gérer la mémoire | parfois | dépliée (menu « … ») | `src/ui/ConversationView.cpp:402` |
| Message : copier, sélectionner, réutiliser | Reprendre du texte | parfois | visible au survol et clavier | `src/ui/ConversationView.cpp:633` |
| Outils : détail et copie du résultat | Vérifier ce qui a été fait | parfois | dépliée | `src/ui/ConversationView.cpp:1268` |
| Barre rapide : modèle, effort, mode | Régler la prochaine réponse | parfois | visible (modèle), effort et mode dépliés | `src/ui/PromptEditor.cpp:88` |
| Barre rapide : joindre, mémoire du projet | Ajouter du contexte | souvent / parfois | visible | `src/ui/PromptEditor.cpp:168` |
| Barre rapide : compte d'IA | Choisir le fournisseur | rare | dépliée, visible si plusieurs comptes | `src/ui/AccountsPanel.cpp:355` |
| Anneau de contexte | Surveiller la saturation | parfois | visible au-delà d'un seuil | `src/ui/PromptEditor.cpp:203` |
| Envoyer, arrêter, dicter, commandes « / » | Écrire | souvent | visible | `src/ui/PromptEditor.cpp:522` |
| Autorisation : autoriser / toujours / refuser (Alt+A/T/R), raison | Décider | souvent | visible | `src/ui/PermissionPanel.cpp:199` |
| Question de Claude, approbation d'un plan | Répondre | parfois | visible | `src/ui/PermissionPanel.cpp:127` |
| Projets : créer, importer, relire, légende, filtre | Gérer l'arbre | parfois | visible (créer, filtre), reste dépliée | `src/ui/WorkspacePanel.cpp:170` |
| Projets : menu d'une conversation (renommer, statut, épingler, déplacer, supprimer) | Ranger | parfois | dépliée (clic droit et clavier) | `src/ui/WorkspacePanel.cpp:334` |
| Projets : menu d'un dossier (thème, fichiers, synthèse, confidentiel, export, corbeille) | Organiser | parfois | dépliée | `src/ui/WorkspacePanel.cpp:816` |
| Inspecteur : reprendre, repartir, récap | Rouvrir un travail | souvent | visible à la sélection | `src/ui/WorkspacePanel.cpp:1069` |
| Inspecteur : type, dossier de travail, notes, orchestrer | Régler le projet | rare | dépliée | `src/ui/WorkspacePanel.cpp:1165` |
| Usage : quota, mesurer, historique, crédits API, détails | Suivre la consommation | parfois | dépliée (résumé déjà en barre de titre) | `src/ui/UsagePanel.cpp:179` |
| Visionneuse : précédent / suivant, ouvrir, révéler, lecteur | Consulter un résultat | souvent | visible | `src/ui/ArtifactsView.cpp:669` |

## Tableau de bord

| Option | À quoi elle sert | Fréq. | Place | Référence |
|---|---|---|---|---|
| Nouvelle conversation | Lancer depuis la vue d'ensemble | parfois | visible | `src/ui/Dashboard.cpp:284` |
| Filtre toutes / actives / à traiter | Trier | souvent | visible | `src/ui/Dashboard.cpp:292` |
| Tout interrompre | Arrêt d'urgence | rare | visible seulement pendant un travail | `src/ui/Dashboard.cpp:296` |
| Fenêtre séparée / rattacher | Second écran | rare | dépliée | `src/ui/Dashboard.cpp:303` |
| Bandeau d'orchestration : pause, reprendre, ouvrir, répondre | Suivre le travail délégué | souvent | visible, un par projet à terme | `src/ui/Dashboard.cpp:419` |
| Carte : ouvrir, arrêter | Agir sur une conversation | souvent | visible | `src/ui/Dashboard.cpp:551` |
| Carte : autoriser, toujours, refuser, détails | Débloquer | souvent | visible | `src/ui/Dashboard.cpp:678` |
| Carte : « Répondre dans le cockpit » | Question de Claude | parfois | supprimée au profit d'une réponse sur place (problème 2) | `src/ui/Dashboard.cpp:667` |
| Carte : message rapide | Relancer sans ouvrir | parfois | visible sur la carte au repos | `src/ui/Dashboard.cpp:703` |
| Fil d'activité : important, effacer, aller en bas | Comprendre ce qui s'est passé | parfois | dépliée | `src/ui/Dashboard.cpp:729` |

## Orchestrateur

| Option | À quoi elle sert | Fréq. | Place | Référence |
|---|---|---|---|---|
| Choix du projet, réduire l'en-tête | Savoir ce qu'on suit | souvent | visible | `src/ui/OrchestratorPanel.cpp:3329` |
| Démarrer, pause, reprendre, arrêter, arrêter les agents | Commander | souvent | visible, une action principale selon l'état | `src/ui/OrchestratorPanel.cpp:1393` |
| Lire le bilan, répondre (en-tête réduit) | Lire le résultat | parfois | visible | `src/ui/OrchestratorPanel.cpp:1475` |
| Question : choix, « autre », précisions, envoyer, laisser décider | Débloquer | souvent | visible | `src/ui/OrchestratorPanel.cpp:1833` |
| Note de blocage : + cycles, sans limite, reprendre | Relancer | parfois | visible quand bloqué | `src/ui/OrchestratorPanel.cpp:1694` |
| Jauge de session à repères, relancer le budget | Voir et borner la dépense | parfois | visible (jauge), repères dépliés | `src/ui/OrchestratorPanel.cpp:1027` |
| Onglets bilan, pilotage, équipe, résultats, discussion, réglages, journal | Naviguer | souvent | visible ; journal déplié | `src/ui/OrchestratorPanel.cpp:3414` |
| Équipe : ouvrir, arrêter un agent | Suivre un agent | souvent | visible | `src/ui/OrchestratorPanel.cpp:3043` |
| Intégration : réessayer | Débloquer une fusion | rare | visible quand bloqué | `src/ui/OrchestratorPanel.cpp:2831` |
| Objectif | Dire ce qu'on veut | souvent | visible | `src/ui/OrchestratorPanel.cpp:1899` |
| Niveau de budget (4 cartes) | Régler tout d'un coup | parfois | visible | `src/ui/OrchestratorPanel.cpp:1941` |
| Mode d'économie et serveur local | Modèle local | rare | dépliée | `src/ui/LocalModesPanel.cpp:81` |
| Bascule réglages simples / avancés | Masquer le détail | parfois | visible | `src/ui/OrchestratorPanel.cpp:2014` |
| Budget : type, part, plafonds, dollars, tolérance, résultat garanti | Ajuster la dépense | rare | dépliée | `src/ui/OrchestratorPanel.cpp:2037` |
| Modèles : familles permises, effort maximal, agents, chef de projet | Choisir les modèles | rare | dépliée | `src/ui/OrchestratorPanel.cpp:2195` |
| Équipe : parallélisme, nouveaux agents, interruptions, super agents | Composer l'équipe | rare | dépliée | `src/ui/OrchestratorPanel.cpp:2267` |
| Suivi : tâches de fond, comptes rendus, captures, cycles | Conduire le travail | rare | dépliée | `src/ui/OrchestratorPanel.cpp:2288` |
| Mémoire : rotation, seuils, cache, conversations allégées | Économiser le contexte | rare | Config. (valeurs par défaut communes) | `src/ui/OrchestratorPanel.cpp:2438` |
| Chef de projet : lecture seule, documents, dossiers, garde-fous | Limiter ses droits | rare | dépliée | `src/ui/OrchestratorPanel.cpp:2500` |
| Produit : aucune trace du pilotage, commits sans co-auteur | Propreté du livrable | rare | Config. (préférence durable) | `src/ui/OrchestratorPanel.cpp:2571` |
| Isolation : worktrees, vérification, préparation, partages, conflits, push | Travailler sans se gêner | rare | dépliée | `src/ui/OrchestratorPanel.cpp:2601` |
| Autorisations : modes, demandes des agents | Sécurité | parfois | visible en résumé, détail déplié | `src/ui/OrchestratorPanel.cpp:2675` |
| Git des agents, push, dépôt privé | Publier | rare | dépliée | `src/ui/OrchestratorPanel.cpp:2717` |
| Économie : serveur local, vérification, seuils, rythme | Réglages du modèle local | rare | Config. | `src/ui/LocalModesPanel.cpp:278` |

Rien n'est supprimé ici : chaque réglage a un effet sur le moteur. Le gain vient du rangement.

## Designer

| Option | À quoi elle sert | Fréq. | Place | Référence |
|---|---|---|---|---|
| Voir l'échange, recommencer, étapes | Se repérer | parfois | visible (étapes), reste dépliée | `src/ui/DesignerPanel.cpp:546` |
| Attente : annuler, voir la réponse, réessayer | Contrôler l'appel | parfois | visible | `src/ui/DesignerPanel.cpp:603` |
| Type de projet, question directe | Orienter | souvent | visible | `src/ui/DesignerPanel.cpp:677` |
| Description, dossier, analyser son contenu | Décrire | souvent | visible | `src/ui/DesignerPanel.cpp:703` |
| Préférences : technologies, taille d'équipe, budget, économie | Cadrer | parfois | dépliée (ouvertes par défaut aujourd'hui) | `src/ui/DesignerPanel.cpp:737` |
| Modèle, effort et mode de la conception | Régler l'appel | rare | dépliée | `src/ui/DesignerPanel.cpp:785` |
| Concevoir le projet | Action principale | souvent | visible | `src/ui/DesignerPanel.cpp:827` |
| Questions, « Autre », au choix de Claude, continuer, revenir | Préciser | souvent | visible | `src/ui/DesignerPanel.cpp:911` |
| Projet : type, nom, technologies, conventions, jalons, budget | Ajuster | parfois | visible (nom), reste dépliée | `src/ui/DesignerPanel.cpp:1028` |
| Affiner, annuler l'affinage | Corriger par une phrase | parfois | visible | `src/ui/DesignerPanel.cpp:1110` |
| Agents : ordre, nom, mission, modèle, effort, navigateur, équipe, rôle | Composer | parfois | visible (nom, mission), reste dépliée | `src/ui/DesignerPanel.cpp:1153` |
| Création : dossier, fichiers, fiches d'agents, ouvrir, démarrer, créer | Valider | souvent | visible (dossier, créer), cases dépliées | `src/ui/DesignerPanel.cpp:1359` |
| Aperçu des fichiers générés | Relire avant écriture | rare | dépliée | `src/ui/DesignerPanel.cpp:1374` |
| Après création : orchestrateur, cockpit, nouveau | Enchaîner | souvent | visible | `src/ui/DesignerPanel.cpp:1254` |

## Comptes

| Option | À quoi elle sert | Fréq. | Place | Référence |
|---|---|---|---|---|
| 5 sections : ensemble, comptes, abonnements, routage, journal | Naviguer | parfois | visible ; journal déplié | `src/ui/AccountsPanel.cpp:444` |
| Ajouter un compte | Étendre | rare | visible | `src/ui/AccountsPanel.cpp:726` |
| Carte : modifier, tester, mesurer, actif | Gérer | parfois | visible (actif), reste dépliée | `src/ui/AccountsPanel.cpp:695` |
| Fiche : nom, clé, adresse, format | Brancher | rare | dépliée | `src/ui/AccountsPanel.cpp:797` |
| Fiche : formule, budget mensuel, prix, abonnement payeur | Compter | rare | dépliée | `src/ui/AccountsPanel.cpp:854` |
| Fiche : modèles par niveau, découverte, limites, priorité, note | Réglage fin | rare | dépliée (avancé) | `src/ui/AccountsPanel.cpp:909` |
| Fiche : supprimer le compte ou la clé | Retirer | rare | dépliée, avec confirmation | `src/ui/AccountsPanel.cpp:1011` |
| Abonnements : ajouter, prix, devise, période, échéance, état | Tenir ses frais | rare | dépliée | `src/ui/AccountsPanel.cpp:1050` |
| Routage : politique, réserve, plafond Claude | Qui fait quoi | rare | Config. | `src/ui/AccountsPanel.cpp:1216` |

## Configuration

| Option | À quoi elle sert | Fréq. | Place | Référence |
|---|---|---|---|---|
| Liste des 8 sections | Naviguer | parfois | visible, avec recherche | `src/ui/ConfigPanel.cpp:562` |
| Modèle : cartes, effort, style | Choisir | parfois | visible | `src/ui/ConfigPanel.cpp:204` |
| Modèle : version précise, identifiant, secours | Cas particuliers | rare | dépliée | `src/ui/ConfigPanel.cpp:296` |
| Mode : cartes d'autorisation, modes extrêmes | Sécurité | parfois | visible ; extrêmes dépliés | `src/ui/ConfigPanel.cpp:350` |
| Outils : disponibles, règles | Restreindre | rare | dépliée | `src/ui/ConfigPanel.cpp:693` |
| Instructions : mode, texte, modèles de consignes, mémoire | Consignes durables | parfois | visible (texte) | `src/ui/ConfigPanel.cpp:807` |
| Avancé : dossiers, budget, options de ligne de commande | Expert | rare | dépliée | `src/ui/ConfigPanel.cpp:885` |
| Appliquer, annuler, enregistrer comme défaut | Valider | parfois | visible quand modifié | `src/ui/ConfigPanel.cpp:637` |
| Général : exécutable, clé API | Installation | rare | dépliée | `src/ui/ConfigPanel.cpp:948` |
| Général : dossiers, récap, enregistrement, réinitialisation | Comportement | rare | dépliée | `src/ui/ConfigPanel.cpp:999` |
| Performances : énergie (secteur, batterie) | Autonomie | rare | visible dans la section | `src/ui/ConfigPanel.cpp:404` |
| Performances : images/s, animations, pilote graphique | Réglage fin | rare | dépliée | `src/ui/ConfigPanel.cpp:1144` |
| Apparence : thème, densité, taille | Confort | parfois | visible | `src/ui/ConfigPanel.cpp:1050` |
| Apparence : polices, graisse, rendu | Confort fin | rare | dépliée | `src/ui/ConfigPanel.cpp:1083` |
| Plafonds et crédit API | Borner la dépense | rare | Config. ou Comptes, un seul endroit | `src/ui/BillingPanel.cpp:233` |
