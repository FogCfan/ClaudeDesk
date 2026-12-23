#include "util/Shortcuts.h"

namespace util {

namespace {

// Lettres et chiffres ASCII. Les caractères non ASCII (« « », « é ») ne comptent pas comme lettres
// de « Ctrl » : ils séparent le mot.
bool isAsciiWordChar(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
}

// Vrai si le mot de longueur `len` commençant en `i` est entier (non accolé à des lettres ou chiffres).
bool wholeWordAt(std::string_view text, size_t i, size_t len) {
    return (i == 0 || !isAsciiWordChar(text[i - 1])) &&
           (i + len == text.size() || !isAsciiWordChar(text[i + len]));
}

// Touche qui suit « Ctrl+ » : sous macOS, la navigation et la suppression par mot passent par Option.
bool isWordKey(std::string_view key) {
    return key.starts_with("←") || key.starts_with("→") || key.starts_with("flèches") ||
           key.starts_with("Retour arrière");
}

}  // namespace

std::string shortcutText(std::string_view text, bool mac) {
    if (!mac) return std::string(text);
    // Quitter : Alt+F4 sous Windows, Cmd+Q sous macOS. Ce n'est pas la même touche, donc pas une simple
    // substitution de mot.
    if (text == "Alt+F4") return "Cmd+Q";
    std::string out;
    out.reserve(text.size() + 8);
    size_t i = 0;
    while (i < text.size()) {
        const bool ctrl = text.substr(i, 4) == "Ctrl" && wholeWordAt(text, i, 4);
        const bool alt = !ctrl && text.substr(i, 3) == "Alt" && wholeWordAt(text, i, 3);
        if (!ctrl && !alt) {
            out += text[i++];
            continue;
        }
        const size_t len = ctrl ? 4 : 3;
        const std::string_view after = text.substr(i + len);
        // « Alt » est la touche Option sous macOS ; « Ctrl » devient Cmd, sauf navigation par mot (Option).
        if (alt) {
            out += "Option";
        } else {
            const bool plus = after.starts_with('+');
            out += (plus && isWordKey(after.substr(1))) ? "Option" : "Cmd";
        }
        i += len;
    }
    return out;
}

std::string shortcutText(std::string_view text) {
#ifdef __APPLE__
    return shortcutText(text, true);
#else
    return shortcutText(text, false);
#endif
}

}  // namespace util
