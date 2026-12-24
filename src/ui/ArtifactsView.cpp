// Résultats produits par Claude et les agents : aperçus sous chaque tour, visionneuse, galerie, onglet « Résultats » de
// l'orchestrateur. La détection est dans claude/Artifacts, le chargement des aperçus dans ui/Preview.
#include <set>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>

#include <SDL3/SDL_timer.h>
#include <imgui.h>
#include <imgui_internal.h>

#include "app/App.h"
#include "claude/TaskHistory.h"
#include "ui/Anim.h"
#include "ui/Icons.h"
#include "ui/NarrowFit.h"
#include "ui/Theme.h"
#include "util/Paths.h"
#include "util/Strings.h"

namespace app {

using claude::Artifact;
using claude::ArtifactKind;
using claude::Entry;
using claude::EntryKind;

namespace {

// Copies de travail des agents isolés : <dépôt>.agents/<agent>.
std::vector<std::string> agentCopies(const std::string& cwd) {
    std::vector<std::string> out;
    std::error_code ec;
    for (std::filesystem::directory_iterator it(util::pathFromUtf8(cwd + ".agents"), ec), end; !ec && it != end && out.size() < 20;
         it.increment(ec)) {
        std::error_code e2;
        if (it->is_directory(e2)) out.push_back(util::pathToUtf8(it->path()));
    }
    return out;
}

std::string dateTime(int64_t t) {
    if (t <= 0) return {};
    const std::time_t tt = (std::time_t)t;
    char b[32] = "";
    if (const std::tm* tm = std::localtime(&tt)) std::strftime(b, sizeof b, "%d/%m %H:%M", tm);
    return b;
}

std::string fileName(const std::string& path) { return util::pathToUtf8(util::pathFromUtf8(path).filename()); }

std::string sizeText(uint64_t n) {
    char b[32];
    if (n < 1024) std::snprintf(b, sizeof b, "%d o", (int)n);
    else if (n < 1024 * 1024) std::snprintf(b, sizeof b, "%.0f Ko", (double)n / 1024.0);
    else std::snprintf(b, sizeof b, "%.1f Mo", (double)n / 1048576.0);
    for (char* p = b; *p; ++p)
        if (*p == '.') *p = ',';
    return b;
}

size_t charStart(const std::string& s, size_t i) {
    while (i > 0 && i < s.size() && ((unsigned char)s[i] & 0xC0) == 0x80) --i;
    return i;
}

// Raccourcit par le milieu : le début du nom et l'extension restent lisibles.
std::string fitMiddle(const std::string& s, float maxW) {
    if (ImGui::CalcTextSize(s.c_str()).x <= maxW) return s;
    for (size_t keep = s.size() > 2 ? s.size() - 2 : 1; keep > 3; --keep) {
        size_t tail = std::min<size_t>(keep / 2, 10), head = keep - tail;
        std::string t = s.substr(0, charStart(s, head)) + "…" + s.substr(charStart(s, s.size() - tail));
        if (ImGui::CalcTextSize(t.c_str()).x <= maxW) return t;
    }
    return "…";
}

ui::Icon artifactIcon(const Artifact& a) {
    switch (a.kind) {
        case ArtifactKind::Image:
        case ArtifactKind::Animation:
        case ArtifactKind::Vector: return ui::Icon::FileImage;
        case ArtifactKind::Html: return ui::Icon::KindSoftware;
        case ArtifactKind::Pdf:
        case ArtifactKind::Document:
        case ArtifactKind::Slides: return ui::Icon::FilePdf;
        case ArtifactKind::Table:
        case ArtifactKind::Sheet:
        case ArtifactKind::Notebook: return ui::Icon::KindData;
        case ArtifactKind::Video: return ui::Icon::FileVideo;
        case ArtifactKind::Audio: return ui::Icon::FileAudio;
        default: return ui::Icon::FileText;
    }
}

// Image ajustée et centrée dans [p0, p1].
void imageIn(ImDrawList* dl, const ui::PreviewImage& im, ImVec2 p0, ImVec2 p1, float rounding, float alpha) {
    const float W = p1.x - p0.x, H = p1.y - p0.y;
    const float k = std::min({W / (float)im.w, H / (float)im.h, std::max(1.0f, 4.0f * (float)im.srcW / (float)im.w)});
    const float w = im.w * k, h = im.h * k;
    ImVec2 a(std::floor(p0.x + (W - w) * 0.5f), std::floor(p0.y + (H - h) * 0.5f)), b(a.x + w, a.y + h);
    // Zones transparentes (graphiques, logos) : fond clair, sinon du texte noir serait illisible sur le thème sombre.
    if (im.alpha) dl->AddRectFilled(a, b, IM_COL32(244, 244, 246, (int)(255 * alpha)), rounding);
    dl->AddImageRounded((ImTextureID)(intptr_t)im.tex, a, b, ImVec2(0, 0), ImVec2(1, 1),
                        IM_COL32(255, 255, 255, (int)(255 * alpha)), rounding);
}

// Trois points animés, centrés.
void loadingDots(ImDrawList* dl, ImVec2 c, float size, double now, const ImVec4& color) {
    for (int i = 0; i < 3; ++i) {
        const float a = 0.35f + 0.45f * (float)std::sin(now * 5.0 - i * 0.7);
        dl->AddCircleFilled(ImVec2(c.x + (i - 1) * size * 0.7f, c.y), size * 0.18f, ui::col(color, std::max(0.15f, a)));
    }
}

// Texte enrichi réduit à ses mots, pour l'extrait d'une vignette.
std::string plain(std::string s) {
    for (const char* m : {"**", "`", "__"}) util::replaceAll(s, m, "");
    return s;
}

// Extrait d'un document ou d'un tableau, dessiné dans [p0, p1] (rogné).
void excerptIn(ImDrawList* dl, const ui::PreviewText& t, ImFont* body, ImFont* bold, ImVec2 p0, ImVec2 p1, float alpha) {
    const auto& pal = ui::palette();
    const float fs = ImGui::GetFontSize() * 0.8f, lh = fs * 1.3f;
    const ImU32 text = ui::col(ImGui::GetStyleColorVec4(ImGuiCol_Text), alpha * 0.85f), dim = ui::col(pal.dim, alpha);
    dl->PushClipRect(p0, p1, true);
    float y = p0.y;
    if (!t.table.empty()) {
        size_t cols = 1;
        for (size_t r = 0; r < t.table.size() && r < 12; ++r) cols = std::max(cols, t.table[r].size());
        const int shown = (int)std::min<size_t>(cols, std::max(2, (int)((p1.x - p0.x) / (fs * 5))));
        const float cw = (p1.x - p0.x) / (float)shown;
        for (size_t r = 0; r < t.table.size() && y < p1.y; ++r, y += lh) {
            for (int c = 0; c < shown && c < (int)t.table[r].size(); ++c) {
                const float x = p0.x + cw * (float)c;
                dl->PushClipRect(ImVec2(x, p0.y), ImVec2(x + cw - fs * 0.4f, p1.y), true);
                std::string cell = util::firstLine(t.table[r][(size_t)c], 60);
                dl->AddText(r == 0 ? bold : body, fs, ImVec2(x, y), text, cell.c_str());
                dl->PopClipRect();
            }
            if (r == 0) dl->AddLine(ImVec2(p0.x, y + lh - 1), ImVec2(p1.x, y + lh - 1), ui::col(pal.dim, alpha * 0.5f));
        }
    } else if (!t.blocks.empty()) {
        for (const auto& b : t.blocks) {
            if (y >= p1.y) break;
            if (b.type == ui::MdBlock::Rule || b.type == ui::MdBlock::Image) continue;
            const bool head = b.type == ui::MdBlock::Heading;
            std::string s = plain(util::truncateUtf8(b.text, 400));
            if (b.type == ui::MdBlock::Table) {  // lignes « | a | b | » : cellules seules, sans la ligne de tirets
                std::string rows;
                for (std::string line : util::split(s, '\n')) {
                    if (line.find_first_not_of("|-: \t\r") == std::string::npos) continue;
                    line = util::trim(line);
                    if (!line.empty() && line.front() == '|') line.erase(0, 1);
                    if (!line.empty() && line.back() == '|') line.pop_back();
                    util::replaceAll(line, "|", " · ");
                    rows += (rows.empty() ? "" : "\n") + util::trim(line);
                }
                s = rows;
            }
            if (b.type == ui::MdBlock::Bullet) s = "• " + s;
            else if (b.type == ui::MdBlock::Numbered) s = b.number + " " + s;
            ImFont* f = head ? bold : body;
            const float size = ui::fontPx(head && b.level <= 2 ? fs * 1.15f : fs);
            dl->AddText(f, size, ImVec2(p0.x, y), b.type == ui::MdBlock::Quote || b.type == ui::MdBlock::Code ? dim : text, s.c_str(),
                        nullptr, p1.x - p0.x);
            y += f->CalcTextSizeA(size, FLT_MAX, p1.x - p0.x, s.c_str()).y + fs * 0.25f;
        }
    } else {
        std::string s = util::truncateUtf8(t.text, 900);
        dl->AddText(body, fs, p0, text, s.c_str(), nullptr, p1.x - p0.x);
    }
    dl->PopClipRect();
}

const char* revealLabel() {
#if defined(__APPLE__)
    return "Afficher dans le Finder";
#elif defined(_WIN32)
    return "Afficher dans l'Explorateur";
#else
    return "Afficher le dossier";
#endif
}

const char* openLabel(ArtifactKind k) {
    return k == ArtifactKind::Html ? "Ouvrir dans le navigateur" : k == ArtifactKind::Video || k == ArtifactKind::Audio ? "Lecteur du système" : "Ouvrir";
}

}  // namespace

// ---------------------------------------------------------------------------------------------------------------------
// Listes
// ---------------------------------------------------------------------------------------------------------------------

claude::ArtifactContext App::artifactContext(const OpenConversation& oc) {
    claude::ArtifactContext c;
    c.cwd = oc.session->cwd;
    c.reports = isOrchBrain(oc.session->localId);
    if (!c.reports)
        if (auto [f, m] = workspace_.findConversation(oc.session->localId); f && m) c.reports = isBrainConversation(f, *m);
    if (c.reports) c.extraDirs = agentCopies(c.cwd);  // agents isolés : leurs fichiers sont là
    return c;
}

claude::ArtifactSortInput App::conversationSortInput(const OpenConversation& oc) {
    claude::ArtifactSortInput in;
    const std::string& id = oc.session->localId;
    in.project = oc.session->cwd;
    for (auto& p : workspace_.projects()) {
        bool mine = false;
        for (auto& m : p->conversations) mine |= m.id == id;
        for (ws::Folder* ch : p->agents())
            for (auto& m : ch->conversations) mine |= m.id == id;
        if (!mine) continue;
        in.project = p->effectiveCwd();
        in.choices = loadResultChoices(p->path / kResultChoicesFile);
        break;
    }
    return in;
}

namespace {
// La dernière réponse d'un tour tient lieu de bilan : un fichier qu'elle cite est à voir.
void addTurnReply(const std::vector<Entry>& es, int first, int last, std::vector<std::string>& replies) {
    for (int i = last; i >= first; --i)
        if (es[(size_t)i].kind == EntryKind::Assistant && es[(size_t)i].parentToolUseId.empty() && !es[(size_t)i].text.empty()) {
            replies.push_back("@@TERMINE\n" + es[(size_t)i].text + "\n@@FIN");
            return;
        }
}
}  // namespace

// Tri d'une conversation seule, avec la réponse de chacun de ses tours. Les choix du projet s'appliquent.
const std::vector<claude::SortedArtifact>& App::sortedConversationArtifacts(OpenConversation& oc) {
    const std::vector<Artifact>& files = conversationArtifacts(oc);
    ConversationSort& g = oc.sortedResults;
    const std::string sig = std::to_string(oc.allArtifactsAt) + "/" + std::to_string(orchChoicesRev_);
    if (sig == g.sig) return g.files;  // rien de neuf : ni disque ni tri
    g.sig = sig;
    claude::ArtifactSortInput in = conversationSortInput(oc);
    const auto& es = oc.session->entries;
    for (int i = 0, first = 0; i < (int)es.size(); ++i)
        if (i + 1 == (int)es.size() || (es[(size_t)i + 1].kind == EntryKind::User && es[(size_t)i + 1].parentToolUseId.empty()))
            addTurnReply(es, first, i, in.replies), first = i + 1;
    g.files = claude::sortArtifacts(files, in);
    return g.files;
}

const std::vector<Artifact>& App::turnArtifacts(OpenConversation& oc, int first, int last) {
    auto& es = oc.session->entries;
    TurnArtifacts& t = oc.turnArtifacts[first];
    const bool tail = last == (int)es.size() - 1;
    bool busy = oc.session->state == claude::SessionState::Busy;
    if (busy && !tail) {  // message envoyé pendant le tour : celui d'avant n'est pas fini tant que ce message attend
        int later = 0;
        for (int i = last + 1; i < (int)es.size(); ++i)
            later += es[(size_t)i].kind == EntryKind::User && es[(size_t)i].parentToolUseId.empty();
        busy = later <= oc.session->queuedMessages;
    }
    const Entry& e = es[(size_t)last];
    const size_t sig = e.artifacts.size() * 4 + (busy ? 1 : 0) + (e.toolDone ? 2 : 0) + (size_t)last * 1024;
    // Tour en cours : relu chaque seconde. Tour fini : une fois, puis de loin en loin (fichier supprimé entre-temps).
    if (sig == t.sig && t.sortRev == orchChoicesRev_ && now_ - t.at < (busy ? 1.0 : 20.0)) return t.items;
    if (sig != t.sig && busy && now_ - t.at < 0.4) return t.items;
    // Longue conversation qu'on vient d'ouvrir : le travail est réparti sur plusieurs images.
    static double spent = 0, frameAt = -1;
    if (frameAt != now_) frameAt = now_, spent = 0;
    if (spent > 0.006) return t.items;
    const uint64_t t0 = SDL_GetTicksNS();
    t.sig = sig;
    t.at = now_;
    t.last = last;
    const claude::ArtifactContext ctx = artifactContext(oc);
    t.reports = ctx.reports;
    std::vector<Artifact> found = claude::collectArtifacts(es, first, last, ctx);
    // Déjà visibles dans la réponse (« ![…](fichier) » seul sur sa ligne) : pas une seconde fois.
    for (int i = first; i <= last; ++i) {
        if (es[(size_t)i].kind != EntryKind::Assistant || es[(size_t)i].text.find("![") == std::string::npos) continue;
        for (const auto& b : ui::parseMarkdown(es[(size_t)i].text)) {
            if (b.type != ui::MdBlock::Image) continue;
            const std::string n = fileName(b.lang);
            found.erase(std::remove_if(found.begin(), found.end(),
                                       [&](const Artifact& a) { return claude::artifactHasPicture(a.kind) && fileName(a.path) == n; }),
                        found.end());
        }
    }
    if (t.final && !busy) {  // bande déjà montrée : ni ajout ni nouvel ordre
        std::vector<Artifact> kept;
        for (const Artifact& old : t.items)
            for (const Artifact& a : found)
                if (a.path == old.path) {
                    kept.push_back(a);
                    break;
                }
        found = std::move(kept);
    }
    t.items = std::move(found);
    t.final = !busy;
    t.sortRev = orchChoicesRev_;
    if (t.final && !t.reports) {
        claude::ArtifactSortInput in = conversationSortInput(oc);
        addTurnReply(es, first, last, in.replies);
        std::set<std::string> see;
        t.work = 0;
        for (const claude::SortedArtifact& s : claude::sortArtifacts(t.items, in))
            if (s.toSee) see.insert(util::toLower(s.key));
            else ++t.work;
        t.shown.clear();
        for (const Artifact& a : t.items)  // l'ordre d'arrivée, pas celui du tri ; une vignette par fichier
            if (see.erase(util::toLower(claude::artifactKey(a.path, in.project, in.copies)))) t.shown.push_back(a);
    }
    spent += (double)(SDL_GetTicksNS() - t0) / 1e9;
    return t.items;
}

const std::vector<Artifact>& App::conversationArtifacts(OpenConversation& oc) {
    auto& es = oc.session->entries;
    const bool busy = oc.session->state == claude::SessionState::Busy;
    const size_t sig = es.size() * 2 + (busy ? 1 : 0);
    if (now_ - oc.allArtifactsAt > (sig != oc.allArtifactsSig ? (busy ? 3.0 : 0.0) : 30.0)) {
        oc.allArtifactsAt = now_;
        oc.allArtifactsSig = sig;
        oc.allArtifacts = claude::collectAllArtifacts(es, artifactContext(oc));
    }
    return oc.allArtifacts;
}

// ---------------------------------------------------------------------------------------------------------------------
// Vignettes
// ---------------------------------------------------------------------------------------------------------------------

void App::openArtifact(const std::vector<Artifact>& list, int index, const std::string& convId) {
    viewer_.list = list;
    viewer_.index = index;
    viewer_.convId = convId;
    viewer_.open = viewer_.focus = true;
    viewer_.source = false;
    viewer_.autoplay = true;
    viewer_.zoom = viewer_.panX = viewer_.panY = 0;
}

void App::saveArtifactAs(const Artifact& a) {
    std::string name = fileName(a.path), ext = name.substr(std::min(name.size(), name.rfind('.') + 1));
    saveFileDialog(
        [this, src = a.path](const std::string& dest) {
            std::error_code ec;
            fs::path from = util::pathFromUtf8(src), to = util::pathFromUtf8(dest);
            if (fs::equivalent(from, to, ec)) return;
            ec.clear();
            fs::copy_file(from, to, fs::copy_options::overwrite_existing, ec);
            if (ec) toast("Enregistrement impossible : " + ec.message(), true);
            else toast("Enregistré : " + dest);
        },
        util::pathToUtf8(util::documentsDir() / util::pathFromUtf8(name)), claude::artifactKindLabel(a.kind), ext.c_str());
}

void App::drawArtifactMenu(const Artifact& a, const std::string& convId) {
    if (ImGui::MenuItem(openLabel(a.kind))) util::openInShell(a.path);
    if (ImGui::MenuItem(revealLabel())) util::revealInShell(a.path);
    if (ImGui::MenuItem("Enregistrer une copie…")) saveArtifactAs(a);
    ImGui::Separator();
    OpenConversation* target = nullptr;
    for (auto& oc : open_)
        if (oc->session->localId == convId) target = oc.get();
    if (!target) target = active();
    if (ImGui::MenuItem("Joindre au prochain message", nullptr, false, target != nullptr)) attachFile(*target, a.path);
    if (ImGui::MenuItem("Copier le chemin")) ImGui::SetClipboardText(a.path.c_str());
}

void App::drawArtifactTile(const std::vector<Artifact>& list, int index, float w, float h, const std::string& convId) {
    const Artifact& a = list[(size_t)index];
    const auto& pal = ui::palette();
    const float fs = ImGui::GetFontSize(), pad = std::floor(fs * 0.45f), foot = fs * 1.7f, round = 7.0f;
    ImGui::PushID(a.path.c_str());
    const bool clicked = ImGui::InvisibleButton("##tile", ImVec2(std::max(w, fs * 4), std::max(h, foot + fs * 2)));
    const bool hovered = ImGui::IsItemHovered();
    ImGui::OpenPopupOnItemClick("##artctx");
    const ImVec2 p0 = ImGui::GetItemRectMin(), p1 = ImGui::GetItemRectMax();
    const float alpha = ImGui::GetStyle().Alpha;
    const std::string name = fileName(a.path);
    if (hovered) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
            ImGui::SetTooltip("%s\n%s · %s%s%s\nClic : agrandir · clic droit : ouvrir, enregistrer…", a.capture ? name.c_str() : a.path.c_str(),
                              claude::artifactKindLabel(a.kind), sizeText(a.size).c_str(), tileSorted_ ? "\n" : "",
                              tileSorted_ ? (*tileSorted_)[(size_t)index].reason.c_str() : "");
    }
    if (ImGui::IsRectVisible(p0, p1)) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(p0, p1, ui::col(pal.cardBg, alpha), round);
        const ImVec2 c0(p0.x + pad, p0.y + pad), c1(p1.x - pad, p1.y - foot);
        const ImVec2 mid((c0.x + c1.x) * 0.5f, (c0.y + c1.y) * 0.5f);
        bool drawn = false, waiting = false;
        if (claude::artifactHasPicture(a.kind)) {
            // Animations coupées (économie d'énergie) : un GIF ne joue qu'au survol.
            const ui::PreviewImage& im = previews_.image(a.path, a.kind, false, now_, settings_.animations || hovered);
            if (im.state == ui::PreviewState::Ready && im.tex) {
                imageIn(dl, im, c0, c1, 4.0f, alpha);
                if (im.frames > 1 && (settings_.animations || hovered)) ui::anim::markBusy();
                drawn = true;
            }
            waiting = im.state == ui::PreviewState::Loading;
        }
        if (!drawn && !waiting && a.kind != ArtifactKind::Image && a.kind != ArtifactKind::Animation && a.kind != ArtifactKind::Video &&
            a.kind != ArtifactKind::Audio && a.kind != ArtifactKind::Pdf && a.kind != ArtifactKind::Html && a.kind != ArtifactKind::Vector) {
            const ui::PreviewText& t = previews_.text(a.path, a.kind, now_);
            if (t.state == ui::PreviewState::Ready) {
                excerptIn(dl, t, fontUi, fontBold, ImVec2(c0.x + pad * 0.5f, c0.y), c1, alpha);
                drawn = true;
            }
            waiting = t.state == ui::PreviewState::Loading;
        }
        if (waiting) {
            loadingDots(dl, mid, fs, now_, pal.dim);
            ui::anim::markBusy();
        } else if (!drawn) {
            const float is = fs * 2.2f, dx = a.kind == ArtifactKind::Audio ? fs * 1.8f : 0;  // son : à côté du bouton de lecture
            ui::drawIcon(dl, artifactIcon(a), ImVec2(mid.x - dx - is * 0.5f, mid.y - is * 0.5f), is);
        }
        if ((a.kind == ArtifactKind::Video || a.kind == ArtifactKind::Audio) && !waiting) {  // un clic ouvre la visionneuse, qui lit
            const ImVec2 at(mid.x + (a.kind == ArtifactKind::Audio ? fs * 1.8f : 0), mid.y);
            dl->AddCircleFilled(at, fs * 1.3f, IM_COL32(0, 0, 0, (int)(150 * alpha)), 32);
            const float r = fs * 0.55f;
            dl->AddTriangleFilled(ImVec2(at.x - r * 0.7f, at.y - r), ImVec2(at.x - r * 0.7f, at.y + r), ImVec2(at.x + r, at.y),
                                  IM_COL32(255, 255, 255, (int)(235 * alpha)));
        }
        // Pied : icône, nom, type
        const float ty = p1.y - foot + (foot - fs) * 0.5f;
        dl->AddLine(ImVec2(p0.x + 1, p1.y - foot + 1), ImVec2(p1.x - 1, p1.y - foot + 1), ui::col(pal.dim, 0.18f * alpha));
        ui::drawIcon(dl, artifactIcon(a), ImVec2(p0.x + pad, ty), fs);
        const float tx = p0.x + pad + fs * 1.35f;
        const std::string kind = a.capture ? "Capture" : claude::artifactKindLabel(a.kind);
        const float kw = ImGui::CalcTextSize(kind.c_str()).x;
        const bool showKind = p1.x - tx - pad > kw + fs * 7;
        const std::string shown = fitMiddle(name, p1.x - tx - pad - (showKind ? kw + fs * 0.6f : 0));
        dl->AddText(ImVec2(tx, ty), ui::col(ImGui::GetStyleColorVec4(ImGuiCol_Text), alpha), shown.c_str());
        if (showKind) dl->AddText(ImVec2(p1.x - pad - kw, ty), ui::col(pal.dim, alpha), kind.c_str());
        dl->AddRect(p0, p1, ui::col(pal.dim, (hovered ? 0.8f : 0.28f) * alpha), round);
    }
    if (ImGui::BeginPopup("##artctx")) {
        if (ImGui::MenuItem("Agrandir")) openArtifact(list, index, convId);
        if (tileSorted_) {
            const claude::SortedArtifact& s = (*tileSorted_)[(size_t)index];
            const bool kept = s.reason == "gardé par vous", hidden = s.reason == "masqué par vous";
            auto choose = [&](claude::ArtifactChoice choice) { tileChoiceKey_ = s.key, tileChoice_ = choice; };
            ImGui::Separator();
            if (ImGui::MenuItem("Garder dans À voir", nullptr, kept)) choose(claude::ArtifactChoice::Kept);
            if (ImGui::MenuItem("Ranger dans les fichiers de travail", nullptr, hidden)) choose(claude::ArtifactChoice::Hidden);
            if ((kept || hidden) && ImGui::MenuItem("Tri automatique")) choose(claude::ArtifactChoice::None);
            ImGui::Separator();
        }
        drawArtifactMenu(a, convId);
        ImGui::EndPopup();
    }
    if (clicked) openArtifact(list, index, convId);
    ImGui::PopID();
}

void App::drawArtifactGrid(const std::vector<Artifact>& list, const std::string& convId, int maxItems) {
    const float fs = ImGui::GetFontSize(), gap = ImGui::GetStyle().ItemSpacing.x;
    const float avail = ImGui::GetContentRegionAvail().x;
    const int cols = std::max(1, (int)((avail + gap) / (fs * 13.0f + gap)));
    const float w = std::floor(std::min((avail - gap * (float)(cols - 1)) / (float)cols, fs * 18.0f));
    const int n = maxItems > 0 ? std::min(maxItems, (int)list.size()) : (int)list.size();
    for (int i = 0; i < n; ++i) {
        if (i % cols) ImGui::SameLine(0, gap);
        ImGui::PushID(i);
        drawArtifactTile(list, i, w, fs * 10.5f, convId);
        ImGui::PopID();
    }
}

void App::drawTurnArtifacts(OpenConversation& oc, int first, int last, float width) {
    if (!settings_.artifactPreviews || !oc.search.empty() || last < first) return;
    const std::vector<Artifact>& items = turnArtifacts(oc, first, last);
    if (items.empty()) return;
    TurnArtifacts& t = oc.turnArtifacts[first];
    int count = (int)items.size();
    const bool orch = t.reports && orchResultsFor(oc.session->localId);
    if (orch) {  // discussion d'orchestration : seuls les résultats « À voir » comptent
        // Tour fini : compté une fois (la ligne ne doit pas apparaître plus haut ensuite), puis à chaque choix.
        if (!t.final || t.toSee < 0 || t.toSeeRev != orchChoicesRev_) {
            t.toSee = 0;
            for (const Artifact& a : items)
                t.toSee += (int)orchResults_.toSeeKeys.count(util::toLower(claude::artifactKey(a.path, orchResults_.in.project)));
            t.toSeeRev = orchChoicesRev_;
        }
        count = t.toSee;
        if (count == 0) return;
    }
    const auto& pal = ui::palette();
    const float fs = ImGui::GetFontSize();
    ImGui::PushID(first);
    ImGui::PushID("##results");
    ImGui::Dummy(ImVec2(0, 2));
    ImGui::Indent(4);
    constexpr int kMax = 6;
    if (!t.final || t.reports) {
        // Tour en cours, ou discussion d'orchestration : une ligne de hauteur fixe, les vignettes sont dans la galerie.
        const std::string label = std::to_string(count) + (count > 1 ? " résultats" : " résultat");
        if (ui::chip(label.c_str(), &pal.link)) {
            if (orch) openOrchResults();
            else galleryConv_ = oc.session->localId;
        }
    } else {
        const int n = (int)t.shown.size();
        if (n == 1) {
            // Un seul résultat : en grand. Taille fixe, pour que rien ne bouge quand l'aperçu arrive.
            const bool pic = claude::artifactHasPicture(t.shown[0].kind);
            drawArtifactTile(t.shown, 0, std::min(width - 12, pic ? fs * 32 : fs * 26), pic ? fs * 19 : fs * 12, oc.session->localId);
        } else if (n > 1) {
            ImGui::TextColored(pal.dim, "%d résultats", n);
            drawArtifactGrid(t.shown, oc.session->localId, kMax);
            if (n > kMax && ui::chip(("Tout voir (" + std::to_string(n) + ")").c_str(), &pal.link)) galleryConv_ = oc.session->localId;
        }
        if (t.work && ui::chip(("Fichiers de travail · " + std::to_string(t.work) + "###turnwork").c_str(), &pal.dim))
            galleryConv_ = oc.session->localId;
    }
    ImGui::Unindent(4);
    ImGui::Dummy(ImVec2(0, 4));
    ImGui::PopID();
    ImGui::PopID();
}

// Image citée dans un message ou un document Markdown. Les adresses http(s) restent des liens : rien n'est téléchargé.
bool App::drawInlineImage(const std::string& alt, const std::string& url, const std::string& dir, const std::string& convId) {
    if (!settings_.artifactPreviews) return false;
    std::vector<std::string> found = claude::extractArtifactPaths("(" + url + ")");
    if (found.empty()) return false;
    fs::path p = util::pathFromUtf8(found[0]);
    if (p.is_relative()) p = util::pathFromUtf8(dir) / p;
    Artifact a;
    a.path = util::pathToUtf8(p.lexically_normal());
    a.kind = claude::artifactKind(a.path);
    if (!claude::artifactHasPicture(a.kind)) return false;
    const ui::PreviewImage& im = previews_.image(a.path, a.kind, false, now_, settings_.animations);
    if (im.state == ui::PreviewState::None) return false;
    const auto& pal = ui::palette();
    const float fs = ImGui::GetFontSize(), maxW = std::max(fs * 4, ImGui::GetContentRegionAvail().x - 4), maxH = fs * 22;
    ImVec2 size(std::min(maxW, fs * 16), fs * 9);
    const bool ready = im.state == ui::PreviewState::Ready && im.tex;
    if (ready) {
        const float k = std::min({maxW / (float)im.srcW, maxH / (float)im.srcH, 1.0f});
        size = ImVec2(std::max(fs, im.srcW * k), std::max(fs, im.srcH * k));
    }
    const bool clicked = ImGui::InvisibleButton("##img", size);
    ImGui::OpenPopupOnItemClick("##imgctx");
    const ImVec2 p0 = ImGui::GetItemRectMin(), p1 = ImGui::GetItemRectMax();
    if (ImGui::IsItemHovered()) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
            ImGui::SetTooltip("%s\nClic : agrandir", alt.empty() ? fileName(a.path).c_str() : alt.c_str());
    }
    if (ready) {
        imageIn(ImGui::GetWindowDrawList(), im, p0, p1, 5.0f, ImGui::GetStyle().Alpha);
        if (im.frames > 1 && settings_.animations && ImGui::IsRectVisible(p0, p1)) ui::anim::markBusy();
    } else {
        ImGui::GetWindowDrawList()->AddRectFilled(p0, p1, ui::col(pal.cardBg), 5.0f);
        loadingDots(ImGui::GetWindowDrawList(), ImVec2((p0.x + p1.x) * 0.5f, (p0.y + p1.y) * 0.5f), fs, now_, pal.dim);
        ui::anim::markBusy();
    }
    if (clicked || ImGui::IsPopupOpen("##imgctx")) claude::fileStamp(a.path, a.mtime, a.size);
    if (ImGui::BeginPopup("##imgctx")) {
        drawArtifactMenu(a, convId);
        ImGui::EndPopup();
    }
    if (clicked) openArtifact({a}, 0, convId);
    return true;
}

// Petites images en ligne : jointes à un message, ou rendues par un outil déplié.
void App::drawMediaRow(const std::vector<std::string>& paths, const std::string& convId) {
    if (paths.empty() || !settings_.artifactPreviews) return;
    const float fs = ImGui::GetFontSize(), h = fs * 6;
    std::vector<Artifact> list;
    for (auto& p : paths) {
        Artifact a;
        a.path = p;
        a.kind = claude::artifactKind(p);
        a.capture = true;
        if (a.kind != ArtifactKind::Other) list.push_back(a);
    }
    bool firstShown = true;
    for (int i = 0; i < (int)list.size(); ++i) {
        const ui::PreviewImage& im = previews_.image(list[(size_t)i].path, list[(size_t)i].kind, false, now_, settings_.animations);
        if (im.state == ui::PreviewState::None) continue;
        const bool ready = im.state == ui::PreviewState::Ready && im.tex;
        const float w = ready ? std::clamp(h * (float)im.w / (float)im.h, fs * 2, fs * 16) : fs * 8;
        if (!firstShown) ui::sameLineIfFits(w);
        firstShown = false;
        ImGui::PushID(i);
        if (ImGui::InvisibleButton("##media", ImVec2(w, h))) openArtifact(list, i, convId);
        if (ImGui::IsItemHovered()) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        const ImVec2 p0 = ImGui::GetItemRectMin(), p1 = ImGui::GetItemRectMax();
        if (ready) imageIn(ImGui::GetWindowDrawList(), im, p0, p1, 4.0f, ImGui::GetStyle().Alpha);
        else loadingDots(ImGui::GetWindowDrawList(), ImVec2((p0.x + p1.x) * 0.5f, (p0.y + p1.y) * 0.5f), fs, now_, ui::palette().dim);
        ImGui::PopID();
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// Visionneuse
// ---------------------------------------------------------------------------------------------------------------------

// Vidéo ou son : image, puis barre de lecture. Clic sur l'image ou Espace : lire / pause.
void App::drawPlayer(const Artifact& a, const ui::PreviewImage* poster) {
    ui::VideoPlayer& p = player_;
    p.update(renderer_);
    if (p.active()) ui::anim::markBusy();
    const auto& pal = ui::palette();
    const float fs = ImGui::GetFontSize(), rowH = ImGui::GetFrameHeight();
    const bool ready = p.state() == ui::VideoPlayer::State::Ready;
    const ImU32 fg = ui::col(ImGui::GetStyleColorVec4(ImGuiCol_Text)), dim = ui::col(pal.dim);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (ImGui::Shortcut(ImGuiKey_Space)) p.toggle();

    // Image
    const ImVec2 avail = ImGui::GetContentRegionAvail(), o = ImGui::GetCursorScreenPos();
    const ImVec2 area(std::max(1.0f, avail.x), std::max(fs * 3, avail.y - rowH - ImGui::GetStyle().ItemSpacing.y));
    const ImVec2 mid(o.x + area.x * 0.5f, o.y + area.y * 0.5f);
    ImGui::InvisibleButton("##video", area);
    const bool hovered = ImGui::IsItemHovered();
    if (hovered && ready) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    if (ImGui::IsItemClicked(0)) p.toggle();
    SDL_Texture* tex = p.texture();
    float w = (float)p.width(), h = (float)p.height();
    if (!tex && poster && poster->state == ui::PreviewState::Ready) tex = poster->tex, w = (float)poster->srcW, h = (float)poster->srcH;
    if (tex && w > 0 && h > 0) {
        const float z = std::min({area.x / w, area.y / h, 3.0f});
        dl->AddImage((ImTextureID)(intptr_t)tex, ImVec2(mid.x - w * z * 0.5f, mid.y - h * z * 0.5f), ImVec2(mid.x + w * z * 0.5f, mid.y + h * z * 0.5f));
    } else if (ready) {
        ui::drawIcon(dl, artifactIcon(a), ImVec2(mid.x - fs * 2, mid.y - fs * 2), fs * 4);
    }
    if (!ready) {
        loadingDots(dl, mid, fs * 1.4f, now_, pal.dim);
    } else if (!p.playing()) {
        dl->AddCircleFilled(mid, fs * 1.8f, IM_COL32(0, 0, 0, hovered ? 190 : 150), 40);
        const float r = fs * 0.75f;
        dl->AddTriangleFilled(ImVec2(mid.x - r * 0.65f, mid.y - r), ImVec2(mid.x - r * 0.65f, mid.y + r), ImVec2(mid.x + r, mid.y), IM_COL32(255, 255, 255, 235));
    }

    // Barre : lire / pause, position, temps, son
    ImGui::BeginDisabled(!ready);
    auto button = [&](const char* id, const char* tip) {
        const bool hit = ImGui::InvisibleButton(id, ImVec2(rowH, rowH));
        if (ImGui::IsItemHovered()) {
            dl->AddRectFilled(ImGui::GetItemRectMin(), ImGui::GetItemRectMax(), ImGui::GetColorU32(ImGuiCol_FrameBgHovered), 4);
            ImGui::SetTooltip("%s", tip);
        }
        return hit;
    };
    if (button("##play", p.playing() ? "Pause (Espace)" : "Lire (Espace)")) p.toggle();
    {
        const ImVec2 c((ImGui::GetItemRectMin().x + ImGui::GetItemRectMax().x) * 0.5f, (ImGui::GetItemRectMin().y + ImGui::GetItemRectMax().y) * 0.5f);
        const float r = fs * 0.36f;
        if (p.playing()) {
            dl->AddRectFilled(ImVec2(c.x - r, c.y - r), ImVec2(c.x - r * 0.3f, c.y + r), fg);
            dl->AddRectFilled(ImVec2(c.x + r * 0.3f, c.y - r), ImVec2(c.x + r, c.y + r), fg);
        } else {
            dl->AddTriangleFilled(ImVec2(c.x - r * 0.7f, c.y - r), ImVec2(c.x - r * 0.7f, c.y + r), ImVec2(c.x + r, c.y), fg);
        }
    }
    ImGui::SameLine();
    auto clock = [](double t) {
        const int s = (int)t;
        char b[32];
        if (s >= 3600) std::snprintf(b, sizeof b, "%d:%02d:%02d", s / 3600, s / 60 % 60, s % 60);
        else std::snprintf(b, sizeof b, "%d:%02d", s / 60, s % 60);
        return std::string(b);
    };
    // Glissière maison : piste fine, partie remplie, poignée au survol. Rend la fraction choisie, -1 sinon.
    auto track = [&](const char* id, float width, float frac) {
        ImGui::InvisibleButton(id, ImVec2(std::max(fs, width), rowH));
        const ImVec2 a0 = ImGui::GetItemRectMin(), a1 = ImGui::GetItemRectMax();
        const bool on = ImGui::IsItemActive(), hot = on || ImGui::IsItemHovered();
        const float y = (a0.y + a1.y) * 0.5f, t = hot ? 2.5f : 1.5f;
        const float at = on ? std::clamp((ImGui::GetIO().MousePos.x - a0.x) / (a1.x - a0.x), 0.0f, 1.0f) : -1.0f;
        const float x = a0.x + (a1.x - a0.x) * std::clamp(on ? at : frac, 0.0f, 1.0f);
        dl->AddRectFilled(ImVec2(a0.x, y - t), ImVec2(a1.x, y + t), ui::col(pal.dim, 0.35f), t);
        dl->AddRectFilled(ImVec2(a0.x, y - t), ImVec2(x, y + t), ui::col(pal.accent), t);
        if (hot) dl->AddCircleFilled(ImVec2(x, y), fs * 0.32f, fg);
        return at;
    };
    const double dur = p.duration();
    const std::string times = clock(p.time()) + " / " + clock(dur);
    const float timesW = ImGui::CalcTextSize(times.c_str()).x, gap = ImGui::GetStyle().ItemSpacing.x;
    const bool room = avail.x > fs * 22;  // panneau étroit : le bouton du son suffit, sans sa glissière
    const float volW = room ? fs * 4 + gap : 0;
    const float at = track("##pos", ImGui::GetContentRegionAvail().x - timesW - rowH - volW - gap * 2, dur > 0 ? (float)(p.time() / dur) : 0);
    // Pendant le glissement, l'image la plus proche suffit ; au relâchement, l'instant exact.
    playerTrack_ = ImVec4(ImGui::GetItemRectMin().x, ImGui::GetItemRectMin().y, ImGui::GetItemRectMax().x, ImGui::GetItemRectMax().y);
    if (at >= 0 && dur > 0 && (ImGui::GetIO().MouseDelta.x != 0 || ImGui::IsItemActivated())) p.seek(at * dur, false);
    if (ImGui::IsItemDeactivated() && dur > 0) p.seek(p.time(), true);
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("%s", times.c_str());
    ImGui::SameLine();
    if (button("##son", p.muted ? "Remettre le son" : "Couper le son")) p.muted = !p.muted;
    {
        const ImVec2 q = ImGui::GetItemRectMin();
        const ImVec2 c(q.x + rowH * 0.5f, q.y + rowH * 0.5f);
        const float r = fs * 0.4f;
        const ImU32 k = p.muted ? dim : fg;
        dl->AddRectFilled(ImVec2(c.x - r, c.y - r * 0.4f), ImVec2(c.x - r * 0.45f, c.y + r * 0.4f), k);
        dl->AddTriangleFilled(ImVec2(c.x - r * 0.75f, c.y), ImVec2(c.x + r * 0.1f, c.y - r), ImVec2(c.x + r * 0.1f, c.y + r), k);
        if (p.muted) {
            dl->AddLine(ImVec2(c.x + r * 0.45f, c.y - r * 0.4f), ImVec2(c.x + r * 1.2f, c.y + r * 0.4f), k, 1.5f);
            dl->AddLine(ImVec2(c.x + r * 1.2f, c.y - r * 0.4f), ImVec2(c.x + r * 0.45f, c.y + r * 0.4f), k, 1.5f);
        } else {
            for (float rr : {0.55f, 1.0f}) {
                dl->PathArcTo(ImVec2(c.x + r * 0.2f, c.y), r * rr, -0.8f, 0.8f, 8);
                dl->PathStroke(k, 0, 1.4f);
            }
        }
    }
    if (room) {
        ImGui::SameLine();
        if (const float vol = track("##vol", fs * 4, p.muted ? 0 : p.volume); vol >= 0) p.volume = vol, p.muted = false;
    }
    ImGui::EndDisabled();
}

void App::drawArtifactViewer() {
    ArtifactViewer& v = viewer_;
    if (!v.open || v.list.empty()) {
        player_.close();
        return;
    }
    v.index = std::clamp(v.index, 0, (int)v.list.size() - 1);
    const auto& pal = ui::palette();
    const float fs = ImGui::GetFontSize();
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    // À droite par défaut : la conversation reste lisible à côté.
    const ImVec2 size(std::max(fs * 24, vp->WorkSize.x * 0.56f), vp->WorkSize.y * 0.9f);
    ImGui::SetNextWindowSize(size, ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x - size.x - fs, vp->WorkPos.y + (vp->WorkSize.y - size.y) * 0.5f),
                            ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSizeConstraints(ImVec2(fs * 18, fs * 14), ImVec2(FLT_MAX, FLT_MAX));
    if (v.focus) ImGui::SetNextWindowFocus();
    v.focus = false;
    bool stay = true;
    if (!ImGui::Begin("Aperçu###apercu", &stay, ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoCollapse)) {
        ImGui::End();
        v.open = stay;
        return;
    }
    // Échap ferme l'aperçu (et n'interrompt pas Claude) ; flèches : résultat précédent / suivant.
    if (ImGui::Shortcut(ImGuiKey_Escape)) stay = false;
    auto go = [&](int d) {
        const int n = std::clamp(v.index + d, 0, (int)v.list.size() - 1);
        if (n != v.index) v.index = n, v.zoom = v.panX = v.panY = 0, v.source = v.autoplay = false;
    };
    if (ImGui::Shortcut(ImGuiKey_LeftArrow)) go(-1);
    if (ImGui::Shortcut(ImGuiKey_RightArrow)) go(1);
    Artifact a = v.list[(size_t)v.index];  // copie : un clic sur une image d'un document remplace la liste
    const bool exists = claude::fileStamp(a.path, a.mtime, a.size);

    // En-tête : navigation, nom, type
    if (v.list.size() > 1) {
        ImGui::BeginDisabled(v.index == 0);
        if (ui::chip("‹##prev")) go(-1);
        ImGui::EndDisabled();
        ImGui::SameLine(0, 2);
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("%d / %d", v.index + 1, (int)v.list.size());
        ImGui::SameLine(0, 2);
        ImGui::BeginDisabled(v.index + 1 >= (int)v.list.size());
        if (ui::chip("›##next")) go(1);
        ImGui::EndDisabled();
        ImGui::SameLine();
    }
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + ImGui::GetStyle().FramePadding.y);
    ui::icon(artifactIcon(a));
    ImGui::SameLine();
    ImGui::PushFont(fontBold, 0.0f);
    ImGui::TextUnformatted(fitMiddle(fileName(a.path), std::max(fs * 4, ImGui::GetContentRegionAvail().x)).c_str());
    ImGui::PopFont();
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", a.path.c_str());
    std::string facts = std::string(claude::artifactKindLabel(a.kind)) + " · " + sizeText(a.size) + " · " + util::humanDate(a.mtime);

    // Actions
    ImGui::BeginDisabled(!exists);
    if (ui::chip(openLabel(a.kind), &pal.link)) util::openInShell(a.path);
    ui::sameLineIfFits(ui::buttonWidth(revealLabel()));
    if (ui::chip(revealLabel(), &pal.dim)) util::revealInShell(a.path);
    ui::sameLineIfFits(ui::buttonWidth("Enregistrer une copie…"));
    if (ui::chip("Enregistrer une copie…", &pal.dim)) saveArtifactAs(a);
    OpenConversation* target = nullptr;
    for (auto& oc : open_)
        if (oc->session->localId == v.convId) target = oc.get();
    if (target) {
        ui::sameLineIfFits(ui::buttonWidth("Joindre"));
        if (ui::chip("Joindre", &pal.dim)) {
            attachFile(*target, a.path);
            toast("Joint au prochain message de « " + target->session->title + " ».");
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("L'ajouter à votre prochain message, pour en demander une modification par exemple");
    }
    ImGui::EndDisabled();
    const bool hasSource = a.kind == ArtifactKind::Html || a.kind == ArtifactKind::Vector || a.kind == ArtifactKind::Markdown ||
                           a.kind == ArtifactKind::Table;
    if (hasSource) {
        ui::sameLineIfFits(ui::buttonWidth(v.source ? "Voir le rendu" : "Voir la source"));
        if (ui::chip(v.source ? "Voir le rendu###src" : "Voir la source###src", &pal.dim)) v.source = !v.source;
    }

    const bool media = a.kind == ArtifactKind::Video || a.kind == ArtifactKind::Audio;
    if (media && exists) player_.open(a.path, a.mtime, v.autoplay);
    else player_.close();
    v.autoplay = false;
    const float footH = ImGui::GetTextLineHeightWithSpacing();
    ImGui::PushStyleColor(ImGuiCol_ChildBg, pal.codeBg);
    ImGui::BeginChild("##body", ImVec2(0, -footH), ImGuiChildFlags_Borders,
                      ImGuiWindowFlags_NoScrollWithMouse * (claude::artifactHasPicture(a.kind) && !v.source));
    ImGui::PopStyleColor();
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    auto centered = [&](const char* text) {
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + avail.y * 0.45f);
        ImGui::SetCursorPosX(std::max(8.0f, (avail.x - ImGui::CalcTextSize(text).x) * 0.5f));
        ImGui::TextDisabled("%s", text);
    };
    bool picture = claude::artifactHasPicture(a.kind) && !v.source;
    const ui::PreviewImage* im = nullptr;
    if (exists && picture) {
        im = &previews_.image(a.path, a.kind, true, now_);
        if (im->state == ui::PreviewState::Loading) {  // en attendant la grande version : la vignette, si elle est là
            const ui::PreviewImage& small = previews_.image(a.path, a.kind, false, now_);
            if (small.state == ui::PreviewState::Ready) im = &small;
            ui::anim::markBusy();
        }
        if (im->state == ui::PreviewState::None && a.kind == ArtifactKind::Slides) picture = false;  // le texte, à défaut
    }
    if (!exists) {
        centered("Ce fichier n'existe plus à cet endroit.");
    } else if (media && player_.state() != ui::VideoPlayer::State::Failed) {
        drawPlayer(a, im);
        if (player_.width() > 0) facts += " · " + std::to_string(player_.width()) + " × " + std::to_string(player_.height());
    } else if (picture && im && im->state == ui::PreviewState::Ready && im->tex) {
        const float fit = std::min({avail.x / (float)im->srcW, avail.y / (float)im->srcH, 3.0f});
        float z = v.zoom > 0 ? v.zoom : fit;
        const ImVec2 o = ImGui::GetCursorScreenPos();
        ImGui::InvisibleButton("##canvas", ImVec2(std::max(1.0f, avail.x), std::max(1.0f, avail.y)));
        const ImGuiIO& io = ImGui::GetIO();
        if (ImGui::IsItemHovered() && io.MouseWheel != 0) {  // zoom autour du pointeur
            const float nz = std::clamp(z * std::pow(1.15f, io.MouseWheel), std::min(fit, 0.05f), 16.0f);
            const float mx = io.MousePos.x - (o.x + avail.x * 0.5f + v.panX), my = io.MousePos.y - (o.y + avail.y * 0.5f + v.panY);
            v.panX -= mx * (nz / z - 1), v.panY -= my * (nz / z - 1);
            v.zoom = z = nz;
        }
        if (ImGui::IsItemActive() && ImGui::IsMouseDragging(0, 2)) v.panX += io.MouseDelta.x, v.panY += io.MouseDelta.y, v.zoom = z;
        if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(0)) {  // ajustée ↔ taille réelle
            v.zoom = v.zoom > 0 || std::fabs(fit - 1.0f) < 0.02f ? 0.0f : 1.0f;
            v.panX = v.panY = 0;
            z = v.zoom > 0 ? v.zoom : fit;
        }
        const float w = im->srcW * z, h = im->srcH * z;
        // L'image ne quitte jamais la fenêtre.
        const float limX = std::max(0.0f, (w + avail.x) * 0.5f - fs * 3), limY = std::max(0.0f, (h + avail.y) * 0.5f - fs * 3);
        v.panX = v.zoom > 0 ? std::clamp(v.panX, -limX, limX) : 0, v.panY = v.zoom > 0 ? std::clamp(v.panY, -limY, limY) : 0;
        const ImVec2 p0(o.x + (avail.x - w) * 0.5f + v.panX, o.y + (avail.y - h) * 0.5f + v.panY), p1(p0.x + w, p0.y + h);
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->PushClipRect(o, ImVec2(o.x + avail.x, o.y + avail.y), true);
        if (im->alpha) dl->AddRectFilled(p0, p1, IM_COL32(244, 244, 246, 255));
        dl->AddImage((ImTextureID)(intptr_t)im->tex, p0, p1);
        dl->PopClipRect();
        if (im->frames > 1) ui::anim::markBusy();
        if (a.kind == ArtifactKind::Image || a.kind == ArtifactKind::Animation)
            facts += " · " + std::to_string(im->srcW) + " × " + std::to_string(im->srcH);
        if (im->frames > 1) facts += " · " + std::to_string(im->frames) + " images";
        if (a.kind == ArtifactKind::Image || a.kind == ArtifactKind::Animation)
            facts += " · " + std::to_string((int)std::lround(z * 100)) + " %";
        if (a.kind == ArtifactKind::Pdf || a.kind == ArtifactKind::Slides) facts += " · première page";
        if (a.kind == ArtifactKind::Html) facts += " · image fixe, sans réseau";
        if (a.kind == ArtifactKind::Video) facts += " · format non lu ici : « Lecteur du système »";
    } else if (picture && !media && im && im->state == ui::PreviewState::Loading) {
        const ImVec2 o = ImGui::GetCursorScreenPos();
        loadingDots(ImGui::GetWindowDrawList(), ImVec2(o.x + avail.x * 0.5f, o.y + avail.y * 0.5f), fs * 1.4f, now_, pal.dim);
    } else if (picture || media) {
        centered(media ? "Ce format ne se lit pas ici : « Lecteur du système »."
                 : a.kind == ArtifactKind::Html && !settings_.webPreviews ? "Rendu des pages web désactivé (Configuration › Général)."
                                                                      : "Pas d'aperçu pour ce fichier : ouvrez-le dans son application.");
    } else {
        // Une source se lit comme un texte, quel que soit le type du fichier.
        const ui::PreviewText& t = previews_.text(a.path, v.source && a.kind != ArtifactKind::Table && a.kind != ArtifactKind::Markdown
                                                              ? ArtifactKind::Text : a.kind, now_);
        if (t.state == ui::PreviewState::Loading) {
            const ImVec2 o = ImGui::GetCursorScreenPos();
            loadingDots(ImGui::GetWindowDrawList(), ImVec2(o.x + avail.x * 0.5f, o.y + avail.y * 0.5f), fs * 1.4f, now_, pal.dim);
            ui::anim::markBusy();
        } else if (t.state == ui::PreviewState::None) {
            centered(a.size == 0 ? "Fichier vide." : "Pas d'aperçu pour ce fichier : ouvrez-le dans son application.");
        } else if (!v.source && !t.table.empty()) {
            size_t cols = 1;
            for (auto& r : t.table) cols = std::max(cols, r.size());
            if (ImGui::BeginTable("##table", (int)cols, ImGuiTableFlags_ScrollX | ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg |
                                                            ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_Resizable |
                                                            ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_NoSavedSettings)) {
                ImGui::TableSetupScrollFreeze(0, 1);
                ImGuiListClipper clip;
                clip.Begin((int)t.table.size());
                clip.IncludeItemByIndex(0);
                while (clip.Step())
                    for (int r = clip.DisplayStart; r < clip.DisplayEnd; ++r) {
                        ImGui::TableNextRow();
                        if (r == 0) ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, ImGui::GetColorU32(ImGuiCol_TableHeaderBg));
                        for (size_t c = 0; c < t.table[(size_t)r].size(); ++c) {
                            ImGui::TableSetColumnIndex((int)c);
                            std::string cell = util::firstLine(t.table[(size_t)r][c], 200);
                            ImGui::TextUnformatted(cell.c_str());
                        }
                    }
                ImGui::EndTable();
            }
            facts += " · " + std::to_string(t.table.size() - 1) + (t.table.size() >= 1000 ? " premières lignes" : " lignes") + ", " +
                     std::to_string(cols) + " colonnes";
        } else if (!v.source && !t.blocks.empty()) {
            const std::function<bool(const std::string&, const std::string&)> image =
                [this, &t, &v](const std::string& alt, const std::string& url) { return drawInlineImage(alt, url, t.dir, v.convId); };
            ui::MdStyle md{fontUi, fontBold, fontMono, settings_.wrapCode, fontItalic, &image};
            ImGui::Indent(fs * 0.5f);
            ui::renderMarkdown(t.blocks, md, 991000);
            ImGui::Unindent(fs * 0.5f);
        } else {
            ui::selectableText("##source", t.text, ImGui::GetContentRegionAvail().x, fontMono);
        }
        if (t.truncated) facts += " · début du fichier";
    }
    ImGui::EndChild();
    ImGui::TextDisabled("%s", fitMiddle(facts, ImGui::GetContentRegionAvail().x).c_str());
    if (picture && !player_.isOpen() && ImGui::IsItemHovered()) ImGui::SetTooltip("Molette : zoom · glisser : déplacer · double-clic : ajuster / taille réelle");
    ImGui::End();
    v.open = stay;
}

// ---------------------------------------------------------------------------------------------------------------------
// Galeries
// ---------------------------------------------------------------------------------------------------------------------

namespace {

// Familles proposées au filtre des galeries.
bool inFamily(ArtifactKind k, int family) {
    switch (family) {
        case 1: return k == ArtifactKind::Image || k == ArtifactKind::Animation || k == ArtifactKind::Vector;
        case 2: return k == ArtifactKind::Markdown || k == ArtifactKind::Pdf || k == ArtifactKind::Document || k == ArtifactKind::Slides ||
                       k == ArtifactKind::Text || k == ArtifactKind::Html || k == ArtifactKind::Notebook;
        case 3: return k == ArtifactKind::Table || k == ArtifactKind::Sheet;
        case 4: return k == ArtifactKind::Audio || k == ArtifactKind::Video;
        default: return true;
    }
}
constexpr const char* kFamilies[] = {"Tout", "Images", "Documents", "Tableaux", "Sons et vidéos"};

}  // namespace

void App::drawArtifactGallery() {
    if (galleryConv_.empty()) return;
    OpenConversation* oc = nullptr;
    for (auto& o : open_)
        if (o->session->localId == galleryConv_) oc = o.get();
    if (!oc) {
        galleryConv_.clear();
        return;
    }
    const float fs = ImGui::GetFontSize();
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowSize(ImVec2(std::min(vp->WorkSize.x * 0.8f, fs * 62), vp->WorkSize.y * 0.75f), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowPos(vp->GetWorkCenter(), ImGuiCond_FirstUseEver, ImVec2(0.5f, 0.5f));
    bool stay = true;
    if (ImGui::Begin("Résultats de la conversation###galerie", &stay, ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoCollapse)) {
        if (ImGui::Shortcut(ImGuiKey_Escape)) stay = false;
        ImGui::TextDisabled("%s", util::truncateUtf8(oc->session->title, 90).c_str());
        ui::segmented("##family", &galleryFilter_, kFamilies, 5);
        ImGui::BeginChild("##grid");
        std::vector<Artifact> see, work;
        for (auto& s : sortedConversationArtifacts(*oc))
            if (inFamily(s.file.kind, galleryFilter_)) (s.toSee ? see : work).push_back(s.file);
        if (!see.empty()) drawArtifactGrid(see, galleryConv_);
        else if (!work.empty()) ImGui::TextDisabled("Rien à voir : seulement des fichiers de travail.");
        else ImGui::TextDisabled("Rien de ce type dans cette conversation.");
        if (!work.empty()) {
            ImGui::PushStyleColor(ImGuiCol_Text, ui::palette().dim);
            const bool open = ui::fitTreeNode(("Fichiers de travail · " + std::to_string(work.size()) + "###work").c_str());
            ImGui::PopStyleColor();
            if (open) {
                ImGui::PushID("work");
                drawArtifactGrid(work, galleryConv_);
                ImGui::PopID();
                ImGui::TreePop();
            }
        }
        ImGui::EndChild();
    }
    ImGui::End();
    if (!stay) galleryConv_.clear();
}

void App::refreshOrchResults() {
    // Lecture en arrière-plan terminée ?
    if (fileArtifactsJob_.valid() && fileArtifactsJob_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        fileArtifacts_[fileArtifactsJobId_] = {fileArtifactsJobStamp_, fileArtifactsJob_.get()};
        orchResults_.at = -1e9;
    }
    OrchResults& r = orchResults_;
    if (now_ - r.at < 2.0 && r.project == orchProject_) return;
    ws::Folder* proj = orchProjectFolder();
    if (r.project != orchProject_) {
        r = {};
        r.project = orchProject_;
        if (proj) r.in.choices = loadResultChoices(proj->path / kResultChoicesFile);
        ++orchChoicesRev_;
    }
    r.at = now_;
    if (!proj) return;
    r.in.project = proj->effectiveCwd();

    struct Source {
        std::string agent;
        const std::vector<Artifact>* files;
        const OpenConversation* open;
        const std::vector<std::string>* replies;
    };
    std::vector<Source> sources;
    std::string sig = std::to_string(orchChoicesRev_) + "/" + std::to_string(claude::taskHistoryRevision());
    auto addConv = [&](ws::Folder* f, const ws::ConversationMeta& m, const std::string& agent) {
        const bool brain = isBrainConversation(f, m);
        for (auto& oc : open_)
            if (oc->session->localId == m.id) {
                sources.push_back({agent, &conversationArtifacts(*oc), brain ? oc.get() : nullptr, nullptr});
                sig += "|" + m.id + ":" + std::to_string(oc->allArtifactsAt) + ":" + std::to_string(oc->session->entries.size());
                return;
            }
        FileArtifacts& fa = fileArtifacts_[m.id];
        if (fa.updated != m.updated && !fileArtifactsJob_.valid()) {
            fileArtifactsJobId_ = m.id;
            fileArtifactsJobStamp_ = m.updated;
            fileArtifactsJob_ = std::async(std::launch::async, readConversationResults, util::pathToUtf8(m.file), brain,
                                           brain ? agentCopies(r.in.project) : std::vector<std::string>{});
        }
        sources.push_back({agent, &fa.data.files, nullptr, &fa.data.replies});
        sig += "|" + m.id + ":" + std::to_string(fa.updated);
    };
    for (ws::Folder* ch : proj->agents())
        for (auto& m : ch->conversations) addConv(ch, m, ch->name);
    r.brainIds.clear();
    r.convId.clear();
    for (auto& m : proj->conversations)
        if (isBrainConversation(proj, m)) {
            r.brainIds.insert(m.id);
            r.convId = m.id;
            addConv(proj, m, {});
        }
    if (sig == r.sig) return;  // rien de neuf : ni relecture ni tri
    r.sig = sig;

    if (const uint64_t rev = claude::taskHistoryRevision() + 1; rev != r.tasksRev) {
        r.tasksRev = rev;
        r.tasks = claude::readTaskHistory(proj->path / claude::kTaskHistoryFile);
    }
    std::vector<Artifact> files;
    r.in.replies.clear();
    for (const Source& src : sources) {
        for (Artifact a : *src.files) {
            a.agent = src.agent;
            files.push_back(std::move(a));
        }
        if (src.open) addUserReplies(src.open->session->entries, r.in.replies);
        if (src.replies) r.in.replies.insert(r.in.replies.end(), src.replies->begin(), src.replies->end());
    }
    r.sorted = claude::sortArtifacts(files, r.in);
    r.history = claude::artifactHistory(r.sorted, r.tasks, r.in);
    r.toSeeKeys.clear();
    for (const claude::SortedArtifact& s : r.sorted)
        if (s.toSee) r.toSeeKeys.insert(util::toLower(s.key));
    r.toSee = (int)r.toSeeKeys.size();
}

bool App::orchResultsFor(const std::string& convId) {
    refreshOrchResults();
    return orchResults_.brainIds.count(convId) > 0;
}

void App::openOrchResults() {
    orchOpenResults_ = true;
    openOrchestratorPage();
}

void App::drawOrchestratorArtifacts() {
    refreshOrchResults();
    OrchResults& r = orchResults_;
    const auto& pal = ui::palette();
    auto note = [&](const char* text) {
        ImGui::PushStyleColor(ImGuiCol_Text, pal.dim);
        ImGui::TextWrapped("%s", text);
        ImGui::PopStyleColor();
    };
    if (r.sorted.empty()) {
        note("Les images, documents, tableaux et pages produits par les agents apparaîtront ici.");
        return;
    }
    static constexpr const char* kViews[] = {"À voir", "Historique"};
    ui::segmented("##view", &orchArtifactsView_, kViews, 2);
    ui::segmented("##family", &orchArtifactsFilter_, kFamilies, 5);
    ImGui::Spacing();

    auto keep = [&](const std::vector<claude::SortedArtifact>& v) {
        std::vector<claude::SortedArtifact> out;
        for (auto& s : v)
            if (inFamily(s.file.kind, orchArtifactsFilter_)) out.push_back(s);
        return out;
    };
    auto grid = [&](const std::vector<claude::SortedArtifact>& v) {
        std::vector<Artifact> list;
        for (auto& s : v) list.push_back(s.file);
        tileSorted_ = &v;
        drawArtifactGrid(list, r.convId);
        tileSorted_ = nullptr;
    };
    auto workNode = [&](const std::vector<claude::SortedArtifact>& work) {
        if (work.empty()) return;
        ImGui::PushStyleColor(ImGuiCol_Text, pal.dim);
        const bool open = ui::fitTreeNode(("Fichiers de travail · " + std::to_string(work.size()) + "###work").c_str());
        ImGui::PopStyleColor();
        if (open) {
            grid(work);
            ImGui::TreePop();
        }
    };

    if (orchArtifactsView_ == 0) {
        std::vector<claude::SortedArtifact> see, work;
        for (auto& s : keep(r.sorted)) (s.toSee ? see : work).push_back(s);
        if (!see.empty()) grid(see);
        else if (!work.empty()) note("Rien à voir pour l'instant : seulement des fichiers de travail.");
        else note("Rien de ce type.");
        workNode(work);
    } else {
        int shown = 0;
        for (const claude::ArtifactHistoryGroup& g : r.history) {
            const auto see = keep(g.toSee), work = keep(g.work);
            if (see.empty() && work.empty()) continue;
            ImGui::PushID((g.title + "|" + g.agent + "|" + std::to_string(g.task ? g.time : 0)).c_str());
            ImGui::SetNextItemOpen(shown++ < 3, ImGuiCond_Once);  // les blocs récents sont ouverts
            const bool open = ui::fitTreeNode((g.title + "###block").c_str());
            if (g.task) {
                ImGui::Indent();
                const std::string when = dateTime(g.time);
                ImGui::TextColored(pal.dim, "%s", ui::fitText(g.agent + (when.empty() ? "" : " · " + when), ImGui::GetContentRegionAvail().x).c_str());
                ImGui::Unindent();
            }
            if (open) {
                if (!see.empty()) grid(see);
                workNode(work);
                ImGui::TreePop();
            }
            ImGui::PopID();
        }
        if (shown == 0) note("Rien de ce type.");
    }

    if (!tileChoiceKey_.empty()) {  // choix au clic droit : enregistré tout de suite
        claude::setArtifactChoice(r.in.choices, tileChoiceKey_, tileChoice_);
        tileChoiceKey_.clear();
        if (ws::Folder* proj = orchProjectFolder(); proj && !saveResultChoices(proj->path / kResultChoicesFile, r.in.choices))
            toast("Choix non enregistré.", true);
        ++orchChoicesRev_;
        r.at = -1e9;
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// Test visuel : --panel artefacts[:visionneuse|:galerie|:doc|:tableau|:page|:un|:plusieurs|:inspecteur] (fichiers d'exemple dans --cwd)
// ---------------------------------------------------------------------------------------------------------------------

// --panel artefacts:piloter:<fichier> : clic à 75 % de la piste, puis Espace (pause), par les événements d'ImGui.
void App::scriptPlayer() {
    if (!util::startsWith(optPanel_, "artefacts:piloter:") || player_.state() != ui::VideoPlayer::State::Ready) return;
    static int n = 0;
    static double next = 0;
    if (now_ < next) return;
    if (next == 0) {
        next = now_ + 1;
        return;
    }
    ImGuiIO& io = ImGui::GetIO();
    const ImVec4 r = playerTrack_;
    next = now_ + 0.3;
    switch (n++) {
        case 0: io.AddMousePosEvent(r.x + (r.z - r.x) * 0.75f, (r.y + r.w) * 0.5f); break;
        case 1: io.AddMouseButtonEvent(0, true); break;
        case 2: io.AddMouseButtonEvent(0, false), next = now_ + 1; break;
        case 3: io.AddKeyEvent(ImGuiKey_Space, true); break;
        case 4: io.AddKeyEvent(ImGuiKey_Space, false); break;
        default: next = now_ + 1e9; break;
    }
}

void App::setupArtifactTest() {
    OpenConversation* oc = newConversation(nullptr, optCwd_);
    if (!oc) return;
    auto& s = *oc->session;
    s.title = "Graphiques et rapport";
    const int64_t t = util::nowUnix();
    auto add = [&](EntryKind k, const std::string& text) -> Entry& {
        Entry e;
        e.kind = k, e.text = text, e.time = t;
        s.entries.push_back(e);
        return s.entries.back();
    };
    auto write = [&](const std::string& rel) {
        Entry& e = add(EntryKind::ToolUse, "Écriture · " + rel);
        e.toolName = "Write", e.toolDone = true, e.toolResult = "ok";
        e.toolInput = nlohmann::json{{"file_path", util::pathToUtf8(util::pathFromUtf8(s.cwd) / rel)}, {"content", "…"}}.dump();
    };
    std::string sub = optPanel_.size() > 10 ? optPanel_.substr(10) : "";
    if (sub != "un") {
        add(EntryKind::User, "Analyse les ventes et prépare un rapport avec des graphiques.");
        for (const char* f : {"courbe.svg", "anim.gif", "page.html", "ventes.csv", "rapport.md", "doc.pdf", "note.docx", "film.mp4"}) write(f);
        add(EntryKind::Assistant, "Tout est prêt : les ventes progressent de **12 %**.\n\n![Carte des ventes](photo.jpg)\n\nLe détail est dans `rapport.md`.");
    }
    if (sub != "plusieurs") {
        add(EntryKind::User, "Un seul graphique, s'il te plaît.");
        write("courbe.svg");
        add(EntryKind::Assistant, "Voici le graphique des ventes par mois.");
    }
    if (sub == "galerie") {
        for (const char* f : {"docs/refonte/00-plan.md", "_captures/avant.svg", "_fond/essai.log.txt"}) write(f);
        add(EntryKind::Assistant, "Le rapport est dans `rapport.md`.");
        galleryConv_ = s.localId;
    }
    if (sub == "inspecteur") selectedFile_ = util::pathToUtf8(util::pathFromUtf8(s.cwd) / "photo.jpg");
    const char* want = sub == "visionneuse" ? "courbe.svg" : sub == "doc" ? "rapport.md" : sub == "tableau" ? "ventes.csv" : sub == "page" ? "page.html" : nullptr;
    const std::string media = util::startsWith(sub, "lire:") ? sub.substr(5) : util::startsWith(sub, "piloter:") ? sub.substr(8) : "";
    if (!media.empty()) write(media), want = media.c_str();
    player_.muted = true;  // jamais de son pendant une capture
    if (want) {
        now_ = 100;  // la première image n'est pas encore dessinée : force la lecture de la liste
        std::vector<Artifact> list = conversationArtifacts(*oc);
        for (int i = 0; i < (int)list.size(); ++i)
            if (fileName(list[(size_t)i].path) == want) openArtifact(list, i, s.localId);
        oc->allArtifactsAt = -1e9;
    }
    oc->scrollToBottom = true;
}

}  // namespace app
