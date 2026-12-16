// Banc de bout en bout de la passerelle : le VRAI `claude -p` parle à la passerelle, qui traduit vers un fournisseur
// compatible OpenAI (le faux fournisseur de docs/multi-fournisseurs/banc, ou un vrai serveur local).
//
// Désactivé par défaut. Pour le lancer :
//   python docs/multi-fournisseurs/banc/faux_fournisseur.py 18765
//   set CLAUDEDESK_GATEWAY_E2E=http://127.0.0.1:18765/v1    (URL de l'amont ; modèle : CLAUDEDESK_GATEWAY_MODEL)
//   desk_tests -tc="banc de la passerelle*"
// Aucun appel à Anthropic : ANTHROPIC_API_KEY est retirée de l'environnement de `claude`, qui ne parle qu'à la
// passerelle locale.
#include <doctest/doctest.h>

#include <chrono>
#include <cstdlib>
#include <thread>

#include <nlohmann/json.hpp>

#include "claude/CommandLine.h"
#include "claude/Process.h"
#include "providers/Gateway.h"
#include "providers/Ledger.h"
#include "util/Paths.h"
#include "util/Strings.h"

using namespace prov;
using nlohmann::json;

namespace {
std::string envOr(const char* name, const std::string& def) {
    const char* v = std::getenv(name);
    return v && *v ? std::string(v) : def;
}

struct RunResult {
    std::string out, err;
    int code = -1;
};

RunResult runClaude(const std::string& exe, const std::vector<std::string>& args, const std::string& cwd,
                    const std::vector<claude::EnvOverride>& env, int timeoutS) {
    claude::Process p;
    p.extraEnv = env;
    RunResult r;
    if (!p.start(exe, args, cwd)) {
        r.err = p.error();
        return r;
    }
    p.closeStdin();
    auto until = std::chrono::steady_clock::now() + std::chrono::seconds(timeoutS);
    while (std::chrono::steady_clock::now() < until) {
        for (auto& l : p.poll()) (l.isStderr ? r.err : r.out) += l.text + "\n";
        if (!p.running()) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    for (auto& l : p.poll()) (l.isStderr ? r.err : r.out) += l.text + "\n";
    if (p.running()) p.kill();
    r.code = p.exitCode();
    return r;
}
}  // namespace

TEST_CASE("banc de la passerelle : claude -p → passerelle → fournisseur OpenAI, avec appel d'outil") {
    std::string upstream = envOr("CLAUDEDESK_GATEWAY_E2E", "");
    if (upstream.empty()) {
        MESSAGE("banc ignoré (CLAUDEDESK_GATEWAY_E2E non défini)");
        return;
    }
    std::string exe = claude::findClaudeExecutable();
    REQUIRE_MESSAGE(!exe.empty(), "claude introuvable");

    Ledger ledger;
    Gateway g(ledger);
    Account a;
    a.id = "banc-1";
    a.provider = "custom_openai";
    a.format = "openai";
    a.label = "Banc";
    a.baseUrl = upstream;
    a.plan = PlanKind::Free;
    std::string model = envOr("CLAUDEDESK_GATEWAY_MODEL", "faux-petit");
    a.models = {model, model, model};
    a.limitsCustom = true;
    a.limits.concurrent = 1;
    g.setAccounts({a}, {{a.id, "cle-du-banc"}});
    REQUIRE(g.start(0));
    std::string route = g.addRoute({{a.id}, TierHaiku, "banc"});

    fs::path dir = fs::temp_directory_path() / ("cdk-banc-" + util::newUuid().substr(0, 8));
    fs::create_directories(dir);
    std::string file = util::pathToUtf8(dir / "bonjour.txt");
    util::writeFileAtomic(dir / "bonjour.txt", "Le mot secret est PAPILLON.\n");
    std::string fwd = file;
    for (char& c : fwd)
        if (c == '\\') c = '/';

    std::vector<claude::EnvOverride> env = {
        {"ANTHROPIC_BASE_URL", g.routeUrl(route)},
        {"ANTHROPIC_AUTH_TOKEN", g.secret()},
        {"ANTHROPIC_API_KEY", std::nullopt},
        {"CLAUDE_CODE_OAUTH_TOKEN", std::nullopt},
        {"CLAUDE_CODE_DISABLE_NONESSENTIAL_TRAFFIC", "1"},
    };
    RunResult r = runClaude(exe,
                            {"-p", "LIS:" + fwd + " puis dis ce que contient le fichier", "--output-format", "json",
                             "--model", "haiku", "--tools", "Read", "--permission-mode", "acceptEdits",
                             "--strict-mcp-config", "--disable-slash-commands", "--no-session-persistence"},
                            util::pathToUtf8(dir), env, 240);
    MESSAGE("sortie : " << util::truncateUtf8(r.out, 1500));
    if (!r.err.empty()) MESSAGE("stderr : " << util::truncateUtf8(r.err, 800));
    json res;
    for (const std::string& line : util::splitLines(r.out)) {
        try {
            json j = json::parse(line);
            if (j.is_object() && j.contains("result")) res = j;
        } catch (...) {
        }
    }
    REQUIRE_MESSAGE(res.is_object(), "pas de résultat JSON");
    CHECK_FALSE(res.value("is_error", true));
    std::string text = res.value("result", "");
    // Le faux fournisseur cite le résultat de l'outil : la boucle d'outil a fait l'aller-retour complet.
    if (envOr("CLAUDEDESK_GATEWAY_MODEL", "").empty()) {
        CHECK(text.find("RESULTAT_OUTIL") != std::string::npos);
        CHECK(text.find("PAPILLON") != std::string::npos);
    }
    CHECK(res.value("num_turns", 0) >= 2);
    DayTotals t = ledger.day(a.id, util::nowUnix());
    MESSAGE("requêtes passées par la passerelle : " << t.requests << ", jetons " << t.inputTokens << " / " << t.outputTokens
                                                     << ", équivalent Claude " << t.equivUsd << " $");
    CHECK(t.requests >= 2);
    CHECK(t.errors == 0);
    g.stop();
    std::error_code ec;
    fs::remove_all(dir, ec);
}
