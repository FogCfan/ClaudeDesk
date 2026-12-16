#pragma once
// Traduction entre l'API Messages d'Anthropic (ce que parle Claude Code) et l'API Chat Completions d'OpenAI (ce que
// parlent la plupart des fournisseurs gratuits et des serveurs locaux), flux SSE compris. Fonctions pures, sans réseau :
// la passerelle (Gateway) s'en sert, les tests les couvrent.
//
// Choix :
//   - La réflexion du modèle amont (reasoning_content) n'est PAS renvoyée : un bloc « thinking » sans signature
//     Anthropic valide ferait refuser la conversation si elle repasse ensuite sur Claude.
//   - Les identifiants d'appels d'outils sont réécrits en « toolu_… » (format exigé par Claude Code) ; le même
//     identifiant est renvoyé tel quel à l'amont au tour suivant.
//   - Les blocs « thinking » de l'historique (venus de Claude) ne sont jamais envoyés à un autre fournisseur.
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

namespace prov {

struct TranslateOptions {
    std::string model;      // modèle du fournisseur
    int maxOutput = 0;      // plafond de max_tokens accepté par l'amont (0 = inchangé)
    bool strictSchema = false;  // retire des schémas JSON les mots-clés que certains fournisseurs refusent (Gemini)
};

// Requête Messages → requête Chat Completions.
nlohmann::json anthropicToOpenAI(const nlohmann::json& req, const TranslateOptions& opt);
// Réponse Chat Completions complète (sans flux) → réponse Messages. `model` : nom renvoyé à Claude Code.
nlohmann::json openAIToAnthropic(const nlohmann::json& resp, const std::string& model);
// Relais Anthropic → fournisseur tiers : modèle remplacé, blocs « thinking » retirés de l'historique.
nlohmann::json prepareAnthropicPassthrough(const nlohmann::json& req, const std::string& model, int maxOutput);

// Estimation grossière des jetons d'entrée (≈ 3,6 caractères par jeton) : count_tokens, choix d'un compte assez grand.
long long estimateInputTokens(const nlohmann::json& req);

// Erreur au format Anthropic (corps JSON) ; type déduit du code HTTP.
nlohmann::json anthropicError(int status, const std::string& message);
const char* anthropicErrorType(int status);
// Texte lisible d'une erreur amont (OpenAI : error.message ; Anthropic : error.message ; sinon le corps tronqué).
std::string upstreamErrorMessage(const std::string& body);

// Découpe un flux SSE en événements (event, data), quel que soit le découpage des paquets reçus.
class SseParser {
public:
    struct Event {
        std::string event;
        std::string data;
    };
    std::vector<Event> feed(const std::string& bytes);
    std::vector<Event> flush();  // fin du flux : dernier événement sans ligne vide finale

private:
    std::string buf_;
    static bool parseBlock(const std::string& block, Event& out);
};

std::string sseEvent(const std::string& event, const nlohmann::json& data);

struct StreamUsage {
    long long inputTokens = 0, outputTokens = 0, cacheReadTokens = 0, cacheWriteTokens = 0;
    bool known = false;  // l'amont a donné des chiffres (sinon : estimation)
};

// Flux Chat Completions → flux Messages. Chaque appel renvoie le texte SSE à transmettre à Claude Code.
class StreamTranslator {
public:
    StreamTranslator(std::string model, long long inputEstimate);
    std::string onChunk(const nlohmann::json& chunk);
    std::string finish();  // ferme les blocs, message_delta + message_stop (idempotent)
    bool started() const { return started_; }
    bool finished() const { return finished_; }
    const StreamUsage& usage() const { return usage_; }
    long long outputChars() const { return outChars_; }
    bool sawToolUse() const { return sawTool_; }

private:
    std::string start();
    std::string closeBlock();
    std::string openText();
    std::string openTool(const std::string& id, const std::string& name);

    std::string model_, msgId_;
    long long inputEstimate_ = 0;
    bool started_ = false, finished_ = false;
    int nextIndex_ = 0, openIndex_ = -1;
    enum class Kind { None, Text, Tool } open_ = Kind::None;
    struct ToolState {
        int upstreamIndex = -1;
        std::string upstreamId, id, name, pendingArgs;
        bool opened = false, sentArgs = false;
        int blockIndex = -1;
    };
    std::vector<ToolState> tools_;
    int currentTool_ = -1;
    std::string finishReason_;
    StreamUsage usage_;
    long long outChars_ = 0;
    bool sawTool_ = false;
};

// Flux Messages relayé tel quel (fournisseur compatible Anthropic) : relève l'usage et retire les blocs « thinking »
// (renumérotation des index) pour que la conversation puisse repasser sur Claude ensuite.
class AnthropicStreamFilter {
public:
    explicit AnthropicStreamFilter(std::string model) : model_(std::move(model)) {}
    std::string onEvent(const SseParser::Event& e);
    const StreamUsage& usage() const { return usage_; }
    bool sawMessageStop() const { return stopped_; }
    bool sawError() const { return error_; }
    const std::string& errorMessage() const { return errorMessage_; }

private:
    std::string model_;
    std::vector<int> map_;  // index amont → index renvoyé (-1 = bloc retiré)
    int next_ = 0;
    StreamUsage usage_;
    bool stopped_ = false, error_ = false;
    std::string errorMessage_;
};

// Réponse Messages complète (relais sans flux) : blocs « thinking » retirés, modèle renommé, usage relevé.
nlohmann::json filterAnthropicResponse(const nlohmann::json& resp, const std::string& model, StreamUsage& usage);

}  // namespace prov
