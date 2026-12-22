#include <doctest/doctest.h>

#include <filesystem>

#include "claude/Designer.h"
#include "claude/History.h"
#include "util/Paths.h"
#include "util/Strings.h"
#include "util/Zip.h"
#include "workspace/ProjectResume.h"
#include "workspace/Workspace.h"

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace {
struct TempDir {
    fs::path path = fs::temp_directory_path() / ("claudedesk-reprise-" + util::newUuid());
    TempDir() { fs::create_directories(path); }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};
json user(const std::string& text, const char* time = "2026-10-03T10:00:00Z") {
    return {{"type", "user"}, {"timestamp", time}, {"cwd", "D:\\Projet"}, {"message", {{"role", "user"}, {"content", text}}}};
}
json assistant(const json& block, const char* time = "2026-10-03T10:01:00Z") {
    return {{"type", "assistant"}, {"timestamp", time}, {"message", {{"id", "m1"}, {"content", json::array({block})}}}};
}
std::string lines(const std::vector<json>& v) {
    std::string s;
    for (auto& j : v) s += j.dump() + "\n";
    return s;
}
bool has(const std::string& s, const std::string& x) { return s.find(x) != std::string::npos; }
}  // namespace

TEST_CASE("reprise : seuls les vrais messages de l'utilisateur comptent") {
    CHECK(claude::humanPrompt(user("Bonjour")) == "Bonjour");
    CHECK(claude::humanPrompt(user("<system-reminder>\ndossier\n</system-reminder>\nMon message")) == "Mon message");
    CHECK(claude::humanPrompt(user("<pasted_content id=\"a1\">\nun journal\n</pasted_content id=\"a1\">\nQue dit-il ?")) == "un journal\n\nQue dit-il ?");
    CHECK(claude::humanPrompt(user("<wake reason=\"mention\"><project id=\"p\"><message from=\"human\" id=\"0\">ancien</message>"
                                   "<message trigger=\"true\" from=\"human\" id=\"1\">Ajoute l&apos;écran &lt;profil&gt;</message></project></wake>")) ==
          "Ajoute l&apos;écran <profil>");
    CHECK(claude::humanPrompt(user("<command-name>/clear</command-name>")).empty());
    CHECK(claude::humanPrompt(user("<relay from=\"coordinator\"><note>Tâche</note></relay>")).empty());
    json j = user("Another Claude session sent a message");
    j["origin"] = {{"kind", "peer"}};
    CHECK(claude::humanPrompt(j).empty());
    j = user("Résumé du contexte");
    j["isCompactSummary"] = true;
    CHECK(claude::humanPrompt(j).empty());
    j = user("x");
    j["message"]["content"] = json::array({{{"type", "tool_result"}, {"content", "ok"}}});
    CHECK(claude::humanPrompt(j).empty());
}

TEST_CASE("reprise : secrets masqués, texte ordinaire intact") {
    using resume::redactSecrets;
    const std::string key = "sk-ant-api03-AbCdEf123456789012345";
    CHECK(redactSecrets("clé " + key + " fin") == "clé [secret masqué] fin");
    CHECK(redactSecrets("STRIPE_SECRET=abc123def") == "STRIPE_SECRET=[secret masqué]");
    CHECK(redactSecrets("\"password\": \"Tr0ub4dor&3\"") == "\"password\": \"[secret masqué]\"");
    CHECK(redactSecrets("mot de passe : azerty12") == "mot de passe : [secret masqué]");
    CHECK(redactSecrets("postgres://bob:hunter2@db.local/x") == "postgres://bob:[secret masqué]@db.local/x");
    CHECK(redactSecrets("a\n-----BEGIN RSA PRIVATE KEY-----\nMIIE\n-----END RSA PRIVATE KEY-----\nb") == "a\n[secret masqué]\nb");
    for (const char* s : {"tokens : 120000 lus", "mot de passe : obligatoire", "le token expire", "https://exemple.fr:8080/a",
                          "risk-based approach", "écran sk- vide", "réunion à 10:30, projet été"})
        CHECK(redactSecrets(s) == s);
}

TEST_CASE("reprise : import, reprise sans doublon, mise à jour qui garde titre et résumé") {
    TempDir t;
    ws::Workspace w;
    REQUIRE(w.open(t.path / "ws"));
    ws::Folder* p = w.createProject("Projet", "D:\\Projet");
    ws::Folder* a = w.createFolder(p, resume::kArchiveFolder);
    REQUIRE(a);
    a->archive = true;
    w.saveFolderMeta(a);
    w.createFolder(p, "01 Fondations");

    const std::string id = "11111111-2222-3333-4444-555555555555";
    const fs::path session = t.path / (id + ".jsonl");
    std::vector<json> v = {user("Crée la page"),
                           assistant({{"type", "tool_use"}, {"id", "t1"}, {"name", "Write"}, {"input", {{"file_path", "src/page.ts"}, {"content", std::string(9000, 'x')}}}}),
                           assistant({{"type", "text"}, {"text", "C'est fait."}})};
    REQUIRE(util::writeFileAtomic(session, lines(v)));
    fs::create_directories(t.path / "memory");
    util::writeFileAtomic(t.path / "memory" / "regles.md", "Toujours tester.");

    auto source = [&] {
        claude::HistorySession hs = claude::scanHistorySession(session);
        resume::Source s;
        s.id = hs.sessionId, s.title = "Page d'accueil", s.file = hs.file, s.cwd = hs.cwd, s.start = hs.start, s.end = hs.end;
        s.messages = hs.userMessages;
        return s;
    };
    auto plan = [&] {
        resume::ImportPlan pl;
        pl.archiveDir = util::pathToUtf8(p->children.front()->archive ? p->children.front()->path : p->children.back()->path);
        pl.sources = {source()};
        pl.memoryDirs = {util::pathToUtf8(t.path / "memory")};
        for (auto& c : p->children)
            for (auto& m : c->conversations) pl.existing[m.id] = {util::pathToUtf8(m.file), m.updated};
        return pl;
    };
    auto r = resume::importAll(plan());
    CHECK(r.added == 1);
    CHECK(r.documents == 1);
    CHECK(r.problems.empty());
    w.rescan();
    p = w.projects().front().get();
    auto [folder, meta] = w.findConversation(id);
    REQUIRE(meta);
    CHECK(folder->archive);
    CHECK(p->agents().size() == 1);  // l'archive n'est pas un agent
    CHECK(p->agents().front()->name == "01 Fondations");
    CHECK(meta->title == "Page d'accueil");
    CHECK(meta->claudeSessionId == id);
    CHECK(meta->messages == 1);
    CHECK(meta->updated == source().end);
    CHECK(fs::file_size(meta->file) < 6000);  // sorties d'outils réduites à un extrait

    {   // L'extrait d'une entrée d'outil reste du JSON : le fichier écrit garde son aperçu.
        std::string txt;
        REQUIRE(util::readFile(meta->file, txt));
        bool found = false;
        for (auto& e : resume::entriesOf(json::parse(txt)))
            if (e.toolName == "Write") {
                json in = json::parse(e.toolInput, nullptr, false);
                REQUIRE(in.is_object());
                found = in.value("file_path", "") == "src/page.ts";
            }
        CHECK(found);
        // Rangée dans un dossier : sorties gardées entières.
        auto pl = plan();
        pl.existing.clear();
        pl.memoryDirs.clear();
        pl.fullOutputs = true;
        pl.archiveDir = util::pathToUtf8(t.path / "dossier");
        CHECK(resume::importAll(pl).added == 1);
        CHECK(fs::file_size(fs::directory_iterator(t.path / "dossier")->path()) > 9000);
    }
    CHECK(resume::importAll(plan()).unchanged == 1);

    ws::ConversationMeta m = *meta;
    m.recap = "Mon résumé", m.title = "Titre changé";
    w.updateConversationMeta(m);
    v.push_back(user("Et la suite ?", "2026-10-05T10:00:00Z"));
    util::writeFileAtomic(session, lines(v));
    CHECK(resume::importAll(plan()).updated == 1);
    w.rescan();
    p = w.projects().front().get();
    meta = w.findConversation(id).second;
    REQUIRE(meta);
    CHECK(meta->messages == 2);
    CHECK(meta->title == "Titre changé");
    CHECK(meta->recap == "Mon résumé");
}

TEST_CASE("reprise : export claude.ai, champs manquants tolérés") {
    json conv = json::array({{{"uuid", "aaaaaaaa-0000-0000-0000-000000000001"}, {"name", ""}, {"created_at", "2026-09-01T08:00:00Z"},
                              {"updated_at", nullptr}, {"project", {{"name", "Sport"}}},
                              {"chat_messages", json::array({{{"sender", "human"}, {"text", "Une idée"}, {"attachments", json::array({{{"file_name", "note.txt"}, {"extracted_content", "contenu"}}})}},
                                                             {{"sender", "assistant"}, {"content", json::array({{{"type", "thinking"}, {"thinking", "secret"}}, {{"type", "text"}, {"text", "Voici."}}})}}})}},
                             {{"name", "sans identifiant"}},
                             {{"uuid", "vide"}, {"chat_messages", json::array()}}});
    TempDir t;
    util::ZipWriter z;
    REQUIRE(z.open(t.path / "export.zip"));
    z.addData("data/conversations.json", conv.dump());
    z.addData("projects.json", json::array({{{"name", "Sport"}, {"prompt_template", "Tutoie."}, {"docs", json::array({{{"filename", "../../plan.md"}, {"content", "Plan"}}})}}}).dump());
    REQUIRE(z.finish());
    resume::ChatExport e;
    std::string err;
    REQUIRE_MESSAGE(resume::readChatExport(t.path / "export.zip", e, &err), err);
    REQUIRE(e.conversations.size() == 1);
    CHECK(e.unreadable == 1);
    const auto& s = e.conversations.front();
    CHECK(s.title.rfind("Une idée", 0) == 0);
    CHECK(s.project == "Sport");
    CHECK(s.messages == 1);
    CHECK_FALSE(s.selected);
    CHECK(has(s.entries[0].text, "contenu"));
    CHECK(s.entries[1].text == "Voici.");

    resume::ImportPlan pl;
    pl.archiveDir = util::pathToUtf8(t.path / "Historique");
    pl.sources = e.conversations;
    pl.knowledge = e.projects;
    auto r = resume::importAll(pl);
    CHECK(r.added == 1);
    CHECK(r.documents == 2);
    CHECK_FALSE(fs::exists(t.path / "plan.md"));  // un nom de document ne sort jamais du dossier

    util::writeFileAtomic(t.path / "faux.json", "pas du json");
    resume::ChatExport bad;
    CHECK_FALSE(resume::readChatExport(t.path / "faux.json", bad, &err));
}

TEST_CASE("reprise : une archive d'export claude.ai est reconnue, pas une autre") {
    TempDir t;
    auto zip = [&](const char* file, const char* entry) {
        const fs::path p = t.path / file;
        util::ZipWriter z;
        REQUIRE(z.open(p));
        REQUIRE(z.addData(entry, "[]"));
        REQUIRE(z.finish());
        return p;
    };
    CHECK(resume::isChatExport(zip("a.zip", "conversations.json")));
    CHECK(resume::isChatExport(zip("b.ZIP", "data-2026/conversations.json")));
    CHECK_FALSE(resume::isChatExport(zip("c.zip", "claudedesk-projet.json")));
    CHECK_FALSE(resume::isChatExport(zip("d.zip", "mes-conversations.json")));
    util::writeFileAtomic(t.path / "faux.zip", "pas une archive");
    CHECK_FALSE(resume::isChatExport(t.path / "faux.zip"));
    CHECK_FALSE(resume::isChatExport(t.path / "absent.zip"));
}

TEST_CASE("reprise : transcript lisible, découpage, document et extrait") {
    std::vector<claude::Entry> es(4);
    es[0].kind = claude::EntryKind::User, es[0].text = "Début " + std::string(3000, 'a');
    es[1].kind = claude::EntryKind::ToolUse, es[1].toolName = "Edit", es[1].toolInput = R"({"file_path":"src/a.ts"})", es[1].toolResult = "SORTIE";
    es[2].kind = claude::EntryKind::Assistant, es[2].text = std::string(3000, 'b') + " fin";
    es[3].kind = claude::EntryKind::Assistant, es[3].text = "interne", es[3].parentToolUseId = "t";
    std::string md = resume::readableTranscript(es, 1000);
    CHECK(md.size() < 1300);
    CHECK(has(md, "Début"));
    CHECK(has(md, " fin"));
    CHECK(has(md, "- src/a.ts"));
    CHECK_FALSE(has(md, "SORTIE"));
    CHECK_FALSE(has(md, "interne"));

    std::vector<resume::Discussion> ds;
    for (int i = 0; i < 5; ++i) ds.push_back({"D" + std::to_string(i), i == 2 ? "" : std::string(400, 'r'), "", 1, 2});
    auto chunks = resume::recapChunks(ds, 1000);
    CHECK(chunks.size() == 2);
    CHECK(has(chunks[1], "[D4]"));  // la numérotation saute la discussion sans résumé, sans se décaler
    CHECK_FALSE(has(chunks[0], "[D3]"));

    std::string doc = resume::historyDocument("Sport", "## État actuel\nEn ligne [D1].\n\n## Reste à faire\nLes tests.\n## Chronologie\nx", ds);
    CHECK(resume::section(doc, "Reste à faire") == "Les tests.");
    CHECK(has(doc, "[D3]"));
    std::string digest = resume::projectDigest(doc, "C:/p/HISTORIQUE.md");
    CHECK(has(digest, "En ligne"));
    CHECK_FALSE(has(digest, "Chronologie\nx"));
    std::string req = resume::designerRequest("Sport", doc, "#### ff-mobile.md");
    CHECK(has(req, "ff-mobile"));
    CHECK_FALSE(has(req, "## Discussions"));

    claude::DesignerDraft d, back;
    d.targetProject = "C:/p";
    back.fromJson(d.toJson());
    CHECK(back.targetProject == "C:/p");
}

TEST_CASE("reprise : export lisible sans écraser, secrets masqués") {
    TempDir t;
    json e = json::array({{{"kind", "user"}, {"text", "mot de passe : azerty12"}}});
    util::writeFileAtomic(t.path / "c.json", json{{"entries", e}, {"recap", "Court"}}.dump());
    std::vector<resume::ExportItem> items = {{util::pathToUtf8(t.path / "c.json"), "Même : titre", 1790000000}, {util::pathToUtf8(t.path / "c.json"), "Même : titre", 1790000000}};
    fs::path out, out2;
    REQUIRE(resume::exportReadable(t.path, "Sport", "", items, out));
    REQUIRE(resume::exportReadable(t.path, "Sport", "", items, out2));
    CHECK(out != out2);
    int n = 0;
    for (auto& f : fs::directory_iterator(out / "Discussions")) {
        std::string txt;
        util::readFile(f.path(), txt);
        CHECK(has(txt, "[secret masqué]"));
        CHECK_FALSE(has(txt, "azerty12"));
        ++n;
    }
    CHECK(n == 2);
    items.push_back({"absent.json", "Perdue", 1});
    std::string err;
    CHECK_FALSE(resume::exportReadable(t.path, "Sport", "", items, out, nullptr, &err));
    CHECK(has(err, "1 discussion"));
}
