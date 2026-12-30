// Rejoue des lignes réelles du protocole stream-json de Claude Code.
#include <doctest/doctest.h>

#include <filesystem>

#include "claude/ClaudeSession.h"
#include "claude/History.h"
#include "util/Paths.h"
#include "util/Strings.h"

using namespace claude;

TEST_CASE("streaming de texte puis message complet") {
    ClaudeSession s;
    s.state = SessionState::Busy;
    s.handleLine(R"({"type":"system","subtype":"init","session_id":"sid-1","tools":["Bash","Read"],"model":"claude-haiku-5-5","permissionMode":"default","claude_code_version":"2.1.318","mcp_servers":[{"name":"x","status":"connected"}]})");
    CHECK(s.claudeSessionId == "sid-1");
    CHECK(s.tools.size() == 2);
    CHECK(s.activeModel == "claude-haiku-5-5");

    s.handleLine(R"({"type":"stream_event","event":{"type":"content_block_start","index":0,"content_block":{"type":"text","text":""}},"parent_tool_use_id":null})");
    s.handleLine(R"({"type":"stream_event","event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":"Bon"}},"parent_tool_use_id":null})");
    s.handleLine(R"({"type":"stream_event","event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":"jour"}},"parent_tool_use_id":null})");
    REQUIRE(s.entries.size() == 1);
    CHECK(s.entries[0].streaming);
    CHECK(s.entries[0].text == "Bonjour");
    s.handleLine(R"({"type":"stream_event","event":{"type":"content_block_stop","index":0},"parent_tool_use_id":null})");
    s.handleLine(R"({"type":"assistant","message":{"model":"claude-haiku-5-5","id":"msg_1","role":"assistant","content":[{"type":"text","text":"Bonjour !"}],"usage":{"input_tokens":2,"cache_creation_input_tokens":100,"cache_read_input_tokens":1000,"output_tokens":5}},"parent_tool_use_id":null})");
    REQUIRE(s.entries.size() == 1);  // le message complet remplace l'entrée diffusée
    CHECK_FALSE(s.entries[0].streaming);
    CHECK(s.entries[0].text == "Bonjour !");
    CHECK(s.stats.contextTokens == 1107);

    bool finished = false;
    s.onTurnFinished = [&](ClaudeSession&) { finished = true; };
    s.handleLine(R"({"type":"result","subtype":"success","is_error":false,"duration_ms":1901,"duration_api_ms":1641,"total_cost_usd":0.0023,"session_id":"sid-1","usage":{"input_tokens":2,"output_tokens":4},"modelUsage":{"claude-haiku-5-5":{"inputTokens":2,"outputTokens":4,"costUSD":0.0023,"contextWindow":1000000}},"model_usage_since_last_result":{"claude-haiku-5-5":{"inputTokens":2,"outputTokens":4,"cacheReadInputTokens":1000,"cacheCreationInputTokens":100,"costUSD":0.0023,"contextWindow":1000000}}})");
    CHECK(finished);
    CHECK(s.state == SessionState::Idle);
    CHECK(s.stats.turns == 1);
    CHECK(s.stats.costUsd == doctest::Approx(0.0023));
    CHECK(s.stats.contextWindow == 1000000);
    CHECK(s.stats.outputTokens == 4);
}

TEST_CASE("appel d'outil, résultat et demande de permission") {
    ClaudeSession s;
    s.state = SessionState::Busy;
    s.handleLine(R"({"type":"assistant","message":{"id":"m2","content":[{"type":"tool_use","id":"toolu_1","name":"Write","input":{"file_path":"C:\\tmp\\a.txt","content":"hi"}}]},"parent_tool_use_id":null})");
    REQUIRE(s.entries.size() == 1);
    CHECK(s.entries[0].kind == EntryKind::ToolUse);
    CHECK(s.entries[0].text == "Création · C:\\tmp\\a.txt");  // nom de l'outil en clair

    s.handleLine(R"({"type":"control_request","request_id":"req-9","request":{"subtype":"can_use_tool","tool_name":"Write","input":{"file_path":"C:\\tmp\\a.txt","content":"hi"},"permission_suggestions":[{"type":"setMode","mode":"acceptEdits","destination":"session"}],"tool_use_id":"toolu_1"}})");
    REQUIRE(s.permissions.size() == 1);
    CHECK(s.permissions[0].toolName == "Write");
    CHECK_FALSE(s.permissions[0].isQuestion);
    s.respondPermission("req-9", false, "non");
    CHECK(s.permissions.empty());

    s.handleLine(R"({"type":"user","message":{"role":"user","content":[{"type":"tool_result","content":"refusé","is_error":true,"tool_use_id":"toolu_1"}]},"parent_tool_use_id":null})");
    CHECK(s.entries[0].toolResult == "refusé");
    CHECK(s.entries[0].toolError);
}

TEST_CASE("limites d'usage") {
    UsageTracker u;
    u.onRateLimitEvent(nlohmann::json::parse(R"({"status":"allowed","resetsAt":1793829000,"rateLimitType":"five_hour","overageStatus":"rejected","isUsingOverage":false,"unifiedWindows":{"seven_day":{"utilization":0.24,"resetsAt":1794031200,"status":"allowed"},"five_hour":{"utilization":0.12,"resetsAt":1793829000,"status":"allowed"}}})"));
    REQUIRE(u.windows.size() == 2);
    CHECK(u.windows[0].name == "five_hour");  // trié : 5 h d'abord
    CHECK(u.find("seven_day")->utilization == doctest::Approx(0.24));
    CHECK(u.history.size() == 1);
}

TEST_CASE("limites d'usage : rapport de la commande /usage") {
    UsageTracker u;
    // Extrait réel de `claude -p "/usage" --output-format stream-json` (CLI 2.1.330).
    auto rl = nlohmann::json::parse(R"({"limits":[
        {"kind":"session","group":"session","percent":100,"resets_at":"2026-11-22T06:09:59.853610+00:00","severity":"normal","is_active":false},
        {"kind":"weekly_all","group":"weekly","percent":28,"resets_at":"2026-11-28T05:59:59.853630+00:00","severity":"normal","is_active":true}],
        "extra_usage":{"is_enabled":false,"monthly_limit":4000,"used_credits":0,"utilization":0,"currency":"EUR"}})");
    REQUIRE(u.onUsageReport(rl));
    REQUIRE(u.windows.size() == 2);
    CHECK(u.windows[0].name == "five_hour");
    CHECK(u.windows[0].utilization == doctest::Approx(1.0));
    CHECK(u.windows[0].status == "rejected");
    CHECK(u.windows[0].resetsAt == util::unixFromIso("2026-11-22T06:09:59Z"));
    CHECK(u.find("seven_day")->utilization == doctest::Approx(0.28));
    CHECK(u.find("seven_day")->status == "allowed");
    CHECK(u.history.size() == 1);
    CHECK_FALSE(u.onUsageReport(nlohmann::json::object()));
    CHECK(u.history.size() == 1);
}

TEST_CASE("sérialisation d'une session") {
    ClaudeSession s;
    s.title = "Test";
    s.claudeSessionId = "abc";
    s.config.model = "opus";
    s.addSystemNote("note");
    auto j = s.toJson();
    ClaudeSession t;
    t.fromJson(j);
    CHECK(t.title == "Test");
    CHECK(t.claudeSessionId == "abc");
    CHECK(t.config.model == "opus");
    CHECK(t.entries.size() == 1);
    CHECK(t.localId == s.localId);
}

TEST_CASE("outils du fil principal : comptés une fois par bloc, sans ceux des sous-agents") {
    ClaudeSession s;
    // Un message de trois outils (un seul appel API), rejoué en entier puis partiellement : compté une fois.
    s.handleLine(R"({"type":"assistant","message":{"model":"claude-haiku-5-5","id":"msg_t","role":"assistant","content":[{"type":"tool_use","id":"toolu_a","name":"Read","input":{"file_path":"/x"}},{"type":"tool_use","id":"toolu_b","name":"Read","input":{"file_path":"/y"}},{"type":"tool_use","id":"toolu_c","name":"Bash","input":{"command":"ls"}}],"usage":{"input_tokens":2,"output_tokens":9}},"parent_tool_use_id":null})");
    CHECK(s.stats.apiCalls == 1);
    CHECK(s.stats.toolCalls == 3);
    s.handleLine(R"({"type":"assistant","message":{"model":"claude-haiku-5-5","id":"msg_t","role":"assistant","content":[{"type":"tool_use","id":"toolu_a","name":"Read","input":{"file_path":"/x"}}],"usage":{"input_tokens":2,"output_tokens":9}},"parent_tool_use_id":null})");
    CHECK(s.stats.apiCalls == 1);
    CHECK(s.stats.toolCalls == 3);
    // Un outil lancé par un sous-agent n'entre pas dans le compte du fil principal.
    s.handleLine(R"({"type":"assistant","message":{"model":"claude-haiku-5-5","id":"msg_sub","role":"assistant","content":[{"type":"tool_use","id":"toolu_s","name":"Grep","input":{"pattern":"x"}}]},"parent_tool_use_id":"toolu_c"})");
    CHECK(s.stats.toolCalls == 3);
    // Les stats se sauvegardent et se relisent avec le compte.
    ClaudeSession t;
    t.stats.fromJson(s.stats.toJson());
    CHECK(t.stats.toolCalls == 3);
}

TEST_CASE("identifiant des messages enregistré") {
    ClaudeSession s;
    Entry u;
    u.kind = EntryKind::User;
    u.text = "Bonjour";
    u.uuid = "u-1";
    s.entries.push_back(u);
    ClaudeSession r;
    r.fromJson(s.toJson());
    REQUIRE(r.entries.size() == 1);
    CHECK(r.entries[0].uuid == "u-1");
}

TEST_CASE("copie d'une session : fichier à part, original intact") {
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / ("cd_copie_" + util::newUuid().substr(0, 8));
    const std::string id = util::newUuid(), line = "{\"type\":\"user\",\"sessionId\":\"" + id + "\",\"p\":\"/x/" + id + "/f.txt\"}\n";
    fs::create_directories(root / "file-history" / id);
    REQUIRE(util::writeFileAtomic(root / "projects" / "C--x" / (id + ".jsonl"), line));
    REQUIRE(util::writeFileAtomic(root / "file-history" / id / "abc.v1", "avant"));
    const std::string copy = duplicateSession(id, root);
    REQUIRE(copy.size() == id.size());
    CHECK(copy != id);
    std::string text;
    REQUIRE(util::readFile(root / "projects" / "C--x" / (copy + ".jsonl"), text));
    // L'identifiant change, pas les chemins vers les fichiers gardés par l'originale.
    CHECK(text == "{\"type\":\"user\",\"sessionId\":\"" + copy + "\",\"p\":\"/x/" + id + "/f.txt\"}\n");
    CHECK(fs::exists(root / "file-history" / copy / "abc.v1"));
    REQUIRE(util::readFile(root / "projects" / "C--x" / (id + ".jsonl"), text));
    CHECK(text == line);
    CHECK(duplicateSession("inconnue", root).empty());
    CHECK(duplicateSession("", root).empty());
    CHECK(duplicateSession("../x", root).empty());
    fs::remove_all(root);
}

TEST_CASE("retour en arrière sans session : le fil est raccourci, le texte rendu") {
    ClaudeSession s;
    for (const char* t : {"un", "deux"}) {
        Entry u, a;
        u.kind = EntryKind::User, u.text = t, u.uuid = t;
        a.kind = EntryKind::Assistant, a.text = "ok";
        s.entries.push_back(u);
        s.entries.push_back(a);
    }
    std::string back, error = "?";
    s.onRewound = [&](ClaudeSession&, const std::string& t, const std::string& e) { back = t, error = e; };
    CHECK_FALSE(s.previewRewind(1));  // pas un message de l'utilisateur
    CHECK_FALSE(s.previewRewind(9));
    CHECK_FALSE(s.applyRewind(false));  // rien de demandé
    REQUIRE(s.previewRewind(2));
    CHECK(s.rewind().phase == Rewind::Phase::Ready);
    CHECK_FALSE(s.rewind().canFiles);
    s.cancelRewind();
    CHECK(s.entries.size() == 4);
    REQUIRE(s.previewRewind(2));
    REQUIRE(s.applyRewind(true));
    CHECK(back == "deux");
    CHECK(error.empty());
    CHECK(s.entries.size() == 2);
    CHECK(s.entries[0].uuid.empty());  // session abandonnée
    CHECK(s.rewind().phase == Rewind::Phase::None);
    s.state = SessionState::Busy;
    CHECK_FALSE(s.previewRewind(0));
}
