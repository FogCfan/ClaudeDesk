// Facturation : abonnement ou clé API (claude/ChildEnv.h) — environnement des processus claude, clé enregistrée.
#include <doctest/doctest.h>

#include <chrono>
#include <thread>

#include "claude/Auth.h"
#include "claude/ChildEnv.h"
#include "claude/Process.h"
#include "util/Paths.h"
#include "util/Strings.h"

using namespace claude;

TEST_CASE("facturation : modification d'un environnement") {
    std::vector<std::string> env = {"PATH=/bin", "=C:=C:\\Dev", "anthropic_api_key=ancienne", "HOME=/home/moi"};
    // Windows : noms sans casse ; une entrée retirée, une remplacée, une ajoutée.
    auto out = applyEnvOverrides(env, {{"ANTHROPIC_API_KEY", std::nullopt}, {"HOME", "/ailleurs"}, {"NOUVELLE", "1"}}, true);
    CHECK(out == std::vector<std::string>{"PATH=/bin", "=C:=C:\\Dev", "HOME=/ailleurs", "NOUVELLE=1"});
    // POSIX : la casse compte.
    out = applyEnvOverrides(env, {{"ANTHROPIC_API_KEY", std::nullopt}}, false);
    CHECK(out == env);
    out = applyEnvOverrides(env, {{"ANTHROPIC_API_KEY", "neuve"}}, false);
    CHECK(out.back() == "ANTHROPIC_API_KEY=neuve");
    CHECK(out.size() == env.size() + 1);
    CHECK(applyEnvOverrides(env, {}, true) == env);
}

TEST_CASE("facturation : environnement selon le mode") {
    CHECK(authEnvironment(AuthMode::Auto, "sk-ant-api03-xxxxxxxxxxxxxxxx").empty());
    auto sub = authEnvironment(AuthMode::Subscription, "sk-ant-api03-xxxxxxxxxxxxxxxx");
    REQUIRE(sub.size() == 2);
    CHECK(sub[0].name == "ANTHROPIC_API_KEY");
    CHECK_FALSE(sub[0].value.has_value());
    CHECK(authEnvironment(AuthMode::ApiKey, "").empty());  // clé de l'environnement
    auto api = authEnvironment(AuthMode::ApiKey, "sk-ant-api03-cle");
    REQUIRE_FALSE(api.empty());
    CHECK(api[0].value == std::optional<std::string>("sk-ant-api03-cle"));

    for (AuthMode m : {AuthMode::Auto, AuthMode::Subscription, AuthMode::ApiKey})
        CHECK(authModeFromId(authModeId(m)) == m);
    CHECK(authModeFromId("n'importe quoi") == AuthMode::Auto);
}

TEST_CASE("facturation : affichage et forme de la clé") {
    CHECK(maskApiKey("sk-ant-api03-abcdefghijklmnopWXYZ") == "sk-ant-api03-…WXYZ");
    CHECK(maskApiKey("court") == "*****");
    CHECK(plausibleApiKey("sk-ant-api03-abcdefghijklmnop"));
    CHECK_FALSE(plausibleApiKey("sk-ant-api03 avec espace et assez long"));
    CHECK_FALSE(plausibleApiKey("trop-court"));
}

TEST_CASE("facturation : clé enregistrée (chiffrée sous Windows)") {
    fs::path dir = fs::temp_directory_path() / ("claudedesk_test_billing_" + util::newUuid().substr(0, 8));
    fs::remove_all(dir);
    std::string path = util::pathToUtf8(dir / "api_key.bin");
    const std::string key = "sk-ant-api03-test-0123456789abcdef";
    REQUIRE(saveApiKey(path, key));
    CHECK(loadApiKey(path) == key);
#ifdef _WIN32
    std::string raw;
    REQUIRE(util::readFile(util::pathFromUtf8(path), raw));
    CHECK(raw.find("sk-ant") == std::string::npos);  // pas en clair sur le disque
#endif
    REQUIRE(saveApiKey(path, ""));  // supprimer
    CHECK(loadApiKey(path).empty());
    CHECK_FALSE(fs::exists(util::pathFromUtf8(path)));
    fs::remove_all(dir);
}

TEST_CASE("facturation : appliquée aux processus enfants") {
    auto childSees = [](const char* var) {
        Process p;
#ifdef _WIN32
        std::string cmd = std::string("if defined ") + var + " (echo [%" + var + "%]) else (echo ABSENTE)";
        REQUIRE(p.start("cmd.exe", {"/d", "/c", cmd}, ""));
#else
        // `env` affiche l'environnement réellement reçu. Pas un shell : sur macOS, /bin/sh (bash) crée lui-même une
        // variable PATH par défaut quand elle est absente, ce qui faussait le test.
        REQUIRE(p.start("/usr/bin/env", {}, ""));
#endif
        std::vector<std::string> lines;
        for (int i = 0; i < 500 && p.running(); ++i) {
            for (auto& l : p.poll())
                if (!l.isStderr) lines.push_back(l.text);
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        p.shutdown(1000);  // attend la fin des threads de lecture : rien de la sortie n'est perdu
        for (auto& l : p.poll())
            if (!l.isStderr) lines.push_back(l.text);
        for (auto& l : lines)
            while (!l.empty() && (l.back() == '\r' || l.back() == '\n' || l.back() == ' ')) l.pop_back();
#ifdef _WIN32
        std::string out;
        for (auto& l : lines) out += l;
        return out;
#else
        const std::string prefix = std::string(var) + "=";
        for (auto& l : lines)
            if (l.rfind(prefix, 0) == 0) return "[" + l.substr(prefix.size()) + "]";
        return std::string("ABSENTE");
#endif
    };
    setChildEnvironment({{"CLAUDEDESK_TEST_KEY", "sk-test"}});
    CHECK(childSees("CLAUDEDESK_TEST_KEY") == "[sk-test]");
    setChildEnvironment({{"CLAUDEDESK_TEST_KEY", std::nullopt}, {"PATH", std::nullopt}});
    CHECK(childSees("CLAUDEDESK_TEST_KEY") == "ABSENTE");
    CHECK(childSees("PATH") == "ABSENTE");
    setChildEnvironment({});
    CHECK(childSees("CLAUDEDESK_TEST_KEY") == "ABSENTE");
}

TEST_CASE("facturation : source de la clé dans auth status") {
    AuthStatus st = parseAuthStatus(R"({"loggedIn":true,"authMethod":"api_key","apiKeySource":"ANTHROPIC_API_KEY"})");
    CHECK(st.apiKey());
    CHECK(st.apiKeySource == "ANTHROPIC_API_KEY");
}

// --- Dépenses avec une clé API (claude/ApiBudget.h) -------------------------------------------------------------

#include "claude/ApiBudget.h"

TEST_CASE("crédits API : part utilisée du solde saisi") {
    ApiLedger L;
    const int64_t t0 = 1'780'000'000;
    L.add(t0, 3.0);  // avant la saisie du solde : ne compte pas dans le crédit
    L.setCredit(50.0, t0 + 10);
    L.add(t0 + 20, 6.0);
    L.add(t0 + 30, 4.0);
    L.add(t0 + 40, -1.0);  // ignoré
    CHECK(L.total == doctest::Approx(13.0));
    CHECK(L.creditUsed() == doctest::Approx(10.0));
    CHECK(L.creditLeft() == doctest::Approx(40.0));
    CHECK(L.creditFraction() == doctest::Approx(0.2));  // « 20 % de 50 $ »
    // Recharge : la part repart de 0
    L.setCredit(100.0, t0 + 50);
    CHECK(L.creditUsed() == doctest::Approx(0.0));
    // Aller-retour JSON
    ApiLedger M;
    M.fromJson(L.toJson());
    CHECK(M.total == doctest::Approx(L.total));
    CHECK(M.creditAmount == doctest::Approx(100.0));
    CHECK(M.entries.size() == 3);
}

TEST_CASE("crédits API : jour, mois et plafonds") {
    ApiLedger L;
    const int64_t now = 1'780'000'000;
    const int64_t today = startOfLocalDay(now);
    CHECK(today <= now);
    CHECK(now - today < 86400);
    CHECK(startOfLocalMonth(now) <= today);
    L.add(today - 3600, 7.0);  // hier
    L.add(today + 60, 2.0);    // aujourd'hui
    CHECK(L.spentToday(now) == doctest::Approx(2.0));
    CHECK(L.spentThisMonth(now) >= 2.0);

    ApiLimits lim;
    CHECK(evaluateApiLimits(L, lim, now).level == ApiLimitLevel::Ok);  // aucun plafond
    lim.daily = 2.4;  // 2 / 2,4 = 83 % ≥ 80 %
    auto st = evaluateApiLimits(L, lim, now);
    CHECK(st.level == ApiLimitLevel::Warning);
    CHECK(st.reason.find("jour") != std::string::npos);
    lim.daily = 2.0;
    st = evaluateApiLimits(L, lim, now);
    CHECK(st.level == ApiLimitLevel::Reached);
    CHECK(st.worst == doctest::Approx(1.0));
    // Crédit épuisé : prioritaire dans le message s'il est le premier atteint
    lim.daily = 0;
    L.setCredit(1.0, now);
    L.add(now, 1.5);
    st = evaluateApiLimits(L, lim, now);
    CHECK(st.level == ApiLimitLevel::Reached);
    CHECK(st.reason.find("Crédit") != std::string::npos);

    ApiLimits back;
    back.fromJson(nlohmann::json{{"daily", 5.0}, {"monthly", -3.0}, {"alertPct", 500}, {"block", false}});
    CHECK(back.daily == 5.0);
    CHECK(back.monthly == 0.0);
    CHECK(back.alertPct == 100);
    CHECK_FALSE(back.block);
}
