#include "util/Shortcuts.h"

namespace util {

namespace {

// Lettres et chiffres ASCII. Les caractères non ASCII (« « », « é ») ne comptent pas comme lettres
// de « Ctrl » : ils séparent le mot.
bool isAsciiWordChar(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
}

// Touche qui suit « Ctrl+ » : sous macOS, la navigation et la suppression par mot passent par Option.
bool isWordKey(std::string_view key) {
    return key.starts_with("←") || key.starts_with("→") || key.starts_with("flèches") ||
           key.starts_with("Retour arrière");
}

}  // namespace

std::string shortcutText(std::string_view text, bool mac) {
    if (!mac) return std::string(text);
    std::string out;
    out.reserve(text.size() + 8);
    size_t i = 0;
    while (i < text.size()) {
        const bool whole = text.substr(i, 4) == "Ctrl" && (i == 0 || !isAsciiWordChar(text[i - 1])) &&
                           (i + 4 == text.size() || !isAsciiWordChar(text[i + 4]));
        if (!whole) {
            out += text[i++];
            continue;
        }
        const std::string_view after = text.substr(i + 4);
        const bool plus = after.starts_with('+');
        out += (plus && isWordKey(after.substr(1))) ? "Option" : "Cmd";
        i += 4;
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
