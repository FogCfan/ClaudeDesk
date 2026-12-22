// Chaque caractère non ASCII écrit dans une chaîne de src/ doit avoir un dessin dans les polices de secours
// fournies : sinon il s'affiche « � » sur les machines dont les polices système ne l'ont pas.
#include <doctest/doctest.h>

#include <ft2build.h>
#include FT_FREETYPE_H

#include <cctype>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <vector>

#include "ui/FontFallbacks.h"

namespace fs = std::filesystem;

namespace {

void appendUtf8(std::string& out, unsigned long c) {
    if (c < 0x80) {
        out += (char)c;
    } else if (c < 0x800) {
        out += (char)(0xC0 | (c >> 6));
        out += (char)(0x80 | (c & 0x3F));
    } else if (c < 0x10000) {
        out += (char)(0xE0 | (c >> 12));
        out += (char)(0x80 | ((c >> 6) & 0x3F));
        out += (char)(0x80 | (c & 0x3F));
    } else {
        out += (char)(0xF0 | (c >> 18));
        out += (char)(0x80 | ((c >> 12) & 0x3F));
        out += (char)(0x80 | ((c >> 6) & 0x3F));
        out += (char)(0x80 | (c & 0x3F));
    }
}

std::vector<unsigned> codepoints(const std::string& s) {
    std::vector<unsigned> out;
    for (size_t i = 0; i < s.size();) {
        const unsigned char b = (unsigned char)s[i];
        const int n = b < 0x80 ? 0 : (b >> 5) == 6 ? 1 : (b >> 4) == 14 ? 2 : (b >> 3) == 30 ? 3 : -1;
        ++i;
        if (n < 0) continue;  // octet isolé (table d'octets) : pas un caractère
        unsigned c = n == 0 ? b : b & (0x3F >> n);
        int k = 0;
        for (; k < n && i < s.size() && ((unsigned char)s[i] & 0xC0) == 0x80; ++k, ++i)
            c = (c << 6) | ((unsigned char)s[i] & 0x3F);
        if (k == n) out.push_back(c);
    }
    return out;
}

// Contenu (décodé en UTF-8) de chaque chaîne ou caractère littéral, avec sa ligne ; commentaires ignorés.
template <class F>
void forEachLiteral(const std::string& src, F&& fn) {
    int line = 1;
    const size_t n = src.size();
    for (size_t i = 0; i < n; ++i) {
        const char c = src[i];
        if (c == '\n') {
            ++line;
        } else if (c == '/' && i + 1 < n && src[i + 1] == '/') {
            while (i + 1 < n && src[i + 1] != '\n') ++i;
        } else if (c == '/' && i + 1 < n && src[i + 1] == '*') {
            const size_t end = src.find("*/", i + 2);
            for (; i < n && i <= end; ++i) line += src[i] == '\n';
            --i;
        } else if (c == 'R' && i + 1 < n && src[i + 1] == '"') {
            const size_t open = src.find('(', i + 2);
            if (open == std::string::npos) continue;
            const std::string close = ")" + src.substr(i + 2, open - i - 2) + "\"";
            const size_t end = src.find(close, open + 1);
            if (end == std::string::npos) continue;
            const std::string body = src.substr(open + 1, end - open - 1);
            fn(body, line);
            for (char b : body) line += b == '\n';
            i = end + close.size() - 1;
        } else if (c == '"' || (c == '\'' && !(i > 0 && std::isalnum((unsigned char)src[i - 1])))) {
            // (une apostrophe collée à un chiffre est un séparateur : 10'000)
            std::string text;
            for (++i; i < n && src[i] != c && src[i] != '\n'; ++i) {
                if (src[i] != '\\' || i + 1 >= n) {
                    text += src[i];
                    continue;
                }
                const char e = src[++i];
                const int digits = e == 'x' ? 2 : e == 'u' ? 4 : e == 'U' ? 8 : 0;
                if (!digits) continue;  // \n, \", \\… : ASCII
                unsigned long v = 0;
                for (int k = 0; k < digits && i + 1 < n && std::isxdigit((unsigned char)src[i + 1]); ++k) {
                    const char h = src[++i];
                    v = v * 16 + (unsigned long)(h <= '9' ? h - '0' : (h | 32) - 'a' + 10);
                }
                if (e == 'x') text += (char)v;  // octet UTF-8 écrit à la main
                else appendUtf8(text, v);
            }
            fn(text, line);
        }
    }
}

}  // namespace

TEST_CASE("polices : tous les caractères des textes de src/ ont un dessin fourni") {
    const fs::path root = CLAUDEDESK_SOURCE_DIR;
    FT_Library ft = nullptr;
    REQUIRE(FT_Init_FreeType(&ft) == 0);
    std::vector<FT_Face> faces;
    for (const char* file : ui::kBundledFallbackFonts) {
        FT_Face face = nullptr;
        REQUIRE_MESSAGE(FT_New_Face(ft, (root / "assets" / "fonts" / file).string().c_str(), 0, &face) == 0, file);
        faces.push_back(face);
    }
    auto drawable = [&](unsigned c) {
        for (const ui::GlyphRemap& r : ui::kGlyphRemaps)
            if (r.from == c) c = r.to;
        for (FT_Face face : faces)
            if (FT_Get_Char_Index(face, c)) return true;
        return false;
    };

    std::map<unsigned, std::string> missing;  // caractère -> premier « fichier:ligne »
    int seen = 0;
    for (const auto& entry : fs::recursive_directory_iterator(root / "src")) {
        if (!entry.is_regular_file()) continue;
        std::ifstream in(entry.path(), std::ios::binary);
        const std::string src((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        forEachLiteral(src, [&](const std::string& text, int line) {
            for (unsigned c : codepoints(text)) {
                if (c < 128 || c == 0xFEFF) continue;  // U+FEFF : marque d'encodage, jamais affichée
                ++seen;
                if (!drawable(c))
                    missing.emplace(c, entry.path().lexically_relative(root).generic_string() + ":" +
                                           std::to_string(line));
            }
        });
    }
    for (FT_Face face : faces) FT_Done_Face(face);
    FT_Done_FreeType(ft);

    std::string list;
    for (const auto& [c, where] : missing) {
        char head[16];
        std::snprintf(head, sizeof head, "\nU+%04X ", c);
        list += head;
        appendUtf8(list, c);
        list += "  " + where;
    }
    CHECK(seen > 100);  // le balayage a bien lu les sources
    CHECK_MESSAGE(missing.empty(), missing.size(), " caractère(s) sans dessin :", list);
}
