#pragma once
// Raccourcir un texte à une largeur (sans dépendance ImGui, testé). Dans l'interface : ui::fitText (Theme.h).
#include <string>
#include <string_view>

namespace ui {

// `text` s'il tient dans `width` ; sinon son plus long début, coupé entre deux caractères UTF-8, suivi d'un seul
// « … ». Vide si même « … » ne tient pas, ou si `width` est nulle ou négative. `measure(std::string)` donne la
// largeur d'un texte ; elle ne doit pas diminuer quand le texte s'allonge. Se termine toujours : la dichotomie
// porte sur le nombre d'octets gardés du texte d'origine.
template <class Measure>
std::string fitTextWith(std::string_view text, float width, Measure&& measure) {
    if (width <= 0) return {};
    std::string whole(text);
    if (measure(whole) <= width) return whole;
    auto cut = [text](size_t bytes) {
        while (bytes > 0 && ((unsigned char)text[bytes] & 0xC0) == 0x80) --bytes;  // pas au milieu d'un caractère
        return std::string(text.substr(0, bytes)) + "\xE2\x80\xA6";
    };
    if (text.empty() || measure(cut(0)) > width) return {};
    size_t lo = 0, hi = text.size() - 1;  // cut(lo) tient toujours
    while (lo < hi) {
        const size_t mid = lo + (hi - lo + 1) / 2;
        if (measure(cut(mid)) <= width) lo = mid;
        else hi = mid - 1;
    }
    return cut(lo);
}

}  // namespace ui
