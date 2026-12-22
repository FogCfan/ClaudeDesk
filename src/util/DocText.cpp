#include "util/DocText.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>

#include <nlohmann/json.hpp>

#include "util/Strings.h"
#include "util/Zip.h"

namespace util {

namespace {

// --- XML, juste ce qu'il faut : une suite de balises et de textes ------------------------------------------------------
struct XmlTok {
    std::string_view name;   // sans « / » ni attributs ; vide = texte
    std::string_view attrs;  // ou le texte
    bool close = false, self = false;
};

class XmlScan {
public:
    explicit XmlScan(std::string_view s) : s_(s) {}
    bool next(XmlTok& t) {
        t = {};
        if (i_ >= s_.size()) return false;
        if (s_[i_] != '<') {
            size_t e = std::min(s_.find('<', i_), s_.size());
            t.attrs = s_.substr(i_, e - i_);
            i_ = e;
            return true;
        }
        if (s_.compare(i_, 4, "<!--") == 0) {
            size_t e = s_.find("-->", i_);
            i_ = e == std::string_view::npos ? s_.size() : e + 3;
            t.name = "!--";
            return true;
        }
        size_t e = s_.find('>', i_);
        if (e == std::string_view::npos) return false;
        std::string_view in = s_.substr(i_ + 1, e - i_ - 1);
        i_ = e + 1;
        if (!in.empty() && in.front() == '/') t.close = true, in.remove_prefix(1);
        if (!in.empty() && in.back() == '/') t.self = true, in.remove_suffix(1);
        size_t sp = in.find_first_of(" \t\r\n");
        t.name = in.substr(0, sp);
        if (sp != std::string_view::npos) t.attrs = in.substr(sp);
        return true;
    }

private:
    std::string_view s_;
    size_t i_ = 0;
};

std::string attr(std::string_view attrs, std::string_view key) {
    for (size_t i = attrs.find(key); i != std::string_view::npos; i = attrs.find(key, i + 1)) {
        if (i > 0 && !std::isspace((unsigned char)attrs[i - 1])) continue;
        size_t j = i + key.size();
        while (j < attrs.size() && std::isspace((unsigned char)attrs[j])) ++j;
        if (j >= attrs.size() || attrs[j] != '=') continue;
        ++j;
        while (j < attrs.size() && std::isspace((unsigned char)attrs[j])) ++j;
        if (j >= attrs.size() || (attrs[j] != '"' && attrs[j] != '\'')) return {};
        size_t e = attrs.find(attrs[j], j + 1);
        return e == std::string_view::npos ? std::string() : std::string(attrs.substr(j + 1, e - j - 1));
    }
    return {};
}

void appendUtf8(std::string& out, uint32_t c) {
    if (c < 0x80) out += (char)c;
    else if (c < 0x800) out += (char)(0xC0 | (c >> 6)), out += (char)(0x80 | (c & 63));
    else if (c < 0x10000) out += (char)(0xE0 | (c >> 12)), out += (char)(0x80 | ((c >> 6) & 63)), out += (char)(0x80 | (c & 63));
    else if (c < 0x110000)
        out += (char)(0xF0 | (c >> 18)), out += (char)(0x80 | ((c >> 12) & 63)), out += (char)(0x80 | ((c >> 6) & 63)),
            out += (char)(0x80 | (c & 63));
}

std::string unescapeXml(std::string_view s) {
    std::string out;
    for (size_t i = 0; i < s.size(); ++i) {
        size_t e = s[i] == '&' ? s.find(';', i) : std::string_view::npos;
        if (e == std::string_view::npos || e - i > 10) {
            out += s[i];
            continue;
        }
        std::string n(s.substr(i + 1, e - i - 1));
        if (n == "amp") out += '&';
        else if (n == "lt") out += '<';
        else if (n == "gt") out += '>';
        else if (n == "quot") out += '"';
        else if (n == "apos") out += '\'';
        else if (n.size() > 1 && n[0] == '#')
            appendUtf8(out, (uint32_t)std::strtoul(n.c_str() + (n[1] == 'x' ? 2 : 1), nullptr, n[1] == 'x' ? 16 : 10));
        i = e;
    }
    return out;
}

bool readPart(const ZipReader& z, const std::string& name, std::string& out) {
    const ZipReader::Item* it = z.find(name);
    return it && it->size < (64u << 20) && z.read(*it, out);
}

std::string cellText(std::string s) {
    replaceAll(s, "\n", " ");
    replaceAll(s, "|", "/");
    return trim(s);
}

}  // namespace

// --- Word ----------------------------------------------------------------------------------------------------------------
std::string docxToMarkdown(const std::filesystem::path& p, size_t maxBytes) {
    ZipReader z;
    std::string xml;
    if (!z.open(p) || !readPart(z, "word/document.xml", xml)) return {};
    std::string out, para, prefix, cell;
    std::vector<std::string> row;
    bool inText = false, firstRow = true;
    int table = 0;
    XmlScan sc(xml);
    XmlTok t;
    while (out.size() < maxBytes && sc.next(t)) {
        if (t.name.empty()) {
            if (inText) para += unescapeXml(t.attrs);
        } else if (t.name == "w:t") {
            inText = !t.close && !t.self;
        } else if (t.name == "w:tab" && !t.close) {
            para += ' ';
        } else if (t.name == "w:br" && !t.close) {
            para += '\n';
        } else if (t.name == "w:pStyle") {
            std::string st = toLower(attr(t.attrs, "w:val"));
            if (st == "title" || st == "titre") prefix = "# ";
            else if (startsWith(st, "heading") || (startsWith(st, "titre") && st.size() > 5)) {
                int n = std::clamp(std::atoi(st.c_str() + (st[0] == 'h' ? 7 : 5)), 1, 5);
                prefix = std::string((size_t)n, '#') + " ";
            }
        } else if (t.name == "w:numPr" && !t.close) {
            if (prefix.empty()) prefix = "- ";
        } else if (t.name == "w:p" && (t.close || t.self)) {
            if (table) {
                cell += para + "\n";
            } else if (!trim(para).empty()) {
                out += prefix + trim(para) + (prefix == "- " ? "\n" : "\n\n");
            }
            para.clear();
            prefix.clear();
        } else if (t.name == "w:tbl" && !t.self) {
            table += t.close ? -1 : 1;
            firstRow = true;
            out += "\n";
        } else if (t.name == "w:tc" && t.close && table == 1) {
            row.push_back(cellText(cell));
            cell.clear();
        } else if (t.name == "w:tr" && t.close && table == 1) {
            out += "|";
            for (auto& c : row) out += " " + c + " |";
            out += "\n";
            if (firstRow) {
                out += "|";
                for (size_t i = 0; i < row.size(); ++i) out += "---|";
                out += "\n";
            }
            firstRow = false;
            row.clear();
        }
    }
    return out;
}

// --- PowerPoint ------------------------------------------------------------------------------------------------------------
std::string pptxToMarkdown(const std::filesystem::path& p, size_t maxBytes) {
    ZipReader z;
    if (!z.open(p)) return {};
    std::string out;
    for (int n = 1; n <= 300 && out.size() < maxBytes; ++n) {
        std::string xml;
        if (!readPart(z, "ppt/slides/slide" + std::to_string(n) + ".xml", xml)) break;
        out += "## Diapositive " + std::to_string(n) + "\n\n";
        XmlScan sc(xml);
        XmlTok t;
        std::string para;
        bool inText = false, title = false;
        while (sc.next(t)) {
            if (t.name.empty()) {
                if (inText) para += unescapeXml(t.attrs);
            } else if (t.name == "a:t") {
                inText = !t.close && !t.self;
            } else if (t.name == "p:sp" && t.close) {
                title = false;
            } else if (t.name == "p:ph" && !t.close) {
                std::string ty = attr(t.attrs, "type");
                title = ty == "title" || ty == "ctrTitle";
            } else if (t.name == "a:p" && t.close) {
                if (!trim(para).empty()) out += title ? "**" + trim(para) + "**\n\n" : "- " + trim(para) + "\n";
                para.clear();
            }
        }
        out += "\n";
    }
    return out;
}

// --- Excel -----------------------------------------------------------------------------------------------------------------
TableRows xlsxToTable(const std::filesystem::path& p, size_t maxRows, size_t maxCols) {
    ZipReader z;
    std::string sheet, shared;
    if (!z.open(p)) return {};
    if (!readPart(z, "xl/worksheets/sheet1.xml", sheet)) {
        for (auto& it : z.items())
            if (startsWith(it.name, "xl/worksheets/") && endsWith(it.name, ".xml") && readPart(z, it.name, sheet)) break;
        if (sheet.empty()) return {};
    }
    std::vector<std::string> strings;
    XmlTok t;
    if (readPart(z, "xl/sharedStrings.xml", shared)) {
        XmlScan sc(shared);
        std::string cur;
        bool inText = false;
        while (sc.next(t)) {
            if (t.name.empty()) {
                if (inText) cur += unescapeXml(t.attrs);
            } else if (t.name == "t") {
                inText = !t.close && !t.self;
            } else if (t.name == "si" && (t.close || t.self)) {
                strings.push_back(cur);
                cur.clear();
            }
        }
    }
    TableRows rows;
    XmlScan sc(sheet);
    std::string type, value;
    size_t col = 0;
    bool inValue = false;
    while (sc.next(t)) {
        if (t.name.empty()) {
            if (inValue) value += unescapeXml(t.attrs);
        } else if (t.name == "row" && !t.close) {
            if (rows.size() >= maxRows) break;
            // Numéro de ligne : les lignes vides sont absentes du fichier.
            size_t r = (size_t)std::max(0, std::atoi(attr(t.attrs, "r").c_str()));
            while (r > rows.size() + 1 && rows.size() + 1 < maxRows && r - rows.size() < 50) rows.push_back({});
            rows.push_back({});
            col = 0;
        } else if (t.name == "c" && !t.close) {
            type = attr(t.attrs, "t");
            value.clear();
            size_t c = 0;
            for (char ch : attr(t.attrs, "r"))  // « BC12 » → colonne 54
                if (std::isalpha((unsigned char)ch)) c = c * 26 + (size_t)(std::toupper((unsigned char)ch) - 'A' + 1);
            col = c ? c - 1 : col;
            if (t.self) ++col;
        } else if (t.name == "v" || t.name == "t") {
            inValue = !t.close && !t.self;
        } else if (t.name == "c" && t.close && !rows.empty()) {
            if (type == "s") {
                size_t i = (size_t)std::strtoul(value.c_str(), nullptr, 10);
                value = i < strings.size() ? strings[i] : std::string();
            } else if (type == "b") {
                value = value == "1" ? "VRAI" : "FAUX";
            }
            if (col < maxCols) {
                if (rows.back().size() <= col) rows.back().resize(col + 1);
                rows.back()[col] = value;
            }
            ++col;
        }
    }
    while (!rows.empty() && rows.back().empty()) rows.pop_back();
    return rows;
}

// --- Notebook --------------------------------------------------------------------------------------------------------------
std::string notebookToMarkdown(const std::string& text) {
    using json = nlohmann::json;
    json j = json::parse(text, nullptr, false);
    if (!j.is_object() || !j.contains("cells") || !j["cells"].is_array()) return {};
    auto joined = [](const json& v) {
        std::string s;
        if (v.is_string()) s = v.get<std::string>();
        else if (v.is_array())
            for (auto& x : v)
                if (x.is_string()) s += x.get<std::string>();
        return s;
    };
    auto at = [](const json& o, const char* k) { return o.is_object() && o.contains(k) ? o[k] : json(); };
    std::string out;
    for (auto& c : j["cells"]) {
        std::string src = joined(at(c, "source"));
        json type = at(c, "cell_type");
        if (type.is_string() && type == "markdown") {
            out += src + "\n\n";
            continue;
        }
        if (!trim(src).empty()) out += "```python\n" + src + "\n```\n\n";
        for (auto& o : at(c, "outputs")) {
            std::string r = joined(at(o, "text"));
            json data = at(o, "data");
            if (r.empty()) r = joined(at(data, "text/plain"));
            if (at(data, "image/png").is_string()) r += (r.empty() ? "" : "\n") + std::string("(graphique : voir le notebook)");
            if (!trim(r).empty()) out += "```\n" + truncateUtf8(trim(r), 4000) + "\n```\n\n";
        }
    }
    return out;
}

// --- CSV -------------------------------------------------------------------------------------------------------------------
TableRows parseCsv(const std::string& s, size_t maxRows, size_t maxCols, char sep) {
    if (!sep) {
        size_t best = 0;
        sep = ',';
        for (char c : {',', ';', '\t', '|'}) {
            size_t n = 0;
            bool q = false;
            for (char x : s) {
                if (x == '"') q = !q;
                else if (x == '\n' && !q) break;
                else if (x == c && !q) ++n;
            }
            if (n > best) best = n, sep = c;
        }
    }
    TableRows rows;
    std::vector<std::string> row;
    std::string cell;
    bool quoted = false;
    auto endCell = [&] {
        if (row.size() < maxCols) row.push_back(cell);
        cell.clear();
    };
    for (size_t i = 0; i < s.size() && rows.size() < maxRows; ++i) {
        char c = s[i];
        if (quoted) {
            if (c == '"' && i + 1 < s.size() && s[i + 1] == '"') cell += '"', ++i;
            else if (c == '"') quoted = false;
            else cell += c;
        } else if (c == '"' && cell.empty()) {
            quoted = true;
        } else if (c == sep) {
            endCell();
        } else if (c == '\n') {
            endCell();
            rows.push_back(std::move(row));
            row.clear();
        } else if (c != '\r') {
            cell += c;
        }
    }
    if (rows.size() < maxRows && (!cell.empty() || !row.empty())) {
        endCell();
        rows.push_back(std::move(row));
    }
    return rows;
}

// --- SVG, GIF --------------------------------------------------------------------------------------------------------------
std::string svgScaledTo(const std::string& svg, int maxDim, int* width, int* height) {
    size_t b = svg.find("<svg");
    if (b == std::string::npos || b + 4 >= svg.size()) return {};
    size_t e = svg.find('>', b);
    if (e == std::string::npos) return {};
    std::string attrs = svg.substr(b + 4, e - b - 4);
    auto len = [](const std::string& v) { return v.find('%') != std::string::npos ? 0.0 : std::strtod(v.c_str(), nullptr); };
    std::string vb = attr(attrs, "viewBox");
    double w = len(attr(attrs, "width")), h = len(attr(attrs, "height"));
    if (!vb.empty()) {
        std::string v = vb;
        std::replace(v.begin(), v.end(), ',', ' ');
        double x = 0, y = 0, vw = 0, vh = 0;
        if (std::sscanf(v.c_str(), "%lf %lf %lf %lf", &x, &y, &vw, &vh) == 4 && vw > 0 && vh > 0) w = vw, h = vh;
    }
    if (!(w > 0) || !(h > 0) || !std::isfinite(w) || !std::isfinite(h)) w = 800, h = 600;
    double k = maxDim / std::max(w, h);
    int nw = std::max(1, (int)std::lround(w * k)), nh = std::max(1, (int)std::lround(h * k));
    // Retire width / height de la balise racine
    for (const char* key : {"width", "height"}) {
        for (size_t i = attrs.find(key); i != std::string::npos; i = attrs.find(key, i + 1)) {
            if (i == 0 || !std::isspace((unsigned char)attrs[i - 1])) continue;
            size_t q = attrs.find_first_of("\"'", i);
            size_t z = q == std::string::npos ? q : attrs.find(attrs[q], q + 1);
            if (z == std::string::npos) break;
            attrs.erase(i, z - i + 1);
            break;
        }
    }
    char head[160];
    std::snprintf(head, sizeof head, "<svg width=\"%d\" height=\"%d\"", nw, nh);
    std::string root = head;
    if (vb.empty()) root += " viewBox=\"0 0 " + std::to_string((long)std::lround(w)) + " " + std::to_string((long)std::lround(h)) + "\"";
    if (width) *width = nw;
    if (height) *height = nh;
    return svg.substr(0, b) + root + attrs + svg.substr(e);
}

int gifFrameCount(const unsigned char* d, size_t n, int* width, int* height) {
    if (n < 13 || d[0] != 'G' || d[1] != 'I' || d[2] != 'F') return 0;
    if (width) *width = d[6] | d[7] << 8;
    if (height) *height = d[8] | d[9] << 8;
    size_t i = 13;
    if (d[10] & 0x80) i += (size_t)3 << ((d[10] & 7) + 1);
    auto skipBlocks = [&] {
        while (i < n && d[i]) i += (size_t)d[i] + 1;
        ++i;
    };
    int frames = 0;
    while (i < n) {
        if (d[i] == 0x21) {  // extension
            i += 2;
            skipBlocks();
        } else if (d[i] == 0x2C) {  // image
            if (i + 9 >= n) break;
            unsigned char f = d[i + 9];
            i += 10;
            if (f & 0x80) i += (size_t)3 << ((f & 7) + 1);
            ++i;  // taille de code LZW
            if (i >= n) break;
            skipBlocks();
            ++frames;
        } else {
            break;  // 0x3B : fin
        }
    }
    return frames;
}

}  // namespace util
