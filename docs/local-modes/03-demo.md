# Modes locaux : démonstration (B14) et banc de la voie locale

Nuit du 6 décembre 2026. Instance **isolée** (`build/debug`, `--data-dir` / `--workspace` temporaires), serveur local
Qwen3.8-27B (llama.cpp b13023, `C:\llm`), facturation **abonnement** (`authMode: subscription` dans le settings.json de
test, `ANTHROPIC_API_KEY` retirée des processus Claude).

## 1. Projet de démonstration

`embkit` : sous-ensemble de la spec T2 du benchmark (RingBuffer, Fixed Q16.16, LineFramer, checksum8), découpé en
modules sous `src/`. Harnais : spec, CMakeLists, 15 tests d'acceptation cachés (H01–H12, H16–H18 du bench T2, un fichier
par test, gabarit `.claudedesk/acceptance/` du Designer). Harnais validé contre l'implémentation de référence du bench :
15/15. Générateur : `make_demo.py` (dossier temporaire du travail de nuit).

## 2. Premier essai (06 h 10) : échec, deux bugs trouvés

- **Boucle pause / reprise** : en ultra low, la pause se déclenchait au plafond « visé − marge » (77 %), la reprise
  comparait au plafond habituel (80 %) ; entre les deux, pause et reprise à chaque tick (500 entrées de journal), la
  tâche de tests jamais envoyée. Corrigé (`76b0259`, test de non-régression).
- **Vérification de toute la suite** : avec une tâche par module en parallèle, chaque tâche aurait échoué tant que les
  autres modules n'étaient pas faits. Ajout du champ `tests` (regex ctest de la tâche) (`944ba6c`).
- Constat : la fenêtre de 5 h était passée de 75 % à 79 % en 30 min sans démo — l'assistant qui développe ClaudeDesk
  consomme le même forfait. Démo reportée après la réinitialisation de 10 h 10.

## 3. Démonstration ultra low (10 h 50 – 11 h 51)

```
ClaudeDesk.exe --data-dir … --workspace … --orchestrate "<objectif embkit>" --mode ultra_low --target 9 --margin 1
    --reserve 1 --horizon 2h --budget low --screenshot fin.bmp --after 5 --max-wait 7200
```

Plafond = usage mesuré au lancement (4 %) + 5 points. Préréglage « bas » : cerveau Sonnet, agents Haiku/Sonnet.

| Étape | Exécutant | Résultat |
|---|---|---|
| Interfaces + tests visibles (+ RingBuffer complet, en-tête seul) | agent « 01 Tests », Sonnet | ✓, 0,24 $ équiv. API |
| impl_checksum (impl_function) | local | ✓ 1re tentative, 49 s |
| impl_framer (impl_module) | local | ✓ 1re tentative, 5 min 33 |
| impl_fixed (impl_module) | local | ✗ ×3 : test rouge (8 min) ; contexte 32K dépassé (7 min) ; 30 échanges (29 min) |
| escalade de impl_fixed vers Haiku | — | **refusée par le pilote** : plafond atteint (8 %) |

- Pilote : « au-dessus de la courbe (5 % > 4 %) : local seulement » dès le départ, puis « plafond atteint : local
  seulement, puis attente de la réinitialisation » ; pause propre de l'orchestration à 9 %, sans boucle.
- **État final vérifié (CMake)** : build sans avertissement ; tests visibles 3/4 ; **tests cachés 13/15** (restent
  H11/H12, `Fixed::parse`).
- **Coût Claude** : cerveau 0,05 $ + agent de tests 0,24 $ = **0,29 $ équiv. API** ; 3 tâches typées sur 3 confiées au
  local, 2 réussies, 7 tentatives locales (0 $). Une orchestration standard aurait confié les trois modules à des agents
  Claude.
- Consommation de la fenêtre : 4 % → 9 % ; la part de la démo n'est pas séparable de celle de l'assistant (même compte).

## 4. Bilan demandé au cerveau de la démo (sa propre conversation, `--resume`, 0,24 $)

Résumé de sa réponse :
- Découpage sain (tests d'abord, tâches indépendantes avec `tests`), mais **Fixed confié en un seul bloc** : il aurait
  fallu 3–4 tâches (conversions, arithmétique, `to_string`, `parse`) avec des tests nommés par fonction.
- N'aurait lancé que 2 tâches locales à la fois vu la faible marge de quota.
- Propositions : **réserver une enveloppe d'escalade** avant de lancer le local ; **estimer la taille** d'une tâche
  avant de l'envoyer au local ; **remonter les échecs locaux en cours de route** (tests rouges) pour redécouper sans
  attendre 3 tentatives ; à la reprise, **état des tâches** (finies / échouées / tests rouges) ; préciser que `tests`
  est une sous-chaîne.
- Suites données : consigne de découpage des modules denses (`0e8436a`) ; mise en garde sur la sous-chaîne (`8ab8c60`).
  Les trois autres sont reportées (voir §6).

## 5. Banc de la voie locale (sans quota Claude)

Même projet, 4 tâches de module, harnais (interfaces, stubs, tests visibles) écrit par Claude, implémentation par le
modèle local via le vrai assemblage de l'application (`LocalRuntime` : file GPU, vérification, tests cachés), sans
relecture. Jusqu'à 3 tentatives. `desk_tests -tc="banc de la voie*"` ; données : `C:\llm\bench\lane\results\`.

| Module | 32K, réflexion 8 000, paquet 20 000 | 64K (K q8_0 / V q4_0), réflexion 16 000, paquet 40 000 |
|---|---|---|
| checksum (impl_function) | 3/3, toutes du 1er coup, médiane 29 s | 2/2, 1er coup, médiane 71 s |
| ring (impl_module) | 3/3, 1er coup, médiane 61 s | 3/3, 1er coup, médiane 52 s |
| framer (impl_module) | 3/3, 1er coup, médiane 2 min 26 | 2/2, 1er coup, médiane 1 min 31 |
| fixed (impl_module dense) | 2/3 (2, 3✗, 2 tentatives), médiane 14 min | 2/3 (1, 3 tentatives ; la 3e passe arrêtée après 65 min), médiane 33 min |

- Les modules simples réussissent **du premier coup** dans les deux réglages (9/9 à 32K, 7/7 à 64K).
- Fixed (≈ 300 lignes de règles fines) reste le point dur : à 32K, 1 échec sur 3 ; à 64K, même taux de réussite mais
  **2 à 2,5 fois plus lent** (la réflexion plus longue est utilisée, pas mieux employée). Le 64K ne supprime que l'échec
  « contexte dépassé ».
- VRAM à 64K : 15,7 / 16,3 Go, sans débordement (PC sans jeu) ; 84 tok/s en génération.
- **Conclusion** : garder 32K pour la voie locale et **découper les modules denses** plutôt qu'agrandir le contexte.
  Le journal du banc (`local-modes/attempts.jsonl`) peut servir de calibration : impl_function ≈ 100 %, impl_module
  simple ≈ 100 %, impl_module dense ≈ 67 %.
- Incident de harnais : le premier filtre `ring` attrapait `H10_fixed_to_string` (3 passes ring invalidées, relancées
  avec `_ring`).

## 6. Suites proposées

1. **Enveloppe d'escalade** : en ultra low, ne lancer une tâche locale que si le pilote peut encore payer son escalade
   (coût appris × chaîne), sinon la garder pour plus tard ou la redécouper.
2. **Remontée des échecs locaux** au cerveau après chaque tentative ratée (tests rouges, cause : contexte, échanges),
   pour redécouper sans attendre la fin de la chaîne.
3. **Redécoupage quand le pilote bloque l'escalade** : rendre la tâche au cerveau (réserve) plutôt qu'attendre la
   réinitialisation.
4. **Mesure séparée de la consommation de l'orchestration** : le quota est celui du compte ; un assistant ou des
   conversations à côté faussent la courbe (vu ici : ~8 points/h consommés par l'assistant de développement).
