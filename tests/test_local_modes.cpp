// Modes d'économie (claude/LocalModes.h) : réglages, valeurs par défaut de la mission, lecture / écriture JSON.
#include <doctest/doctest.h>

#include "app/Settings.h"
#include "claude/LocalModes.h"
#include "claude/Orchestrator.h"

using namespace claude;
using nlohmann::json;

TEST_CASE("modes locaux : identifiants") {
    CHECK(economyModeFromId("slow") == EconomyMode::Slow);
    CHECK(economyModeFromId("ultra_low") == EconomyMode::UltraLow);
    CHECK(economyModeFromId("ultra-low") == EconomyMode::UltraLow);
    CHECK(economyModeFromId("") == EconomyMode::Standard);
    CHECK(economyModeFromId("n'importe quoi") == EconomyMode::Standard);
    for (EconomyMode m : {EconomyMode::Standard, EconomyMode::Slow, EconomyMode::UltraLow})
        CHECK(economyModeFromId(economyModeId(m)) == m);
    CHECK(isLocalTaskType("fix_bug"));
    CHECK_FALSE(isLocalTaskType("deploy"));
}

TEST_CASE("modes locaux : alias des modèles") {
    CHECK(normalizeModelAlias("claude-haiku-5-5") == "haiku");
    CHECK(normalizeModelAlias("claude-opus-5-5") == "opus");
    CHECK(normalizeModelAlias("sonnet") == "sonnet");
    CHECK(normalizeModelAlias("local") == "local");
    CHECK(normalizeModelAlias("") == "");
}

TEST_CASE("modes locaux : horizon du pilote") {
    CHECK(horizonSeconds("until_session_reset") == -1);
    CHECK(horizonSeconds("4h") == 4 * 3600);
    CHECK(horizonSeconds("90m") == 90 * 60);
    CHECK(horizonSeconds("90min") == 90 * 60);
    CHECK(horizonSeconds("2h30") == 2 * 3600 + 30 * 60);
    CHECK(horizonSeconds("2h30m") == 2 * 3600 + 30 * 60);
    CHECK(horizonSeconds(" 1H ") == 3600);
    CHECK(horizonSeconds("90") == 0);
    CHECK(horizonSeconds("0h") == 0);
    CHECK(horizonSeconds("4 heures") == 0);
    CHECK(horizonSeconds("") == 0);
}

TEST_CASE("modes locaux : valeurs par défaut = configuration de la mission") {
    LocalModesSettings s;
    CHECK(s.mode == EconomyMode::Standard);
    CHECK_FALSE(s.active());
    CHECK(s.verification.frozenPaths == std::vector<std::string>{"tests/"});
    CHECK(s.verification.hiddenTestsDir == ".claudedesk/acceptance/");
    CHECK(s.slow.eligibleAuto);
    CHECK(s.slow.minLocalSuccessRate == doctest::Approx(0.7));
    CHECK(s.slow.maxSlowdown == doctest::Approx(1.5));
    CHECK(s.slow.localAttempts == 2);
    CHECK(s.slow.reviewer == "haiku");
    CHECK(s.ultraLow.orchestrator == "opus");
    CHECK(s.ultraLow.workerDefault == "local");
    REQUIRE(s.ultraLow.escalation.size() == 4);
    CHECK(s.ultraLow.escalation[0].isLocal());
    CHECK(s.ultraLow.escalation[0].attempts == 3);
    CHECK(s.ultraLow.escalation[1].model == "haiku");
    CHECK(s.ultraLow.escalation[1].attempts == 2);
    CHECK(s.ultraLow.escalation[2].model == "sonnet");
    CHECK(s.ultraLow.escalation[3].isReplan());
    CHECK(s.ultraLow.pacing.targetUsagePct == doctest::Approx(100));
    CHECK(s.ultraLow.pacing.safetyMarginPct == doctest::Approx(3));
    CHECK(s.ultraLow.pacing.orchestratorReservePct == doctest::Approx(5));
    CHECK(s.ultraLow.pacing.weeklyLimitGuardPct < 0);
    CHECK(s.ultraLow.fallbackIfLocalDown == "haiku");

    LocalLlmSettings l;
    CHECK(l.model == "qwen3.8-27b");
    CHECK(l.baseUrl == "http://127.0.0.1:8080");
    CHECK(l.maxConcurrency == 1);
    CHECK(l.maxTaskContextTokens == 20000);
}

TEST_CASE("modes locaux : aller-retour JSON") {
    LocalModesSettings s;
    s.mode = EconomyMode::UltraLow;
    s.slow.eligibleAuto = false;
    s.slow.eligibleTypes = {"fix_bug", "impl_function"};
    s.ultraLow.pacing.targetUsagePct = 85;
    s.ultraLow.pacing.horizon = "2h";
    s.ultraLow.pacing.weeklyLimitGuardPct = 70;
    s.ultraLow.escalation = {{"local", "", 2, ""}, {"", "sonnet", 1, ""}};
    LocalModesSettings r;
    r.fromJson(json::parse(s.toJson().dump()));
    CHECK(r.toJson() == s.toJson());
    CHECK(r.mode == EconomyMode::UltraLow);
    CHECK(r.slow.eligibleTypes == std::vector<std::string>{"fix_bug", "impl_function"});
    CHECK(r.ultraLow.pacing.weeklyLimitGuardPct == doctest::Approx(70));
    CHECK(r.ultraLow.escalation == s.ultraLow.escalation);
    // Garde hebdomadaire absente = null dans le fichier.
    CHECK(LocalModesSettings{}.toJson()["ultraLow"]["pacing"]["weeklyLimitGuardPct"].is_null());
}

TEST_CASE("modes locaux : lecture tolérante (identifiants complets, bornes, entrées invalides)") {
    json j = json::parse(R"({
        "mode": "ultra_low",
        "slow": {"eligibleTaskTypes": ["fix_bug", "deploy"], "maxSlowdown": 0.2, "localAttempts": 99,
                 "reviewer": "claude-haiku-5-5"},
        "ultraLow": {"orchestrator": "claude-opus-5-5",
                     "escalation": [{"provider": "local", "attempts": 3}, {"model": "claude-haiku-5-5", "attempts": 2},
                                    {"model": "local"}, {"provider": "ailleurs", "model": "x"}, {"oups": 1},
                                    {"action": "replan_by_orchestrator"}],
                     "pacing": {"targetUsagePct": 150, "horizon": "demain", "safetyMarginPct": -4}}
    })");
    LocalModesSettings s;
    s.fromJson(j);
    CHECK(s.slow.eligibleTypes == std::vector<std::string>{"fix_bug"});  // type inconnu écarté
    CHECK(s.slow.maxSlowdown == doctest::Approx(1.0));
    CHECK(s.slow.localAttempts == 10);
    CHECK(s.slow.reviewer == "haiku");
    CHECK(s.ultraLow.orchestrator == "opus");
    REQUIRE(s.ultraLow.escalation.size() == 4);  // fournisseur inconnu et entrée vide écartés
    CHECK(s.ultraLow.escalation[1].model == "haiku");
    CHECK(s.ultraLow.escalation[2].isLocal());
    CHECK(s.ultraLow.escalation[3].isReplan());
    CHECK(s.ultraLow.pacing.targetUsagePct == doctest::Approx(100));
    CHECK(s.ultraLow.pacing.horizon == "until_session_reset");  // illisible : défaut gardé
    CHECK(s.ultraLow.pacing.safetyMarginPct == doctest::Approx(0));

    LocalModesSettings d;
    d.fromJson(json("pas un objet"));
    CHECK(d.toJson() == LocalModesSettings{}.toJson());
}

TEST_CASE("modes locaux : validation") {
    LocalModesSettings s;
    CHECK(validateLocalModes(s).empty());  // standard : rien à vérifier
    s.mode = EconomyMode::UltraLow;
    CHECK(validateLocalModes(s).empty());
    s.ultraLow.reviewer = "local";
    CHECK(validateLocalModes(s).size() == 1);
    s.ultraLow.reviewer = "haiku";
    s.ultraLow.escalation = {{"local", "", 3, ""}};
    CHECK(validateLocalModes(s).size() == 1);  // chaîne qui ne sort jamais du local
    s.ultraLow.escalation = UltraLowSettings::defaultEscalation();
    s.ultraLow.pacing.targetUsagePct = 6;
    CHECK(validateLocalModes(s).size() == 1);  // marge + réserve ≥ plafond
    s.ultraLow.pacing.targetUsagePct = 100;
    s.verification.frozenPaths.clear();
    CHECK(validateLocalModes(s).size() == 1);
}

TEST_CASE("modes locaux : réglages de l'orchestrateur et de l'appli") {
    // Une orchestration enregistrée avant les modes locaux se relit en mode standard.
    Orchestrator o;
    o.settings.objective = "x";
    json j = o.toJson();
    j["settings"].erase("localModes");
    Orchestrator old;
    old.fromJson(j);
    CHECK(old.settings.localModes.mode == EconomyMode::Standard);
    CHECK(old.settings.objective == "x");

    o.settings.localModes.mode = EconomyMode::Slow;
    o.settings.localModes.slow.maxSlowdown = 2.0;
    Orchestrator back;
    back.fromJson(json::parse(o.toJson().dump()));
    CHECK(back.settings.localModes.mode == EconomyMode::Slow);
    CHECK(back.settings.localModes.slow.maxSlowdown == doctest::Approx(2.0));

    app::Settings a;
    a.localLlm.maxConcurrency = 2;
    a.localLlm.thinkingBudget = 4000;
    json aj = json::parse(a.dump());
    CHECK(aj["localLlm"]["maxConcurrency"] == 2);
    LocalLlmSettings l;
    l.fromJson(aj["localLlm"]);
    CHECK(l.thinkingBudget == 4000);
    l.fromJson(json{{"maxConcurrency", 0}, {"maxTaskContextTokens", 10}});
    CHECK(l.maxConcurrency == 1);
    CHECK(l.maxTaskContextTokens == 2000);
}
