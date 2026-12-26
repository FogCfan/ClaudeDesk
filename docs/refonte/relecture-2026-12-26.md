# Relecture critique de l'orchestration — 2026-12-26

Périmètre : `git diff 90e1514..18edc53` (neuf commits). Aucun code n'est modifié ici : ce document liste des défauts à
corriger. Lignes données pour `18edc53`.

Bilan : **14 défauts prouvés par un test rouge** (2 hauts, 6 moyens, 6 bas), 9 soupçons.
Suite existante au même moment : 543 cas, 8448 vérifications, 0 échec (preset `mac-debug`).

Gravité : **haute** = l'orchestration reste bloquée ou dépense sans borne ; **moyenne** = information fausse, tours
gaspillés, accord trop large ; **basse** = gêne limitée ou cas rare.

## Défauts prouvés

| N° | Gravité | Défaut | Où | Correction proposée |
|---|---|---|---|---|
| D1 ✅ corrigé | Haute | Le processus meurt alors qu'un message est en file : la conversation reste « occupée » pour toujours. | `src/claude/ClaudeSession.cpp:326-360` (`update`), `src/ui/OrchestratorPanel.cpp:320` | Dans la branche « processus arrêté » d'`update`, remettre à zéro `queuedMessages`, `midTurn_` et `lifecycleSeen_`, comme `stop()`. |
| D2 ✅ corrigé | Haute | Une demande d'accès impossible, répétée pendant qu'un agent travaille, relance le cerveau sans fin. | `src/claude/Orchestrator.cpp:5646` et `7518` | Ne remettre `nudges_` à zéro que si une demande attend l'humain ; sinon garder les réponses pour le prochain compte rendu. Appliquer aussi budget et étapes à l'envoi de la ligne 7518. |
| D3 ✅ corrigé | Moyenne | `@@ATTENDRE` est refusé alors qu'une demande de lecture attend l'humain : relances, puis question « ne donne plus de consignes ». | `src/claude/Orchestrator.cpp:5603` et `5643` | Admettre une réponse sans délégation dès que `access.hasPending()`, même si la demande date d'une réponse précédente. |
| D4 ✅ corrigé | Moyenne | Erreur définitive de `gh` (option inconnue, 404) prise pour une coupure : « tests en cours » pendant 60 min, orchestration immobile. | `src/claude/Orchestrator.cpp:2980-3007`, attente dans `tickWorking` | Conclure `Unavailable` après quelques échecs de suite (ou à `kCiNoRunSeconds`) quand la commande répond par une erreur autre que réseau. |
| D5 ✅ corrigé | Moyenne | Une tâche qui attend le changement de dépôt n'est pas marquée « retenue » : elle bloque le compte rendu des tâches finies. | `src/claude/Orchestrator.cpp:6295` | Utiliser `hold(t, …)` au lieu d'écrire `waitReason` seul. |
| D6 ✅ corrigé | Moyenne | Preuves mal jugées : « aucun échec, ctest 502/502 » refusé, « tests non lancés » accepté. | `src/claude/Orchestrator.cpp:1117-1122` (`bodyIsProof`) | Ne rejeter sur le premier mot que sans chiffre ni commande ensuite ; rejeter « non lancé », « pas été lancé » quand aucun chiffre ne suit. |
| D7 ✅ corrigé | Moyenne | Un dossier accordé puis remplacé par un lien symbolique reste transmis au CLI, y compris après un redémarrage. | `src/claude/AccessRequests.cpp:223` (`dirs`), `readRules` | Revérifier `realPath(path) == path` et le type avant chaque transmission ; sinon retirer l'accord et le dire. |
| D8 ✅ corrigé | Moyenne | Exécutions en ligne toutes « ignorées » : affichées « ✓ Tests en ligne réussis ». | `src/claude/Orchestrator.cpp:3001` | Exiger au moins un `success` ; sinon conclure `NoRuns` (« pas de tests en ligne »). |
| D9 ✅ corrigé | Basse | Réseau coupé entre l'envoi et la relecture : « échec, serveur injoignable » alors que la version est en ligne. | `src/claude/Orchestrator.cpp:2833` | Si `push` a réussi et que seul `ls-remote` échoue, le dire (« envoyée, non confirmée ») et relire plus tard. |
| D10 ✅ corrigé | Basse | Dépôt réglé : consignes et règles du cerveau changent quand un distant GitHub apparaît (première publication) ; cache réécrit en cours d'orchestration. | `src/claude/Orchestrator.cpp:1234` (`githubRepo`), `brainPrompt`, `brainAllowRules` | Figer le dépôt GitHub au départ de l'orchestration (valeur enregistrée), relu seulement au lancement ou au changement de réglage. |
| D11 ✅ corrigé | Basse | Dépôt réglé sur un worktree (`.git` est un fichier) : « Aucun dépôt GitHub distant connu », `gh` retiré des règles. | `src/claude/Orchestrator.cpp:1239` | Suivre `gitdir:` puis `commondir` pour trouver le `config` commun. |
| D12 ✅ corrigé | Basse | Toute orchestration terminée rechargée rouvre la conversation du cerveau ; si elle a disparu, nouvel essai à chaque image. | `src/claude/AccessRequests.cpp:296`, `src/claude/Orchestrator.cpp:5541` | Ne marquer `dirty` à la relecture que s'il existe un accord ou une règle déjà transmise, et le baisser après un échec d'ouverture. |
| D13 ✅ corrigé | Basse | `@@ACCES` non reconnu par le découpage d'affichage : la directive brute apparaît dans la discussion. | `src/claude/Orchestrator.cpp:1425-1433` | Ajouter un segment `Access` et sa carte, comme pour `@@CONSIGNE`. |
| D14 ✅ corrigé | Basse | Consignes contradictoires au cerveau : trop grosse « au-delà de 150 k » et, plus bas, « au-delà de ~100 k ». | `src/claude/Orchestrator.cpp:3663` et `3680` | Aligner la seconde phrase sur la première (viser 100 k, redécouper au-delà de 150 k). |

Même boucle que D2, trouvée et corrigée pour quatre autres réponses répétées : aucune tâche recevable (agent inconnu,
tâche locale mal formée), `@@INTERROMPRE` sans rien à interrompre, `@@POUSSER` sans effet, proposition d'agent écartée
d'office. À la troisième de suite, l'utilisateur est consulté. `@@CONSIGNE` seule et la question pendant « ne pas
déranger » étaient déjà bornées.

### Scénarios

- **D1** — Départ : un agent travaille, un outil tourne, son contexte passe 100 k jetons. Événement : le rappel
  automatique part (`queuedMessages` = 1), puis le processus s'arrête (plantage, mémoire). Résultat : état « arrêté »
  mais `busy` vrai ; la tâche n'est jamais rendue. Un message suivant relance le processus, mais son résultat ne
  libère pas non plus la conversation. Le compteur n'était déjà pas remis à zéro avant ces commits ; le rappel
  automatique rend le cas possible sans aucun geste de l'utilisateur.
- **D2** — Départ : un agent travaille. Événement : le cerveau demande un chemin relatif, introuvable, déjà lisible ou
  déjà refusé, et recommence à chaque réponse. Résultat mesuré : 27 tours du cerveau en 25 passages avec « 3 étapes au
  plus », sans arrêt. Sans agent au travail, le garde-fou des trois relances fonctionne.
- **D3** — Départ : une demande de lecture et une délégation dans la même réponse. Événement : l'agent finit, le compte
  rendu part, le cerveau répond `@@ATTENDRE`. Résultat : « plus aucun agent ne travaille, @@ATTENDRE n'attendrait
  rien », deux tours perdus, puis une question inutile à l'humain en plus de la demande de lecture.
- **D4** — Départ : version envoyée sur GitHub, le cerveau attend les tests. Événement : `gh` répond « unknown flag:
  --commit » ou « HTTP 404 ». Résultat : toujours « en cours » après 50 min simulées, aucun message au cerveau.
- **D5** — Départ : 01 et 02 travaillent, 03 suit 01 (`apres=01`), le dossier du dépôt est modifié. Événement : 01
  finit. Résultat : 03 attend la fin de 02, et le compte rendu de 01 aussi. Témoin vert : sans changement de dossier,
  03 part. Cause : la mise en attente du 2026-12-26 (dépôt par projet) n'a pas repris le marquage `held` ajouté juste
  avant. Pas de blocage définitif : tout repart quand 02 finit.
- **D7** — Le test montre que le chemin est encore transmis ; ce que le CLI en fait ensuite n'a pas été essayé.
- **D9** — Sans risque pour le dépôt (« Réessayer » renvoie la même version), mais l'état affiché est faux.
- **D10** — Une réécriture du cache par apparition ou changement de distant, pas à chaque tour.

## Tests rouges

À ajouter à la fin de `tests/test_orchestrator.cpp` (ils utilisent ses outils : `FakeHost`, `PubRepo`, `GhRunner`,
`AccessDirs`). Exécutés le 2026-12-26, tous rouges sur `18edc53`, puis retirés.
Commande : `build/mac-debug/desk_tests -tc='relecture*'`.

### D1

```cpp
TEST_CASE("relecture D1 : processus mort avec un message en file, la conversation redevient libre") {
#ifndef _WIN32
    const fs::path dir = fs::temp_directory_path() / ("desk_relecture_" + util::newUuid());
    fs::create_directories(dir);
    const fs::path cli = dir / "claude";
    util::writeFileAtomic(cli, R"SH(#!/bin/sh
echo '{"type":"system","subtype":"init","session_id":"sid"}'
echo '{"type":"command_lifecycle","command_uuid":"premier","state":"started"}'
echo '{"type":"assistant","message":{"id":"m1","role":"assistant","content":[{"type":"tool_use","id":"t1","name":"Bash","input":{"command":"sleep 9"}}]},"parent_tool_use_id":null}'
while [ ! -f "$0.stop" ]; do sleep 0.05; done
exit 1
)SH");
    fs::permissions(cli, fs::perms::owner_all);
    ClaudeSession s;
    s.claudeExe = cli.string();
    s.cwd = dir.string();
    s.promptDir = dir.string();
    s.send("travaille");
    auto wait = [&](auto done) {
        for (int i = 0; i < 400 && !done(); ++i) {
            s.update(i * 0.01);
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return done();
    };
    REQUIRE(wait([&] { return s.toolRunning(); }));
    REQUIRE(s.steer("rappel"));
    util::writeFileAtomic(dir / "claude.stop", "x");
    REQUIRE(wait([&] { return s.state == SessionState::Stopped; }));
    CHECK(s.queuedMessages == 0);  // l'hôte dit « occupée » tant qu'il en reste
    CHECK(s.pendingMessages().empty());
    // Tour suivant, relancé après la panne : son résultat doit le terminer.
    s.state = SessionState::Busy;
    s.handleLine(R"({"type":"result","subtype":"success","is_error":false,"session_id":"sid","usage":{}})");
    CHECK(s.state == SessionState::Idle);
    fs::remove_all(dir);
#endif
}
```

### D2

```cpp
TEST_CASE("relecture D2 : accès impossible redemandé pendant qu'un agent travaille, pas de boucle") {
    AccessDirs f;
    FakeHost h;
    h.projDir = f.str(f.project);
    Orchestrator o;
    o.settings.objective = "Bilan";
    o.settings.maxCycles = 3;
    REQUIRE(o.start(h));
    h.answer("brain", "@@DELEGUER 02\nInstalle.\n@@FIN");
    o.tick(h);
    REQUIRE(o.tasksInFlight() == 1);
    h.answer("brain", ask("relatif.md"));
    for (int i = 0; i < 25; ++i) {
        o.tick(h);
        o.tick(h);
        if (h.convs["brain"].st.busy) h.answer("brain", ask("relatif.md"));
    }
    INFO("tours du cerveau : ", h.convs["brain"].st.turns, " coût ", o.brainSpentUsd);
    CHECK(h.convs["brain"].st.turns < 10);
}
```

### D3

```cpp
TEST_CASE("relecture D3 : @@ATTENDRE admis tant qu'une demande de lecture attend l'humain") {
    AccessDirs f;
    FakeHost h;
    h.projDir = f.str(f.project);
    Orchestrator o;
    o.settings.objective = "Bilan";
    REQUIRE(o.start(h));
    h.answer("brain", ask(f.str(f.outside / "rapport.md")) + "@@DELEGUER 02\nInstalle.\n@@FIN");
    o.tick(h);
    h.answer("conv:02 Build", "**Fait** : installé. **Vérifié** : 3/3.");
    o.tick(h);
    REQUIRE(h.convs["brain"].received.size() == 2);  // le compte rendu
    REQUIRE(o.access.hasPending());
    for (int i = 0; i < 4 && h.convs["brain"].st.busy; ++i) {
        h.answer("brain", "J'attends votre accord de lecture.\n@@ATTENDRE\n@@FIN");
        o.tick(h);
        o.tick(h);
    }
    INFO(util::truncateUtf8(h.convs["brain"].received.back(), 200));
    CHECK(h.convs["brain"].received.size() == 2);
    CHECK(o.state == OrchState::Working);
}
```

### D4

```cpp
TEST_CASE("relecture D4 : erreur définitive de gh, le suivi ne tourne pas une heure") {
    for (const char* error : {"unknown flag: --commit", "failed to get runs: HTTP 404: Not Found"}) {
        CAPTURE(error);
        PubRepo repo("ci_404");
        asGitHub(repo);
        repo.commit("a.txt", "a\n", "a");
        GhRunner gh;
        gh.reply(error, 1);
        FakeHost h;
        Orchestrator o;
        startGh(repo, h, o, gh, "@@POUSSER\nLe travail\n@@FIN");
        REQUIRE(tickUntil(o, h, [&] { return h.convs["brain"].received.size() == 2; }));
        h.answer("brain", "@@ATTENDRE");
        for (int i = 0; i < 300; ++i) h.t += 10, o.tick(h);  // 50 minutes
        CHECK(o.publishRequest().ci.state != CiState::Watching);
        CHECK(h.convs["brain"].received.size() > 2);  // l'orchestration n'est pas immobilisée
    }
}
```

### D5

```cpp
TEST_CASE("relecture D5 : compte rendu retenu par une tâche qui attend le changement de dépôt") {
    PubRepo repo("change");
    FakeHost h;
    h.git = &repo.runner;
    h.projDir = repo.root.generic_string();
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.repoDir = "projet";
    o.settings.maxParallel = 3;
    o.settings.isolation.enabled = true;
    o.settings.isolation.verifyCommand = "exit 0";
    REQUIRE(o.start(h));
    h.answer("brain", "@@DELEGUER 01\na\n@@FIN\n@@DELEGUER 02\nb\n@@FIN\n@@DELEGUER 03 | apres=01\nc\n@@FIN");
    REQUIRE(spin(o, h, [&] {
        return h.convs["conv:01 Modèle"].received.size() == 1 && h.convs["conv:02 Build"].received.size() == 1;
    }));
    o.settings.repoDir = "autre";
    h.answer("conv:01 Modèle", "**Fait** : A. **Vérifié** : 3/3.");
    REQUIRE(spin(o, h, [&] { return o.tasks[0].done; }));
    for (int i = 0; i < 100; ++i) h.t += 1, o.tick(h);
    INFO(o.tasks[2].waitReason);
    CHECK(h.convs["brain"].received.size() == 2);
}
```

### D6

```cpp
TEST_CASE("relecture D6 : preuves refusées ou admises à tort") {
    CHECK(reportHasProof("**Fait** : x\n**Vérifié** : aucun échec, ctest 502/502."));
    CHECK(reportHasProof("**Fait** : x\n**Vérifié** : non-régression passée, 45/45 cas."));
    CHECK(reportHasProof("**Fait** : x\n**Vérifié** : rien de cassé, `ctest` : 502 cas, 0 échec."));
    CHECK_FALSE(reportHasProof("**Fait** : x\n**Vérifié** : tests non lancés, faute de temps."));
    CHECK_FALSE(reportHasProof("**Fait** : x\n**Vérifié** : le build n'a pas été lancé."));
}
```

### D7

```cpp
TEST_CASE("relecture D7 : dossier accordé puis remplacé par un lien, l'accord ne suit pas") {
    AccessDirs f;
    fs::create_directories(f.base / "prive");
    AccessBook b;
    REQUIRE(b.request({f.str(f.outside / "annexes"), "x"}, {}, "/nulle/part"));
    REQUIRE(b.decide(1, AccessState::Always));
    REQUIRE(b.dirs().size() == 1);
    fs::remove_all(f.outside / "annexes");
    fs::create_directory_symlink(f.base / "prive", f.outside / "annexes");
    AccessBook again;
    again.fromJson(b.toJson());
    CHECK(b.dirs().empty());
    CHECK(again.dirs().empty());
}
```

### D8

```cpp
TEST_CASE("relecture D8 : exécutions toutes ignorées, ce n'est pas un succès des tests") {
    PubRepo repo("ci_ignore");
    asGitHub(repo);
    repo.commit("a.txt", "a\n", "a");
    GhRunner gh;
    gh.reply(R"([{"name":"Tests","status":"completed","conclusion":"skipped","url":"https://github.com/exemple/projet/actions/runs/1"}])");
    FakeHost h;
    Orchestrator o;
    startGh(repo, h, o, gh, "@@POUSSER\nLe travail\n@@FIN");
    REQUIRE(watchCi(o, h));
    CHECK(o.publishRequest().ci.state != CiState::Success);
}
```

### D9

```cpp
struct CutAfterPush : GhRunner {
    bool cut = false;
    int startWithEnv(const std::string& exe, const std::vector<std::string>& args, const std::string& cwd, int timeout,
                     const std::vector<EnvOverride>& env) override {
        if (std::find(args.begin(), args.end(), "ls-remote") != args.end() && util::startsWith(args.back(), "refs/heads/")) {
            cut = true;
            fake[next].exitCode = 128;
            fake[next].output = "fatal: unable to access: Could not resolve host: github.com";
            return next++;
        }
        return GhRunner::startWithEnv(exe, args, cwd, timeout, env);
    }
};

TEST_CASE("relecture D9 : réseau coupé juste après l'envoi, le message ne dit pas que rien n'est parti") {
    PubRepo repo("coupure");
    asGitHub(repo);
    const std::string sha = repo.commit("a.txt", "a\n", "a");
    CutAfterPush gh;
    FakeHost h;
    Orchestrator o;
    startGh(repo, h, o, gh, "@@POUSSER\nLe travail\n@@FIN");
    const PublishRequest& p = o.publishRequest();
    REQUIRE(repo.remoteHead() == sha);  // le commit est bien en ligne
    REQUIRE(gh.cut);
    INFO((int)p.state, " ", p.message);
    CHECK_FALSE((p.state == PublishState::Failed && p.message.find("envoy") == std::string::npos));
}
```

### D10

```cpp
TEST_CASE("relecture D10 : dépôt réglé, les consignes ne changent pas quand un distant apparaît") {
    PubRepo repo("distant_neuf", false);
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.repoDir = "projet";
    const std::string root = repo.root.generic_string();
    const std::string prompt = o.brainPrompt(root);
    const auto rules = o.brainAllowRules(root);
    repo.git({"remote", "add", "origin", "https://github.com/exemple/projet.git"});  // ce que fait la première publication
    const bool samePrompt = o.brainPrompt(root) == prompt, sameRules = o.brainAllowRules(root) == rules;
    CHECK(samePrompt);
    CHECK(sameRules);
}
```

### D11

```cpp
TEST_CASE("relecture D11 : dépôt réglé sur un worktree, le distant GitHub est reconnu") {
    PubRepo repo("worktree");
    asGitHub(repo);
    repo.git({"worktree", "add", "-b", "autre", (repo.root / "copie").string()});
    REQUIRE(fs::is_regular_file(repo.root / "copie" / ".git"));
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.repoDir = "copie";
    const std::string p = o.brainPrompt(repo.root.generic_string());
    CHECK(p.find("Aucun dépôt GitHub distant connu") == std::string::npos);
}
```

### D12

```cpp
TEST_CASE("relecture D12 : orchestration terminée et rechargée, la conversation du cerveau n'est pas rouverte") {
    struct Counting : FakeHost {
        int opened = 0;
        bool exists = true;
        bool ensureOpen(const std::string& id) override { return ++opened, exists && FakeHost::ensureOpen(id); }
    };
    Counting h;
    Orchestrator o;
    o.settings.objective = "x";
    REQUIRE(o.start(h));
    h.answer("brain", "@@TERMINE\nFait.\n@@FIN");
    o.tick(h);
    REQUIRE(o.state == OrchState::Finished);
    for (bool exists : {true, false}) {
        CAPTURE(exists);
        Orchestrator back;
        back.fromJson(o.toJson());
        h.opened = 0;
        h.exists = exists;
        for (int i = 0; i < 50; ++i) back.tick(h);
        CHECK(h.opened == 0);
    }
}
```

### D13

```cpp
TEST_CASE("relecture D13 : @@ACCES et @@POUSSER reconnus à l'affichage comme les autres directives") {
    const auto acces = splitDirectiveSegments("Bonjour.\n@@ACCES /tmp/x\nRaison.\n@@FIN");
    for (auto& s : acces) CHECK(s.body.find("@@ACCES") == std::string::npos);
}
```

### D14

```cpp
TEST_CASE("relecture D14 : consignes du cerveau, un seul seuil pour une tâche trop grosse") {
    Orchestrator o;
    o.settings.objective = "x";
    const std::string p = o.brainPrompt({});
    const bool both = p.find("au-delà de 150 k, elle est trop grosse") != std::string::npos &&
                      p.find("au-delà de ~100 k jetons était trop large") != std::string::npos;
    CHECK_FALSE(both);
}
```

## Soupçons (non démontrés)

1. **Rappel annulé, compteur non rendu** — `ClaudeSession::interrupt` envoie `cancel_async_message` et compte sur un
   `command_lifecycle` « cancelled » pour baisser `queuedMessages`. Si le CLI ne répond que par `control_response`,
   la conversation resterait occupée après une interruption. À vérifier avec le vrai CLI (2.1.358 ici).
2. **Succès annoncé trop tôt** — le premier relevé part dès l'envoi : si toutes les exécutions listées sont finies, le
   suivi conclut, même si une autre est créée ensuite (workflow déclenché par `workflow_run`, création tardive).
   Piste : deux relevés identiques avant de conclure.
3. **Consigne perdue pendant la saisie** — `src/ui/OrchestratorPanel.cpp:2687-2692` : le texte du champ remplace la liste à
   la sortie. Une `@@CONSIGNE` notée pendant la saisie serait effacée, et jamais relue (`rulesSeen_`). Lu, non exécuté.
4. **Cerveau autorisé à écrire** — hors lecture seule, `denyEditRules` interdit Edit dans les dossiers accordés, mais
   rien n'interdit une écriture par Bash (`cp`, redirection). Dépend du mode de permission et du CLI.
5. **Windows, dossier personnel accentué** — `userHome()` lit `USERPROFILE` avec `getenv` (page de code du système) et
   le traite comme de l'UTF-8 : avec un nom accentué, l'avertissement « dossier personnel » pourrait manquer.
6. **Windows, casse et chemins réseau** — `within` compare en respectant la casse. Si `canonical` ne rend pas la casse
   réelle, un refus serait redemandé et un avertissement manquerait. `readRule` d'un chemin `\\serveur\…` donne
   `Read(///serveur/…)`, forme non vérifiée. Sur Mac, le cas de la casse a été essayé : correct.
7. **Plusieurs distants** — le cerveau reçoit `-R` d'« origin », alors que l'envoi suit le distant de la branche : pour
   un fork, `gh run list` pourrait regarder un autre dépôt que celui où la version est partie.
8. **Avertissement de taille sur une conversation déjà chargée** — « tâche trop grosse » se fonde sur le contexte total,
   pas sur ce que la tâche a ajouté. Trompeur seulement si l'allègement automatique (100 k) est coupé.
9. **CI et consigne de publication** — les consignes invitent encore à lire `gh run list` après un envoi, alors que le
   message d'envoi demande de ne pas surveiller les tests. Tours inutiles possibles.

## Rien trouvé

- **Fusions** : diffs des neuf commits lus dans l'ordre, sans code perdu ni doublé. Reste un commentaire séparé de sa
  fonction (`overloaded`, vers la ligne 1735) et l'oubli décrit en D5.
- **Demandes d'accès** : `..`, liens présents au moment de la demande, chemin relatif, cible changée avant l'accord,
  fin d'objectif et relecture du fichier enregistré se comportent comme prévu.
- **État enregistré** : anciens fichiers relus avec des valeurs par défaut sûres ; envoi interrompu par la fermeture
  annoncé comme échec réessayable, préparation refaite.
- **Cache** : heure, consignes permanentes, accords et état de la publication restent dans les messages, jamais dans
  les consignes système. Seule exception trouvée : D10.

## Non relu

- Interface : `Dashboard.cpp`, `FeedPage.cpp`, `DashSaved.cpp`, réglage « Dossier du dépôt » dans `OrchestratorPanel.cpp`.
- `SuperAgents.cpp` et `StopAgents.cpp` : seuls les appels modifiés, vus dans les diffs.
- Pertinence des tests ajoutés par ces commits.
- Windows : lecture seulement, `outils/verif_windows.py` non lancé. Aucun essai avec le vrai CLI ni le vrai GitHub.
