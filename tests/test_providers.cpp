// Comptes d'IA multiples : catalogue, carnet, journal d'usage, traduction Anthropic ⇄ OpenAI, routeur, passerelle.
#include <doctest/doctest.h>

#include <atomic>
#include <chrono>
#include <thread>

#include <nlohmann/json.hpp>

#include "providers/Accounts.h"
#include "providers/Catalog.h"
#include "providers/Gateway.h"
#include "providers/Hub.h"
#include "providers/Ledger.h"
#include "providers/Router.h"
#include "providers/Translate.h"
#include "providers/Upstream.h"
#include "util/Paths.h"
#include "util/Strings.h"

using namespace prov;
using nlohmann::json;

namespace {

int64_t kNow = 1765800000;  // 15/12/2025, valeur fixe

std::string joinEvents(const std::string& sse, std::vector<json>* events = nullptr) {
    SseParser p;
    std::string types;
    for (auto& e : p.feed(sse)) {
        json j = json::parse(e.data);
        types += j.value("type", "") + ";";
        if (events) events->push_back(j);
    }
    return types;
}


}  // namespace

// --- Catalogue ----------------------------------------------------------------------------------------------------

TEST_CASE("fournisseurs : catalogue et niveaux") {
    REQUIRE(findProvider("nvidia_nim") != nullptr);
    CHECK(findProvider("nvidia_nim")->format == ApiFormat::OpenAI);
    CHECK(findProvider("deepseek")->format == ApiFormat::Anthropic);
    CHECK(findProvider("claude_sub")->format == ApiFormat::ClaudeDirect);
    CHECK(findProvider("inexistant") == nullptr);

    CHECK(tierOfModel("claude-haiku-4-5-20251001") == TierHaiku);
    CHECK(tierOfModel("sonnet") == TierSonnet);
    CHECK(tierOfModel("claude-opus-5-5") == TierOpus);
    CHECK(tierOfModel("fable") == TierOpus);
    CHECK(tierOfModel("qwen") == TierNone);

    ModelMap m{"", "gros", "petit"};
    CHECK(m.forTier(TierOpus) == "gros");   // pas d'opus : le niveau inférieur
    CHECK(m.forTier(TierHaiku) == "petit");
    ModelMap only{"", "", "seul"};
    CHECK(only.forTier(TierOpus) == "seul");
    ModelMap top{"opus-like", "", ""};
    CHECK(top.forTier(TierHaiku) == "opus-like");  // rien en dessous : le plus proche au-dessus
}

// --- Carnet -------------------------------------------------------------------------------------------------------

TEST_CASE("fournisseurs : carnet, ids uniques et aller-retour JSON") {
    AccountBook b;
    Account& a1 = b.addFromProvider("groq", kNow);
    std::string id1 = a1.id;
    Account& a2 = b.addFromProvider("groq", kNow);
    CHECK(a2.id != id1);
    CHECK(a2.label == "Groq 2");
    CHECK(b.find(id1)->plan == PlanKind::Free);
    b.find(id1)->limitsCustom = true;
    b.find(id1)->limits.rpm = 7;
    b.find(id1)->models = {"", "m-sonnet", "m-haiku"};
    Subscription& s = b.addSubscription("Claude Pro", kNow);
    s.price = 18;
    b.find(id1)->subscription = s.id;
    b.policy.mode = RoutingMode::Max;
    b.policy.reserve = 0.2;

    AccountBook c;
    c.fromJson(b.toJson());
    REQUIRE(c.accounts.size() == 2);
    CHECK(c.find(id1)->effectiveLimits().rpm == 7);
    CHECK(c.find(id1)->effectiveModels().sonnet == "m-sonnet");
    CHECK(c.find(id1)->subscription == s.id);
    CHECK(c.policy.mode == RoutingMode::Max);
    CHECK(c.policy.reserve == doctest::Approx(0.2));
    REQUIRE(c.subscriptions.size() == 1);
    CHECK(c.subscriptions[0].price == doctest::Approx(18));

    // Le compte Claude par défaut n'est jamais stocké ; l'id est réservé.
    json j = b.toJson();
    j["accounts"].push_back({{"id", kDefaultClaudeAccount}, {"provider", "claude_sub"}});
    c.fromJson(j);
    CHECK(c.find(kDefaultClaudeAccount) == nullptr);

    CHECK(c.removeSubscription(s.id));
    CHECK(c.find(id1)->subscription.empty());
}

TEST_CASE("fournisseurs : abonnements (coût mensuel, échéance, total)") {
    AccountBook b;
    Subscription& s = b.addSubscription("Pro", kNow);
    s.price = 216;
    s.periodMonths = 12;
    s.currency = "€";
    CHECK(s.monthlyCost() == doctest::Approx(18));
    int64_t next = s.nextRenewal(kNow);
    CHECK(next > kNow);
    CHECK(next - kNow <= 366LL * 86400);
    Subscription& m = b.addSubscription("GLM", kNow);
    m.price = 6;
    m.currency = "$";
    CHECK(b.monthlyTotalText(kNow).find("18 €") != std::string::npos);
    CHECK(b.monthlyTotalText(kNow).find("6 $") != std::string::npos);
    m.status = SubStatus::Cancelled;
    CHECK(m.monthlyCost() == 0);
    CHECK(m.nextRenewal(kNow) == 0);
    CHECK(b.monthlyTotalText(kNow).find("$") == std::string::npos);
    // Mensuel : prochaine échéance dans le mois qui vient
    Subscription& t = b.addSubscription("Mensuel", kNow - 40 * 86400);
    t.price = 20;
    int64_t n = t.nextRenewal(kNow);
    CHECK(n > kNow);
    CHECK(n - kNow <= 32LL * 86400);
}

// --- Journal d'usage ----------------------------------------------------------------------------------------------

TEST_CASE("fournisseurs : débit par minute, quota du jour (réserve), pause, budget") {
    AccountBook b;
    b.accounts.reserve(8);  // références stables pendant le test
    Account& a = b.addFromProvider("groq", kNow);
    a.limitsCustom = true;
    a.limits = {3, 10, 0, 0, 0, 0, 0};
    Ledger L;
    for (int i = 0; i < 3; ++i) L.record(a.id, UsageRecord{kNow - 10 + i, 100, 50});
    Availability av = L.check(a, kNow, 0.1);
    CHECK_FALSE(av.ok);
    CHECK(av.reason.find("req/min") != std::string::npos);
    CHECK(av.retryAt == kNow - 10 + 61);
    // Une minute plus tard : libre, mais 3/10 du jour
    av = L.check(a, kNow + 70, 0.1);
    CHECK(av.ok);
    CHECK(av.dayFraction == doctest::Approx(0.3));
    // 9/10 avec 10 % de réserve : arrêt
    for (int i = 0; i < 6; ++i) L.record(a.id, UsageRecord{kNow + 100 + i * 30, 10, 10});
    av = L.check(a, kNow + 400, 0.1);
    CHECK_FALSE(av.ok);
    CHECK(av.reason.find("limite du jour") != std::string::npos);

    Account& p = b.addFromProvider("deepseek", kNow);
    p.monthlyBudget = 1.0;
    UsageRecord r{kNow, 1000, 1000};
    r.costUsd = 1.2;
    L.record(p.id, r);
    av = L.check(p, kNow, 0.1);
    CHECK_FALSE(av.ok);
    CHECK(av.reason.find("budget du mois") != std::string::npos);

    Account& q = b.addFromProvider("cerebras", kNow);
    L.setCooldown(q.id, kNow + 30, "HTTP 429", kNow, true);
    CHECK_FALSE(L.check(q, kNow, 0.1).ok);
    CHECK(L.check(q, kNow, 0.1).retryAt == kNow + 30);  // refus de débit : la passerelle peut l'attendre
    CHECK(L.check(q, kNow + 31, 0.1).ok);
    // Panne : compte écarté pendant la pause, sans attente (un serveur arrêté ne doit pas bloquer la conversation)
    L.setCooldown(q.id, kNow + 100, "connexion impossible", kNow + 40);
    CHECK_FALSE(L.check(q, kNow + 50, 0.1).ok);
    CHECK(L.check(q, kNow + 50, 0.1).retryAt == 0);

    // Persistance
    Ledger L2;
    L2.fromJson(L.toJson(kNow + 400));
    CHECK(L2.day(a.id, kNow + 400).requests == 9);
    CHECK_FALSE(L2.check(a, kNow + 400, 0.1).ok);
}

TEST_CASE("fournisseurs : économie du mois") {
    Ledger L;
    UsageRecord r{kNow, 1000000, 100000};
    r.equivUsd = 4.5;
    L.record("groq-1", r);
    UsageRecord c{kNow, 1000, 1000};
    c.equivUsd = 2;
    L.record(kDefaultClaudeAccount, c);
    CHECK(L.savedThisMonth(kNow, {kDefaultClaudeAccount}) == doctest::Approx(4.5));
}

// --- Traduction ---------------------------------------------------------------------------------------------------

TEST_CASE("traduction : requête Messages → Chat Completions") {
    json req = json::parse(R"({
      "model": "claude-sonnet-4-5", "max_tokens": 32000, "stream": true,
      "system": [{"type":"text","text":"Tu es utile."},{"type":"text","text":"Sois bref."}],
      "tools": [{"name":"Read","description":"lit","input_schema":{"$schema":"x","type":"object","properties":{"p":{"type":"string"}},"additionalProperties":false}}],
      "messages": [
        {"role":"user","content":"Lis a.txt"},
        {"role":"assistant","content":[{"type":"thinking","thinking":"hmm","signature":"sig"},{"type":"text","text":"Je lis."},{"type":"tool_use","id":"toolu_abc","name":"Read","input":{"p":"a.txt"}}]},
        {"role":"user","content":[{"type":"tool_result","tool_use_id":"toolu_abc","content":[{"type":"text","text":"bonjour"}]},{"type":"text","text":"Et ensuite ?"}]}
      ]})");
    json out = anthropicToOpenAI(req, {"qwen", 8192, false});
    CHECK(out["model"] == "qwen");
    CHECK(out["max_tokens"] == 8192);
    CHECK(out["stream"] == true);
    CHECK(out["stream_options"]["include_usage"] == true);
    auto& m = out["messages"];
    REQUIRE(m.size() == 5);
    CHECK(m[0]["role"] == "system");
    CHECK(m[0]["content"] == "Tu es utile.\nSois bref.");
    CHECK(m[1]["content"] == "Lis a.txt");
    CHECK(m[2]["role"] == "assistant");
    CHECK(m[2]["content"] == "Je lis.");  // réflexion retirée
    CHECK(m[2]["tool_calls"][0]["id"] == "toolu_abc");
    CHECK(json::parse(m[2]["tool_calls"][0]["function"]["arguments"].get<std::string>())["p"] == "a.txt");
    CHECK(m[3]["role"] == "tool");  // le résultat suit l'appel, avant le texte de l'utilisateur
    CHECK(m[3]["tool_call_id"] == "toolu_abc");
    CHECK(m[3]["content"] == "bonjour");
    CHECK(m[4]["role"] == "user");
    CHECK(m[4]["content"] == "Et ensuite ?");
    auto& fn = out["tools"][0]["function"];
    CHECK(fn["name"] == "Read");
    CHECK_FALSE(fn["parameters"].contains("$schema"));
    CHECK(fn["parameters"].contains("additionalProperties"));  // gardé hors mode strict

    json strict = anthropicToOpenAI(req, {"g", 0, true});
    CHECK_FALSE(strict["tools"][0]["function"]["parameters"].contains("additionalProperties"));
    CHECK(strict["max_tokens"] == 32000);
}

TEST_CASE("traduction : messages utilisateur consécutifs fusionnés (alternance des rôles)") {
    json req = json::parse(R"({"model":"x","max_tokens":10,"messages":[
      {"role":"user","content":"Demande"},{"role":"user","content":[{"type":"text","text":"# Environment"}]}]})");
    json out = anthropicToOpenAI(req, {});
    REQUIRE(out["messages"].size() == 1);
    CHECK(out["messages"][0]["content"] == "Demande\n\n# Environment");
}

TEST_CASE("traduction : images et appel sans texte") {
    json req = json::parse(R"({"model":"x","max_tokens":10,"messages":[
      {"role":"user","content":[{"type":"text","text":"Regarde"},{"type":"image","source":{"type":"base64","media_type":"image/png","data":"AAA"}}]},
      {"role":"assistant","content":[{"type":"tool_use","id":"toolu_1","name":"Bash","input":{}}]}]})");
    json out = anthropicToOpenAI(req, {});
    auto& u = out["messages"][0]["content"];
    REQUIRE(u.is_array());
    CHECK(u[1]["image_url"]["url"] == "data:image/png;base64,AAA");
    CHECK(out["messages"][1]["content"].is_null());
    CHECK(out["messages"][1]["tool_calls"][0]["function"]["arguments"] == "{}");
}

TEST_CASE("traduction : flux OpenAI → flux Messages (texte puis appel d'outil en morceaux)") {
    StreamTranslator tr("claude-haiku-4-5", 120);
    std::string sse;
    sse += tr.onChunk(json::parse(R"({"choices":[{"delta":{"role":"assistant","content":""}}]})"));
    sse += tr.onChunk(json::parse(R"({"choices":[{"delta":{"reasoning_content":"je réfléchis"}}]})"));
    sse += tr.onChunk(json::parse(R"({"choices":[{"delta":{"content":"Bon"}}]})"));
    sse += tr.onChunk(json::parse(R"({"choices":[{"delta":{"content":"jour"}}]})"));
    sse += tr.onChunk(json::parse(R"({"choices":[{"delta":{"tool_calls":[{"index":0,"id":"call_1","function":{"name":"Read","arguments":""}}]}}]})"));
    sse += tr.onChunk(json::parse(R"({"choices":[{"delta":{"tool_calls":[{"index":0,"function":{"arguments":"{\"p\":"}}]}}]})"));
    sse += tr.onChunk(json::parse(R"({"choices":[{"delta":{"tool_calls":[{"index":0,"function":{"arguments":"\"a\"}"}}]}}]})"));
    sse += tr.onChunk(json::parse(R"({"choices":[{"delta":{"tool_calls":[{"index":1,"id":"call_2","function":{"name":"Glob","arguments":"{}"}}]}}]})"));
    sse += tr.onChunk(json::parse(R"({"choices":[{"delta":{},"finish_reason":"tool_calls"}]})"));
    sse += tr.onChunk(json::parse(R"({"choices":[],"usage":{"prompt_tokens":500,"completion_tokens":42}})"));
    sse += tr.finish();
    std::vector<json> ev;
    std::string types = joinEvents(sse, &ev);
    CHECK(types ==
          "message_start;content_block_start;content_block_delta;content_block_delta;content_block_stop;"
          "content_block_start;content_block_delta;content_block_delta;content_block_stop;"
          "content_block_start;content_block_delta;content_block_stop;message_delta;message_stop;");
    CHECK(ev[0]["message"]["model"] == "claude-haiku-4-5");
    CHECK(ev[1]["content_block"]["type"] == "text");
    CHECK(ev[2]["delta"]["text"] == "Bon");
    CHECK(ev[5]["index"] == 1);
    CHECK(ev[5]["content_block"]["name"] == "Read");
    std::string id = ev[5]["content_block"]["id"];
    CHECK(util::startsWith(id, "toolu_"));
    CHECK(ev[6]["delta"]["partial_json"].get<std::string>() + ev[7]["delta"]["partial_json"].get<std::string>() == "{\"p\":\"a\"}");
    CHECK(ev[9]["content_block"]["name"] == "Glob");
    CHECK(ev[12]["delta"]["stop_reason"] == "tool_use");
    CHECK(ev[12]["usage"]["output_tokens"] == 42);
    CHECK(ev[12]["usage"]["input_tokens"] == 500);
    CHECK(tr.usage().known);
    CHECK(sse.find("réfléchis") == std::string::npos);  // réflexion jamais renvoyée
}

TEST_CASE("traduction : flux sans index (Gemini) et arguments avant le nom") {
    StreamTranslator tr("claude-sonnet-4-5", 10);
    std::string sse;
    sse += tr.onChunk(json::parse(R"({"choices":[{"delta":{"tool_calls":[{"id":"a","function":{"name":"Read","arguments":"{\"x\":1}"}}]}}]})"));
    sse += tr.onChunk(json::parse(R"({"choices":[{"delta":{"tool_calls":[{"id":"b","function":{"name":"Grep","arguments":"{}"}}]}}]})"));
    sse += tr.onChunk(json::parse(R"({"choices":[{"delta":{},"finish_reason":"stop"}]})"));
    sse += tr.finish();
    std::vector<json> ev;
    joinEvents(sse, &ev);
    int tools = 0;
    for (auto& e : ev)
        if (e["type"] == "content_block_start" && e["content_block"]["type"] == "tool_use") ++tools;
    CHECK(tools == 2);
    CHECK(ev[ev.size() - 2]["delta"]["stop_reason"] == "tool_use");

    StreamTranslator t2("m", 0);
    std::string s2 = t2.onChunk(json::parse(R"({"choices":[{"delta":{"tool_calls":[{"index":0,"function":{"arguments":"{\"a\""}}]}}]})"));
    s2 += t2.onChunk(json::parse(R"({"choices":[{"delta":{"tool_calls":[{"index":0,"id":"c","function":{"name":"Edit","arguments":":2}"}}]}}]})"));
    s2 += t2.finish();
    std::vector<json> e2;
    joinEvents(s2, &e2);
    std::string args;
    for (auto& e : e2)
        if (e["type"] == "content_block_delta") args += e["delta"].value("partial_json", "");
    CHECK(args == "{\"a\":2}");
}

TEST_CASE("traduction : réponse vide, longueur, sans flux") {
    StreamTranslator tr("m", 0);
    std::string sse = tr.onChunk(json::parse(R"({"choices":[{"delta":{},"finish_reason":"length"}]})"));
    sse += tr.finish();
    std::vector<json> ev;
    joinEvents(sse, &ev);
    CHECK(ev[1]["content_block"]["type"] == "text");  // un bloc vide, comme l'API Messages
    CHECK(ev[ev.size() - 2]["delta"]["stop_reason"] == "max_tokens");
    CHECK(tr.finish().empty());  // idempotent

    json resp = json::parse(R"({"choices":[{"message":{"content":"Salut","tool_calls":[{"id":"x1","function":{"name":"Read","arguments":"{\"p\":1}"}}]},"finish_reason":"tool_calls"}],"usage":{"prompt_tokens":9,"completion_tokens":3}})");
    json a = openAIToAnthropic(resp, "claude-haiku-4-5");
    CHECK(a["content"][0]["text"] == "Salut");
    CHECK(a["content"][1]["input"]["p"] == 1);
    CHECK(a["stop_reason"] == "tool_use");
    CHECK(a["usage"]["output_tokens"] == 3);
}

TEST_CASE("traduction : SSE découpé n'importe où") {
    std::string all = "event: a\ndata: {\"x\":1}\n\n: commentaire\n\ndata: {\"y\":\r\ndata: 2}\r\n\r\ndata: [DONE]\n\n";
    SseParser p;
    std::vector<SseParser::Event> ev;
    for (char ch : all)
        for (auto& e : p.feed(std::string(1, ch))) ev.push_back(e);
    REQUIRE(ev.size() == 3);
    CHECK(ev[0].event == "a");
    CHECK(json::parse(ev[1].data)["y"] == 2);
    CHECK(ev[2].data == "[DONE]");
}

TEST_CASE("traduction : relais Anthropic sans réflexion") {
    AnthropicStreamFilter f("claude-sonnet-4-5");
    std::string out;
    auto feed = [&](const char* ev, const char* data) { out += f.onEvent({ev, data}); };
    feed("message_start", R"({"type":"message_start","message":{"model":"deepseek-chat","usage":{"input_tokens":77,"output_tokens":1}}})");
    feed("content_block_start", R"({"type":"content_block_start","index":0,"content_block":{"type":"thinking","thinking":""}})");
    feed("content_block_delta", R"({"type":"content_block_delta","index":0,"delta":{"type":"thinking_delta","thinking":"x"}})");
    feed("content_block_stop", R"({"type":"content_block_stop","index":0})");
    feed("content_block_start", R"({"type":"content_block_start","index":1,"content_block":{"type":"text","text":""}})");
    feed("content_block_delta", R"({"type":"content_block_delta","index":1,"delta":{"type":"text_delta","text":"ok"}})");
    feed("content_block_stop", R"({"type":"content_block_stop","index":1})");
    feed("message_delta", R"({"type":"message_delta","delta":{"stop_reason":"end_turn"},"usage":{"output_tokens":5}})");
    feed("message_stop", R"({"type":"message_stop"})");
    std::vector<json> ev;
    std::string types = joinEvents(out, &ev);
    CHECK(types == "message_start;content_block_start;content_block_delta;content_block_stop;message_delta;message_stop;");
    CHECK(ev[0]["message"]["model"] == "claude-sonnet-4-5");
    CHECK(ev[1]["index"] == 0);  // renuméroté
    CHECK(f.usage().inputTokens == 77);
    CHECK(f.usage().outputTokens == 5);
    CHECK(f.sawMessageStop());

    json req = json::parse(R"({"model":"claude-opus","max_tokens":64000,"context_management":{},"messages":[{"role":"assistant","content":[{"type":"thinking","thinking":"a","signature":"s"},{"type":"text","text":"b"}]}]})");
    json p = prepareAnthropicPassthrough(req, "glm-4.6", 8000);
    CHECK(p["model"] == "glm-4.6");
    CHECK(p["max_tokens"] == 8000);
    CHECK(p["messages"][0]["content"].size() == 1);
    CHECK_FALSE(p.contains("context_management"));
}

TEST_CASE("traduction : erreurs") {
    CHECK(anthropicError(429, "x")["error"]["type"] == "rate_limit_error");
    CHECK(anthropicError(529, "x")["error"]["type"] == "overloaded_error");
    CHECK(upstreamErrorMessage(R"({"error":{"message":"Rate limit reached"}})") == "Rate limit reached");
    CHECK(upstreamErrorMessage(R"([{"error":{"code":429,"message":"quota"}}])") == "quota");
    CHECK(upstreamErrorMessage("texte brut") == "texte brut");
}

// --- Routeur ------------------------------------------------------------------------------------------------------

TEST_CASE("routeur : politique, niveaux, confidentialité, secours") {
    AccountBook b;
    Ledger L;
    Router R;
    b.accounts.reserve(8);
    Account& nim = b.addFromProvider("nvidia_nim", kNow);
    Account& gem = b.addFromProvider("gemini", kNow);  // peut entraîner ses modèles
    Account& loc = b.addFromProvider("llamacpp", kNow);
    Account& ds = b.addFromProvider("deepseek", kNow);  // payant sans budget
    std::string nimId = nim.id, gemId = gem.id, locId = loc.id, dsId = ds.id;
    std::vector<ClaudeAccountState> claude = {{kDefaultClaudeAccount, 0.3, 0.2, true, true}};

    RouteRequest agentHaiku{Role::Agent, "haiku", "medium"};
    RouteDecision d = R.decide(agentHaiku, b, L, claude, kNow);
    CHECK(d.account == kDefaultClaudeAccount);  // politique « Claude seulement »

    // L'orchestrateur peut toujours confier une tâche Sonnet à un compte gratuit, quel que soit le mode.
    d = R.decide(RouteRequest{Role::Agent, "sonnet", "medium", nimId}, b, L, claude, kNow);
    CHECK(d.viaGateway);
    CHECK(d.account == nimId);
    d = R.decide(RouteRequest{Role::Agent, "sonnet", "high", "gratuit"}, b, L, claude, kNow);
    CHECK(d.viaGateway);
    CHECK(d.account == nimId);
    CHECK(std::find(d.chain.begin(), d.chain.end(), locId) == d.chain.end());  // le local plafonne à Haiku

    b.policy.mode = RoutingMode::Balanced;
    d = R.decide(agentHaiku, b, L, claude, kNow);
    CHECK(d.viaGateway);
    CHECK(d.account == nimId);  // gratuit avant local, priorité
    CHECK(std::find(d.chain.begin(), d.chain.end(), dsId) == d.chain.end());  // payant sans budget écarté
    CHECK(std::find(d.chain.begin(), d.chain.end(), locId) != d.chain.end());

    RouteRequest agentSonnet{Role::Agent, "sonnet", "medium"};
    CHECK(R.decide(agentSonnet, b, L, claude, kNow).account == kDefaultClaudeAccount);
    b.policy.mode = RoutingMode::Max;
    d = R.decide(agentSonnet, b, L, claude, kNow);
    CHECK(d.viaGateway);
    CHECK(std::find(d.chain.begin(), d.chain.end(), locId) == d.chain.end());  // le local est au niveau Haiku
    CHECK(R.decide(RouteRequest{Role::Agent, "opus"}, b, L, claude, kNow).account == kDefaultClaudeAccount);
    CHECK(R.decide(RouteRequest{Role::Brain, "sonnet"}, b, L, claude, kNow).account == kDefaultClaudeAccount);

    // Projet confidentiel : jamais vers un compte qui peut entraîner ses modèles, ni non approuvé.
    RouteRequest secret = agentHaiku;
    secret.sensitive = true;
    d = R.decide(secret, b, L, claude, kNow);
    CHECK(d.account == locId);

    // Comptes gratuits épuisés : secours Claude
    L.setCooldown(nimId, kNow + 600, "429", kNow);
    L.setCooldown(gemId, kNow + 600, "429", kNow);
    L.setCooldown(locId, kNow + 600, "429", kNow);
    d = R.decide(agentHaiku, b, L, claude, kNow);
    CHECK(d.account == kDefaultClaudeAccount);
    CHECK(d.reason.find("indisponibles") != std::string::npos);
    b.policy.fallbackToClaude = false;
    d = R.decide(agentHaiku, b, L, claude, kNow);
    CHECK(d.viaGateway);  // attend un compte gratuit

    // Payant avec budget : admis, après les gratuits
    b.find(dsId)->monthlyBudget = 5;
    b.policy.fallbackToClaude = true;
    d = R.decide(agentHaiku, b, L, claude, kNow);
    CHECK(d.account == dsId);

    // Choix explicite
    d = R.decide(RouteRequest{Role::Chat, "sonnet", "", gemId}, b, L, claude, kNow);
    CHECK(d.account == gemId);
    d = R.decide(RouteRequest{Role::Chat, "sonnet", "", "claude"}, b, L, claude, kNow);
    CHECK(d.account == kDefaultClaudeAccount);
    // Récaps : gratuits même en « Économie », niveau Haiku
    L.clearCooldown(nimId);
    b.policy.mode = RoutingMode::Balanced;
    d = R.decide(RouteRequest{Role::Recap, "haiku"}, b, L, claude, kNow);
    CHECK(d.account == nimId);
}

TEST_CASE("routeur : plusieurs comptes Claude, le moins entamé d'abord") {
    AccountBook b;
    Ledger L;
    Router R;
    Account& second = b.addFromProvider("claude_sub", kNow);
    std::string sid = second.id;
    std::vector<ClaudeAccountState> claude = {{kDefaultClaudeAccount, 0.7, 0.2, true, true}, {sid, 0.2, 0.1, true, true}};
    RouteDecision d = R.decide(RouteRequest{Role::Brain, "opus"}, b, L, claude, kNow);
    CHECK(d.account == sid);
    claude[1].fiveHour = 0.95;  // au-delà du plafond (90 %)
    CHECK(R.decide(RouteRequest{Role::Brain, "opus"}, b, L, claude, kNow).account == kDefaultClaudeAccount);
    b.policy.balanceClaude = false;
    claude[1].fiveHour = 0.1;
    CHECK(R.decide(RouteRequest{Role::Brain, "opus"}, b, L, claude, kNow).account == kDefaultClaudeAccount);
}

// --- Passerelle ---------------------------------------------------------------------------------------------------

namespace {

UpstreamResult callGateway(Gateway& g, const std::string& path, const json& body, const std::string& token,
                           std::string* streamed = nullptr) {
    UpstreamRequest r;
    r.url = g.baseUrl() + path;
    r.body = body.dump();
    r.headers = {{"Content-Type", "application/json"}, {"x-api-key", token}};
    r.idleTimeoutMs = 20000;
    if (!streamed) return upstreamFetch(r, {});
    return upstreamFetch(r, [&](const char* d, size_t n) {
        streamed->append(d, n);
        return true;
    });
}

std::string openAiStream(const std::string& text) {
    std::string s;
    s += "data: " + json{{"choices", json::array({json{{"delta", {{"content", text}}}}})}}.dump() + "\n\n";
    s += "data: " + json{{"choices", json::array({json{{"delta", json::object()}, {"finish_reason", "stop"}}})}}.dump() + "\n\n";
    s += "data: " + json{{"choices", json::array()}, {"usage", {{"prompt_tokens", 11}, {"completion_tokens", 2}}}}.dump() + "\n\n";
    s += "data: [DONE]\n\n";
    return s;
}

}  // namespace

TEST_CASE("passerelle : flux traduit, bascule sur le secours, erreur marquée") {
    Ledger L;
    Gateway g(L);
    AccountBook b;
    b.accounts.reserve(8);
    Account& a1 = b.addFromProvider("groq", kNow);
    Account& a2 = b.addFromProvider("cerebras", kNow);
    std::string id1 = a1.id, id2 = a2.id;
    g.setAccounts(b.accounts, {{id1, "k1"}, {id2, "k2"}});
    g.setMaxQueueWait(0);

    std::atomic<int> calls1{0}, calls2{0};
    std::string lastModel, lastAuth;
    std::mutex mu;
    g.setUpstream([&](const UpstreamRequest& r, const std::function<bool(const char*, size_t)>& onData) {
        UpstreamResult res;
        json body = json::parse(r.body);
        bool first = r.url.find("groq") != std::string::npos;
        {
            std::lock_guard lock(mu);
            lastModel = body.value("model", "");
            for (auto& [k, v] : r.headers)
                if (k == "Authorization") lastAuth = v;
        }
        if (first) {
            ++calls1;
            res.status = 429;
            res.headers["retry-after"] = "30";
            res.body = R"({"error":{"message":"Rate limit reached for requests"}})";
            return res;
        }
        ++calls2;
        res.status = 200;
        std::string s = openAiStream("Bonjour");
        if (onData) onData(s.data(), s.size());
        else res.body = s;
        return res;
    });
    std::string err;
    REQUIRE(g.start(0, &err));
    std::string route = g.addRoute({{id1, id2}, TierHaiku, "test"});

    json req = {{"model", "claude-haiku-4-5"},
                {"max_tokens", 100},
                {"stream", true},
                {"messages", json::array({json{{"role", "user"}, {"content", "Salut"}}})}};

    // Jeton invalide : refus
    UpstreamResult bad = callGateway(g, "/r/" + route + "/v1/messages", req, "faux");
    CHECK(bad.status == 401);

    std::string streamed;
    UpstreamResult ok = callGateway(g, "/r/" + route + "/v1/messages?beta=true", req, g.secret(), &streamed);
    CHECK(ok.status == 200);
    CHECK(calls1 == 1);
    CHECK(calls2 == 1);
    CHECK(lastAuth == "Bearer k2");
    CHECK(lastModel == "llama3.1-8b");  // modèle « haiku » du catalogue Cerebras
    std::vector<json> ev;
    std::string types = joinEvents(streamed, &ev);
    CHECK(types.find("message_start;content_block_start;content_block_delta;") == 0);
    CHECK(streamed.find("Bonjour") != std::string::npos);
    CHECK(types.find("message_stop;") != std::string::npos);
    CHECK(g.currentAccount(route) == id2);
    // Le compte refusé est en pause, l'usage est compté
    CHECK(L.health(id1).cooldownUntil > util::nowUnix() + 20);
    for (int i = 0; i < 100 && L.day(id2, util::nowUnix()).requests == 0; ++i)  // inscrit après l'envoi de la réponse
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    CHECK(L.day(id2, util::nowUnix()).requests == 1);
    CHECK(L.day(id2, util::nowUnix()).inputTokens == 11);
    L.addEquivalent(id2, util::nowUnix(), 0.25);
    CHECK(L.day(id2, util::nowUnix()).equivUsd == doctest::Approx(0.25));
    CHECK(L.day(id2, util::nowUnix()).requests == 1);

    // Deuxième requête : le secours est retenu, le premier (en pause) n'est même pas essayé
    streamed.clear();
    callGateway(g, "/r/" + route + "/v1/messages", req, g.secret(), &streamed);
    CHECK(calls1 == 1);
    CHECK(calls2 == 2);

    // Plus aucun compte : erreur 400 marquée [ClaudeDesk] (Claude Code ne réessaie pas en boucle)
    L.setCooldown(id2, util::nowUnix() + 600, "panne", util::nowUnix());
    UpstreamResult none = callGateway(g, "/r/" + route + "/v1/messages", req, g.secret());
    CHECK(none.status == 400);
    CHECK(none.body.find(kGatewayMarker) != std::string::npos);
    CHECK(none.body.find("Aucun compte disponible") != std::string::npos);

    // count_tokens : estimation locale
    UpstreamResult ct = callGateway(g, "/r/" + route + "/v1/messages/count_tokens", req, g.secret());
    CHECK(ct.status == 200);
    CHECK(json::parse(ct.body)["input_tokens"].get<int>() > 0);

    // Route inconnue
    CHECK(callGateway(g, "/r/inconnue/v1/messages", req, g.secret()).status == 404);

    auto events = g.drainEvents();
    bool sawFailover = false;
    for (auto& e : events)
        if (e.failover && e.account == id1) sawFailover = true;
    CHECK(sawFailover);
    g.stop();
}

TEST_CASE("passerelle : relais Anthropic et réponse sans flux") {
    Ledger L;
    Gateway g(L);
    AccountBook b;
    Account& a = b.addFromProvider("deepseek", kNow);
    std::string id = a.id;
    g.setAccounts(b.accounts, {{id, "sk-ds"}});
    std::string seenUrl, seenKey;
    json seenBody;
    std::mutex mu;
    g.setUpstream([&](const UpstreamRequest& r, const std::function<bool(const char*, size_t)>&) {
        std::lock_guard lock(mu);
        seenUrl = r.url;
        seenBody = json::parse(r.body);
        for (auto& [k, v] : r.headers)
            if (k == "x-api-key") seenKey = v;
        UpstreamResult res;
        res.status = 200;
        res.body = R"({"id":"m","type":"message","role":"assistant","model":"deepseek-chat","content":[{"type":"thinking","thinking":"x"},{"type":"text","text":"Salut"}],"stop_reason":"end_turn","usage":{"input_tokens":5,"output_tokens":2}})";
        return res;
    });
    REQUIRE(g.start(0));
    std::string route = g.addRoute({{id}, TierSonnet, "relais"});
    json req = {{"model", "claude-sonnet-4-5"},
                {"max_tokens", 100},
                {"messages", json::array({json{{"role", "user"}, {"content", "Salut"}}})}};
    UpstreamResult r = callGateway(g, "/r/" + route + "/v1/messages", req, g.secret());
    CHECK(r.status == 200);
    CHECK(seenUrl == "https://api.deepseek.com/anthropic/v1/messages");
    CHECK(seenKey == "sk-ds");
    CHECK(seenBody["model"] == "deepseek-chat");
    json out = json::parse(r.body);
    CHECK(out["model"] == "claude-sonnet-4-5");
    CHECK(out["content"].size() == 1);
    CHECK(out["content"][0]["text"] == "Salut");
    g.stop();  // attend la fin de la connexion : l'usage est inscrit après l'envoi de la réponse
    CHECK(L.day(id, util::nowUnix()).outputTokens == 2);
}

TEST_CASE("hub : environnement d'une conversation servie par la passerelle") {
    Hub h;
    std::string dir = util::pathToUtf8(fs::temp_directory_path() / ("cdk-hub-" + util::newUuid().substr(0, 8)));
    claude::UsageTracker u;
    h.init(dir, &u);
    Account& a = h.book().addFromProvider("groq", kNow);
    std::string id = a.id;
    REQUIRE(h.setKey(id, "gsk_test"));
    h.changed();
    CHECK(h.usable(*h.book().find(id)));
    RouteDecision d = h.decisionFor(id);
    std::string err;
    auto env = h.environmentFor(d, "conv-1", "Test", &err);
    REQUIRE(env.size() >= 3);
    CHECK(env[0].name == "ANTHROPIC_BASE_URL");
    CHECK(util::startsWith(*env[0].value, "http://127.0.0.1:"));
    CHECK(env[1].value == h.gateway().secret());
    CHECK_FALSE(env[2].value.has_value());  // ANTHROPIC_API_KEY retirée
    // Même conversation : même route
    auto env2 = h.environmentFor(d, "conv-1", "Test", &err);
    CHECK(*env2[0].value == *env[0].value);
    // Compte Claude par défaut : rien à changer
    CHECK(h.environmentFor(h.decisionFor(kDefaultClaudeAccount), "conv-2", "x").empty());
    // Second abonnement Claude : jeton setup-token
    std::string cid = h.book().addFromProvider("claude_sub", kNow).id;
    Account& c = *h.book().find(cid);
    CHECK_FALSE(h.usable(c));
    h.setKey(cid, "sk-ant-oat01-xyz");
    auto envc = h.environmentFor(h.decisionFor(cid), "conv-3", "x");
    REQUIRE_FALSE(envc.empty());
    CHECK(envc[0].name == "CLAUDE_CODE_OAUTH_TOKEN");
    h.saveNow();
    // Rechargement : clés chiffrées relues
    Hub h2;
    claude::UsageTracker u2;
    h2.init(dir, &u2);
    CHECK(h2.key(id) == "gsk_test");
    CHECK(h2.book().find(cid) != nullptr);
    h.shutdown();
    h2.shutdown();
    std::error_code ec;
    fs::remove_all(util::pathFromUtf8(dir), ec);
}
