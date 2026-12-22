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
