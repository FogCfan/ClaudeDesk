#include "providers/Catalog.h"

#include "util/Strings.h"

namespace prov {

const char* apiFormatId(ApiFormat f) {
    switch (f) {
        case ApiFormat::ClaudeDirect: return "claude";
        case ApiFormat::Anthropic: return "anthropic";
        default: return "openai";
    }
}

ApiFormat apiFormatFromId(const std::string& id) {
    if (id == "claude") return ApiFormat::ClaudeDirect;
    if (id == "anthropic") return ApiFormat::Anthropic;
    return ApiFormat::OpenAI;
}

const char* apiFormatLabel(ApiFormat f) {
    switch (f) {
        case ApiFormat::ClaudeDirect: return "Claude (direct)";
        case ApiFormat::Anthropic: return "Compatible Anthropic (relayé)";
        default: return "Compatible OpenAI (traduit)";
    }
}

const char* planKindId(PlanKind k) {
    switch (k) {
        case PlanKind::Local: return "local";
        case PlanKind::Subscription: return "subscription";
        case PlanKind::PayAsYouGo: return "payg";
        default: return "free";
    }
}

PlanKind planKindFromId(const std::string& id) {
    if (id == "local") return PlanKind::Local;
    if (id == "subscription") return PlanKind::Subscription;
    if (id == "payg") return PlanKind::PayAsYouGo;
    return PlanKind::Free;
}

const char* planKindLabel(PlanKind k) {
    switch (k) {
        case PlanKind::Local: return "Local";
        case PlanKind::Subscription: return "Abonnement";
        case PlanKind::PayAsYouGo: return "À l'usage";
        default: return "Gratuit";
    }
}

const char* tierLabel(int tier) {
    switch (tier) {
        case TierHaiku: return "Haiku";
        case TierSonnet: return "Sonnet";
        case TierOpus: return "Opus";
        default: return "—";
    }
}

int tierOfModel(const std::string& claudeModel) {
    std::string m = util::toLower(claudeModel);
    if (m.find("haiku") != std::string::npos) return TierHaiku;
    if (m.find("sonnet") != std::string::npos) return TierSonnet;
    if (m.find("opus") != std::string::npos || m.find("fable") != std::string::npos) return TierOpus;
    return TierNone;
}

std::string ModelMap::forTier(int tier) const {
    // Le niveau demandé, sinon le plus proche : d'abord vers le bas (moins cher), puis vers le haut.
    const std::string* byTier[4] = {nullptr, &haiku, &sonnet, &opus};
    if (tier < TierHaiku || tier > TierOpus) tier = TierSonnet;
    for (int t = tier; t >= TierHaiku; --t)
        if (!byTier[t]->empty()) return *byTier[t];
    for (int t = tier + 1; t <= TierOpus; ++t)
        if (!byTier[t]->empty()) return *byTier[t];
    return {};
}

namespace {

std::vector<ProviderDef> buildCatalog() {
    std::vector<ProviderDef> c;
    auto add = [&](ProviderDef d) { c.push_back(std::move(d)); };

    // --- Claude -------------------------------------------------------------------------------------------------
    {
        ProviderDef d;
        d.id = "claude_sub";
        d.name = "Claude (abonnement)";
        d.format = ApiFormat::ClaudeDirect;
        d.plan = PlanKind::Subscription;
        d.needsKey = false;
        d.maxTier = TierOpus;
        d.models = {"opus", "sonnet", "haiku"};
        d.monthlyPrice = 20;
        d.keyHint = "facultatif : code de connexion « claude setup-token » (sk-ant-oat01-…)";
        d.keyUrl = "https://claude.ai/settings/billing";
        d.blurb = "Pro / Max. Sans code de connexion : la connexion du CLI. Avec un code (claude setup-token) : un autre compte.";
        d.limitsNote = "Limite de 5 h et limite hebdomadaire, mesurées par /usage.";
        add(d);
    }
    {
        ProviderDef d;
        d.id = "claude_api";
        d.name = "Claude (clé API)";
        d.format = ApiFormat::ClaudeDirect;
        d.plan = PlanKind::PayAsYouGo;
        d.maxTier = TierOpus;
        d.models = {"opus", "sonnet", "haiku"};
        d.price = {3, 15};
        d.keyHint = "sk-ant-api03-…";
        d.keyUrl = "https://console.anthropic.com/settings/keys";
        d.blurb = "Facturé au jeton sur la console Anthropic.";
        d.limitsNote = "Selon le palier de la console ; ClaudeDesk compte les dépenses.";
        add(d);
    }

    // --- Gratuits -----------------------------------------------------------------------------------------------
    {
        ProviderDef d;
        d.id = "nvidia_nim";
        d.name = "NVIDIA NIM";
        d.baseUrl = "https://integrate.api.nvidia.com/v1";
        d.plan = PlanKind::Free;
        d.maxTier = TierSonnet;
        d.models = {"", "nvidia/nemotron-3-ultra-550b-a55b", "qwen/qwen4-35b-a3b"};
        d.limits = {40, 0, 0, 0, 0, 128000};
        d.keyHint = "nvapi-…";
        d.keyUrl = "https://build.nvidia.com/settings/api-keys";
        d.blurb = "Grands modèles ouverts (Nemotron, Qwen, Kimi, MiniMax…) gratuits avec une clé développeur.";
        d.limitsNote = "≈ 40 requêtes / min ; crédits d'essai selon le compte.";
        add(d);
    }
    {
        ProviderDef d;
        d.id = "groq";
        d.name = "Groq";
        d.baseUrl = "https://api.groq.com/openai/v1";
        d.plan = PlanKind::Free;
        d.maxTier = TierSonnet;
        d.models = {"", "moonshotai/kimi-k2-instruct-0905", "llama-3.1-8b-instant"};
        d.limits = {30, 1000, 0, 0, 0, 131072};
        d.keyHint = "gsk_…";
        d.keyUrl = "https://console.groq.com/keys";
        d.blurb = "Très rapide ; offre gratuite limitée par minute et par jour.";
        d.limitsNote = "≈ 30 req/min, ~1 000 req/jour selon le modèle.";
        add(d);
    }
    {
        ProviderDef d;
        d.id = "cerebras";
        d.name = "Cerebras";
        d.baseUrl = "https://api.cerebras.ai/v1";
        d.plan = PlanKind::Free;
        d.maxTier = TierSonnet;
        d.models = {"", "qwen-3-coder-480b", "llama3.1-8b"};
        d.limits = {30, 14400, 1000000, 0, 0, 65536};
        d.keyHint = "csk-…";
        d.keyUrl = "https://cloud.cerebras.ai/platform";
        d.blurb = "Inférence très rapide ; ~1 M de jetons gratuits par jour.";
        d.limitsNote = "≈ 30 req/min, ~1 M jetons/jour ; contexte réduit sur l'offre gratuite.";
        add(d);
    }
    {
        ProviderDef d;
        d.id = "gemini";
        d.name = "Google Gemini";
        d.baseUrl = "https://generativelanguage.googleapis.com/v1beta/openai";
        d.plan = PlanKind::Free;
        d.mayTrainOnData = true;
        d.maxTier = TierSonnet;
        d.models = {"", "gemini-3.5-flash-lite", "gemini-flash-lite-latest"};
        d.limits = {10, 250, 0, 250000, 0, 1000000};
        d.keyHint = "AIza…";
        d.keyUrl = "https://aistudio.google.com/apikey";
        d.blurb = "Gemini Flash-Lite gratuit (AI Studio), très grand contexte.";
        d.limitsNote = "≈ 10 req/min, 250 req/jour (Flash) ; données utilisables par Google sur l'offre gratuite.";
        add(d);
    }
    {
        ProviderDef d;
        d.id = "openrouter";
        d.name = "OpenRouter";
        d.baseUrl = "https://openrouter.ai/api/v1";
        d.plan = PlanKind::Free;
        d.mayTrainOnData = true;
        d.maxTier = TierSonnet;
        d.models = {"", "nvidia/nemotron-3-ultra-550b-a55b:free", ""};
        d.limits = {20, 50, 0, 0, 0, 128000};
        d.keyHint = "sk-or-v1-…";
        d.keyUrl = "https://openrouter.ai/settings/keys";
        d.blurb = "Des dizaines de modèles ; ceux en « :free » sont gratuits.";
        d.limitsNote = "Modèles :free : 20 req/min, 50 req/jour (1 000 avec 10 $ de crédit).";
        add(d);
    }
    {
        ProviderDef d;
        d.id = "github_models";
        d.name = "GitHub Models";
        d.baseUrl = "https://models.github.ai/inference";
        d.plan = PlanKind::Free;
        d.maxTier = TierSonnet;
        d.models = {"", "openai/gpt-4.1", "openai/gpt-4.1-mini"};
        d.limits = {10, 50, 0, 0, 2, 8000};
        d.keyHint = "jeton GitHub (scope models:read)";
        d.keyUrl = "https://github.com/settings/tokens";
        d.blurb = "Modèles gratuits avec un jeton GitHub ; requêtes courtes seulement.";
        d.limitsNote = "≈ 10 req/min, 50 req/jour ; entrée limitée à ~8 k jetons sur l'offre gratuite.";
        add(d);
    }

    // --- Locaux -------------------------------------------------------------------------------------------------
    {
        ProviderDef d;
        d.id = "llamacpp";
        d.name = "llama.cpp (local)";
        d.baseUrl = "http://127.0.0.1:8080/v1";
        d.plan = PlanKind::Local;
        d.needsKey = false;
        d.local = true;
        d.maxTier = TierHaiku;
        d.models = {"", "", "qwen3.8-27b"};
        d.limits = {0, 0, 0, 0, 1, 32768};
        d.blurb = "llama-server sur cette machine (C:\\llm) : rien ne sort de l'ordinateur.";
        d.limitsNote = "Une requête à la fois ; contexte selon le lancement du serveur.";
        add(d);
    }
    {
        ProviderDef d;
        d.id = "ollama";
        d.name = "Ollama (local)";
        d.baseUrl = "http://127.0.0.1:11434/v1";
        d.plan = PlanKind::Local;
        d.needsKey = false;
        d.local = true;
        d.maxTier = TierHaiku;
        d.models = {"", "", "qwen3-coder:30b"};
        d.limits = {0, 0, 0, 0, 1, 32768};
        d.blurb = "Modèles Ollama sur cette machine.";
        d.limitsNote = "Une requête à la fois.";
        add(d);
    }
    {
        ProviderDef d;
        d.id = "lmstudio";
        d.name = "LM Studio (local)";
        d.baseUrl = "http://127.0.0.1:1234/v1";
        d.plan = PlanKind::Local;
        d.needsKey = false;
        d.local = true;
        d.maxTier = TierHaiku;
        d.limits = {0, 0, 0, 0, 1, 32768};
        d.blurb = "Serveur local de LM Studio.";
        d.limitsNote = "Une requête à la fois.";
        add(d);
    }

    // --- Payants bon marché / abonnements ------------------------------------------------------------------------
    {
        ProviderDef d;
        d.id = "deepseek";
        d.name = "DeepSeek";
        d.format = ApiFormat::Anthropic;
        d.baseUrl = "https://api.deepseek.com/anthropic";
        d.plan = PlanKind::PayAsYouGo;
        d.maxTier = TierSonnet;
        d.models = {"deepseek-reasoner", "deepseek-chat", "deepseek-chat"};
        d.limits = {0, 0, 0, 0, 0, 128000};
        d.price = {0.28, 0.42};
        d.keyHint = "sk-…";
        d.keyUrl = "https://platform.deepseek.com/api_keys";
        d.blurb = "API compatible Anthropic, environ 10× moins chère que Sonnet.";
        d.limitsNote = "Pas de limite de débit annoncée ; crédit prépayé.";
        add(d);
    }
    {
        ProviderDef d;
        d.id = "zai";
        d.name = "Z.ai (GLM Coding Plan)";
        d.format = ApiFormat::Anthropic;
        d.baseUrl = "https://api.z.ai/api/anthropic";
        d.plan = PlanKind::Subscription;
        d.maxTier = TierSonnet;
        d.models = {"glm-4.6", "glm-4.6", "glm-4.5-air"};
        d.limits = {0, 0, 0, 0, 0, 200000};
        d.monthlyPrice = 6;
        d.keyUrl = "https://z.ai/manage-apikey/apikey-list";
        d.blurb = "Abonnement de code GLM, pensé pour Claude Code (API compatible Anthropic).";
        d.limitsNote = "Quota de requêtes par fenêtre de 5 h selon la formule.";
        add(d);
    }
    {
        ProviderDef d;
        d.id = "moonshot";
        d.name = "Moonshot (Kimi)";
        d.format = ApiFormat::Anthropic;
        d.baseUrl = "https://api.moonshot.ai/anthropic";
        d.plan = PlanKind::PayAsYouGo;
        d.maxTier = TierSonnet;
        d.models = {"kimi-k2-thinking", "kimi-k2-0905-preview", "kimi-k2-turbo-preview"};
        d.limits = {0, 0, 0, 0, 0, 256000};
        d.price = {0.6, 2.5};
        d.keyUrl = "https://platform.moonshot.ai/console/api-keys";
        d.blurb = "Kimi K2 : bon agent de code, API compatible Anthropic.";
        add(d);
    }
    {
        ProviderDef d;
        d.id = "minimax";
        d.name = "MiniMax";
        d.format = ApiFormat::Anthropic;
        d.baseUrl = "https://api.minimax.io/anthropic";
        d.plan = PlanKind::PayAsYouGo;
        d.maxTier = TierSonnet;
        d.models = {"MiniMax-M2", "MiniMax-M2", "MiniMax-M2"};
        d.limits = {0, 0, 0, 0, 0, 200000};
        d.price = {0.3, 1.2};
        d.keyUrl = "https://platform.minimax.io/user-center/basic-information/interface-key";
        d.blurb = "MiniMax M2, API compatible Anthropic.";
        add(d);
    }

    // --- Personnalisés ------------------------------------------------------------------------------------------
    {
        ProviderDef d;
        d.id = "custom_openai";
        d.name = "Autre (compatible OpenAI)";
        d.plan = PlanKind::PayAsYouGo;
        d.custom = true;
        d.blurb = "N'importe quel service /v1/chat/completions (Together, Fireworks, vLLM…).";
        add(d);
    }
    {
        ProviderDef d;
        d.id = "custom_anthropic";
        d.name = "Autre (compatible Anthropic)";
        d.format = ApiFormat::Anthropic;
        d.plan = PlanKind::PayAsYouGo;
        d.custom = true;
        d.blurb = "N'importe quel service /v1/messages.";
        add(d);
    }
    return c;
}

}  // namespace

const std::vector<ProviderDef>& catalog() {
    static const std::vector<ProviderDef> c = buildCatalog();
    return c;
}

const ProviderDef* findProvider(const std::string& id) {
    for (const ProviderDef& d : catalog())
        if (d.id == id) return &d;
    return nullptr;
}

Price claudeReferencePrice(int tier) {
    switch (tier) {
        case TierHaiku: return {1, 5};
        case TierOpus: return {5, 25};
        default: return {3, 15};
    }
}

double costOf(const Price& p, long long inputTokens, long long outputTokens) {
    return (p.input * (double)inputTokens + p.output * (double)outputTokens) / 1e6;
}

}  // namespace prov
