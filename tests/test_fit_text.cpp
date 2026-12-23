#include <doctest/doctest.h>

#include <string>

#include "ui/FitText.h"

namespace {

size_t chars(const std::string& s) {
    size_t n = 0;
    for (unsigned char c : s) n += (c & 0xC0) != 0x80;
    return n;
}

// Une unité par caractère ; compte les appels pour repérer une recherche qui ne finirait pas.
std::string fit(const std::string& text, float width) {
    int calls = 0;
    return ui::fitTextWith(text, width, [&](const std::string& s) {
        REQUIRE(++calls < 100);
        return (float)chars(s);
    });
}

bool validUtf8(const std::string& s) {
    for (size_t i = 0; i < s.size();) {
        const unsigned char c = s[i];
        const size_t len = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 0;
        if (!len || i + len > s.size()) return false;
        for (size_t k = 1; k < len; ++k)
            if (((unsigned char)s[i + k] & 0xC0) != 0x80) return false;
        i += len;
    }
    return true;
}

}  // namespace

TEST_CASE("fitText : textes de 1 à 8 octets, toutes les largeurs") {
    for (const std::string text : {"a", "ab", "abc", "abcd", "abcde", "abcdef", "abcdefg", "abcdefgh", "é", "éà", "aéàç", "éàçù"}) {
        CAPTURE(text);
        for (int w = -2; w <= 10; ++w) {
            CAPTURE(w);
            const std::string out = fit(text, (float)w);
            CHECK(validUtf8(out));
            CHECK(chars(out) <= chars(text));
            if (w <= 0) CHECK(out.empty());
            else {
                CHECK(chars(out) <= (size_t)w);
                if ((size_t)w >= chars(text)) CHECK(out == text);
                else CHECK(chars(out) == (size_t)w);  // le plus long début qui tient
            }
        }
    }
}

TEST_CASE("fitText : largeur juste suffisante et un seul « … »") {
    CHECK(fit("Exécuter", 8) == "Exécuter");
    CHECK(fit("Exécuter", 7) == "Exécut…");
    CHECK(fit("Exécuter", 4) == "Exé…");
    CHECK(fit("Exécuter", 3) == "Ex…");
    CHECK(fit("Exécuter", 1) == "…");
    CHECK(fit("", 5).empty());
}

TEST_CASE("fitText : rien ne tient") {
    // « … » lui-même trop large : vide, sans boucle.
    const auto wide = [](const std::string& s) { return 10.0f * (float)chars(s); };
    CHECK(ui::fitTextWith("Lire des fichiers", 5.0f, wide).empty());
    CHECK(ui::fitTextWith("Lire des fichiers", 0.0f, wide).empty());
    CHECK(ui::fitTextWith("Lire des fichiers", -40.0f, wide).empty());
}

TEST_CASE("fitText : cas du blocage (place plus petite que six octets)") {
    // L'ancienne boucle revenait sans fin à « 3 octets + … ».
    CHECK(fit("Modifier", 1) == "…");
    CHECK(fit("Modifier", 2) == "M…");
}
