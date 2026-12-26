#include "ui/Markdown.h"

#include <algorithm>
#include <cctype>
#include <cfloat>
#include <cmath>
#include <cstring>
#include <utility>

#include <imgui.h>
#include <imgui_internal.h>

#include "ui/Theme.h"
#include "util/Paths.h"
#include "util/Shortcuts.h"
#include "util/Strings.h"

namespace ui {

// --- Sélection (état de l'image en cours) ---------------------------------------
namespace {
struct SelRun {
    std::string text;
    ImVec2 pos;
    float w = 0, h = 0;
    ImFont* font = nullptr;
    float size = 0;
    int brk = 0;  // séparateur avant ce morceau (0, 1 = ligne, 2 = tabulation)
    ImDrawList* dl = nullptr;
    ImVec4 clip;
};
TextSelection* g_sel = nullptr;
int g_owner = -1;
std::vector<SelRun> g_runs;
int g_break = 0;
TextSelection g_shared;       // sélection des SelScope
bool g_copied = false;
bool g_overBlock = false;     // souris sur le bloc que selEnd vient de traiter
int g_escFrame = -10;         // dernière image où une sélection attendait Échap…
ImGuiContext* g_escCtx = nullptr;  // … et sa fenêtre système (tableau de bord détaché : autre contexte)
}  // namespace

// --- Analyse ------------------------------------------------------------------

static size_t leadingSpaces(std::string_view s) {
    size_t n = 0;
    for (char c : s) {
        if (c == ' ') ++n;
        else if (c == '\t') n += 4;
        else break;
    }
    return n;
}

static bool isRule(const std::string& t) {
    if (t.size() < 3) return false;
    char c = t[0];
    if (c != '-' && c != '*' && c != '_') return false;
    for (char x : t)
        if (x != c && x != ' ') return false;
    return true;
}

std::vector<MdBlock> parseMarkdown(std::string_view src) {
    std::vector<MdBlock> out;
    auto lines = util::splitLines(src);
    MdBlock para;
    auto flush = [&] {
        if (!para.text.empty()) out.push_back(para);
        para = MdBlock{};
    };
    for (size_t i = 0; i < lines.size(); ++i) {
        const std::string& line = lines[i];
        std::string t = util::trim(line);
        size_t indent = leadingSpaces(line);

        if (util::startsWith(t, "```") || util::startsWith(t, "~~~")) {
            flush();
            std::string fence = t.substr(0, 3);
            MdBlock b;
            b.type = MdBlock::Code;
            b.lang = util::trim(t.substr(3));
            for (++i; i < lines.size(); ++i) {
                if (util::startsWith(util::trim(lines[i]), fence)) break;
                std::string l = lines[i];
                // retire l'indentation commune de la clôture (blocs dans des listes)
                size_t strip = std::min(indent, leadingSpaces(l));
                b.text += l.substr(std::min(strip, l.size())) + "\n";
            }
            if (!b.text.empty()) b.text.pop_back();
            out.push_back(b);
            continue;
        }
        if (t.empty()) {
            flush();
            continue;
        }
        if (t[0] == '#') {
            size_t lvl = 0;
            while (lvl < t.size() && t[lvl] == '#') ++lvl;
            if (lvl <= 6 && lvl < t.size() && t[lvl] == ' ') {
                flush();
                out.push_back({MdBlock::Heading, (int)lvl, util::trim(t.substr(lvl))});
                continue;
            }
        }
        if (isRule(t)) {
            flush();
            out.push_back({MdBlock::Rule});
            continue;
        }
        if (t[0] == '!' && t.size() > 5 && t[1] == '[' && t.back() == ')') {  // image seule sur sa ligne
            size_t close = t.find("](");
            if (close != std::string::npos && t.find("![", 2) == std::string::npos) {
                flush();
                MdBlock b;
                b.type = MdBlock::Image;
                b.text = t.substr(2, close - 2);
                b.lang = util::trim(t.substr(close + 2, t.size() - close - 3));
                if (size_t q = b.lang.find(" \""); q != std::string::npos) b.lang = util::trim(b.lang.substr(0, q));  // titre
                if (b.lang.size() > 2 && b.lang.front() == '<' && b.lang.back() == '>') b.lang = b.lang.substr(1, b.lang.size() - 2);
                out.push_back(b);
                continue;
            }
        }
        if (t[0] == '>') {
            flush();
            std::string q = util::trim(t.substr(1));
            if (!out.empty() && out.back().type == MdBlock::Quote && i > 0 && !util::trim(lines[i - 1]).empty())
                out.back().text += "\n" + q;
            else
                out.push_back({MdBlock::Quote, 0, q});
            continue;
        }
        if (t[0] == '|') {
            flush();
            if (!out.empty() && out.back().type == MdBlock::Table && i > 0 && util::trim(lines[i - 1])[0] == '|')
                out.back().text += "\n" + t;
            else
                out.push_back({MdBlock::Table, 0, t});
            continue;
        }
        if (t.size() > 1 && (t[0] == '-' || t[0] == '*' || t[0] == '+') && t[1] == ' ') {
            flush();
            out.push_back({MdBlock::Bullet, (int)(indent / 2), util::trim(t.substr(2))});
            continue;
        }
        {
            size_t d = 0;
            while (d < t.size() && std::isdigit((unsigned char)t[d])) ++d;
            if (d > 0 && d < 4 && d + 1 < t.size() && (t[d] == '.' || t[d] == ')') && t[d + 1] == ' ') {
                flush();
                MdBlock b{MdBlock::Numbered, (int)(indent / 2), util::trim(t.substr(d + 2))};
                b.number = t.substr(0, d + 1);
                out.push_back(b);
                continue;
            }
        }
        // Ligne de continuation d'un élément de liste
        if (para.text.empty() && indent >= 2 && !out.empty() &&
            (out.back().type == MdBlock::Bullet || out.back().type == MdBlock::Numbered) && i > 0 &&
            !util::trim(lines[i - 1]).empty()) {
            out.back().text += " " + t;
            continue;
        }
        // Paragraphe : on conserve les retours à la ligne (Claude s'en sert souvent).
        if (!para.text.empty()) para.text += "\n";
        para.text += t;
    }
    flush();
    return out;
}

// --- Texte enrichi en ligne ---------------------------------------------------

namespace {

enum SegKind { Normal, Bold, Italic, InlineCode, Link };
struct Seg {
    std::string text;
    SegKind kind = Normal;
    std::string url;
};

// « _italique_ » : seulement entre des mots, pour ne pas toucher aux noms comme « mon_fichier » ou « _build ».
bool wordByte(char c) { return std::isalnum((unsigned char)c) || (unsigned char)c >= 0x80 || c == '_'; }

bool closesUnderscore(std::string_view s, size_t i) {
    return i > 0 && !std::isspace((unsigned char)s[i - 1]) && (i + 1 >= s.size() || !wordByte(s[i + 1]));
}

bool opensUnderscore(std::string_view s, size_t i) {
    if (i > 0 && !std::isspace((unsigned char)s[i - 1]) && s[i - 1] != '(') return false;
    if (i + 1 >= s.size() || std::isspace((unsigned char)s[i + 1])) return false;
    for (size_t j = s.find('_', i + 2); j != std::string_view::npos; j = s.find('_', j + 1))
        if (closesUnderscore(s, j)) return true;
    return false;
}

std::vector<Seg> parseInline(std::string_view s) {
    std::vector<Seg> segs;
    std::string cur;
    bool bold = false, italic = false, underscore = false;  // underscore : italique ouvert par « _ »
    auto push = [&](SegKind forced = Normal) {
        if (cur.empty()) return;
        Seg sg;
        sg.text = cur;
        sg.kind = forced != Normal ? forced : bold ? Bold : italic ? Italic : Normal;
        segs.push_back(sg);
        cur.clear();
    };
    for (size_t i = 0; i < s.size(); ++i) {
        char c = s[i];
        if (c == '`') {
            size_t end = s.find('`', i + 1);
            if (end != std::string_view::npos) {
                push();
                cur = std::string(s.substr(i + 1, end - i - 1));
                push(InlineCode);
                i = end;
                continue;
            }
        }
        if ((c == '*' || c == '_') && i + 1 < s.size() && s[i + 1] == c) {
            push();
            bold = !bold;
            ++i;
            continue;
        }
        if (c == '_' && (underscore ? closesUnderscore(s, i) : !italic && opensUnderscore(s, i))) {
            push();
            underscore = italic = !underscore;
            continue;
        }
        if (c == '*' && !underscore) {
            bool canOpen = !italic && i + 1 < s.size() && s[i + 1] != ' ';
            bool canClose = italic && i > 0 && s[i - 1] != ' ';
            if (canOpen || canClose) {
                push();
                italic = !italic;
                continue;
            }
        }
        if (c == '[') {
            size_t close = s.find("](", i);
            size_t end = close == std::string_view::npos ? close : s.find(')', close);
            if (close != std::string_view::npos && end != std::string_view::npos && s.find('\n', i) > end) {
                push();
                Seg sg;
                sg.text = std::string(s.substr(i + 1, close - i - 1));
                sg.url = std::string(s.substr(close + 2, end - close - 2));
                sg.kind = Link;
                segs.push_back(sg);
                i = end;
                continue;
            }
        }
        cur += c;
    }
    push();
    return segs;
}

}  // namespace

void renderRichText(std::string_view text, const MdStyle& st, float wrapRight) {
    const Palette& pal = palette();
    float lineStartX = ImGui::GetCursorScreenPos().x;
    bool atLineStart = true;
    float lastMaxX = lineStartX;
    auto segs = parseInline(text);
    if (segs.empty()) {
        ImGui::NewLine();
        return;
    }
    for (auto& sg : segs) {
        ImFont* font = sg.kind == Bold ? st.bold : sg.kind == InlineCode ? st.mono
                       : (sg.kind == Italic && st.italic) ? st.italic : st.body;
        // Le code en ligne garde la taille courante (titres…) mais un peu réduite.
        float unscaled = ImGui::GetFontSize() / (ImGui::GetStyle().FontScaleMain * ImGui::GetStyle().FontScaleDpi);
        if (font) ImGui::PushFont(font, sg.kind == InlineCode ? unscaled * 0.84f : 0.0f);
        ImVec4 color = ImGui::GetStyleColorVec4(ImGuiCol_Text);
        if (sg.kind == InlineCode) color = pal.codeText;
        else if (sg.kind == Link) color = pal.link;
        else if (sg.kind == Italic && !st.italic) color = ImVec4(color.x * 0.85f, color.y * 0.85f, color.z * 0.85f, color.w);

        // Découpe en jetons « mot + espaces qui suivent » ; \n force un retour.
        const std::string& s = sg.text;
        size_t i = 0;
        while (i < s.size()) {
            if (s[i] == '\n') {
                if (atLineStart) ImGui::NewLine();
                atLineStart = true;
                selBreak(1);
                ++i;
                continue;
            }
            size_t j = i;
            while (j < s.size() && s[j] != ' ' && s[j] != '\n') ++j;
            while (j < s.size() && s[j] == ' ') ++j;
            std::string_view tok(s.data() + i, j - i);
            i = j;
            if (atLineStart) {
                size_t k = 0;
                while (k < tok.size() && tok[k] == ' ') ++k;
                tok.remove_prefix(k);
                if (tok.empty()) continue;
            }
            // Largeur sans les espaces finaux, pour décider du retour à la ligne.
            std::string_view word = tok;
            while (!word.empty() && word.back() == ' ') word.remove_suffix(1);
            float wordW = ImGui::CalcTextSize(word.data(), word.data() + word.size()).x;
            if (!atLineStart) {
                if (lastMaxX + wordW > wrapRight) atLineStart = true;
                else ImGui::SameLine(0, 0);
            }
            // Mot plus long qu'une ligne entière : on le coupe.
            while (atLineStart && wordW > wrapRight - lineStartX && wrapRight - lineStartX > 20) {
                ImFont* f = ImGui::GetFont();
                const char* cut = f->CalcWordWrapPosition(ImGui::GetFontSize(), tok.data(), tok.data() + tok.size(),
                                                          wrapRight - lineStartX);
                if (cut <= tok.data()) cut = tok.data() + 1;
                ImGui::PushStyleColor(ImGuiCol_Text, color);
                selText(tok.data(), cut);
                ImGui::PopStyleColor();
                tok.remove_prefix(cut - tok.data());
                word = tok;
                while (!word.empty() && word.back() == ' ') word.remove_suffix(1);
                wordW = ImGui::CalcTextSize(word.data(), word.data() + word.size()).x;
            }
            if (tok.empty()) continue;
            ImVec2 pos = ImGui::GetCursorScreenPos();
            if (sg.kind == InlineCode) {
                ImVec2 sz = ImGui::CalcTextSize(word.data(), word.data() + word.size());
                ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(pos.x - 2, pos.y), ImVec2(pos.x + sz.x + 2, pos.y + sz.y),
                                                          col(pal.codeBg), 3.0f);
            }
            ImGuiWindow* window = ImGui::GetCurrentWindow();
            const float contentRight = window->DC.CursorMaxPos.x;
            ImGui::PushStyleColor(ImGuiCol_Text, color);
            selText(tok.data(), tok.data() + tok.size());
            ImGui::PopStyleColor();
            // Les espaces qui suivent le mot ne décident pas du retour à la ligne : elles ne doivent pas non plus
            // élargir le contenu. Un mot réellement trop large, lui, reste compté.
            window->DC.CursorMaxPos.x = std::max(contentRight, std::min(window->DC.CursorMaxPos.x,
                                                                        std::max(wrapRight, pos.x + wordW)));
            if (sg.kind == Link) {
                ImVec2 mn = ImGui::GetItemRectMin(), mx = ImGui::GetItemRectMax();
                if (ImGui::IsItemHovered()) {
                    ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                    ImGui::GetWindowDrawList()->AddLine(ImVec2(mn.x, mx.y - 1), ImVec2(mn.x + wordW, mx.y - 1), col(color));
                    ImGui::SetTooltip("%s", sg.url.c_str());
                }
                if (ImGui::IsItemHovered() && ImGui::IsMouseReleased(0) && !ImGui::IsMouseDragPastThreshold(0) &&
                    !(g_sel && g_sel->active()))
                    util::openInShell(sg.url);
            }
            lastMaxX = ImGui::GetItemRectMax().x;
            atLineStart = false;
        }
        if (font) ImGui::PopFont();
    }
}

// --- Blocs --------------------------------------------------------------------

static void codeBlock(const MdBlock& b, const MdStyle& st, int id) {
    const Palette& pal = palette();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImDrawListSplitter splitter;
    splitter.Split(dl, 2);
    splitter.SetCurrentChannel(dl, 1);
    ImVec2 start = ImGui::GetCursorScreenPos();
    float width = ImGui::GetContentRegionAvail().x;
    float pad = ImGui::GetStyle().FramePadding.x;

    ImGui::PushID(id);
    ImGui::BeginGroup();
    ImGui::Dummy(ImVec2(0, 2));
    ImGui::Indent(pad);
    ImGui::TextColored(pal.dim, "%s", b.lang.empty() ? "code" : b.lang.c_str());
    ImGui::SameLine();
    float btnW = ImGui::CalcTextSize("Copier").x + ImGui::GetStyle().FramePadding.x * 2;
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, width - pad * 2 - btnW - ImGui::GetItemRectSize().x - 8));
    if (ImGui::SmallButton("Copier")) ImGui::SetClipboardText(b.text.c_str());
    if (st.mono) ImGui::PushFont(st.mono, ImGui::GetStyle().FontSizeBase * 0.84f);
    ImGui::PushStyleColor(ImGuiCol_Text, pal.codeText);
    if (st.wrapCode) {
        selTextWrapped(b.text, start.x + width - pad);
    } else {
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
        ImGui::BeginChild("code", ImVec2(width - pad * 2, 0), ImGuiChildFlags_AutoResizeY,
                          ImGuiWindowFlags_HorizontalScrollbar | ImGuiWindowFlags_NoBackground);
        selTextWrapped(b.text, FLT_MAX);
        ImGui::EndChild();
        ImGui::PopStyleColor();
    }
    ImGui::PopStyleColor();
    if (st.mono) ImGui::PopFont();
    ImGui::Unindent(pad);
    ImGui::Dummy(ImVec2(0, 2));
    ImGui::EndGroup();
    ImGui::PopID();

    ImVec2 end(start.x + width, ImGui::GetItemRectMax().y);
    splitter.SetCurrentChannel(dl, 0);
    dl->AddRectFilled(start, end, col(pal.codeBg), 6.0f);
    splitter.Merge(dl);
}

static std::vector<std::string> tableCells(const std::string& row) {
    std::string r = util::trim(row);
    if (!r.empty() && r.front() == '|') r.erase(0, 1);
    if (!r.empty() && r.back() == '|') r.pop_back();
    auto cells = util::split(r, '|');
    for (auto& c : cells) c = util::trim(c);
    return cells;
}

static void table(const MdBlock& b, const MdStyle& st, int id) {
    auto rows = util::splitLines(b.text);
    std::vector<std::vector<std::string>> cells;
    for (auto& r : rows) {
        auto c = tableCells(r);
        bool sep = !c.empty();
        for (auto& x : c)
            if (x.find_first_not_of("-: ") != std::string::npos) sep = false;
        if (!sep) cells.push_back(c);
    }
    if (cells.empty()) return;
    int ncols = 0;
    for (auto& r : cells) ncols = std::max(ncols, (int)r.size());
    ncols = std::min(ncols, 32);
    ImGui::PushID(id);
    if (ImGui::BeginTable("t", ncols, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
        for (size_t r = 0; r < cells.size(); ++r) {
            ImGui::TableNextRow(r == 0 ? ImGuiTableRowFlags_Headers : 0);
            for (int c = 0; c < ncols; ++c) {
                ImGui::TableSetColumnIndex(c);
                if (c >= (int)cells[r].size()) continue;
                float right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
                selBreak(c == 0 ? 1 : 2);
                if (r == 0 && st.bold) ImGui::PushFont(st.bold, 0.0f);
                renderRichText(cells[r][c], st, right);
                if (r == 0 && st.bold) ImGui::PopFont();
            }
        }
        ImGui::EndTable();
    }
    ImGui::PopID();
}

void renderMarkdown(const std::vector<MdBlock>& blocks, const MdStyle& st, int idSeed) {
    SelScope scope(idSeed);
    const Palette& pal = palette();
    float baseSize = ImGui::GetStyle().FontSizeBase;
    for (size_t i = 0; i < blocks.size(); ++i) {
        const MdBlock& b = blocks[i];
        float right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
        selBreak(1);
        switch (b.type) {
            case MdBlock::Paragraph:
                renderRichText(b.text, st, right);
                break;
            case MdBlock::Heading: {
                float scale = b.level == 1 ? 1.35f : b.level == 2 ? 1.2f : b.level == 3 ? 1.08f : 1.0f;
                if (i > 0) ImGui::Dummy(ImVec2(0, 2));
                ImGui::PushFont(st.bold, baseSize * scale);
                ImGui::PushStyleColor(ImGuiCol_Text, b.level <= 2 ? pal.accent : ImGui::GetStyleColorVec4(ImGuiCol_Text));
                MdStyle hs = st;
                hs.body = st.bold ? st.bold : st.body;
                renderRichText(b.text, hs, right);
                ImGui::PopStyleColor();
                ImGui::PopFont();
                break;
            }
            case MdBlock::Bullet:
            case MdBlock::Numbered: {
                float ind = ImGui::GetFontSize() * (0.6f + b.level * 1.1f);
                ImGui::Indent(ind);
                ImVec2 p = ImGui::GetCursorScreenPos();
                float h = ImGui::GetTextLineHeight();
                if (b.type == MdBlock::Bullet) {
                    ImGui::GetWindowDrawList()->AddCircleFilled(ImVec2(p.x + h * 0.25f, p.y + h * 0.55f), h * 0.13f,
                                                                col(b.level == 0 ? pal.accent : pal.dim));
                    ImGui::Dummy(ImVec2(h * 0.75f, 0));
                } else {
                    ImGui::PushStyleColor(ImGuiCol_Text, pal.accent);
                    std::string num = b.number + " ";
                    selText(num.data(), num.data() + num.size());
                    ImGui::PopStyleColor();
                }
                ImGui::SameLine(0, b.type == MdBlock::Bullet ? 0 : h * 0.3f);
                renderRichText(b.text, st, right);
                ImGui::Unindent(ind);
                break;
            }
            case MdBlock::Code:
                codeBlock(b, st, idSeed * 1000 + (int)i);
                break;
            case MdBlock::Quote: {
                ImVec2 p0 = ImGui::GetCursorScreenPos();
                ImGui::Indent(14);
                ImGui::PushStyleColor(ImGuiCol_Text, pal.dim);
                renderRichText(b.text, st, right);
                ImGui::PopStyleColor();
                ImGui::Unindent(14);
                ImGui::GetWindowDrawList()->AddRectFilled(p0, ImVec2(p0.x + 3, ImGui::GetItemRectMax().y), col(pal.accent, 0.7f));
                break;
            }
            case MdBlock::Rule:
                ImGui::Separator();
                break;
            case MdBlock::Table:
                table(b, st, idSeed * 1000 + (int)i);
                break;
            case MdBlock::Image:
                ImGui::PushID((int)i);
                if (!st.image || !(*st.image)(b.text, b.lang))
                    renderRichText("[" + (b.text.empty() ? b.lang : b.text) + "](" + b.lang + ")", st, right);
                ImGui::PopID();
                break;
        }
    }
}

// --- Sélection à la souris ------------------------------------------------------

void selBreak(int kind) {
    if (g_sel && (kind == 1 || g_break == 0)) g_break = kind;  // un saut de ligne l'emporte sur une tabulation
}

void selText(const char* b, const char* e) {
    if (!e) e = b + std::strlen(b);
    ImGui::TextUnformatted(b, e);
    if (!g_sel) return;
    ImGuiWindow* w = ImGui::GetCurrentWindow();
    SelRun r;
    r.text.assign(b, e);
    r.pos = ImGui::GetItemRectMin();  // et non le curseur : après AlignTextToFramePadding, le texte est plus bas
    r.w = ImGui::GetItemRectSize().x;
    r.h = ImGui::GetItemRectSize().y;
    r.font = ImGui::GetFont();
    r.size = ImGui::GetFontSize();
    r.brk = g_runs.empty() ? 0 : g_break;
    r.dl = ImGui::GetWindowDrawList();
    r.clip = w->ClipRect.ToVec4();
    g_runs.push_back(std::move(r));
    g_break = 0;
}

void selTextWrapped(std::string_view text, float wrapRight) {
    // Très long (sortie d'outil « tout afficher ») : rendu direct, la copie entière reste possible.
    if (text.size() > 200000) {
        ImGui::PushTextWrapPos(wrapRight >= FLT_MAX ? -1.0f : wrapRight - ImGui::GetWindowPos().x);
        ImGui::TextUnformatted(text.data(), text.data() + text.size());
        ImGui::PopTextWrapPos();
        return;
    }
    const float x0 = ImGui::GetCursorScreenPos().x;
    size_t i = 0;
    while (true) {
        size_t nl = text.find('\n', i);
        std::string_view line = text.substr(i, nl == std::string_view::npos ? std::string_view::npos : nl - i);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        selBreak(1);
        const char* b = line.data();
        const char* e = b + line.size();
        if (b == e) {
            selText(b, e);  // ligne vide : garde sa hauteur et son saut de ligne dans la copie
        } else {
            while (b < e) {
                const char* cut = e;
                if (wrapRight < FLT_MAX) {
                    ImGui::SetCursorScreenPos(ImVec2(x0, ImGui::GetCursorScreenPos().y));
                    cut = ImGui::GetFont()->CalcWordWrapPosition(ImGui::GetFontSize(), b, e, std::max(10.0f, wrapRight - x0));
                    if (cut <= b) {  // un seul caractère trop large
                        cut = b + 1;
                        while (cut < e && (*cut & 0xC0) == 0x80) ++cut;
                    }
                    // Les espaces de la coupure restent en fin de ligne (et dans la copie), sans élargir le contenu.
                    if (cut < e)
                        while (cut < e && (*cut == ' ' || *cut == '\t')) ++cut;
                }
                ImVec2& contentMax = ImGui::GetCurrentWindow()->DC.CursorMaxPos;
                const float before = contentMax.x;
                selText(b, cut);
                if (cut < e) contentMax.x = std::max(before, std::min(contentMax.x, wrapRight));
                b = cut;
            }
        }
        if (nl == std::string_view::npos) break;
        i = nl + 1;
    }
}

namespace {

// Octet du morceau sous l'abscisse x (frontière de caractère UTF-8 la plus proche).
int offsetAt(const SelRun& r, float x) {
    if (x <= r.pos.x) return 0;
    if (x >= r.pos.x + r.w) return (int)r.text.size();
    const char* s = r.text.c_str();
    const char* end = s + r.text.size();
    float prev = 0;
    for (const char* p = s; p < end;) {
        const char* n = p + 1;
        while (n < end && (*n & 0xC0) == 0x80) ++n;
        float wx = r.font->CalcTextSizeA(r.size, FLT_MAX, 0.0f, s, n).x;
        if (r.pos.x + wx >= x) return (int)((x - r.pos.x - prev < wx - (x - r.pos.x)) ? p - s : n - s);
        prev = wx;
        p = n;
    }
    return (int)r.text.size();
}

// Morceau et octet sous la souris (le plus proche : au-dessus = début, en dessous = fin).
std::pair<int, int> hitTest(const std::vector<SelRun>& runs, ImVec2 m) {
    int best = 0;
    float bestDy = FLT_MAX, bestDx = FLT_MAX;
    for (int k = 0; k < (int)runs.size(); ++k) {
        const SelRun& r = runs[k];
        float dy = m.y < r.pos.y ? r.pos.y - m.y : m.y > r.pos.y + r.h ? m.y - (r.pos.y + r.h) : 0.0f;
        float dx = m.x < r.pos.x ? r.pos.x - m.x : m.x > r.pos.x + r.w ? m.x - (r.pos.x + r.w) : 0.0f;
        if (dy < bestDy - 0.5f || (std::fabs(dy - bestDy) <= 0.5f && dx < bestDx)) {
            best = k;
            bestDy = dy;
            bestDx = dx;
        }
    }
    return {best, offsetAt(runs[best], m.x)};
}

bool isSpace(char c) { return c == ' ' || c == '\t'; }

}  // namespace

void selBegin(TextSelection* sel, int owner) {
    g_sel = sel;
    g_owner = owner;
    g_runs.clear();
    g_break = 0;
}

bool selEnd() {
    TextSelection* sel = g_sel;
    const int owner = g_owner;
    g_sel = nullptr;
    std::vector<SelRun> runs = std::move(g_runs);
    g_runs.clear();
    if (!sel || runs.empty()) return false;

    ImGuiContext& g = *GImGui;
    ImGuiWindow* win = ImGui::GetCurrentWindow();
    ImGuiIO& io = ImGui::GetIO();
    const ImGuiID id = ImGui::GetID("##textsel");
    const int last = (int)runs.size() - 1;

    ImRect bb(runs[0].pos, runs[0].pos);
    for (auto& r : runs) bb.Add(ImRect(r.pos, ImVec2(r.pos.x + r.w, r.pos.y + r.h)));
    bb.Expand(2.0f);
    const ImVec2 m = io.MousePos;
    bool hoverWin = ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows | ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
    bool inBox = hoverWin && bb.Contains(m);
    g_overBlock = inBox;
    // Bouton, ligne cliquable… : leur clic d'abord (image précédente : ceux dessinés après le texte).
    bool overItem = (g.HoveredId != 0 && g.HoveredId != id) ||
                    (g.HoveredIdPreviousFrame != 0 && g.HoveredIdPreviousFrame != id);
    // Menu ou dialogue ouvert par-dessus ; le texte du dialogue lui-même reste sélectionnable.
    bool popup = g.OpenPopupStack.Size > 0 && g.OpenPopupStack.back().Window != win->RootWindow;

    bool overText = false;
    if (inBox && !overItem)
        for (auto& r : runs)
            if (ImRect(r.pos, ImVec2(r.pos.x + r.w, r.pos.y + r.h)).Contains(m)) overText = true;
    bool mine = sel->owner == owner;
    if (overText || (mine && sel->dragging)) ImGui::SetMouseCursor(ImGuiMouseCursor_TextInput);

    if (ImGui::IsMouseClicked(0) && !popup) {
        if (inBox && !overItem) {
            auto [r, o] = hitTest(runs, m);
            int clicks = io.MouseClickedCount[0];
            sel->owner = owner;
            sel->dragging = false;
            if (clicks == 2) {  // mot
                const std::string& t = runs[r].text;
                int a = std::min(o, (int)t.size()), b = a;
                while (a > 0 && !isSpace(t[a - 1])) --a;
                while (b < (int)t.size() && !isSpace(t[b])) ++b;
                sel->aRun = sel->bRun = r;
                sel->aOff = a;
                sel->bOff = b;
            } else if (clicks >= 3) {  // ligne / paragraphe : jusqu'aux sauts de ligne
                int a = r, b = r;
                while (a > 0 && runs[a].brk != 1) --a;
                while (b < last && runs[b + 1].brk != 1) ++b;
                sel->aRun = a;
                sel->aOff = 0;
                sel->bRun = b;
                sel->bOff = (int)runs[b].text.size();
            } else {
                sel->aRun = sel->bRun = r;
                sel->aOff = sel->bOff = o;
                sel->dragging = true;
            }
            ImGui::SetActiveID(id, win);  // la souris est à nous : ni déplacement de fenêtre, ni autre élément
            ImGui::FocusWindow(win);
            mine = true;
        } else if (mine) {
            sel->clear();
            return false;
        }
    }
    if (!mine) return false;

    if (sel->dragging) {
        if (ImGui::IsMouseDown(0)) {
            auto [r, o] = hitTest(runs, m);
            sel->bRun = r;
            sel->bOff = o;
            if (g.ActiveId == id) ImGui::KeepAliveID(id);
        } else {
            sel->dragging = false;
            if (g.ActiveId == id) ImGui::ClearActiveID();
        }
    }

    bool focused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && !io.WantTextInput;
    if (focused && io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_A, false)) {
        sel->aRun = 0;
        sel->aOff = 0;
        sel->bRun = last;
        sel->bOff = (int)runs[last].text.size();
    }
    if (focused && sel->active()) {
        g_escFrame = ImGui::GetFrameCount();
        g_escCtx = &g;
    }
    if (focused && ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
        sel->clear();
        return false;
    }

    // Bornes ordonnées, ramenées au contenu de cette image (il a pu changer : réponse en cours).
    auto clampPos = [&](int& r, int& o) {
        r = std::clamp(r, 0, last);
        o = std::clamp(o, 0, (int)runs[r].text.size());
    };
    int sr = sel->aRun, so = sel->aOff, er = sel->bRun, eo = sel->bOff;
    clampPos(sr, so);
    clampPos(er, eo);
    if (er < sr || (er == sr && eo < so)) {
        std::swap(sr, er);
        std::swap(so, eo);
    }

    std::string text;
    const ImU32 hl = ImGui::GetColorU32(ImGuiCol_TextSelectedBg);
    for (int k = sr; k <= er; ++k) {
        const SelRun& r = runs[k];
        int a = k == sr ? so : 0, b = k == er ? eo : (int)r.text.size();
        if (k > sr && r.brk) text += r.brk == 2 ? '\t' : '\n';
        if (b > a) text.append(r.text, a, b - a);
        float x0 = r.pos.x + (a > 0 ? r.font->CalcTextSizeA(r.size, FLT_MAX, 0.0f, r.text.c_str(), r.text.c_str() + a).x : 0.0f);
        float x1 = r.pos.x + r.font->CalcTextSizeA(r.size, FLT_MAX, 0.0f, r.text.c_str(), r.text.c_str() + b).x;
        if (b == a && k > sr && k < er) x1 = x0 + r.size * 0.3f;  // ligne vide au milieu : un repère
        if (x1 > x0) {
            r.dl->PushClipRect(ImVec2(r.clip.x, r.clip.y), ImVec2(r.clip.z, r.clip.w), true);
            r.dl->AddRectFilled(ImVec2(x0, r.pos.y), ImVec2(x1, r.pos.y + r.h), hl);
            r.dl->PopClipRect();
        }
    }
    sel->text = std::move(text);

    if (focused && io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_C, false) && !sel->text.empty()) {
        ImGui::SetClipboardText(sel->text.c_str());
        return true;
    }
    return false;
}

// --- Sélection commune ------------------------------------------------------------

SelScope::SelScope(const char* seed) { open(ImGui::GetID(seed)); }
SelScope::SelScope(int seed) { open(ImGui::GetID(seed)); }

void SelScope::open(unsigned id) {
    if (g_sel || ImGui::GetCurrentWindow()->SkipItems) return;
    id_ = id ? id : 1;
    selBegin(&g_shared, (int)(id_ & 0x7fffffff));
}

SelScope::~SelScope() {
    if (!id_) return;
    const int owner = (int)(id_ & 0x7fffffff);
    ImGui::PushID(owner);
    if (selEnd()) g_copied = true;
    if (g_shared.owner == owner && g_shared.active()) {
        if (ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) && ImGui::IsMouseReleased(ImGuiMouseButton_Right) &&
            g_overBlock)
            ImGui::OpenPopup("##selctx");
        if (ImGui::BeginPopup("##selctx")) {
            if (ImGui::MenuItem("Copier la sélection", util::shortcutText("Ctrl+C").c_str())) {
                ImGui::SetClipboardText(g_shared.text.c_str());
                g_copied = true;
            }
            ImGui::EndPopup();
        }
    }
    ImGui::PopID();
}

void plainText(std::string_view text, const ImVec4* color, bool wrap) {
    ImGuiWindow* win = ImGui::GetCurrentWindow();
    if (win->SkipItems) return;
    const char* b = text.data() ? text.data() : "";
    const ImGuiID seed = ImHashStr(b, text.size(), win->IDStack.back());  // avant le groupe et le style
    float right = FLT_MAX;
    if (wrap) {
        const ImVec2 p = ImGui::GetCursorScreenPos();
        right = p.x + ImGui::CalcWrapWidthForPos(p, std::max(0.0f, win->DC.TextWrapPos));
    }
    SelScope scope((int)seed);
    if (color) ImGui::PushStyleColor(ImGuiCol_Text, *color);
    // Lignes serrées, comme un seul TextWrapped.
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x, 0));
    ImGui::BeginGroup();
    selTextWrapped(std::string_view(b, text.size()), right);
    ImGui::PopStyleVar();
    ImGui::EndGroup();
    if (color) ImGui::PopStyleColor();
}

void plainText(std::string_view text, const ImVec4& color) { plainText(text, &color); }

const std::string& scopeSelection() { return g_shared.text; }

bool selTakeCopied() { return std::exchange(g_copied, false); }

bool selHandlesEscape() {
    return g_escCtx == ImGui::GetCurrentContext() && ImGui::GetFrameCount() - g_escFrame <= 1;
}

void selectableText(const char* id, const std::string& text, float width, ImFont* font) {
    if (font) ImGui::PushFont(font, 0.0f);
    ImGuiStyle& s = ImGui::GetStyle();
    float innerW = width - s.FramePadding.x * 2 - s.ScrollbarSize;
    float h = ImGui::CalcTextSize(text.c_str(), nullptr, false, innerW).y + s.FramePadding.y * 2 + ImGui::GetTextLineHeight();
    h = std::min(h, ImGui::GetFontSize() * 40);
    ImGui::InputTextMultiline(id, const_cast<char*>(text.c_str()), text.size() + 1, ImVec2(width, h),
                              ImGuiInputTextFlags_ReadOnly | ImGuiInputTextFlags_WordWrap);
    if (font) ImGui::PopFont();
}

}  // namespace ui
