// Relecture des tentatives (claude/Reviewer.h) : diff unifié, garde « jamais le local en relecteur », prompt, verdict.
#include <doctest/doctest.h>

#include <algorithm>

#include "claude/Reviewer.h"

using namespace claude;

namespace {
bool has(const std::string& s, const std::string& w) { return s.find(w) != std::string::npos; }
}  // namespace

TEST_CASE("relecture : diff unifié") {
    CHECK(unifiedDiff("a.cpp", "x\ny\n", "x\ny\n").empty());
    std::string d = unifiedDiff("src/a.cpp", "1\n2\n3\n4\n5\n6\n7\n8\n9\n10\n", "1\n2\n3\n4\nCINQ\n6\n7\n8\n9\n10\n");
    CHECK(d == "--- a/src/a.cpp\n+++ b/src/a.cpp\n@@ -2,7 +2,7 @@\n 2\n 3\n 4\n-5\n+CINQ\n 6\n 7\n 8\n");
    // Fichier créé.
    std::string c = unifiedDiff("n.cpp", "", "a\nb\n");
    CHECK(c == "--- /dev/null\n+++ b/n.cpp\n@@ -0,0 +1,2 @@\n+a\n+b\n");
    // Deux changements éloignés → deux blocs ; proches → un seul.
    std::string before, far, near;
    for (int i = 1; i <= 30; ++i) before += std::to_string(i) + "\n";
    far = before;
    far.replace(far.find("2\n"), 2, "deux\n");
    far.replace(far.find("\n28\n") + 1, 3, "vingt-huit\n");
    CHECK(std::count(far.begin(), far.end(), '\n') == 30);
    std::string df = unifiedDiff("f", before, far);
    size_t hunks = 0;
    for (size_t p = 0; (p = df.find("@@ -", p)) != std::string::npos; ++p) ++hunks;
    CHECK(hunks == 2);
    near = before;
    near.replace(near.find("\n5\n") + 1, 2, "cinq\n");
    near.replace(near.find("\n9\n") + 1, 2, "neuf\n");
    std::string dn = unifiedDiff("f", before, near);
    hunks = 0;
    for (size_t p = 0; (p = dn.find("@@ -", p)) != std::string::npos; ++p) ++hunks;
    CHECK(hunks == 1);
    CHECK(has(dn, "@@ -2,11 +2,11 @@"));
    // CRLF ignoré.
    CHECK(unifiedDiff("w", "a\r\nb\r\n", "a\nb\n").empty());

    std::vector<FileChange> ch = {{"a", "1\n", "2\n"}, {"b", "x\n", "x\n"}, {"c", "", std::string(500, 'z') + "\n"}};
    std::string all = changesDiff(ch);
    CHECK(has(all, "+++ b/a"));
    CHECK_FALSE(has(all, "+++ b/b"));
    CHECK(has(all, "+++ b/c"));
    std::string cut = changesDiff(ch, 100);
    CHECK(has(cut, "+++ b/a"));
    CHECK(has(cut, "1 fichier(s) de plus"));
}

TEST_CASE("relecture : jamais le modèle local") {
    std::string why;
    CHECK(reviewerAllowed("haiku", why));
    CHECK(reviewerAllowed("sonnet", why));
    CHECK(reviewerAllowed("claude:opus", why));
    CHECK(reviewerAllowed("Haiku", why));
    CHECK_FALSE(reviewerAllowed("local", why));
    CHECK(has(why, "ne relit jamais"));
    CHECK_FALSE(reviewerAllowed("qwen3.8-27b", why));
    CHECK_FALSE(reviewerAllowed("local:qwen", why));
    CHECK_FALSE(reviewerAllowed("", why));
    CHECK_FALSE(reviewerAllowed("gpt-5", why));
    CHECK(has(why, "inconnu"));
}

TEST_CASE("relecture : prompt et verdict") {
    std::string p = reviewPrompt("Implémenter parse()", "int parse(const std::string&);", "+++ b/p.cpp\n+x\n");
    CHECK(has(p, "Implémenter parse()"));
    CHECK(has(p, "int parse(const std::string&);"));
    CHECK(has(p, "```diff\n+++ b/p.cpp"));
    CHECK(has(p, "\"verdict\""));

    ReviewVerdict v = parseReview(R"({"verdict":"approve","issues":[]})");
    CHECK(v.valid);
    CHECK(v.approve);
    v = parseReview("Voici :\n```json\n{\"verdict\": \"request_changes\", \"issues\": [\"p.cpp:3 — débordement si vide\"]}\n```");
    CHECK(v.valid);
    CHECK_FALSE(v.approve);
    CHECK(v.issues == std::vector<std::string>{"p.cpp:3 — débordement si vide"});
    CHECK(has(reviewFailureText(v), "- p.cpp:3"));
    // Accolades dans une chaîne, objet sans verdict avant.
    v = parseReview(R"({"note":"x"} puis {"verdict":"REQUEST_CHANGES","issues":["a { b } c"]})");
    CHECK(v.valid);
    CHECK(v.issues.front() == "a { b } c");
    v = parseReview(R"({"verdict":"request_changes"})");
    CHECK(v.issues.size() == 1);  // jamais un refus vide
    CHECK_FALSE(parseReview("Ça me semble bien.").valid);
    CHECK_FALSE(parseReview(R"({"verdict":"maybe"})").valid);
    CHECK_FALSE(parseReview(R"({"verdict":"approve")").valid);
    CHECK(has(reviewFailureText(parseReview("rien")), "Relecture impossible"));
}
