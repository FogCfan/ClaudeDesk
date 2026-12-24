#include "app/PaletteModel.h"

#include <algorithm>

#include "app/OrchSettingsModel.h"
#include "util/Strings.h"

namespace app::palette {

namespace {
// Texte comparable : sans accents ni majuscules, la ponctuation devient une espace.
std::string plain(std::string_view s) {
    std::string out = orchpage::fold(s);
    for (char& c : out) {
        const auto u = (unsigned char)c;
        if (u < 0x80 && !((u >= 'a' && u <= 'z') || (u >= '0' && u <= '9'))) c = ' ';
    }
    // « › », « … », guillemets : des séparateurs aussi.
    for (const char* sep : {"›", "…", "«", "»", "·", "—"})
        for (size_t p; (p = out.find(sep)) != std::string::npos;) out.replace(p, std::string(sep).size(), " ");
    return out;
}

std::vector<std::string> wordsOf(std::string_view s) {
    std::vector<std::string> words;
    for (auto& w : util::split(plain(s), ' '))
        if (!w.empty()) words.push_back(w);
    return words;
}

// 2 : début d'un mot ; 1 : au milieu ; 0 : absent.
int found(const std::string& text, const std::string& word) {
    int best = 0;
    for (size_t p = text.find(word); p != std::string::npos; p = text.find(word, p + 1)) {
        if (p == 0 || text[p - 1] == ' ') return 2;
        best = 1;
    }
    return best;
}

// Quelques lettres oubliées : toutes les lettres tapées, dans l'ordre, dans un même mot commençant pareil.
bool loose(const std::vector<std::string>& words, const std::string& typed) {
    if (typed.size() < 3) return false;
    for (const std::string& w : words) {
        if (w.size() <= typed.size() || w[0] != typed[0]) continue;
        size_t i = 0, last = 0;
        for (size_t j = 0; j < w.size() && i < typed.size(); ++j)
            if (w[j] == typed[i]) ++i, last = j;
        if (i == typed.size() && last + 1 - typed.size() <= (typed.size() < 5 ? 2u : 3u)) return true;
    }
    return false;
}
}  // namespace

const char* kindName(Kind k) {
    switch (k) {
        case Kind::Action: return "Action";
        case Kind::Page: return "Page";
        case Kind::Panel: return "Panneau";
        case Kind::Project: return "Projet";
        case Kind::Theme: return "Thème";
        case Kind::Agent: return "Agent";
        case Kind::Conversation: return "Conversation";
        case Kind::Setting: return "Réglage";
    }
    return "";
}

int score(const Item& item, std::string_view query) {
    const std::vector<std::string> typed = wordsOf(query);
    if (typed.empty()) return 0;
    const std::string label = plain(item.label);
    const std::string around = plain(item.detail + " " + kindName(item.kind));
    const std::string keys = plain(item.keywords);
    int total = 0;
    for (const std::string& w : typed) {
        int s = 0;
        if (const int l = found(label, w)) s = l == 2 ? 100 : 50;
        else if (const int a = found(around, w)) s = a == 2 ? 40 : 15;
        else if (const int k = found(keys, w)) s = k == 2 ? 25 : 8;
        else if (loose(wordsOf(label), w)) s = 12;
        else return -1;
        total += s;
    }
    if (label.rfind(plain(query), 0) == 0) total += 50;  // le libellé commence par la saisie
    return total * 100 - (int)std::min<size_t>(label.size(), 99);
}

std::vector<int> rank(const std::vector<Item>& items, std::string_view query, const std::vector<std::string>& recent,
                      size_t emptyMax, size_t max) {
    std::vector<int> out;
    auto recency = [&](const Item& it) {
        const auto p = std::find(recent.begin(), recent.end(), it.id);
        return p == recent.end() ? 0 : (int)(recent.end() - p);
    };
    if (wordsOf(query).empty()) {
        for (const std::string& id : recent)
            for (int i = 0; i < (int)items.size(); ++i)
                if (items[i].id == id) out.push_back(i);
        std::vector<int> rest;
        for (int i = 0; i < (int)items.size(); ++i)
            if (items[i].suggest > 0 && items[i].blocked.empty() && !recency(items[i])) rest.push_back(i);
        std::stable_sort(rest.begin(), rest.end(), [&](int a, int b) { return items[a].suggest > items[b].suggest; });
        out.insert(out.end(), rest.begin(), rest.end());
        if (out.size() > emptyMax) out.resize(emptyMax);
        return out;
    }
    std::vector<std::pair<int, int>> scored;  // note, rang
    for (int i = 0; i < (int)items.size(); ++i) {
        int s = score(items[i], query);
        if (s < 0) continue;
        s += recency(items[i]) * 10;
        if (!items[i].blocked.empty()) s -= 1000;  // à note de mots égale, ce qui est possible d'abord
        scored.push_back({s, i});
    }
    std::stable_sort(scored.begin(), scored.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    for (const auto& [s, i] : scored) {
        if (out.size() >= max) break;
        out.push_back(i);
    }
    return out;
}

std::vector<Item> fallbacks(std::string_view query) {
    if (util::trim(std::string(query)).empty()) return {};
    Item ask;
    ask.id = kAskId;
    ask.label = "Poser cette question";
    ask.detail = "nouvelle conversation préremplie, non envoyée";
    Item work;
    work.id = kDelegateId;
    work.label = "Déléguer ce travail";
    work.detail = "formulaire « Déléguer un travail » prérempli, non lancé";
    return {ask, work};
}

int step(int current, int dir, int count) { return count <= 0 ? 0 : ((current + dir) % count + count) % count; }

void remember(std::vector<std::string>& recent, const std::string& id, size_t max) {
    recent.erase(std::remove(recent.begin(), recent.end(), id), recent.end());
    recent.insert(recent.begin(), id);
    if (recent.size() > max) recent.resize(max);
}

}  // namespace app::palette
