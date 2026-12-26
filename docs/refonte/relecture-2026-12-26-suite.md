# Relecture critique de l'orchestration — suite, 2026-12-26

Suite de `relecture-2026-12-26.md` : soupçons tranchés, mode « Ne pas déranger » (`d816a67`), corrections `29753ad` et
`f9921e1`, tableau de bord, qualité des tests. Aucun code n'est modifié ici. Lignes données pour `57afeb1`.

Bilan : **11 défauts** (0 haut, 4 moyens, 7 bas) :

- 7 prouvés par un test `doctest` rouge (D15, D16, D17, D20, D21, D22, D24) ;
- 1 par un programme qui exécute les lignes du panneau (D19), 1 par un essai du vrai CLI sans quota (D23) ;
- 2 par lecture seulement, propres à Windows et **non exécutés** (D18, D25).

Des 9 soupçons, 7 sont confirmés et 2 écartés. Un groupe de 13 modifications volontaires du code passe toute la suite
sans un échec : voir « Tests trop faibles ».

Gravité : même échelle que le premier document.

## Défauts

| N° | Gravité | Défaut | Où | Correction proposée |
|---|---|---|---|---|
| D15 | Moyenne | ✅ corrigé — « Ne pas déranger » et quota atteint : la question retenue passe en « Pause : limite d'usage ». Elle n'est ni annoncée à la fin du mode, ni ouverte à une réponse avant la réinitialisation, ni signalée ensuite. | `src/claude/Orchestrator.cpp:4946` (`nudgeQuiet` appelle `usageOk`, qui change l'état) et `4922` (`tickQuiet`) | Tester le quota sans changer d'état avant de renvoyer la question. Dans `tickQuiet`, citer aussi la question quand l'état est `UsagePause`. |
| D16 | Moyenne | « Tests en ligne réussis » annoncé dès le premier relevé, alors qu'une exécution créée ensuite échoue. (Soupçon 2) | `src/claude/Orchestrator.cpp:3160` (`tickCi`) | Exiger deux relevés identiques et un délai minimal depuis l'envoi avant de conclure au succès. ✅ corrigé |
| D17 | Moyenne | Envoi non confirmé, puis un collègue envoie par-dessus : « échec » alors que la version validée est en ligne. Introduit par la correction de D9. | `src/claude/Orchestrator.cpp:3052` (`tickConfirm`) | Sha différent à la relecture : chercher si la version validée est un ancêtre (`fetch`, puis `merge-base --is-ancestor`). Sinon, garder « non confirmée » plutôt qu'« échec ». ✅ corrigé |
| D18 | Moyenne | Windows : liens symboliques et jonctions ne sont pas résolus. La demande d'accès montre le lien, pas sa cible, et le contrôle ajouté pour D7 ne voit pas un remplacement. (Soupçon 6, lecture) ✅ corrigé (non exécuté sous Windows) | `src/claude/AccessRequests.cpp:24` (`realPath`), `48`, `51` | Résoudre avec `GetFinalPathNameByHandleW`, qui rend aussi la casse réelle. À défaut, refuser tout chemin dont un élément est un lien (`util::isDirectoryLink` existe). |
| D19 | Basse | ✅ corrigé — Une `@@CONSIGNE` notée pendant que l'utilisateur modifie les consignes permanentes est effacée à la sortie du champ. (Soupçon 3) | `src/ui/OrchestratorPanel.cpp:2704` | Retenir le texte de départ ; à la sortie, rajouter les lignes apparues depuis. |
| D20 | Basse | ✅ corrigé — Mode arrêté avant l'heure : le cerveau n'en est pas averti. Sa dernière consigne reste « ne pose pas de question » jusqu'à l'heure prévue. | `src/claude/Orchestrator.cpp:4896` (`sendBrain`) | Mémoriser que la consigne a été transmise et joindre une fois « L'utilisateur est de nouveau disponible », comme pour les consignes levées. |
| D21 | Basse | Dépôt réglé et plusieurs distants : le cerveau consulte `origin`, alors que la version part sur le distant de la branche. (Soupçon 7) | `src/claude/Orchestrator.cpp:1253` (`githubRepo`) | Lire le distant de la branche courante, puis `origin` à défaut. ✅ corrigé |
| D22 | Basse | ✅ corrigé — « Tâche trop grosse » pour une tâche de 5 k jetons lancée dans une conversation déjà chargée. (Soupçon 8) | `src/claude/Orchestrator.cpp:4427` et `4516` | Noter le contexte au départ et juger la taille ajoutée. |
| D23 | Basse | Cerveau hors lecture seule : un dossier accordé « en lecture seule » peut être modifié par un script, sans question à l'utilisateur. (Soupçon 4) ✅ corrigé (consultation sur le texte de la commande, pas un verrou) | `src/claude/AccessRequests.cpp:261` (`denyEditRules`), `src/ui/OrchestratorPanel.cpp:644` (`autoApproveAgents`) | Ne pas autoriser d'office une commande Bash du cerveau qui cite un chemin accordé, ou retirer la promesse de la carte dans ce mode. |
| D24 | Basse | Orchestration en pause avec une lecture demandée : le tableau de bord dit « Attend votre accord de lecture » et cache la pause. Donner l'accord ne la relance pas. ✅ corrigé | `src/app/DashSaved.cpp:49` et `59`, `src/ui/Dashboard.cpp:280` | Employer `awaitsAccess()`, comme la barre d'état et la page Orchestrateur, ou garder la pause dans le texte. |
| D25 | Basse | Windows, nom d'utilisateur accentué : l'avertissement « dossier personnel » peut manquer. (Soupçon 5, lecture) ✅ corrigé (non exécuté sous Windows) | `src/claude/AccessRequests.cpp:70` (`userHome`) | Lire par `_wgetenv` et `util::narrow`, comme dans `src/util/Paths.cpp:42`. |

### Scénarios

- **D15** — Départ : mode actif jusqu'à 8 h, usage à 99 %, réinitialisation à 9 h. Événement : le cerveau pose une
  question, sans agent au travail. Résultat : état `UsagePause` ; à 8 h, aucune notification et réponse refusée ; à 9 h,
  la question revient sans être signalée. Sans le mode, la même question reste ouverte et accepte une réponse.
- **D16** — Départ : version envoyée. Événement : seul « Lint », déjà réussi, est listé ; les vrais tests apparaissent
  ensuite et échouent. Résultat : succès conclu 0 s après l'envoi (horloge simulée), échec jamais vu.
- **D17** — Départ : l'envoi réussit, la relecture échoue (réseau). Événement : un collègue envoie un commit par-dessus
  avant la nouvelle relecture. Résultat : « Après l'envoi, la branche « main » en ligne n'est pas à la version validée ».
- **D18** — Dans la bibliothèque standard de GCC 15 (`ops-common.h`), `lstat` sous Windows porte la note « symlinks not
  currently supported » et appelle `stat`. `fs::canonical` y parcourt donc le chemin sans suivre de lien ni corriger la
  casse, et `fs::is_symlink` répond toujours non. À vérifier sur un vrai PC : MSYS2 peut modifier cette bibliothèque.
- **D19** — Départ : consignes « alpha », champ en cours de saisie (« alphaZ »). Événement : le cerveau note « beta ».
  Résultat après un clic ailleurs : réglage « alphaZ », « beta » perdue. `rulesSeen_` empêche de la relire.
- **D20** — Départ : mode jusqu'à 8 h, annoncé au cerveau. Événement : « Arrêter » à 14 h, puis un compte rendu part.
  Résultat : rien dans ce message ne dit que l'utilisateur est revenu.
- **D21** — Départ : `origin` = `exemple/projet`, branche suivie sur `fork` = `moi/projet`. Résultat : l'application suit
  les tests de `moi/projet`, le cerveau reçoit `-R exemple/projet`.
- **D22** — Départ : conversation à 148 k jetons, allègement automatique coupé. Événement : la tâche en ajoute 5 k.
  Résultat : « tâche trop grosse : découper la suite » au compte rendu.
- **D23** — Vrai CLI 2.1.358, faux serveur local, règle `Edit(<dossier>/**)` refusée. `cp` et `echo >` vers le dossier
  accordé sont bloqués par le CLI. `python3 w.py <dossier>/d.txt` provoque une demande d'autorisation ; acceptée, elle
  écrit le fichier. Avec le réglage par défaut « tout accepter », l'application accepte cette demande à la place de
  l'utilisateur (lu dans `autoApproveAgents`, non exécuté dans l'application). Modes essayés : `acceptEdits` et `auto`.
- **D24** — Départ : orchestration en pause, une lecture demandée. Résultat : « Attend votre réponse » pour une
  orchestration enregistrée ; `Dashboard.cpp:280` remplace de même le texte d'une orchestration chargée (lu).
- **D25** — `getenv` rend le texte dans la page de code de Windows ; il est ensuite traité comme de l'UTF-8. Aucun
  manifeste du dépôt ne règle cette page de code sur UTF-8.

## Soupçons écartés

- **1. Rappel annulé, compteur non rendu** — essai avec le vrai CLI 2.1.358 (faux serveur local, sans quota) : l'annulation
  émet bien `command_lifecycle` « cancelled » pour le rappel, avant la réponse de contrôle. Le compteur redescend.
- **9. CI et consigne de publication** — la phrase « tu peux aussi la consulter toi-même (`gh run list -L 5`) » n'est
  écrite que si les agents poussent eux-mêmes, sans isolation. Dans ce cas `brainPushes()` est faux : l'application ne
  publie pas. Les deux consignes ne se rencontrent jamais. Reste une phrase générale qui permet de constater l'état de
  la CI, sans inviter à la surveiller.

Une partie du soupçon 6 reste ouverte : la forme `Read(///serveur/…)` d'un chemin réseau Windows n'a pas été essayée.

## Rien trouvé

- **Ne pas déranger** : heure passée application fermée (une seule annonce au retour, même deux jours après) ; deux
  orchestrations indépendantes ; changements d'heure d'automne et de printemps (essayés sur Mac, fuseau de Paris).
  Aucun accord donné par le moteur : la proposition d'agent en attente n'est ni acceptée ni perdue. Veille : l'instant
  de fin est comparé à l'heure réelle, sans minuterie (lu).
- **`f9921e1`** : remise à zéro après l'arrêt du processus, relance et renvoi du dernier message lus sans défaut trouvé.
  La fin d'objectif retire bien une demande en attente et fait enregistrer l'état.
- **`29753ad`** : `gh` trop lent traité comme une coupure (essayé avec un vrai délai dépassé) ; worktree, dépôt figé et
  exécutions ignorées sans défaut trouvé.
- **Interface** : pas d'accès disque à chaque image dans les changements relus (« Dossier du dépôt » : au plus toutes les
  2 s) ; identifiants ImGui distincts pour les cartes d'accès et les boutons « Retirer » (lu). Fermer le volet pendant la
  saisie des consignes ne perd pas le texte (essayé).

## Tests trop faibles

Méthode : 20 modifications dans cinq fonctions, activées une à une. 7 sont détectées par les tests du même sujet. Les 13
autres, activées **ensemble**, laissent la suite verte : 568 cas, 8783 vérifications, 0 échec.

| Fonction | Ce qu'on peut casser sans rien voir | Test témoin |
|---|---|---|
| `nudgeQuiet` | Garde « un nouvel agent attend l'accord ». Le test « rien n'est accordé à la place de l'utilisateur » passe quand même : sans question jointe, la fonction sort avant. | T1 |
| `nudgeQuiet` | Contrôle du quota avant de renvoyer la question. | aucun ; voir D15 |
| `tickQuiet` | Mention de l'accès, de l'envoi en ligne et du nouvel agent en attente. | T2 |
| `tickQuiet` | Mention de la question d'une orchestration en pause. | T3 |
| `tickCi` | Masquage des secrets dans le nom des exécutions ; remise à zéro des erreurs après un relevé correct ; attente quand tout est ignoré. | T4 |
| `tickCi` | Remise à zéro des erreurs pour une nouvelle version envoyée. | à écrire |
| `AccessBook::recheck` | Cible remplacée par un lien cassé. | T5 |
| `AccessBook::recheck` | `dirty = true` après un retrait : sans effet visible, les deux appelants remettent déjà les réglages à jour. | inutile |
| `noteStandingRules` | Garde « résumé en cours » : une `@@CONSIGNE` citée dans un résumé serait notée. | à écrire |

T1 à T5 sont verts sur le code actuel et rouges avec la modification qu'ils visent. Autre faiblesse : `FakeHost` ne règle
pas `taskHistoryFile` ; `traceDoneTasks` y remet donc `quietSpent_` à zéro à chaque passage dès qu'une tâche est finie. La
règle « une relance par tâche finie » n'est pas vraiment testée.

## Tests rouges

À ajouter à la fin de `tests/test_orchestrator.cpp`, sauf D24. Exécutés le 2026-12-26, rouges sur `57afeb1`, puis retirés.

### D15

```cpp
namespace {
struct QuotaHost : FakeHost {
    int64_t reset = 0;
    int64_t resetsAt(const std::string& w) override { return w == "five_hour" ? reset : 0; }
};
}  // namespace

TEST_CASE("relecture : question retenue puis pause de quota, la fin du mode l'annonce et on peut y répondre") {
    for (bool quietMode : {false, true}) {
        CAPTURE(quietMode);
        QuotaHost h;
        h.t = localStamp(2026, 12, 26, 14, 5);
        h.reset = localStamp(2026, 12, 27, 9, 0);
        Orchestrator o;
        o.settings.objective = "x";
        if (quietMode) o.settings.quietUntil = localStamp(2026, 12, 27, 8, 0);
        REQUIRE(o.start(h));
        h.answer("brain", "@@HUMAIN\nQuelle couleur ?\n@@FIN");
        h.usage = 0.99;
        o.tick(h);
        o.tick(h);
        CHECK(o.state == OrchState::WaitingHuman);
        h.t = localStamp(2026, 12, 27, 8, 0);
        for (int i = 0; i < 3; ++i) o.tick(h);
        if (quietMode) {
            CHECK(h.notified.size() == 1);
            CHECK((!h.notified.empty() && has(h.notified[0], "Quelle couleur ?")));
        }
        CHECK(o.answerHuman(h, "Bleu"));
    }
}

TEST_CASE("relecture : après la réinitialisation, la question revient sans nouvelle notification") {
    QuotaHost h;
    h.t = localStamp(2026, 12, 26, 14, 5);
    h.reset = localStamp(2026, 12, 27, 9, 0);
    Orchestrator o;
    startQuiet(h, o);
    h.answer("brain", "@@HUMAIN\nQuelle couleur ?\n@@FIN");
    h.usage = 0.99;
    o.tick(h);
    const int seq = o.questionSeq;
    o.tick(h);
    h.t = localStamp(2026, 12, 27, 8, 0);
    o.tick(h);
    h.t = localStamp(2026, 12, 27, 9, 1);
    h.usage = 0.0;
    for (int i = 0; i < 3; ++i) o.tick(h);
    CHECK(o.state == OrchState::WaitingHuman);
    CHECK((o.questionSeq != seq || !h.notified.empty()));
}
```

### D16

```cpp
TEST_CASE("relecture : une exécution finie d'abord, une autre créée ensuite en échec") {
    PubRepo repo("tot");
    asGitHub(repo);
    repo.commit("a.txt", "a\n", "a");
    GhRunner gh;
    gh.reply(R"([{"name":"Lint","status":"completed","conclusion":"success","url":"u"}])");
    FakeHost h;
    Orchestrator o;
    startGh(repo, h, o, gh, "@@POUSSER\nLe travail\n@@FIN");
    const int64_t sent = h.t;
    REQUIRE(tickUntil(o, h, [&] { return o.publishRequest().ci.state != CiState::Watching || h.t++ > sent + 200; }));
    MESSAGE("conclu après " << h.t - sent << " s : état " << (int)o.publishRequest().ci.state);
    gh.reply(kRunsKo);
    for (int i = 0; i < 50; ++i) h.t += 10, o.tick(h);
    CHECK(o.publishRequest().ci.state == CiState::Failure);
}
```

### D17

```cpp
TEST_CASE("relecture : envoi non confirmé, puis un collègue envoie par-dessus") {
    PubRepo repo("collegue");
    asGitHub(repo);
    const std::string sha = repo.commit("a.txt", "a\n", "a");
    CutAfterPush gh;
    FakeHost h;
    Orchestrator o;
    startGh(repo, h, o, gh, "@@POUSSER\nLe travail\n@@FIN");
    REQUIRE(repo.remoteHead() == sha);
    const fs::path other = repo.root / "collegue";
    repo.git({"clone", "-q", repo.bare.string(), other.string()}, repo.root);
    repo.git({"config", "user.name", "Autre"}, other);
    repo.git({"config", "user.email", "autre@example.invalid"}, other);
    repo.commit("b.txt", "b\n", "b", other);
    repo.git({"push", "-q", "origin", "main"}, other);
    repo.git({"merge-base", "--is-ancestor", sha, "main"}, repo.bare);  // la version validée est bien en ligne
    gh.back = true;
    for (int i = 0; i < 200; ++i) {
        h.t += 30;
        o.tick(h);
        std::this_thread::sleep_for(std::chrono::milliseconds(3));
    }
    INFO(o.publishRequest().message);
    CHECK(o.publishRequest().state == PublishState::Published);
}
```

### D19

Programme séparé, lié à la bibliothèque ImGui du build. `extrait.inc` est la copie exacte des lignes 2696 à 2706 de
`src/ui/OrchestratorPanel.cpp`. Attendu : « beta » présente après la sortie. Obtenu : « alphaZ » seul.

```cpp
// Exécute les lignes de src/ui/OrchestratorPanel.cpp (extrait.inc, copie exacte) dans une image ImGui sans écran.
#include <cstdio>
#include <string>
#include <imgui.h>
#include <misc/cpp/imgui_stdlib.h>
struct Ui { std::string rulesEdit; bool rulesEditing = false; } ui_;
struct Eng { struct { std::string standingRules = "alpha"; } settings; bool changed = false; } o;
using OrchUiState = Ui;
static Ui& orchUi() { return ui_; }
static bool show(const char*) { return true; }
static void help(const char*) {}
static bool visible = true;
static ImVec2 pos;
static void frame() {
    ImGui::NewFrame();
    ImGui::SetNextWindowPos({0, 0}); ImGui::SetNextWindowSize({400, 400});
    ImGui::Begin("w");
    if (visible) {
#include "extrait.inc"
        pos = ImGui::GetItemRectMin();
    }
    ImGui::Button("ailleurs");
    ImGui::End();
    ImGui::Render();
}
static void click(ImVec2 p) {
    auto& io = ImGui::GetIO();
    io.AddMousePosEvent(p.x, p.y); frame(); io.AddMouseButtonEvent(0, true); frame(); io.AddMouseButtonEvent(0, false); frame(); frame();
}
int main() {
    ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr; io.DisplaySize = {400, 400}; io.DeltaTime = 1 / 60.f;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    frame(); frame();
    click({pos.x + 100, pos.y + 8});
    io.AddInputCharacter('Z'); frame(); frame();
    printf("saisie en cours : %d, texte « %s »\n", ui_.rulesEditing, ui_.rulesEdit.c_str());
    o.settings.standingRules += "\nbeta notee par le cerveau";
    frame();
    click({300, 390});
    printf("après la sortie : « %s »\n", o.settings.standingRules.c_str());
    // Volet fermé pendant la saisie (raccourci clavier) : le champ n'est plus dessiné.
    o.settings.standingRules = "alpha"; frame(); frame();
    click({pos.x + 100, pos.y + 8}); io.AddInputCharacter('Y'); frame(); frame();
    printf("saisie : « %s »\n", ui_.rulesEdit.c_str());
    visible = false; frame(); frame(); visible = true; frame(); frame(); frame();
    printf("volet rouvert : champ « %s », réglage « %s »\n", ui_.rulesEdit.c_str(), o.settings.standingRules.c_str());
}
```

### D20

```cpp
TEST_CASE("relecture : mode arrêté avant l'heure, le cerveau l'apprend") {
    FakeHost h = clockHost();
    Orchestrator o;
    startQuiet(h, o);
    h.answer("brain", "@@DELEGUER 01\nA\n@@FIN");
    o.tick(h);
    o.settings.quietUntil = 0;  // bouton « Arrêter »
    h.answer("conv:01 Modèle", "Fait : A.");
    o.tick(h);
    REQUIRE(h.convs["brain"].received.size() == 2);
    CHECK(has(h.convs["brain"].received.back(), "dérang"));
}
```

### D21

```cpp
TEST_CASE("relecture : plusieurs distants, le cerveau regarde le dépôt où la version part") {
    PubRepo repo("fork");
    const fs::path fork = repo.root / "fork.git";
    repo.git({"init", "-q", "--bare", "-b", "main", fork.string()}, repo.root);
    repo.git({"remote", "add", "fork", "https://github.com/moi/projet.git"});
    repo.git({"config", "url." + fork.string() + ".insteadOf", "https://github.com/moi/projet.git"});
    asGitHub(repo);
    repo.git({"push", "-q", "-u", "fork", "main"});
    repo.commit("a.txt", "a\n", "a");
    GhRunner gh;
    gh.reply(kRunsBusy);
    FakeHost h;
    h.git = &gh;
    h.projDir = repo.root.string();
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.repoDir = "projet";
    o.settings.publish = kPublishAuto;
    REQUIRE(o.start(h));
    h.answer("brain", "@@POUSSER\nLe travail\n@@FIN");
    o.tick(h);
    REQUIRE(settle(o, h));
    REQUIRE(o.publishRequest().state == PublishState::Published);
    CHECK(o.publishRequest().ci.repo == "moi/projet");
    CHECK(h.brainPrompt.find("-R " + o.publishRequest().ci.repo) != std::string::npos);
}
```

### D22

```cpp
TEST_CASE("relecture : petite tâche dans une conversation déjà chargée") {
    FakeHost h;
    Orchestrator o;
    o.settings.objective = "x";
    o.settings.contextRotation = false;
    REQUIRE(o.start(h));
    const std::string conv = "conv:01 Modèle";
    h.convs[conv].st.contextTokens = 148000;
    h.answer("brain", "@@DELEGUER 01\na\n@@FIN");
    o.tick(h);
    grow(h, o, conv, 153000);  // 5 k ajoutés
    h.answer(conv, "Fait : A.");
    o.tick(h);
    REQUIRE(h.convs["brain"].received.size() == 2);
    CHECK_FALSE(has(h.convs["brain"].received[1], "tâche trop grosse"));
}
```

### D24

Dans `tests/test_dash_saved.cpp`, avec `#include "claude/Orchestrator.h"`.

```cpp
TEST_CASE("relecture : orchestration en pause avec une lecture demandée, le tableau dit la pause") {
    claude::Orchestrator o;
    o.state = claude::OrchState::Paused;
    REQUIRE(o.access.request({"/etc/hosts", "x"}, {}, "/nulle"));
    CHECK_FALSE(o.awaitsAccess());
    CHECK(app::dashSaved(app::dashRecord(o), 0).state == claude::orchStateLabel(claude::OrchState::Paused));
}
```

## Tests témoins

```cpp
TEST_CASE("relecture : question et nouvel agent ensemble, rien n'est renvoyé") {
    FakeHost h = clockHost();
    Orchestrator o;
    startQuiet(h, o);
    h.answer("brain", "@@NOUVEL_AGENT 04 Docs\nPourquoi : documenter.\n@@FIN\n@@HUMAIN\nQuelle couleur ?\n@@FIN");
    for (int i = 0; i < 4; ++i) o.tick(h);
    CHECK(o.pendingAgents.size() == 1);
    CHECK(h.convs["brain"].received.size() == 1);
}

TEST_CASE("relecture : la fin du mode cite l'accès, l'envoi et le nouvel agent en attente") {
    FakeHost h = clockHost();
    Orchestrator o;
    startQuiet(h, o);
    h.answer("brain", "@@NOUVEL_AGENT 04 Docs\nPourquoi : documenter.\n@@FIN");
    o.tick(h);
    REQUIRE(o.access.request({"/etc/hosts", "x"}, {}, "/nulle"));
    auto j = o.toJson();
    j["publishRequest"]["state"] = (int)PublishState::Pending;
    Orchestrator back;
    back.fromJson(j);
    h.t = localStamp(2026, 12, 27, 8, 0);
    back.tick(h);
    REQUIRE(h.notified.size() == 1);
    CHECK(has(h.notified[0], "nouvel agent"));
    CHECK(has(h.notified[0], "accès hors du projet"));
    CHECK(has(h.notified[0], "envoi en ligne"));
}

TEST_CASE("relecture : la fin du mode cite la question d'une orchestration en pause") {
    FakeHost h = clockHost();
    Orchestrator o;
    startQuiet(h, o);
    h.answer("brain", "@@DELEGUER 01\nA\n@@FIN\n@@HUMAIN\nQuelle couleur ?\n@@FIN");
    o.tick(h);
    o.pause("vous");
    h.t = localStamp(2026, 12, 27, 8, 0);
    o.tick(h);
    REQUIRE(h.notified.size() == 1);
    CHECK(has(h.notified[0], "Quelle couleur ?"));
}

static void ciStep(Orchestrator& o, FakeHost& h) {  // un relevé
    h.t += kCiPollSeconds;
    for (int i = 0; i < 3; ++i) o.tick(h);
}

TEST_CASE("relecture : suivi des tests en ligne, secret masqué, erreurs non cumulées, exécutions ignorées attendues") {
    PubRepo repo("temoin");
    asGitHub(repo);
    repo.commit("a.txt", "a\n", "a");
    GhRunner gh;
    gh.reply(kRunsBusy);
    FakeHost h;
    Orchestrator o;
    startGh(repo, h, o, gh, "@@POUSSER\nLe travail\n@@FIN");
    const auto& ci = o.publishRequest().ci;
    ciStep(o, h);  // le relevé parti avec l'envoi
    SUBCASE("secret") {
        const std::string secret = "ghp_" + std::string(36, 'a');
        gh.reply(R"([{"name":"Clé )" + secret + R"(","status":"completed","conclusion":"failure","url":"u"}])");
        ciStep(o, h);
        CHECK(ci.state == CiState::Failure);
        CHECK(ci.detail.find(secret) == std::string::npos);
    }
    SUBCASE("deux erreurs, un relevé correct, deux erreurs") {
        for (int round = 0; round < 2; ++round) {
            gh.reply("HTTP 404: Not Found", 1);
            ciStep(o, h);
            ciStep(o, h);
            gh.reply(kRunsBusy);
            ciStep(o, h);
        }
        CHECK(ci.state == CiState::Watching);
    }
    SUBCASE("tout ignoré au premier relevé") {
        gh.reply(R"([{"name":"x","status":"completed","conclusion":"skipped","url":"u"}])");
        ciStep(o, h);
        CHECK(ci.state == CiState::Watching);
    }
}

TEST_CASE("relecture : cible remplacée par un lien cassé, l'accord est retiré") {
    AccessDirs f;
    AccessBook b;
    const fs::path file = f.outside / "rapport.md";
    REQUIRE(b.request({f.str(file), ""}, {}, "/nulle"));
    REQUIRE(b.decide(1, AccessState::Always));
    fs::remove(file);
    fs::create_symlink(f.outside / "absent", file);
    b.recheck();
    CHECK(b.entries.empty());
}
```

## Non relu

- Windows : lecture seulement, `outils/verif_windows.py` non lancé (aucun code modifié).
- Pas de capture ni d'essai dans l'application : les constats d'interface viennent de la lecture, sauf D19.
- Tests ajoutés : cinq fonctions contrôlées, les autres non.
- Vrai GitHub non essayé ; vrai CLI essayé seulement pour les soupçons 1 et 4.
