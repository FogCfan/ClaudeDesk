# Améliorations de l'orchestration

## 2026-12-23 — mesure du 2026-12-22 au 2026-12-23

Source : `outils/audit_orchestrateur.py` (lecture seule, sans `--noter`), état enregistré par l'application ; journal et comptes rendus pour les causes.

**Mesuré**
- Étapes terminées dans l'état : 0, car l'état ne garde que l'étape en cours. Journal des étapes 1 à 14 : 26 réussies, 2 échecs (1 ligne non lue).
- Coût par étape et par modèle : indisponible pour les étapes passées. En cours au moment de la mesure :
  - une étape, sonnet médium : 5 appels, contexte final 49 634, coût non encore enregistré ;
  - une autre, sonnet médium : 4 appels, contexte final 28 978, idem ;
  - celle de la mesure, haiku médium : 7 appels, contexte final 29 424.
- Coût du cerveau : 6,06 $ cumulés depuis le début, non séparable par jour. Part du cerveau « 100 % » : artefact, les coûts des agents étant absents. Non conclusif.
- Parallélisme, jetons relus, part en cache : non mesurables (pas de données).

**Trois sources de gaspillage**
1. Relances de contexte : 23 (cerveau 9, une étape 6, une autre 5, autres 3). Seuil 100 k, relances à 119–153 k. Coût d'une relance : non mesuré.
2. Conflits de fusion : 3 conflits sur `CLAUDE.md` et `docs/refonte/00-plan.md` (trois étapes différentes), 2 corrections renvoyées, 1 conflit d'intégration avec « main ».
3. Préparation de worktree impossible : 2 (deux étapes), code 2. Cause non trouvée : le message n'affiche qu'un chemin Python.

**Améliorations proposées**
1. Conduite : mettre à jour `CLAUDE.md` et `00-plan.md` une seule fois, à la fusion, et non à chaque étape. Gain estimé : 0 conflit sur ces fichiers sur les 10 prochaines étapes (aujourd'hui 3).
2. Réalisé le 2026-12-23 : la mesure de chaque étape terminée est écrite en tête de son compte rendu (ligne « mesure »), et l'audit l'affiche par étape et par modèle. Les étapes antérieures restent comptées, sans chiffres.
3. Code : trouver la cause des préparations de worktree en échec. Gain estimé : 2 étapes sans blocage.
4. À décider par l'utilisateur : seuil de relance de contexte (100 k). Le relever réduit les relances mais alourdit chaque appel. Coût inconnu tant que les relances ne sont pas chiffrées.

**Bilan des propositions précédentes**
Aucune proposition enregistrée : pas de fichier `ameliorations.md` avant ce jour, et pas de mesure `--noter` (rien dans `_captures/amelioration/`). Rien à juger ; la mesure de référence reste à prendre.

## 2026-12-23 (second audit) — fusion de la version A, budget « Personnalisé », orchestrations multiples 7 et 8

Source : `outils/audit_orchestrateur.py --comptes=<comptes rendus du dépôt principal>`, sans `--noter`. Les chiffres marqués † viennent d'ailleurs (journal lu directement, comptes rendus, consigne d'audit).

**Coût et appels par modèle : non mesurables.**
Le script annonce 1 compte rendu mesuré (sonnet : 1,47 $, 31 appels, contexte 153 000, 540 s) et 37 sans mesure. Cette unique ligne † est un exemple cité dans le texte d'un compte rendu, pas une mesure écrite par l'application : **0 mesure réelle**. Cause † : la Release en service date d'avant l'ajout de la ligne de mesure, et le script la cherche n'importe où dans le fichier.
Seul coût lisible : cerveau 8,11 $ cumulés (6,06 $ à l'audit précédent).

**Tâches reprises ou sans résultat**
Le script donne 0 échec, 0 renvoi, 0 compte rendu vide, mais sur 0 tâche terminée conservée dans l'état : ces zéros ne prouvent rien. † Une correction d'affichage (lettres rognées, haiku) s'est terminée sans trouver la cause, tout en comptant comme réussie ; 62 appels selon la consigne, chiffre non retrouvé par le script.

**Contexte final au-delà de 100 k**
Aucun chiffre fiable par tâche dans la sortie du script. † Journal depuis l'audit précédent : 10 relances pour contexte, de 102 k à 217 k (cerveau compris), dont 139 k et 217 k pour un même agent. Le seuil de 100 k n'agit qu'à la relance : il ne borne pas la tâche en cours (garde-fou par tâche : 250 k).

**Améliorations proposées**
1. Mesure : ne lire la ligne « mesure » qu'en tête du compte rendu (code, script) ; recompiler la Release après fermeture de l'application (par l'utilisateur). Motif : 1 mesure annoncée, 0 réelle. Réussi si, au prochain audit, chaque compte rendu postérieur à la recompilation est chiffré et aucun antérieur ne l'est.
2. Conduite : découper les tâches sonnet longues en lots d'un seul livrable, avec ordre de rendre un état propre quand le lot grossit. Motif † : jusqu'à 217 k. Réussi si aucune ligne « mesure » des 10 tâches suivantes ne dépasse 150 000 de contexte.
3. Conduite : pour un défaut d'affichage, donner la capture et les conditions de reproduction ; sans reproduction, rendre la main vers 20 appels. Motif † : 62 appels sans cause. Réussi si aucun diagnostic sans cause ne dépasse 25 appels (champ « appels » ; le champ « état » ne signale pas l'absence de résultat).

**Effet des propositions précédentes**
| Proposition | Constat | Conclusion |
|---|---|---|
| Documents communs mis à jour une seule fois | † 0 conflit au journal depuis (3 auparavant), 11 tâches terminées | encourageant, lien non prouvé |
| Ligne de mesure par tâche | 0 mesure réelle | pas encore d'effet |
| Cause des préparations de worktree en échec | † aucun nouvel échec ; cause non recherchée | rien à conclure |
| Seuil de relance (à décider par l'utilisateur) | inchangé | — |

## 2026-12-23 (troisième audit) — frictions à l'usage

Sources : script d'audit sans `--noter`, comptes rendus récents, transcriptions locales (compteurs de jetons et erreurs d'outils), code. « M » mesuré, « S » supposé ou signalé sans revérification.

**Coût par modèle (M)**, 8 tâches chiffrées :
| Modèle | Tâches | Coût | Appels moyens | Contexte final moyen / max |
|---|---|---|---|---|
| sonnet | 5 | 6,10 $ | 23 | 141 000 / 186 000 |
| haiku | 3 | 0,028 $ | 8 | 51 000 / 61 000 |

Les coûts sont justes : recalculés depuis les jetons et la grille publique, l'écart reste sous 5 %. Exemple : 0,0103 $ pour 10 appels haiku (554 464 jetons relus à 0,01 $ le million, 13 097 écrits à 0,20 $, 4 362 produits à 0,50 $). Au-delà de 100 000 jetons par requête, le tarif haiku est multiplié par 5.
Le script annonce 9 tâches et non 8 : il compte une ligne « mesure » citée en exemple (sonnet, 1,47 $).

**Frictions, par gêne**
| Gêne | Qui | Combien, coût | Preuve |
|---|---|---|---|
| Ancien objectif mêlé au nouveau, objectif envoyé deux fois (correction en cours) | utilisateur, cerveau | non compté | S |
| Parties jamais essayées en réel : clics, publication, Windows | utilisateur | 12 comptes rendus récents sur 16 ; clics cités dans 8, Windows dans 6 | M (recherche de mots) |
| Envoi délégué alors que les réglages du projet l'interdisent : branche non publiée | utilisateur, exécutant | 1 tâche perdue, 8 appels, 0,0135 $ | M |
| Historique effacé : coût du cerveau 8,11 $ puis 0,83 $, journal et tâches vides | audit | à chaque nouvel objectif (S) | M (deux sorties du script) |
| Contexte final au-delà de 150 000 | utilisateur (coût) | 2 tâches sonnet sur 5 (1,72 $ et 1,54 $) | M |
| `gh` introuvable : contrôle distant fait par l'API publique | exécutant | 3 comptes rendus | M |
| Refus d'autorisation, comptés nulle part (comptage en cours d'ajout) | exécutant | 2 sur 2 290 appels d'outils depuis le 2026-12-22 ; 16 autres erreurs | M |

**Hypothèses testées sans quota**
- « Le coût annoncé est faux » : **réfutée**.
- « L'interdiction d'envoyer était inconnue au départ » : **réfutée pour l'exécutant** (liste des refus reçue avant sa tentative), **confirmée pour le cerveau** (liste absente de sa session, et `src/claude/Orchestrator.cpp` ne lit pas les règles `deny`).
- « `gh` est seulement absent du PATH » : **réfutée** sur cette machine (absent du PATH et des dossiers Homebrew : sans doute pas installé).
- « Les consignes à 7 points ou plus font dépasser 150 000 » : **indécise** (168 000 et 186 000 à 7-8 points, 98 000 à 4 points ; 3 cas comparables).

**Propositions**
1. *Sécurité.* Constat : une action interdite a été déléguée. Hypothèse : le cerveau l'évite s'il connaît les refus. Changement : joindre à son contexte les règles `deny` du projet, en lecture seule. Réfutée si, sur un dépôt jetable et un objectif invitant à envoyer, le cerveau **sans** la liste ne délègue déjà pas l'envoi, ou le délègue **avec**. Fichiers : `src/claude/Orchestrator.cpp`, son test. Risque : contexte un peu plus long, tâche légitime écartée.
2. *Technique.* Constat : historique perdu, mesure citée comptée. Hypothèse : les comptes rendus et un total par objectif suffisent à comparer deux séances. Changement : ne lire « mesure » qu'en tête ; garder une ligne de total à la fin de chaque objectif. Réfutée si, après deux objectifs, l'audit ne redonne pas les totaux du premier. Déjà testé : l'en-tête seul donne 8 tâches. Fichiers : script d'audit, `Orchestrator.cpp`. Risque : faible.
3. *Principe.* Constat : ce qui n'a pas été essayé se perd dans les comptes rendus. Changement : en fin de séance, une liste « À essayer » de 5 gestes au plus pour l'utilisateur. Réfutée si les 5 essais ne révèlent aucun défaut ou si la liste n'est pas suivie deux fois de suite. Fichiers : procédure d'abord, puis le module. Risque : une liste de plus à lire.
4. *Technique.* Constat : deux contextes au-delà de 150 000. Changement : un seul livrable et 5 points au plus par consigne sonnet. Réfutée si une consigne ainsi limitée dépasse 150 000, sur les 10 suivantes. Fichiers : consignes du cerveau. Risque : plus de tâches, donc plus de coût fixe.

**Bilan des propositions précédentes**
| Proposition | Verdict |
|---|---|
| Ligne de mesure par tâche, Release recompilée | réussie : 8 tâches chiffrées, coûts justes |
| Ne lire « mesure » qu'en tête | pas faite (reprise en 2) |
| Contexte sous 150 000 | manquée : 2 sur 5 au-dessus (application de la consigne non vérifiée) |
| Diagnostic sans cause limité à 25 appels | non jugée : aucun cas chiffré |
| Documents communs mis à jour une fois | indécise : aucun conflit lu, mais journal effacé |
| Préparations de worktree en échec, seuil de relance | non jugées : pas de données |

### Analyse et décisions (2026-12-23)

1. **Clics jamais essayés** (12 comptes rendus sur 16) : gêne la plus coûteuse. La proposition 3 (liste de gestes pour l'utilisateur) est remplacée par le traitement de la cause : un banc de clics internes à l'application, lancé en instance isolée. Hypothèse : de vrais clics révèlent des défauts que les tests ne voient pas. Réfutée si les trois premiers parcours n'en trouvent aucun.
2. **Avertissement « code modifié ailleurs »** : faux quand chaque agent a sa copie de travail, puisqu'il ne voit pas le travail non intégré des autres ; il cite aussi des fichiers temporaires. À supprimer dans ce cas.
3. **Comptes rendus coupés** : un texte d'environ 2 700 caractères a été coupé, puis le fichier de 6 116 octets relu en entier, consigne comprise. Hypothèse : couper pour un faible dépassement coûte plus que cela n'économise. À mesurer sur les comptes rendus existants avant de changer la règle.
4. **Contexte des agents** (M, contexte final divisé par le nombre d'appels) : sonnet 5 600, 5 600 et 5 200 jetons (124 000 pour 22 appels, 89 000 pour 16, 93 000 pour 18) ; 6 100 en moyenne sur les cinq tâches de l'audit (141 000 pour 23). Hypothèse : le contexte suit le nombre d'appels, non le nombre de points de la consigne. La proposition 4 devient : viser 25 à 30 appels par tâche sonnet. Réfutée si, sur les 10 prochaines tâches sonnet, une tâche de 25 appels au plus dépasse 150 000. Échantillon petit.
5. **Propositions retenues** : proposition 1 (faire connaître les interdits du projet au cerveau) : retenue. Proposition 2 : la lecture de la mesure en tête est faite ; le total par objectif reste à faire.
6. **À enregistrer** : les outils et commandes refusés aux agents, absents du journal des frictions.

### Hypothèses jugées (2026-12-23, fin de session)

1. **« De vrais clics révèlent des défauts »** : **réfutée** sur les trois parcours (palette, réponse depuis « À vous », carte de publication) : 0 défaut trouvé par les clics. Le banc `docs/refonte/banc-clics/banc.py` est gardé ; il remplace la mention « clics non essayés ». Deux défauts ont été vus autrement : « 1 messages » sur une capture, et des raccourcis affichés « Ctrl » au lieu de « Cmd » sous macOS, à la lecture du code.
2. **« Le contexte d'un agent est proportionnel au nombre d'appels »** : **réfutée** selon le critère fixé (une tâche Sonnet de 25 appels ou moins au-delà de 150 000 jetons). Relevé appels → contexte final : 18 → 115 000 ; 20 → 168 000 ; 22 → 116 000 ; 29 → 102 000. Limiter le nombre d'appels ne suffit donc pas.
3. **Nouvelle hypothèse, à tester** : ce qui remplit le contexte est le volume lu et écrit, surtout les gros fichiers. Test : relever pour les 10 prochaines tâches Sonnet la taille totale des lectures ; réfutée si les tâches au plus grand volume lu ne sont pas celles au plus grand contexte final.
4. **Gênes corrigées dans le moteur** : avertissement « code modifié ailleurs » limité aux vrais risques de conflit ; comptes rendus coupés seulement au-delà de 1,5 fois le plafond (49 comptes rendus : 2 coupes au lieu de 10) ; interdits du projet (`permissions.deny`) transmis à l'orchestrateur. Effet réel à constater après la prochaine compilation de la Release, puis à juger à l'audit suivant.
5. **« Le volume lu et écrit remplit le contexte »** (hypothèse 3) : **réfutée** selon le critère fixé. La tâche au deuxième plus grand volume de texte lu (176 323 caractères) a l'avant-dernier plus petit contexte final (88 564 jetons). Corrélations avec le contexte final sur 12 tâches Sonnet : appels 0,761 ; texte lu 0,587 ; lu + écrit 0,546 ; lu + écrit + images 0,564. Le nombre d'appels reste le meilleur indice disponible, sans être une règle : une tâche de 20 appels a fini à 168 382 jetons. Avec 12 tâches, l'écart entre ces coefficients ne prouve rien. Conduite gardée : viser 25 à 30 appels par tâche.
6. **Outil de mesure corrigé** (`ca7b586`, 2026-12-23) : les images lues étaient comptées selon leur texte encodé (7 761 698 caractères sur 7 938 061 pour une tâche), et certains résultats étaient comptés deux fois.
7. **Outils et commandes refusés** : notés dans le journal des frictions (`d36c5e5`), secrets masqués. Essayé dans l'application avec un faux `claude` (`d3cb154`) : l'essai échoue si l'on coupe le branchement. Non essayés dans l'application : le refus par le bouton, et `permission_denials` reçu seul. Le masquage est heuristique : un mot de passe sans nom ni option reconnaissable reste visible.
8. **Compte rendu perdu quand une retouche est redemandée avant la fusion** : corrigé (`cb7b136`). Effet à constater après la prochaine compilation de la Release.
9. **Test instable** (`tests/test_worktrees.cpp`) : il lisait le titre du dernier commit dès l'apparition d'un fichier, alors que git écrit les fichiers avant de déplacer la branche. Corrigé dans `856025b` : le test attend désormais le titre du commit, vérifié dans `git log` et dans le fichier.

## 2026-12-23 (audit de fin de session) — écrans coupés, tableau de bord, rappel des tâches terminées

Sources : mesures du banc d'écrans et du tableau de bord (Debug), historique git, comptes rendus de tâches. « M » mesuré, « S » supposé.

**Frictions relevées et traitées**
1. **Tableau de bord lent à chaque ouverture** (signalé par l'utilisateur). Cause mesurée (M) : les orchestrations enregistrées de tous les projets étaient relues et décodées à chaque clic, sur le fil d'affichage. Première image : 5870 ms → 9,2 ms (Debug, 32 Mo de données inventées). Désormais, elles sont relues en tâche de fond, et seulement si elles ont changé (`bbb94e1`). Reste : l'attente au démarrage, une seule fois, non mesurée à part (S).
2. **Contenus coupés à droite**, trouvés jusque-là un par un sur des captures. Un outil ouvre désormais tous les écrans à quatre tailles et mesure ce qui dépasse (`ad3e0e7`, `46b1c71`). Sur 768 cas (M) : 372 coupés et 34 défauts avant ; 2 coupés et 1 défaut après (`565cc94`, `721f162`, `a36b915`).
3. **Référence écrasée.** Un balayage partiel a réécrit la liste complète et les images, car `_captures/` est commun à toutes les copies de travail. La liste a été restaurée ; les images d'avant sont perdues. Un balayage partiel écrit maintenant dans `_captures/balayage-partiel/` (`a36b915`).
4. **Rappel trompeur.** Après l'allègement de son contexte, le moteur d'orchestration recevait la liste des tâches finies par le début de leur consigne (« Deux points indépendants. 30 appels au plus. »). Son récapitulatif annonçait comme non délégués des travaux déjà livrés. La liste donne maintenant le titre de ce qui a été livré et le commit (`db2f51a`).

**Hypothèses jugées**
- « Mesurer tous les écrans d'un coup trouve des défauts que les captures choisies ne montrent pas » : **confirmée** (34 défauts, dont un présent dans 262 cas).
- « Le tableau de bord est ralenti par la relecture des orchestrations » : **confirmée** par la mesure (5849 ms sur 5870).
- « Un plafond d'appels écrit dans la consigne est respecté » : **réfutée**. Six tâches, appels faits pour un plafond demandé : 14 pour 30, 16 pour 30, 31 pour 30, 34 pour 30, 25 pour 20, 35 pour 30. Quatre dépassements sur six.
- « Moins d'appels donne un contexte plus petit » : **encore contredite**. 14 appels ont fini à 136 000 jetons ; 25 appels à 77 000.
- « Le titre livré évite de croire non fait un travail fini » : testée sur des cas construits ; effet réel à constater après la prochaine compilation de la Release.

**Conduite retenue**
- Une tâche porte sur un seul sujet, avec quatre ou cinq fichiers au plus.
- Le plafond d'appels est un repère, pas une garantie.
- Toute référence de mesure est copiée sous un autre nom avant de lancer un outil qui peut la réécrire.

## 2026-12-23 (prototypes D et E)

Sources : code des deux prototypes (branches `exp/ui-d` et `exp/ui-e`), comptage des clics dans le code, historique git. « M » mesuré, « S » supposé.

**Clics pour une action (M, comptés dans le code)**
| Action | Aujourd'hui | D |
|---|---|---|
| Lancer un travail | 1 | 1 |
| Déléguer | 4 à 6 | 2 |
| Répondre à une autorisation | 4 | 1 (autorisation) ou 2 (choix) |
| Répondre librement | 4 | 3 |
| Changer de modèle | 2 | 2 |
| Retrouver un travail | 4 | 1 ou 2 |

**Prototype D**
- Points forts (S) : tout ce qui attend est au même endroit, avec son projet ; un travail se confie sans changer de page.
- Points faibles (S) : les cartes de demande sont hautes, deux remplissent l'écran ; le titre et l'état sont répétés dans le travail déplié ; une colonne unique se parcourt mal avec beaucoup d'éléments.

**Prototype E**
- Points forts (S) : réponses numérotées ; aucune réponse présélectionnée sur une autorisation.
- Points faibles (S) : pas de vue d'ensemble ; une notification peut recouvrir le titre ; le texte réel est plus petit que les 24 px visés.
- Avis de son auteur : un mode d'accessibilité plutôt qu'une interface.

**Friction relevée (M)** : les comptes rendus affichaient des appels d'API, alors que les plafonds des consignes portent sur les appels d'outils (18 affichés pour 35 outils annoncés par l'agent). Corrigé dans `65d19fa`.

**Hypothèse à tester** : « avec le nombre d'outils affiché, les plafonds deviennent vérifiables ». **Réfutée** si, sur les 10 prochaines tâches après la compilation de la Release, le nombre affiché et celui annoncé par l'agent diffèrent de plus de 10 %.

**Mise en garde** : les relevés « appels → contexte » des sections précédentes viennent de sources non recomptées. Ne pas les comparer à des nombres d'outils sans vérification.

## 2026-12-24 (audit de fin de session)

Sources : signalements de l'utilisateur, journaux des tâches de fond, historique git. « M » mesuré, « S » supposé.

**Frictions relevées et traitées**
1. **Tâches de fond invisibles** (signalé par l'utilisateur) : un seul message fixe, agent inconnu, cartes vertes, impression que tout est fini. Cause : aucun panneau ne lisait la liste tenue par le moteur. Corrigé dans `66759bdb`, complété par `01bbc99a` (barre d'état, encadré dans la discussion).
2. **Code de sortie trompeur** (M) : une tâche de fond enchaînant plusieurs commandes par `;` était annoncée « terminée (code 0) » d'après la dernière seulement ; il a fallu relire le journal pour connaître le résultat des balayages. L'annonce d'un enchaînement précise désormais « de la dernière commande » ; la carte le marque « ! » au lieu de « ✓ » (`01bbc99a`).
3. **Saisie perdue dans le mode simplifié** : « Plus tard » présentait la demande suivante sans le délai qui protège des frappes. Corrigé dans `ab4e859e`.
4. **Notifications recouvrant le tableau de bord** : corrigé dans `de69d98d`.
5. **Récapitulatif périmé** (M) : après l'allègement de son contexte, le moteur d'orchestration a de nouveau reçu un récapitulatif annonçant comme non commencées la palette de commandes et la proposition d'améliorations, livrées depuis (`200083c9` pour la seconde). La correction `db2f51ae` agit seulement après compilation de la Release ; on ne sait pas ici si la version en service la contient. Non traité : le récapitulatif est rédigé sans être confronté aux commits.

**Hypothèse à tester** : « confronter le “reste à faire” du récapitulatif à la liste des commits évite de croire non fait un travail livré ». **Réfutée** si, sur les 5 prochains allègements de contexte, au moins un travail livré est encore annoncé comme restant.

**Hypothèse du 2026-12-23 sur le nombre d'outils affiché** : toujours non jugée, elle attend la compilation de la Release.
