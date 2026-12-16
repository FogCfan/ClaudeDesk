#include "providers/Translate.h"

#include <algorithm>
#include <random>

#include "util/Strings.h"

using nlohmann::json;

namespace prov {

namespace {

std::string randomHex(size_t n) {
    static thread_local std::mt19937_64 rng{std::random_device{}()};
    static const char* hex = "0123456789abcdef";
    std::string s;
    s.reserve(n);
    for (size_t i = 0; i < n; ++i) s.push_back(hex[rng() % 16]);
    return s;
}

// Un identifiant d'outil accepté par Claude Code : lettres, chiffres, _ et -.
std::string toolId(const std::string& upstream) {
    std::string clean;
    for (char c : upstream)
        if (std::isalnum((unsigned char)c) || c == '_' || c == '-') clean.push_back(c);
    if (util::startsWith(clean, "toolu_") && clean.size() > 10) return clean;
    return "toolu_" + (clean.size() >= 8 ? clean.substr(0, 40) : randomHex(24));
}

std::string textOfBlocks(const json& content) {
    if (content.is_string()) return content.get<std::string>();
    std::string out;
    if (!content.is_array()) return out;
    for (const json& b : content) {
        if (!b.is_object()) continue;
        std::string t = b.value("type", "");
        if (t == "text") out += (out.empty() ? "" : "\n") + b.value("text", "");
        else if (t == "image") out += (out.empty() ? "" : "\n") + std::string("[image]");
        else if (t == "document") out += (out.empty() ? "" : "\n") + std::string("[document]");
    }
    return out;
}

json imagePart(const json& block) {
    const json& src = block.contains("source") ? block["source"] : json::object();
    std::string url;
    if (src.value("type", "") == "base64")
        url = "data:" + src.value("media_type", "image/png") + ";base64," + src.value("data", "");
    else if (src.value("type", "") == "url")
        url = src.value("url", "");
    if (url.empty()) return json();
    return json{{"type", "image_url"}, {"image_url", {{"url", url}}}};
}

void stripSchema(json& s, bool strict) {
    if (s.is_object()) {
        s.erase("$schema");
        if (strict)
            for (const char* k : {"additionalProperties", "propertyNames", "exclusiveMinimum", "exclusiveMaximum", "$id",
                                  "$ref", "$defs", "definitions", "examples", "default"})
                s.erase(k);
        for (auto& [k, v] : s.items()) stripSchema(v, strict);
    } else if (s.is_array()) {
        for (json& v : s) stripSchema(v, strict);
    }
}

}  // namespace

// --- Requête ------------------------------------------------------------------------------------------------------

json anthropicToOpenAI(const json& req, const TranslateOptions& opt) {
    json out;
    out["model"] = opt.model.empty() ? req.value("model", "") : opt.model;
    json msgs = json::array();

    if (req.contains("system")) {
        std::string sys = textOfBlocks(req["system"]);
        if (!util::trim(sys).empty()) msgs.push_back({{"role", "system"}, {"content", sys}});
    }

    if (req.contains("messages") && req["messages"].is_array()) {
        for (const json& m : req["messages"]) {
            std::string role = m.value("role", "user");
            const json& content = m.contains("content") ? m["content"] : json("");
            if (content.is_string()) {
                msgs.push_back({{"role", role == "assistant" ? "assistant" : "user"}, {"content", content}});
                continue;
            }
            if (!content.is_array()) continue;
            if (role == "assistant") {
                std::string text;
                json calls = json::array();
                for (const json& b : content) {
                    std::string t = b.value("type", "");
                    if (t == "text") text += b.value("text", "");
                    else if (t == "tool_use") {
                        json input = b.contains("input") ? b["input"] : json::object();
                        calls.push_back({{"id", b.value("id", "")},
                                         {"type", "function"},
                                         {"function", {{"name", b.value("name", "")}, {"arguments", input.dump()}}}});
                    }
                    // thinking / redacted_thinking : jamais envoyés à un autre fournisseur
                }
                json am = {{"role", "assistant"}};
                am["content"] = text.empty() && !calls.empty() ? json(nullptr) : json(text);
                if (!calls.empty()) am["tool_calls"] = calls;
                if (text.empty() && calls.empty()) am["content"] = "";
                msgs.push_back(am);
                continue;
            }
            // Utilisateur : résultats d'outils d'abord (ils doivent suivre l'appel de l'assistant), puis le reste.
            json parts = json::array();
            json toolImages = json::array();
            bool hasImage = false;
            for (const json& b : content) {
                std::string t = b.value("type", "");
                if (t == "tool_result") {
                    std::string text;
                    const json& c = b.contains("content") ? b["content"] : json("");
                    if (c.is_array()) {
                        for (const json& cb : c) {
                            if (cb.value("type", "") == "image") {
                                json ip = imagePart(cb);
                                if (!ip.is_null()) toolImages.push_back(ip);
                            }
                        }
                    }
                    text = textOfBlocks(c);
                    if (b.value("is_error", false)) text = "[erreur] " + text;
                    if (text.empty()) text = "(aucune sortie)";
                    msgs.push_back({{"role", "tool"}, {"tool_call_id", b.value("tool_use_id", "")}, {"content", text}});
                } else if (t == "text") {
                    parts.push_back({{"type", "text"}, {"text", b.value("text", "")}});
                } else if (t == "image") {
                    json ip = imagePart(b);
                    if (!ip.is_null()) {
                        parts.push_back(ip);
                        hasImage = true;
                    }
                } else if (t == "document") {
                    parts.push_back({{"type", "text"}, {"text", "[document joint non transmis à ce modèle]"}});
                }
            }
            if (!toolImages.empty()) {
                json p = json::array({json{{"type", "text"}, {"text", "Images renvoyées par l'outil :"}}});
                for (json& ip : toolImages) p.push_back(ip);
                msgs.push_back({{"role", "user"}, {"content", p}});
            }
            if (!parts.empty()) {
                // Texte seul : une chaîne (accepté partout) ; avec image : la forme en parties.
                if (!hasImage) {
                    std::string t;
                    for (const json& p : parts) t += (t.empty() ? "" : "\n\n") + p.value("text", "");
                    msgs.push_back({{"role", "user"}, {"content", t}});
                } else {
                    msgs.push_back({{"role", "user"}, {"content", parts}});
                }
            }
        }
    }
    // Messages utilisateur consécutifs (Claude Code ajoute un message d'environnement après la demande) : fusionnés,
    // car plusieurs gabarits de discussion (Qwen, Mistral…) exigent l'alternance des rôles.
    json merged = json::array();
    for (json& m : msgs) {
        if (!merged.empty() && m.value("role", "") == "user" && merged.back().value("role", "") == "user") {
            json& prev = merged.back();
            auto asParts = [](const json& c) {
                if (c.is_array()) return c;
                return json::array({json{{"type", "text"}, {"text", c.is_string() ? c.get<std::string>() : ""}}});
            };
            if (prev["content"].is_string() && m["content"].is_string())
                prev["content"] = prev["content"].get<std::string>() + "\n\n" + m["content"].get<std::string>();
            else {
                json parts = asParts(prev["content"]);
                for (const json& p : asParts(m["content"])) parts.push_back(p);
                prev["content"] = parts;
            }
            continue;
        }
        merged.push_back(std::move(m));
    }
    out["messages"] = merged;

    if (req.contains("tools") && req["tools"].is_array()) {
        json tools = json::array();
        for (const json& t : req["tools"]) {
            if (!t.contains("input_schema")) continue;  // outils serveur (recherche web…) : non pris en charge
            json schema = t["input_schema"];
            stripSchema(schema, opt.strictSchema);
            json fn = {{"name", t.value("name", "")}, {"parameters", schema}};
            if (t.contains("description")) fn["description"] = t.value("description", "");
            tools.push_back({{"type", "function"}, {"function", fn}});
        }
        if (!tools.empty()) out["tools"] = tools;
    }
    if (req.contains("tool_choice") && req["tool_choice"].is_object() && out.contains("tools")) {
        std::string t = req["tool_choice"].value("type", "auto");
        if (t == "any") out["tool_choice"] = "required";
        else if (t == "none") out["tool_choice"] = "none";
        else if (t == "tool")
            out["tool_choice"] = {{"type", "function"}, {"function", {{"name", req["tool_choice"].value("name", "")}}}};
        else out["tool_choice"] = "auto";
        if (req["tool_choice"].value("disable_parallel_tool_use", false)) out["parallel_tool_calls"] = false;
    }

    int maxTokens = req.value("max_tokens", 4096);
    if (opt.maxOutput > 0) maxTokens = std::min(maxTokens, opt.maxOutput);
    out["max_tokens"] = maxTokens;
    if (req.contains("temperature")) out["temperature"] = req["temperature"];
    if (req.contains("top_p")) out["top_p"] = req["top_p"];
    if (req.contains("stop_sequences") && req["stop_sequences"].is_array() && !req["stop_sequences"].empty())
        out["stop"] = req["stop_sequences"];
    if (req.value("stream", false)) {
        out["stream"] = true;
        out["stream_options"] = {{"include_usage", true}};
    }
    return out;
}

json prepareAnthropicPassthrough(const json& req, const std::string& model, int maxOutput) {
    json out = req;
    if (!model.empty()) out["model"] = model;
    if (maxOutput > 0 && out.value("max_tokens", 0) > maxOutput) out["max_tokens"] = maxOutput;
    if (out.contains("messages") && out["messages"].is_array()) {
        for (json& m : out["messages"]) {
            if (!m.contains("content") || !m["content"].is_array()) continue;
            json kept = json::array();
            for (json& b : m["content"]) {
                std::string t = b.value("type", "");
                if (t == "thinking" || t == "redacted_thinking") continue;
                kept.push_back(b);
            }
            if (kept.empty()) kept.push_back({{"type", "text"}, {"text", "…"}});
            m["content"] = kept;
        }
    }
    // Options propres à Anthropic que les autres fournisseurs refusent ou ignorent mal.
    out.erase("context_management");
    out.erase("container");
    out.erase("mcp_servers");
    return out;
}

long long estimateInputTokens(const json& req) {
    size_t chars = 0;
    if (req.contains("system")) chars += req["system"].dump().size();
    if (req.contains("messages")) chars += req["messages"].dump().size();
    if (req.contains("tools")) chars += req["tools"].dump().size();
    return (long long)(chars / 3.6) + 1;
}

// --- Réponse complète ---------------------------------------------------------------------------------------------

namespace {
std::string stopReasonOf(const std::string& finish, bool hadTools) {
    if (hadTools) return "tool_use";
    if (finish == "length") return "max_tokens";
    if (finish == "tool_calls" || finish == "function_call") return "tool_use";
    return "end_turn";
}
}  // namespace

json openAIToAnthropic(const json& resp, const std::string& model) {
    json content = json::array();
    std::string finish;
    bool hadTools = false;
    if (resp.contains("choices") && resp["choices"].is_array() && !resp["choices"].empty()) {
        const json& c = resp["choices"][0];
        finish = c.value("finish_reason", "") ;
        if (c.contains("finish_reason") && c["finish_reason"].is_null()) finish.clear();
        const json& msg = c.contains("message") ? c["message"] : json::object();
        if (msg.contains("content") && msg["content"].is_string() && !msg["content"].get<std::string>().empty())
            content.push_back({{"type", "text"}, {"text", msg["content"]}});
        if (msg.contains("tool_calls") && msg["tool_calls"].is_array()) {
            for (const json& tc : msg["tool_calls"]) {
                const json& fn = tc.contains("function") ? tc["function"] : json::object();
                json input = json::object();
                std::string args = fn.value("arguments", "");
                if (!util::trim(args).empty()) {
                    try {
                        input = json::parse(args);
                    } catch (...) {
                        input = json{{"_raw", args}};
                    }
                }
                content.push_back({{"type", "tool_use"},
                                   {"id", toolId(tc.value("id", ""))},
                                   {"name", fn.value("name", "")},
                                   {"input", input}});
                hadTools = true;
            }
        }
    }
    if (content.empty()) content.push_back({{"type", "text"}, {"text", ""}});
    json usage = {{"input_tokens", 0}, {"output_tokens", 0}};
    if (resp.contains("usage") && resp["usage"].is_object()) {
        usage["input_tokens"] = resp["usage"].value("prompt_tokens", 0);
        usage["output_tokens"] = resp["usage"].value("completion_tokens", 0);
    }
    return json{{"id", "msg_" + randomHex(24)},
                {"type", "message"},
                {"role", "assistant"},
                {"model", model},
                {"content", content},
                {"stop_reason", stopReasonOf(finish, hadTools)},
                {"stop_sequence", nullptr},
                {"usage", usage}};
}

// --- Erreurs ------------------------------------------------------------------------------------------------------

const char* anthropicErrorType(int status) {
    switch (status) {
        case 400: return "invalid_request_error";
        case 401: return "authentication_error";
        case 403: return "permission_error";
        case 404: return "not_found_error";
        case 413: return "request_too_large";
        case 429: return "rate_limit_error";
        case 503:
        case 529: return "overloaded_error";
        default: return "api_error";
    }
}

json anthropicError(int status, const std::string& message) {
    return json{{"type", "error"}, {"error", {{"type", anthropicErrorType(status)}, {"message", message}}}};
}

std::string upstreamErrorMessage(const std::string& body) {
    try {
        json j = json::parse(body);
        if (j.is_array() && !j.empty()) j = j[0];  // Gemini renvoie parfois un tableau
        if (j.contains("error")) {
            const json& e = j["error"];
            if (e.is_string()) return e.get<std::string>();
            if (e.is_object()) {
                std::string m = e.value("message", "");
                if (!m.empty()) return m;
            }
        }
        if (j.contains("message") && j["message"].is_string()) return j["message"];
        if (j.contains("detail") && j["detail"].is_string()) return j["detail"];
    } catch (...) {
    }
    return util::truncateUtf8(util::trim(body), 300);
}

// --- SSE ----------------------------------------------------------------------------------------------------------

bool SseParser::parseBlock(const std::string& block, Event& out) {
    out = {};
    bool any = false;
    for (std::string line : util::split(block, '\n')) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == ':') continue;
        size_t colon = line.find(':');
        std::string field = colon == std::string::npos ? line : line.substr(0, colon);
        std::string value = colon == std::string::npos ? std::string() : line.substr(colon + 1);
        if (!value.empty() && value[0] == ' ') value.erase(0, 1);
        if (field == "event") {
            out.event = value;
            any = true;
        } else if (field == "data") {
            out.data += (out.data.empty() ? "" : "\n") + value;
            any = true;
        }
    }
    return any;
}

std::vector<SseParser::Event> SseParser::feed(const std::string& bytes) {
    buf_ += bytes;
    std::vector<Event> out;
    for (;;) {
        size_t a = buf_.find("\n\n");
        size_t b = buf_.find("\r\n\r\n");
        size_t pos, len;
        if (a == std::string::npos && b == std::string::npos) break;
        if (b != std::string::npos && (a == std::string::npos || b < a)) {
            pos = b;
            len = 4;
        } else {
            pos = a;
            len = 2;
        }
        std::string block = buf_.substr(0, pos);
        buf_.erase(0, pos + len);
        Event e;
        if (parseBlock(block, e)) out.push_back(std::move(e));
    }
    return out;
}

std::vector<SseParser::Event> SseParser::flush() {
    std::vector<Event> out;
    Event e;
    if (!util::trim(buf_).empty() && parseBlock(buf_, e)) out.push_back(std::move(e));
    buf_.clear();
    return out;
}

std::string sseEvent(const std::string& event, const json& data) {
    return "event: " + event + "\ndata: " + data.dump(-1, ' ', false, json::error_handler_t::replace) + "\n\n";
}

// --- Flux OpenAI → Anthropic --------------------------------------------------------------------------------------

StreamTranslator::StreamTranslator(std::string model, long long inputEstimate)
    : model_(std::move(model)), msgId_("msg_" + randomHex(24)), inputEstimate_(inputEstimate) {}

std::string StreamTranslator::start() {
    if (started_) return {};
    started_ = true;
    json msg = {{"id", msgId_},
                {"type", "message"},
                {"role", "assistant"},
                {"model", model_},
                {"content", json::array()},
                {"stop_reason", nullptr},
                {"stop_sequence", nullptr},
                {"usage", {{"input_tokens", inputEstimate_}, {"output_tokens", 1}}}};
    return sseEvent("message_start", {{"type", "message_start"}, {"message", msg}});
}

std::string StreamTranslator::closeBlock() {
    if (open_ == Kind::None) return {};
    std::string out;
    if (open_ == Kind::Tool && currentTool_ >= 0) {
        ToolState& t = tools_[currentTool_];
        if (!t.sentArgs)  // aucun argument reçu : un objet vide, sinon Claude Code ne peut pas lire l'appel
            out += sseEvent("content_block_delta", {{"type", "content_block_delta"},
                                                    {"index", openIndex_},
                                                    {"delta", {{"type", "input_json_delta"}, {"partial_json", "{}"}}}});
    }
    out += sseEvent("content_block_stop", {{"type", "content_block_stop"}, {"index", openIndex_}});
    open_ = Kind::None;
    openIndex_ = -1;
    currentTool_ = -1;
    return out;
}

std::string StreamTranslator::openText() {
    if (open_ == Kind::Text) return {};
    std::string out = closeBlock();
    openIndex_ = nextIndex_++;
    open_ = Kind::Text;
    out += sseEvent("content_block_start", {{"type", "content_block_start"},
                                            {"index", openIndex_},
                                            {"content_block", {{"type", "text"}, {"text", ""}}}});
    return out;
}

std::string StreamTranslator::openTool(const std::string& id, const std::string& name) {
    std::string out = closeBlock();
    openIndex_ = nextIndex_++;
    open_ = Kind::Tool;
    sawTool_ = true;
    out += sseEvent("content_block_start",
                    {{"type", "content_block_start"},
                     {"index", openIndex_},
                     {"content_block", {{"type", "tool_use"}, {"id", id}, {"name", name}, {"input", json::object()}}}});
    return out;
}

std::string StreamTranslator::onChunk(const json& chunk) {
    if (finished_) return {};
    std::string out = start();
    if (chunk.contains("usage") && chunk["usage"].is_object()) {
        const json& u = chunk["usage"];
        usage_.inputTokens = u.value("prompt_tokens", usage_.inputTokens);
        usage_.outputTokens = u.value("completion_tokens", usage_.outputTokens);
        if (u.contains("prompt_tokens_details") && u["prompt_tokens_details"].is_object())
            usage_.cacheReadTokens = u["prompt_tokens_details"].value("cached_tokens", 0LL);
        usage_.known = true;
    }
    if (!chunk.contains("choices") || !chunk["choices"].is_array() || chunk["choices"].empty()) return out;
    const json& c = chunk["choices"][0];
    const json& d = c.contains("delta") && c["delta"].is_object() ? c["delta"]
                    : c.contains("message") && c["message"].is_object() ? c["message"]
                                                                         : json::object();
    if (d.contains("content") && d["content"].is_string()) {
        std::string text = d["content"];
        if (!text.empty()) {
            out += openText();
            outChars_ += (long long)text.size();
            out += sseEvent("content_block_delta", {{"type", "content_block_delta"},
                                                    {"index", openIndex_},
                                                    {"delta", {{"type", "text_delta"}, {"text", text}}}});
        }
    }
    if (d.contains("tool_calls") && d["tool_calls"].is_array()) {
        for (const json& tc : d["tool_calls"]) {
            int idx = tc.contains("index") && tc["index"].is_number() ? tc["index"].get<int>() : -1;
            std::string upId = tc.contains("id") && tc["id"].is_string() ? tc["id"].get<std::string>() : "";
            const json& fn = tc.contains("function") && tc["function"].is_object() ? tc["function"] : json::object();
            std::string name = fn.contains("name") && fn["name"].is_string() ? fn["name"].get<std::string>() : "";
            std::string args = fn.contains("arguments") && fn["arguments"].is_string() ? fn["arguments"].get<std::string>()
                               : fn.contains("arguments") && fn["arguments"].is_object() ? fn["arguments"].dump()
                                                                                        : "";
            // Retrouver l'appel : même index (cas général), sinon même id, sinon nouvel appel.
            int k = -1;
            for (int i = 0; i < (int)tools_.size(); ++i) {
                if (idx >= 0 && tools_[i].upstreamIndex == idx) k = i;
                else if (idx < 0 && !upId.empty() && tools_[i].upstreamId == upId) k = i;
            }
            if (k >= 0 && idx < 0 && upId.empty() && !name.empty()) k = -1;  // fournisseur sans index : nouveau nom
            if (k < 0 && idx < 0 && upId.empty() && name.empty() && !tools_.empty()) k = (int)tools_.size() - 1;
            if (k < 0) {
                ToolState t;
                t.upstreamIndex = idx;
                t.upstreamId = upId;
                t.id = toolId(upId);
                tools_.push_back(t);
                k = (int)tools_.size() - 1;
            }
            ToolState& t = tools_[k];
            if (t.name.empty() && !name.empty()) t.name = name;
            if (!t.opened) {
                if (t.name.empty()) {  // pas encore de nom : on garde les arguments
                    t.pendingArgs += args;
                    continue;
                }
                out += openTool(t.id, t.name);
                t.opened = true;
                t.blockIndex = openIndex_;
                currentTool_ = k;
                args = t.pendingArgs + args;
                t.pendingArgs.clear();
            } else if (currentTool_ != k) {
                // Arguments d'un appel déjà fermé (fournisseur qui entrelace) : on ne peut plus les envoyer.
                continue;
            }
            if (!args.empty()) {
                t.sentArgs = true;
                outChars_ += (long long)args.size();
                out += sseEvent("content_block_delta", {{"type", "content_block_delta"},
                                                        {"index", openIndex_},
                                                        {"delta", {{"type", "input_json_delta"}, {"partial_json", args}}}});
            }
        }
    }
    if (c.contains("finish_reason") && c["finish_reason"].is_string()) finishReason_ = c["finish_reason"];
    return out;
}

std::string StreamTranslator::finish() {
    if (finished_) return {};
    std::string out = start();
    // Appels dont le nom n'est jamais venu : on les ouvre quand même (nom vide refusé par Claude Code → on saute).
    out += closeBlock();
    if (nextIndex_ == 0) {  // aucune sortie : un bloc texte vide, comme l'API Messages
        out += openText();
        out += closeBlock();
    }
    finished_ = true;
    long long outTok = usage_.known ? usage_.outputTokens : std::max<long long>(1, outChars_ / 4);
    json u = {{"output_tokens", outTok}};
    if (usage_.known) u["input_tokens"] = usage_.inputTokens;
    out += sseEvent("message_delta", {{"type", "message_delta"},
                                      {"delta", {{"stop_reason", stopReasonOf(finishReason_, sawTool_)}, {"stop_sequence", nullptr}}},
                                      {"usage", u}});
    out += sseEvent("message_stop", {{"type", "message_stop"}});
    return out;
}

// --- Relais Anthropic ---------------------------------------------------------------------------------------------

namespace {
void readAnthropicUsage(const json& u, StreamUsage& usage) {
    if (!u.is_object()) return;
    if (u.contains("input_tokens") && u["input_tokens"].is_number()) usage.inputTokens = u["input_tokens"];
    if (u.contains("output_tokens") && u["output_tokens"].is_number()) usage.outputTokens = u["output_tokens"];
    if (u.contains("cache_read_input_tokens") && u["cache_read_input_tokens"].is_number())
        usage.cacheReadTokens = u["cache_read_input_tokens"];
    if (u.contains("cache_creation_input_tokens") && u["cache_creation_input_tokens"].is_number())
        usage.cacheWriteTokens = u["cache_creation_input_tokens"];
    usage.known = true;
}
}  // namespace

std::string AnthropicStreamFilter::onEvent(const SseParser::Event& e) {
    if (e.data.empty() || e.data == "[DONE]") return {};
    json j;
    try {
        j = json::parse(e.data);
    } catch (...) {
        return "event: " + e.event + "\ndata: " + e.data + "\n\n";
    }
    std::string type = j.value("type", e.event);
    std::string ev = e.event.empty() ? type : e.event;
    if (type == "message_start" && j.contains("message")) {
        if (!model_.empty()) j["message"]["model"] = model_;
        if (j["message"].contains("usage")) readAnthropicUsage(j["message"]["usage"], usage_);
    } else if (type == "message_delta") {
        if (j.contains("usage")) readAnthropicUsage(j["usage"], usage_);
    } else if (type == "message_stop") {
        stopped_ = true;
    } else if (type == "error") {
        error_ = true;
        if (j.contains("error") && j["error"].is_object()) errorMessage_ = j["error"].value("message", "");
    } else if (type == "content_block_start" || type == "content_block_delta" || type == "content_block_stop") {
        int idx = j.value("index", 0);
        if (idx < 0) idx = 0;
        if (type == "content_block_start") {
            std::string bt = j.contains("content_block") ? j["content_block"].value("type", "") : "";
            if ((int)map_.size() <= idx) map_.resize(idx + 1, -2);
            map_[idx] = (bt == "thinking" || bt == "redacted_thinking") ? -1 : next_++;
        }
        int mapped = idx < (int)map_.size() ? map_[idx] : -2;
        if (mapped == -1) return {};               // bloc de réflexion retiré
        if (mapped == -2) mapped = idx;            // début jamais vu : on garde l'index
        j["index"] = mapped;
    }
    return sseEvent(ev, j);
}

json filterAnthropicResponse(const json& resp, const std::string& model, StreamUsage& usage) {
    json out = resp;
    if (!model.empty()) out["model"] = model;
    if (out.contains("content") && out["content"].is_array()) {
        json kept = json::array();
        for (const json& b : out["content"]) {
            std::string t = b.value("type", "");
            if (t != "thinking" && t != "redacted_thinking") kept.push_back(b);
        }
        out["content"] = kept;
    }
    if (out.contains("usage")) readAnthropicUsage(out["usage"], usage);
    return out;
}

}  // namespace prov
