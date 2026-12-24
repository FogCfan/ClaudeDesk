// Résultats produits dans une conversation (claude/Artifacts) et lecture des documents (util/DocText).
#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <fstream>

#include "claude/Artifacts.h"
#include "claude/ClaudeSession.h"
#include "util/DocText.h"
#include "util/Paths.h"
#include "util/Strings.h"
#include "util/Zip.h"

using namespace claude;

// Midi, heure locale : les fichiers d'un essai tombent le même jour partout.
static int64_t unixDay() { return util::unixFromIso("2026-12-20T12:00:00"); }

namespace {

struct Dir {
    fs::path p;
    Dir() : p(fs::temp_directory_path() / util::pathFromUtf8("desk artefacts é " + util::newUuid().substr(0, 8))) { fs::create_directories(p); }
    ~Dir() {
        std::error_code ec;
        fs::remove_all(p, ec);
    }
    std::string file(const std::string& rel, const std::string& data = "x", int ageSeconds = 0) const {
        fs::path f = p / util::pathFromUtf8(rel);
        util::writeFileAtomic(f, data);
        if (ageSeconds) fs::last_write_time(f, fs::file_time_type::clock::now() - std::chrono::seconds(ageSeconds));
        return util::pathToUtf8(f.lexically_normal());
    }
    std::string str() const { return util::pathToUtf8(p); }
};

bool has(const std::vector<std::string>& v, const std::string& s) { return std::find(v.begin(), v.end(), s) != v.end(); }
bool has(const std::vector<Artifact>& v, const std::string& s) {
    return std::any_of(v.begin(), v.end(), [&](auto& a) { return a.path == s; });
}

Entry user(const std::string& t, int64_t time) {
    Entry e;
    e.kind = EntryKind::User, e.text = t, e.time = time;
    return e;
}
Entry say(const std::string& t, int64_t time) {
    Entry e;
    e.kind = EntryKind::Assistant, e.text = t, e.time = time;
    return e;
}
Entry tool(const std::string& name, const nlohmann::json& in, const std::string& result, int64_t time) {
    Entry e;
    e.kind = EntryKind::ToolUse, e.toolName = name, e.toolInput = in.dump(), e.toolResult = result, e.time = time, e.toolDone = true;
    return e;
}

}  // namespace

TEST_CASE("résultats : sons et vidéos reconnus par leur extension") {
    for (const char* f : {"voix.mp3", "a.WAV", "b.ogg", "c.flac", "d.m4a", "e.aac", "f.opus", "g.aiff"})
        CHECK(claude::artifactKind(f) == claude::ArtifactKind::Audio);
    for (const char* f : {"film.mp4", "a.MOV", "b.webm", "c.m4v"}) CHECK(claude::artifactKind(f) == claude::ArtifactKind::Video);
    CHECK_FALSE(claude::artifactHasPicture(claude::ArtifactKind::Audio));
}

TEST_CASE("artefacts: chemins cités dans un texte") {
    auto v = extractArtifactPaths("J'ai créé `figures/plot.png`, [le rapport](docs/rapport%20final.md) et \"Mon dossier/a b.csv\".\n"
                                  "Voir https://exemple.fr/logo.png, archive.html.gz, main.cpp et les fichiers .png.\n"
                                  "Sortie=/tmp/out/anim.GIF. Commande : `python t.py --out res/x.svg`");
    CHECK(has(v, "figures/plot.png"));
    CHECK(has(v, "docs/rapport final.md"));
    CHECK(has(v, "Mon dossier/a b.csv"));
    CHECK(has(v, "/tmp/out/anim.GIF"));
    CHECK(has(v, "res/x.svg"));
    for (auto& s : v) {
        CHECK(s.find("exemple.fr") == std::string::npos);
        CHECK(s.find("archive") == std::string::npos);
        CHECK(s != ".png");
    }
    CHECK(has(extractArtifactPaths("C:\\Dev\\x\\image.png : ok"), "C:\\Dev\\x\\image.png"));
    CHECK(has(extractArtifactPaths("fichier:C:/Dev/a.pdf"), "C:/Dev/a.pdf"));
    CHECK(has(extractArtifactPaths("ouvrir file:///tmp/a.html"), "/tmp/a.html"));
    CHECK(extractArtifactPaths("").empty());
    CHECK(extractArtifactPaths("...").empty());
}

TEST_CASE("artefacts: écrits ou modifiés pendant le tour, pas les fichiers seulement lus ou cités") {
    Dir d;
    const int64_t now = util::nowUnix();
    std::string page = d.file("page.html"), fig = d.file("out/fig.png"), old = d.file("ancien.png", "x", 7200);
    std::string code = d.file("main.cpp"), guide = d.file("CLAUDE.md"), vide = d.file("vide.png", "");
    std::vector<Entry> es = {user("fais une page", now - 60),
                             tool("Write", {{"file_path", page}}, "ok", now - 50),
                             tool("Write", {{"file_path", code}}, "ok", now - 50),
                             tool("Edit", {{"file_path", guide}}, "ok", now - 50),
                             tool("Read", {{"file_path", old}}, "[image]", now - 40),
                             tool("Bash", {{"command", "cd out && python t.py"}}, "enregistré : fig.png vide.png", now - 30),
                             say("Terminé : `ancien.png` sert de modèle.", now)};
    ArtifactContext ctx;
    ctx.cwd = d.str();
    auto v = collectArtifacts(es, 0, (int)es.size() - 1, ctx);
    REQUIRE(v.size() == 2);
    CHECK(v[0].path == page);
    CHECK(v[0].kind == ArtifactKind::Html);
    CHECK(v[1].path == fig);  // trouvé grâce au « cd out »

    SUBCASE("un outil en erreur ou une commande git ne produit rien") {
        es = {user("x", now - 60), tool("Bash", {{"command", "git status"}}, "modified: out/fig.png", now),
              tool("Write", {{"file_path", page}}, "refusé", now)};
        es[2].toolError = true;
        CHECK(collectArtifacts(es, 0, 2, ctx).empty());
    }
    SUBCASE("un fichier refait au tour suivant appartient au tour suivant") {
        es = {user("a", now - 600), say("fig : out/fig.png", now - 500), user("b", now - 60), say("refait : out/fig.png", now)};
        CHECK(collectArtifacts(es, 0, 1, ctx).empty());
        CHECK(has(collectArtifacts(es, 2, 3, ctx), fig));
        CHECK(collectAllArtifacts(es, ctx).size() == 1);
    }
}

TEST_CASE("artefacts: liste figée en fin de tour, enregistrée, insensible aux dates") {
    Dir d;
    const int64_t now = util::nowUnix();
    std::string fig = d.file("fig.png");
    std::vector<Entry> es = {user("dessine", now - 10), say("Voici `fig.png`", now)};
    ArtifactContext ctx;
    ctx.cwd = d.str();
    REQUIRE(freezeTurnArtifacts(es, ctx));
    CHECK_FALSE(freezeTurnArtifacts(es, ctx));  // une seule fois
    Entry back = entryFromJson(entryToJson(es[1]));
    REQUIRE(back.artifacts.size() == 1);
    CHECK(back.artifacts[0] == fig);
    es[1] = back;
    fs::last_write_time(util::pathFromUtf8(fig), fs::file_time_type::clock::now() - std::chrono::hours(48));
    CHECK(has(collectArtifacts(es, 0, 1, ctx), fig));
    fs::remove(util::pathFromUtf8(fig));
    CHECK(collectArtifacts(es, 0, 1, ctx).empty());  // supprimé : plus rien à montrer
}

TEST_CASE("artefacts: comptes rendus reçus par l'orchestrateur") {
    Dir d;
    const int64_t now = util::nowUnix();
    std::string fig = d.file("fig.png", "x", 4000), spec = d.file("docs/00-spec.md", "x", 90000);
    std::vector<Entry> es = {user("Compte rendu de 01 : `fig.png`, selon docs/00-spec.md", now - 5), say("Bien.", now)};
    ArtifactContext ctx;
    ctx.cwd = d.str();
    CHECK(collectArtifacts(es, 0, 1, ctx).empty());  // conversation ordinaire : l'utilisateur ne produit rien
    ctx.reports = true;
    auto v = collectArtifacts(es, 0, 1, ctx);
    CHECK(has(v, fig));
    CHECK_FALSE(has(v, spec));
}

TEST_CASE("artefacts: images rendues par un outil, gardées sur le disque") {
    Dir d;
    ClaudeSession s;
    s.mediaDir = d.str();
    s.handleLine(R"({"type":"assistant","message":{"id":"m","content":[{"type":"tool_use","id":"t1","name":"mcp__nav__capture","input":{}}]}})");
    s.handleLine(R"({"type":"user","message":{"content":[{"type":"tool_result","tool_use_id":"t1","content":[{"type":"image","source":{"type":"base64","media_type":"image/png","data":"iVBORw0KGgo="}}]}]}})");
    REQUIRE(s.entries.size() == 1);
    REQUIRE(s.entries[0].media.size() == 1);
    auto v = collectArtifacts(s.entries, 0, 0, {});
    REQUIRE(v.size() == 1);
    CHECK(v[0].capture);
    CHECK(saveMediaImage(d.str(), "image/png", "iVBORw0KGgo=") == s.entries[0].media[0]);  // même image : même fichier
    CHECK(saveMediaImage(d.str(), "text/html", "iVBORw0KGgo=").empty());
}

TEST_CASE("documents: Word, PowerPoint, Excel") {
    Dir d;
    util::ZipWriter z;
    fs::path f = d.p / "a.docx";
    REQUIRE(z.open(f));
    z.addData("word/document.xml",
              "<w:document><w:body><w:p><w:pPr><w:pStyle w:val=\"Heading1\"/></w:pPr><w:r><w:t>Bilan &amp; suite</w:t></w:r></w:p>"
              "<w:p><w:pPr><w:numPr><w:ilvl w:val=\"0\"/></w:numPr></w:pPr><w:r><w:t xml:space=\"preserve\">un </w:t></w:r><w:r><w:t>point</w:t></w:r></w:p>"
              "<w:tbl><w:tr><w:tc><w:p><w:r><w:t>A</w:t></w:r></w:p></w:tc><w:tc><w:p/></w:tc></w:tr></w:tbl></w:body></w:document>");
    REQUIRE(z.finish());
    std::string md = util::docxToMarkdown(f);
    CHECK(md.find("# Bilan & suite") != std::string::npos);
    CHECK(md.find("- un point") != std::string::npos);
    CHECK(md.find("| A |  |\n|---|---|") != std::string::npos);

    util::ZipWriter x;
    fs::path g = d.p / "a.xlsx";
    REQUIRE(x.open(g));
    x.addData("xl/sharedStrings.xml", "<sst><si><t>Nom</t></si><si><r><t>Va</t></r><r><t>leur</t></r></si></sst>");
    x.addData("xl/worksheets/sheet1.xml",
              "<worksheet><sheetData><row r=\"1\"><c r=\"A1\" t=\"s\"><v>0</v></c><c r=\"C1\" t=\"s\"><v>1</v></c></row>"
              "<row r=\"3\"><c r=\"A3\" t=\"inlineStr\"><is><t>x</t></is></c><c r=\"B3\"/><c r=\"C3\"><f>1+1</f><v>2</v></c></row></sheetData></worksheet>");
    REQUIRE(x.finish());
    auto t = util::xlsxToTable(g);
    REQUIRE(t.size() == 3);
    REQUIRE(t[0].size() == 3);
    CHECK(t[0][2] == "Valeur");
    CHECK(t[2][0] == "x");
    CHECK(t[2][2] == "2");

    CHECK(util::docxToMarkdown(d.p / "absent.docx").empty());
    d.file("faux.xlsx", "pas un zip");
    CHECK(util::xlsxToTable(d.p / "faux.xlsx").empty());
    CHECK(util::pptxToMarkdown(d.p / "faux.xlsx").empty());
}

TEST_CASE("documents: CSV, notebook, SVG, GIF") {
    auto t = util::parseCsv("a;b;c\n1;\"x;\"\"y\"\"\n2\";3\n");
    REQUIRE(t.size() == 2);
    CHECK(t[1][1] == "x;\"y\"\n2");
    CHECK(util::parseCsv("").empty());
    CHECK(util::parseCsv("a,b\n1,2\n3,4\n", 2).size() == 2);

    std::string nb = util::notebookToMarkdown(
        R"js({"cells":[{"cell_type":"markdown","source":["# Titre"]},{"cell_type":"code","source":"print(1)","outputs":[{"text":["1\n"]}]}]})js");
    CHECK(nb.find("# Titre") != std::string::npos);
    CHECK(nb.find("print(1)") != std::string::npos);
    CHECK(util::notebookToMarkdown("[]").empty());

    int w = 0, h = 0;
    std::string svg = util::svgScaledTo("<?xml?><svg width='200' height='100' stroke-width='3'><rect width='5'/></svg>", 1000, &w, &h);
    CHECK(w == 1000);
    CHECK(h == 500);
    CHECK(svg.find("viewBox=\"0 0 200 100\"") != std::string::npos);
    CHECK(svg.find("stroke-width='3'") != std::string::npos);
    CHECK(svg.find("<rect width='5'/>") != std::string::npos);
    CHECK(util::svgScaledTo("bonjour", 100).empty());

    const unsigned char gif[] = {'G','I','F','8','9','a',2,0,1,0,0x80,0,0, 0,0,0,255,255,255,
                                 0x21,0xF9,4,0,10,0,0,0, 0x2C,0,0,0,0,2,0,1,0,0, 2,2,0x44,0x0A,0,
                                 0x2C,0,0,0,0,2,0,1,0,0, 2,2,0x44,0x0A,0, 0x3B};
    CHECK(util::gifFrameCount(gif, sizeof gif, &w, &h) == 2);
    CHECK(w == 2);
    CHECK(util::gifFrameCount(gif, 20) == 0);  // tronqué
}

namespace {
Artifact made(const std::string& path, int64_t mtime = 100, const std::string& agent = {}) {
    Artifact a;
    a.path = path;
    a.kind = artifactKind(path);
    a.mtime = mtime;
    a.agent = agent;
    return a;
}
ArtifactSortInput sortInput(std::vector<std::string> replies = {}) {
    ArtifactSortInput in;
    in.project = "/travail/depot";
    in.replies = std::move(replies);
    return in;
}
SortedArtifact one(const Artifact& a, const ArtifactSortInput& in) { return sortArtifacts({a}, in).at(0); }
}  // namespace

TEST_CASE("tri des résultats : chaque règle") {
    const ArtifactSortInput in = sortInput({"Voici.\n@@TERMINE\nBilan dans `docs/bilan.md`.\n@@FIN",
                                            "@@HUMAIN\nLe tableau docs/choix.csv convient-il ?\n@@FIN",
                                            "Hors bloc : docs/brouillon.md\n@@DELEGUER 01 Code\nÉcris docs/plan.md\n@@FIN"});
    auto check = [&](const std::string& path, bool see, const std::string& why) {
        CAPTURE(path);
        const SortedArtifact s = one(made(path), in);
        CHECK(s.toSee == see);
        CHECK(s.reason == why);
    };
    check("/travail/depot/docs/bilan.md", true, "cité dans le bilan");
    check("/travail/depot/docs/choix.csv", true, "cité dans une question");
    check("/travail/depot/docs/brouillon.md", false, "fichier de travail");
    check("/travail/depot/docs/plan.md", false, "fichier de travail");
    check("/travail/depot/autre/bilan.md", false, "fichier de travail");  // le nom seul ne suffit pas
    for (const char* p : {"/travail/depot/_captures/a.pdf", "/travail/depot/_fond/a.pdf", "/travail/depot/.claudedesk/a.pdf",
                          "/travail/depot/build/x/a.pdf", "/travail/depot/.cache/a.pdf", "/tmp/a.pdf",
                          "/var/folders/ab/T/a.pdf", "C:/Users/x/AppData/Local/Temp/a.pdf"})
        check(p, false, "dossier de travail");
    for (const char* n : {"a.docx", "a.xlsx", "a.pptx", "a.pdf", "a.mp4", "a.mp3"})
        check(std::string("/travail/depot/livrables/") + n, true, "document à remettre");
    check("/travail/depot/livrables/a.png", true, "livré");
    check("/travail/depot/images/a.png", false, "fichier de travail");
    Artifact shot = made("/donnees/images/c/a.pdf");
    shot.capture = true;
    CHECK(one(shot, in).reason == "capture d'un outil");
}

TEST_CASE("tri des résultats : ordre des règles et choix de l'utilisateur") {
    ArtifactSortInput in = sortInput({"@@TERMINE\n_captures/ecran.png et docs/a.md\n@@FIN", "@@HUMAIN\ndocs/a.md ?\n@@FIN"});
    CHECK(one(made("/travail/depot/_captures/ecran.png"), in).reason == "cité dans le bilan");
    CHECK(one(made("/travail/depot/docs/a.md"), in).reason == "cité dans le bilan");
    setArtifactChoice(in.choices, "docs/a.md", ArtifactChoice::Hidden);
    setArtifactChoice(in.choices, "_fond/x.log.txt", ArtifactChoice::Kept);
    CHECK_FALSE(one(made("/travail/depot/docs/a.md"), in).toSee);
    CHECK(one(made("/travail/depot/docs/a.md"), in).reason == "masqué par vous");
    CHECK(one(made("/travail/depot.agents/01 Code/_fond/x.log.txt"), in).reason == "gardé par vous");
    setArtifactChoice(in.choices, "DOCS/A.md", ArtifactChoice::Kept);
    CHECK(in.choices.hidden.empty());
    const ArtifactChoices back = artifactChoicesFromJson(artifactChoicesToJson(in.choices));
    CHECK(back.kept == in.choices.kept);
    CHECK(artifactChoicesFromJson(nlohmann::json::array()).kept.empty());
    setArtifactChoice(in.choices, "docs/a.md", ArtifactChoice::None);
    CHECK(in.choices.kept.size() == 1);
}

TEST_CASE("tri des résultats : copies d'un même fichier et citation relative") {
    const ArtifactSortInput in = sortInput({"@@TERMINE\nVoir `docs/mon rapport.md`.\n@@FIN"});
    const SortedArtifact copy = one(made("/travail/depot.agents/01 Code/docs/mon rapport.md"), in);
    CHECK(copy.key == "docs/mon rapport.md");
    CHECK(copy.toSee);

    auto list = sortArtifacts({made("/travail/depot.agents/01 Code/r.pdf", 300, "01 Code"), made("/travail/depot/r.pdf", 200),
                               made("/travail/depot.agents/01 Code/n.pdf", 100), made("/travail/depot.agents/02 Docs/n.pdf", 150)},
                              in);
    REQUIRE(list.size() == 2);
    CHECK(list[0].file.path == "/travail/depot/r.pdf");  // dépôt principal, même plus ancien
    CHECK(list[0].file.agent == "01 Code");
    CHECK(list[1].file.path == "/travail/depot.agents/02 Docs/n.pdf");  // sinon le plus récent
    CHECK(list[1].madeAt == 100);
}

TEST_CASE("tri des résultats : liste réaliste d'un projet mené à plusieurs") {
    const ArtifactSortInput in = sortInput({"Terminé.\n@@TERMINE\nComparaison dans `docs/comparaison.md`.\n@@FIN",
                                            "@@HUMAIN\nQuelle maquette retenir : docs/maquettes/accueil.png ?\n@@FIN"});
    const std::pair<const char*, bool> expected[] = {
        // Ce que les agents s'échangent ou produisent pour vérifier leur travail.
        {"docs/refonte/00-plan.md", false},
        {"docs/journal.md", false},
        {"docs/architecture.md", false},
        {"docs/refonte/fiches/01 Code.md", false},
        {"docs/refonte/fiches/02 Docs.md", false},
        {"docs/refonte/fiches/README.md", false},
        {"docs/refonte/guide-des-fiches.md", false},
        {"CLAUDE.md", false},
        {"docs/refonte/comptes-rendus/02 Docs.md", false},
        {"_captures/refonte/accueil-avant.png", false},
        {"_captures/refonte/accueil-apres.png", false},
        {"_captures/refonte/etroit.png", false},
        {"_fond/essai.log.txt", false},
        {"_fond/mesure.csv", false},
        {"_fond/rapport.pdf", false},
        {"docs/refonte/rapport-essai.md", false},
        {"docs/refonte/rapport-essai.html", false},
        {"test-results/index.html", false},
        {"coverage/index.html", false},
        {"tests/donnees/exemple.html", false},
        {"tests/donnees/exemple.pdf", false},
        {"docs/refonte/mesures.json", false},
        {"docs/refonte/temps.csv", false},
        {"docs/refonte/schema.png", false},
        {"notes.txt", false},
        // Ce qui est remis à l'utilisateur.
        {"README.md", true},
        {"docs/guide-utilisateur.md", true},
        {"LISEZMOI.txt", true},
        {"docs/manuel.html", true},
        {"livrables/presentation.pptx", true},
        {"livrables/budget.xlsx", true},
        {"docs/notice.pdf", true},
        {"assets/icone.png", true},
        {"assets/illustrations/accueil.svg", true},
        {"web/index.html", true},
        {"site/tarifs.html", true},
        {"livrables/affiche.png", true},
        {"docs/comparaison.md", true},
        {"docs/maquettes/accueil.png", true},
    };
    int wrong = 0;
    for (const auto& [path, see] : expected) {
        CAPTURE(path);
        const bool got = one(made(std::string("/travail/depot/") + path), in).toSee;
        CHECK(got == see);
        wrong += got != see;
    }
    MESSAGE("mal classés : " << wrong << " sur " << std::size(expected));
}

TEST_CASE("historique des résultats : par tâche, sinon par jour") {
    const ArtifactSortInput in = sortInput();
    const int64_t day = unixDay();
    const auto files = sortArtifacts({made("/travail/depot/docs/a.pdf", day + 500), made("/travail/depot/docs/a.md", day + 500),
                                      made("/travail/depot.agents/02 Docs/b.png", day + 220, "02 Docs"),
                                      made("/travail/depot/vieux.pdf", day - 3 * 86400)},
                                     in);
    std::vector<ArtifactTask> tasks(2);
    tasks[0] = {"Écrire le guide\nDétail", "01 Code", day + 10, day + 100, 1, {"docs/a.pdf", "docs/a.md"}};
    tasks[1] = {"Vérifier l'écran", "02 Docs", day + 200, day + 300, 2, {}};
    const auto groups = artifactHistory(files, tasks, in);
    REQUIRE(groups.size() == 3);
    CHECK(groups[0].title == "Vérifier l'écran");
    CHECK(groups[0].toSee.empty());
    CHECK(groups[0].work.size() == 1);
    CHECK(groups[1].title == "Écrire le guide");
    CHECK(groups[1].agent == "01 Code");
    CHECK(groups[1].cycle == 1);
    CHECK(groups[1].time == day + 100);
    CHECK(groups[1].toSee.size() == 1);
    CHECK(groups[1].work.size() == 1);
    CHECK_FALSE(groups[2].task);
    CHECK(groups[2].title.size() == 10);
    CHECK(groups[2].toSee.size() == 1);

    const auto unknown = artifactHistory(files, {}, in);
    REQUIRE(unknown.size() == 2);
    CHECK_FALSE(unknown[0].task);
    CHECK(unknown[0].toSee.size() + unknown[0].work.size() == 3);
}

TEST_CASE("tri et historique des résultats : listes vides") {
    CHECK(sortArtifacts({}, {}).empty());
    CHECK(artifactHistory({}, {}, {}).empty());
}
