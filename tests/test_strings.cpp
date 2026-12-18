#include <doctest/doctest.h>

#include "claude/CommandLine.h"
#include "claude/History.h"
#include "claude/SessionConfig.h"
#include "util/Strings.h"

TEST_CASE("quoteArg suit les règles CommandLineToArgvW") {
    using claude::quoteArg;
    CHECK(quoteArg("simple") == "simple");
    CHECK(quoteArg("") == "\"\"");
    CHECK(quoteArg("a b") == "\"a b\"");
    CHECK(quoteArg("say \"hi\"") == "\"say \\\"hi\\\"\"");
    CHECK(quoteArg("C:\\dir with space\\") == "\"C:\\dir with space\\\\\"");
    CHECK(quoteArg("{\"outputStyle\":\"Concise\"}") == "\"{\\\"outputStyle\\\":\\\"Concise\\\"}\"");
}

TEST_CASE("utilitaires texte") {
    CHECK(util::truncateUtf8("héllo", 2) == "h…");  // ne coupe pas le é en deux
    CHECK(util::firstLine("\n  \n  Bonjour le monde\nsuite") == "Bonjour le monde");
    CHECK(util::sanitizeFileName("a/b:c?") == "a_b_c_");
    CHECK(util::sanitizeFileName("  fin. ") == "fin");
    CHECK(util::base64Encode({'M', 'a', 'n'}) == "TWFu");
    CHECK(util::base64Encode({'M', 'a'}) == "TWE=");
    CHECK(util::base64Encode({'M'}) == "TQ==");
    CHECK(util::base64Decode("TWFu") == std::vector<uint8_t>{'M', 'a', 'n'});
    CHECK(util::base64Decode("TWE=") == std::vector<uint8_t>{'M', 'a'});
    CHECK(util::base64Decode("TQ==") == std::vector<uint8_t>{'M'});
    std::vector<uint8_t> all(256);
    for (int i = 0; i < 256; ++i) all[i] = (uint8_t)i;
    CHECK(util::base64Decode(util::base64Encode(all)) == all);
    CHECK(util::humanTokens(12345) == "12,3 k");
    CHECK(util::newUuid().size() == 36);
    CHECK(util::unixFromIso("1970-01-01T00:01:00.000Z") == 60);
    CHECK(util::unixFromIso("1970-01-01T00:01:00.853610+00:00") == 60);
    CHECK(util::unixFromIso("1970-01-01T02:01:00+02:00") == 60);
    CHECK(util::unixFromIso("1969-12-31T23:01:00-01:00") == 60);
    int64_t t = util::nowUnix();
    CHECK(util::humanWhen(t).rfind("aujourd'hui ", 0) == 0);
    CHECK(util::humanWhen(t + 86400).rfind("demain ", 0) == 0);
    CHECK(util::localMinuteOfDay(t) >= 0);
    CHECK(util::localMinuteOfDay(t) < 1440);
}

TEST_CASE("compte à rebours à la seconde") {
    CHECK(util::countdown(0) == "0 s");
    CHECK(util::countdown(45) == "45 s");
    CHECK(util::countdown(247) == "4 min 07 s");
    CHECK(util::countdown(2 * 3600 + 5 * 60 + 9) == "2 h 05 min 09 s");
    CHECK(util::countdown(86400 + 3 * 3600 + 60) == "1 j 3 h 01 min 00 s");
    CHECK(util::countdown(-5) == "0 s");
}

TEST_CASE("encodage des dossiers de projet Claude Code") {
    CHECK(claude::encodeProjectDir("C:\\Dev") == "C--Dev");
    CHECK(claude::encodeProjectDir("C:\\Dev\\Créateur d'interfaces Windows") == "C--Dev-Cr-ateur-d-interfaces-Windows");
}

TEST_CASE("SessionConfig -> arguments") {
    claude::SessionConfig c;
    c.model = "opus";
    c.effort = "high";
    c.permissionMode = "plan";
    c.allowedTools = {"Read", " Bash(git *) "};
    auto a = c.toArgs("abc", "", false);
    auto has = [&](const std::string& k, const std::string& v) {
        for (size_t i = 0; i + 1 < a.size(); ++i)
            if (a[i] == k && a[i + 1] == v) return true;
        return false;
    };
    CHECK(has("--resume", "abc"));
    CHECK(has("--model", "opus"));
    CHECK(has("--effort", "high"));
    CHECK(has("--permission-mode", "plan"));
    CHECK(has("--allowedTools", "Read,Bash(git *)"));
    CHECK(has("--permission-prompt-tool", "stdio"));

    claude::SessionConfig d = c;
    d.model = "sonnet";
    CHECK_FALSE(d.needsRestartComparedTo(c));  // le modèle se change à chaud
    d.effort = "low";
    CHECK(d.needsRestartComparedTo(c));
    claude::SessionConfig acc = c;
    acc.account = "groq";
    CHECK(acc.needsRestartComparedTo(c));  // autre compte d'IA = autre environnement
    CHECK(nlohmann::json(acc).get<claude::SessionConfig>().account == "groq");
    CHECK_FALSE(nlohmann::json(c).contains("account"));

    nlohmann::json j = c;
    auto back = j.get<claude::SessionConfig>();
    CHECK(back.allowedTools == c.allowedTools);
    CHECK(back.effort == "high");
}
