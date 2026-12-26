# Relecture critique de l'orchestration — fin, 2026-12-26

Suite de `relecture-2026-12-26-suite.md` : seulement le code ajouté depuis `b31785ab` dans `src/claude` et `src/app`.
Aucun code n'est modifié ici. Lignes données pour `ddd55e1`.

Bilan : **8 défauts** (0 haut, 2 moyens, 6 bas), chacun démontré par un essai qui échoue sur le code actuel : sept tests
`doctest` et un essai Python (D33). **Aucun défaut grave** : ni travail perdu, ni boucle sans fin, ni envoi non voulu.

Gravité : même échelle que les deux premiers documents.

## Défauts

| N° | Gravité | Où | Scénario | Correction conseillée |
|---|---|---|---|---|
| D26 | Moyenne | `src/claude/Orchestrator.cpp:6181` (`pushAdvances`) | ✅ corrigé — Un `@@POUSSER` seul et valable est compté comme « sans effet » tant qu'il est en cours d'examen et que l'équipe est au repos : au troisième écart de suite, la question « répète des directives sans effet » bloque l'orchestration, et le résultat de l'envoi accepté n'est plus transmis. | Ne compter que les demandes refusées aussitôt : `Checking` avance toujours, équipe au travail ou non. Remettre `nudges_` à zéro quand l'utilisateur accepte ou refuse l'envoi. |
| D27 | Moyenne | `src/claude/Orchestrator.cpp:3435` (`observedCostsNote`) | ✅ corrigé — Plafond commun à 60 %, usage à 59 % : le cerveau lit « Encore environ 7 à 17 tâches avant la pause », alors que la pause tombe à 60 % ; il lance un cycle qui sera coupé. | Calculer la place avec `pauseLimit("five_hour")`. Même remplacement pour « Marge faible » (lignes 3470-3471). |
| D28 | Basse | `src/claude/Orchestrator.cpp:5292` (`answerHuman`) | ✅ corrigé — L'utilisateur répond à « Que doit-il faire ? » ; au premier écart suivant, la question revient aussitôt, sans les deux relances prévues. | `nudges_ = 0` dans `answerHuman`. |
| D29 | Basse | `src/claude/Orchestrator.cpp:6734` (`dispatch`) | ✅ corrigé — Question ouverte, une tâche en file, quota atteint : la question passe en « Pause : limite d'usage » et refuse toute réponse jusqu'à la réinitialisation. Reste de D15, corrigé seulement sans tâche en file. | En `WaitingHuman`, tester `saturatedWindow` : garder les tâches en file sans changer d'état. |
| D30 | Basse | `src/claude/Orchestrator.cpp:6044` et `8102` | ✅ corrigé — Accès accordé ou refusé, puis application fermée avant l'envoi : après reprise, la réponse attend la fin d'une tâche au lieu de partir tout de suite. | Enregistrer et relire `accessDecided_`. |
| D31 | Basse | `src/claude/Worktrees.cpp:773` | ✅ corrigé — Fichier accentué réservé et modifié avec l'isolation : signalé « Hors des fichiers réservés », sous un nom illisible (`r/303/251sum/303/251.md`). | Lire les noms avec `git -c core.quotepath=false diff --cached --name-only -z`. |
| D32 | Basse | `src/claude/Orchestrator.cpp:7631` (`outsideReserveNote`) | ✅ corrigé — Dépôt réglé sur un sous-dossier, fichier réservé par son chemin depuis le projet (`projet/zones.txt`) : signalé à tort, car le commit donne `zones.txt`. | Comparer aussi le chemin précédé du dossier du dépôt réglé. |
| D33 | Basse | `outils/audit_orchestrateur.py:48` (`NOM`) | ✅ corrigé — Les comptes rendus nommés `o<départ>-c<étape>-…` ne sont pas reconnus : sans date, ils manquent dans le coût par lancement et les volumes. | Admettre le préfixe : `^(?:o\d+-)?c(\d+)-…`. |

### Précisions

- **D26** — Introduit par `5308fb20` : avant, un envoi seul remettait le compte à zéro. Vu aussi sans aucune erreur du
  cerveau : trois demandes d'envoi de suite, refusées une à une par l'utilisateur, suffisent. Avec la publication sans
  accord, personne n'est forcément là pour répondre.
- **D27** — À 60 %, l'essai témoin donne bien « limite de 5 h à 60 % (limite 60 %) ». Le mode ultra low a aussi son
  propre plafond dans `pauseLimit` ; ce cas est lu, pas essayé.
- **D28** — S'ajoute à D26 : après la réponse, chaque envoi seul rouvre la question.
- **D29** — Rien n'est perdu : la question revient après la réinitialisation. Sans tâche en file, la même question
  reste ouverte et accepte une réponse.
- **D30** — Témoin sans rechargement : la réponse part au passage suivant.
- **D31, D32** — Le signalement ne bloque rien, mais il pousse le cerveau à reprocher un écart qui n'existe pas.

## Rien trouvé

- **Fusions** : chaque ligne ajoutée par les 8 commits est encore présente ou a été retirée par un commit suivant ;
  aucune ligne doublée par erreur. Champs ajoutés tous relus, sauf `accessDecided_` (D30) ; `heldBy` et le relevé
  précédent des tests en ligne ne sont pas enregistrés, sans conséquence.
- **Enregistrement antérieur** : sans les nouveaux champs, l'orchestration reprend, et l'ancien compte rendu reste cité
  sous son nom d'origine (essai vert). Aucun nettoyage de ces fichiers n'existe dans `src` : rien ne peut effacer les anciens.
- **Consignes du cerveau** : `brainPrompt` et `brainAllowRules` identiques après un tour, un changement d'usage, « Ne pas
  déranger », un changement de branche et une relecture (essai vert). Budget, heure et file passent par les messages.
- **Titres** : lecture avec « | », guillemet jamais fermé, titre trop long.
- **D16, D17, D21** : pas de régression vue ; tests existants verts.

## Craintes non prouvées

- `tickConfirm` : si `git fetch` ne peut pas démarrer, la relecture recommence à chaque passage, sans délai ni limite.
- Tâche en vol enregistrée avant l'ajout de `contextAtSend` : « tâche trop grosse » peut encore juger tout le contexte, une fois.
- `@@INTERROMPRE` qui arrête la dernière tâche de fond : compté comme sans effet, `jobsRunning()` étant lu après l'arrêt.
- `Integrator::lane().changed` : si la tâche est arrêtée pendant son intégration, ses fichiers peuvent être attribués à la suivante.
- `commandCitesGrant` : un chemin accentué écrit en Unicode décomposé dans la commande ne serait pas reconnu.
- `costHistory` survit à un nouveau départ, alors que le texte dit « dans cette orchestration ».

## Tests rouges

À copier à la fin de `tests/test_orchestrator.cpp` (ils emploient ses outils : `PubRepo`, `IsoRepo`, `QuotaHost`,
`AccessDirs`, `repeatAnswer`).

### D26

```cpp
TEST_CASE("publication : un envoi seul mais valable ne compte pas comme une directive sans effet") {
    PubRepo repo("relance");
    repo.commit("a.txt", "a\n", "a");
    FakeHost h;
    h.git = &repo.runner;
    h.projDir = repo.work.string();
    Orchestrator o;
    o.settings.objective = "x";
    REQUIRE(o.start(h));
    for (int i = 0; i < 2; ++i) {
        h.answer("brain", "@@DELEGUER 09 Absent\nA\n@@FIN");
        o.tick(h);
        o.tick(h);
    }
    h.answer("brain", "@@POUSSER\nLa page d'accueil\n@@FIN");
    o.tick(h);
    REQUIRE(settle(o, h));
    REQUIRE(o.publishRequest().state == PublishState::Pending);
    CHECK(o.humanQuestion == "");
    CHECK(o.state == OrchState::Working);
    REQUIRE(o.publishAccept(h));
    CHECK(tickUntil(o, h, [&] { return h.convs["brain"].st.busy; }));
}
```

### D27

```cpp
TEST_CASE("prévision : tâches encore possibles comptées jusqu'au plafond commun") {
    struct CeilingHost : FakeHost {
        double commonCeiling(const std::string& w) override { return w == "five_hour" ? 0.60 : 0; }
    } h;
    h.sub = true;
    h.usage = 0.59;
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.usagePause = 0.95;
    REQUIRE(o.start(h));
    for (int i = 0; i < 4; ++i) o.ratioSamples.push_back({0.07, 2.0});
    o.costHistory["sonnet/medium"] = kCosts;
    h.answer("brain", "@@DELEGUER 01 Modèle | modele=opus effort=high\nfaire\n@@FIN");
    o.tick(h);
    h.answer("conv:01 Modèle", "**Fait** : A");
    o.tick(h);
    const std::string m = h.convs["brain"].received.back();
    const size_t at = m.find("Encore environ");
    REQUIRE(at != std::string::npos);
    CHECK(m.substr(at, 60).find("Encore environ 0 tâches") == 0);  // reste 1 %, une tâche en prend 2 à 5
}
```

### D28

```cpp
TEST_CASE("directives sans effet : le compte repart de zéro après la réponse de l'utilisateur") {
    FakeHost h;
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.maxCycles = 0;
    REQUIRE(o.start(h));
    repeatAnswer(o, h, "@@DELEGUER 09 Absent\nA\n@@FIN");
    REQUIRE(o.state == OrchState::WaitingHuman);
    REQUIRE(o.answerHuman(h, "Utilise l'agent 02."));
    h.answer("brain", "@@DELEGUER 08 Absent\nA\n@@FIN");
    o.tick(h);
    o.tick(h);
    CHECK(o.state == OrchState::Thinking);
}
```

### D29

```cpp
TEST_CASE("quota atteint avec une tâche en file : la question ouverte accepte toujours une réponse") {
    QuotaHost h;
    h.reset = 90000;
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.maxParallel = 1;
    REQUIRE(o.start(h));
    h.answer("brain", "@@DELEGUER 01 Modèle\nA\n@@FIN\n@@DELEGUER 02 Build\nB\n@@FIN\n@@HUMAIN\nQuelle couleur ?\n@@FIN");
    o.tick(h);
    REQUIRE(o.state == OrchState::WaitingHuman);
    h.usage = 0.99;
    o.tick(h);
    CHECK(o.state == OrchState::WaitingHuman);
    CHECK(o.answerHuman(h, "Bleu"));
}
```

### D30

```cpp
TEST_CASE("accès en lecture : décision prise avant un rechargement, transmise sans attendre l'équipe") {
    AccessDirs f;
    FakeHost h;
    h.projDir = f.str(f.project);
    Orchestrator o;
    o.settings.objective = "x";
    REQUIRE(o.start(h));
    h.answer("brain", "@@DELEGUER 02\nInstalle.\n@@FIN\n" + ask(f.str(f.outside / "rapport.md")));
    o.tick(h);
    REQUIRE(o.access.hasPending());
    REQUIRE(o.decideAccess(h, 1, AccessState::Refused));
    Orchestrator back;
    back.fromJson(o.toJson());
    back.resume(h);
    for (int i = 0; i < 5; ++i) back.tick(h);
    CHECK(h.convs["brain"].received.back().find("rapport.md") != std::string::npos);
}
```

### D31

```cpp
TEST_CASE("isolation : un fichier accentué réservé n'est pas annoncé hors des fichiers réservés") {
    IsoRepo repo;
    FakeHost h;
    h.projDir = util::pathToUtf8(repo.dir);
    h.git = &repo.runner;
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.isolation.enabled = true;
    o.settings.isolation.verifyCommand = "exit 0";
    REQUIRE(o.start(h));
    h.answer("brain", "@@DELEGUER 01 Modèle | fichiers=docs/**\nfaire A\n@@FIN");
    REQUIRE(spin(o, h, [&] { return h.convs["conv:01 Modèle"].received.size() == 1; }));
    const auto dir = util::pathFromUtf8(h.lastAgentCwd) / "docs";
    std::filesystem::create_directories(dir);
    util::writeFileAtomic(dir / util::pathFromUtf8("résumé.md"), "a\n");
    h.answer("conv:01 Modèle", "**Fait** : résumé");
    REQUIRE(spin(o, h, [&] { return h.convs["brain"].received.size() == 2; }));
    const std::string rep = h.convs["brain"].received[1];
    const size_t at = rep.find("Hors des fichiers réservés");
    CHECK((at == std::string::npos ? std::string() : rep.substr(at, rep.find('\n', at) - at)) == "");
}
```

### D32

```cpp
TEST_CASE("dossier du dépôt : fichier réservé par son chemin depuis le projet, aucun écart annoncé") {
    PubRepo repo("reserve");
    FakeHost h;
    h.git = &repo.runner;
    h.projDir = repo.root.generic_string();
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.repoDir = "projet";
    o.settings.isolation.enabled = true;
    o.settings.isolation.verifyCommand = "exit 0";
    REQUIRE(o.start(h));
    h.answer("brain", "@@DELEGUER 01 Modèle | fichiers=projet/zones.txt\nfaire A\n@@FIN");
    REQUIRE(spin(o, h, [&] { return h.convs["conv:01 Modèle"].received.size() == 1; }));
    util::writeFileAtomic(util::pathFromUtf8(h.lastAgentCwd) / "zones.txt", "zones\n");
    h.answer("conv:01 Modèle", "**Fait** : zones");
    REQUIRE(spin(o, h, [&] { return h.convs["brain"].received.size() == 2; }));
    CHECK(h.convs["brain"].received[1].find("Hors des fichiers réservés") == std::string::npos);
}
```

### D33

`python3 -B -I <ce fichier> outils/audit_orchestrateur.py`

```python
import importlib.util, pathlib, sys, tempfile
spec = importlib.util.spec_from_file_location("audit", sys.argv[1])
audit = importlib.util.module_from_spec(spec)
spec.loader.exec_module(audit)
with tempfile.TemporaryDirectory() as d:
    for nom in ("c3-01-modele-1700000000.md", "o1699990000-c3-01-modele-1700000000.md"):
        pathlib.Path(d, nom).write_text("# 01 Modèle — cycle 3\n", encoding="utf-8")
    dates = {r["fichier"]: r["unix"] for r in audit.comptes(d)}
assert all(dates.values()), dates
```

## Non relu

- `src/ui` (hors périmètre), dont les panneaux qui affichent ces états.
- Code propre à Windows (`realPath`, `userHome`, `jobShell`) : lu, non exécuté.
- Aucun essai dans l'application, ni avec le vrai GitHub ou le vrai CLI.
