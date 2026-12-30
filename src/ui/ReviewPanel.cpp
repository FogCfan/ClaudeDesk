// Fenêtre « Modifications » : ce que la conversation a changé, remarques ligne à ligne renvoyées à Claude, puis commit,
// envoi et pull request. Lecture et envoi : claude/ChangeReview (testé). Rien n'est lu pendant le dessin.
#include <algorithm>
#include <set>

#include <imgui.h>
#include <imgui_stdlib.h>

#include "app/App.h"
#include "claude/ChangeReview.h"
#include "ui/Dictation.h"
#include "ui/Markdown.h"
#include "ui/NarrowFit.h"
#include "ui/Theme.h"
#include "util/Paths.h"
#include "util/Strings.h"

namespace app {

namespace review = claude::review;
using review::File;
using review::FileState;

struct ReviewUi {
    std::string conv;
    claude::ProcessRunner runner;
    review::Loader loader;
    review::Sender sender;
    bool loaded = false, wasBusy = false, focus = true;
    bool onlyMine = true;       // seulement les fichiers de cette conversation
    std::vector<File> files;    // de la dernière lecture
    std::string selected;       // chemin affiché
    size_t widest = 0;          // sa ligne la plus longue
    std::string widestFor = "?";
    int row = -1;               // ligne choisie pour une remarque
    bool focusComment = false;
    std::string draft, general;
    std::vector<review::Comment> comments;
    // Commit et envoi
    bool sending = false;       // fenêtre ouverte
    std::set<std::string> left; // fichiers laissés de côté
    int action = 0;             // 0 commit, 1 commit et envoi, 2 pull request
    bool newBranch = false, prDraft = false, secretsOk = false;
    std::string message, branch, title, body;

    std::vector<const File*> shown() const {
        std::vector<const File*> out;
        for (const File& f : files)
            if (!onlyMine || f.touched) out.push_back(&f);
        return out;
    }
    const File* current() const {
        for (const File& f : files)
            if (f.path == selected) return &f;
        return nullptr;
    }
};

namespace {

const char* stateLetter(FileState s) {
    return s == FileState::Added ? "A" : s == FileState::Deleted ? "S" : s == FileState::Renamed ? "R" : "M";
}
const char* stateName(FileState s) {
    return s == FileState::Added ? "ajouté" : s == FileState::Deleted ? "supprimé" : s == FileState::Renamed ? "renommé" : "modifié";
}
ImVec4 stateColor(FileState s) {
    const auto& pal = ui::palette();
    return s == FileState::Added ? pal.ok : s == FileState::Deleted ? pal.err : s == FileState::Renamed ? pal.link : pal.warn;
}

std::string untabbed(std::string s) {
    util::replaceAll(s, "\t", "    ");
    return s;
}

bool commentOn(const review::Comment& c, const std::string& path, const review::Line& l) {
    const int no = l.kind == '-' ? l.oldNo : l.newNo;
    return c.path == path && c.removed == (l.kind == '-') && c.line == no && (no > 0 || c.quote == l.text);
}

const char* kDemoDiff =
    "diff --git a/src/panier.ts b/src/panier.ts\n--- a/src/panier.ts\n+++ b/src/panier.ts\n"
    "@@ -12,7 +12,9 @@ export function total(lignes: Ligne[]) {\n"
    "   let somme = 0;\n   for (const l of lignes) {\n-    somme += l.prix * l.quantite;\n"
    "+    const remise = l.remise ?? 0;\n+    somme += l.prix * l.quantite * (1 - remise);\n   }\n-  return somme;\n"
    "+  return Math.round(somme * 100) / 100;\n+  // arrondi au centime\n }\n \n"
    "diff --git a/tests/panier.test.ts b/tests/panier.test.ts\nnew file mode 100644\n--- /dev/null\n+++ b/tests/panier.test.ts\n"
    "@@ -0,0 +1,3 @@\n+import { total } from '../src/panier';\n+\n+test('remise', () => expect(total([{ prix: 10, quantite: 1, remise: 0.1 }])).toBe(9));\n"
    "diff --git a/src/ancien.ts b/src/ancien.ts\ndeleted file mode 100644\n--- a/src/ancien.ts\n+++ /dev/null\n@@ -1,1 +0,0 @@\n-export {};\n";

}  // namespace

void App::openReview(OpenConversation& oc) {
    if (!review_) review_ = std::make_shared<ReviewUi>();
    ReviewUi& r = *review_;
    if (r.sender.running()) {
        r.focus = true;
        return;
    }
    if (r.conv != oc.session->localId) {
        r.loader.cancel(r.runner);
        review_ = std::make_shared<ReviewUi>();
        review_->conv = oc.session->localId;
    }
    review_->focus = true;
    reloadReview();
}

void App::reloadReview() {
    ReviewUi& r = *review_;
    const int at = indexOfConversation(r.conv);
    if (at < 0) return;
    const auto& s = *open_[at]->session;
    r.loader.cancel(r.runner);
    r.loader.start(s.cwd, review::touchedPaths(s.entries, s.cwd));
}

// Relecture d'exemple (captures) : aucun dépôt lu, rien ne peut partir.
void App::setupReviewDemo() {
    OpenConversation* oc = newConversation(nullptr, optCwd_);
    oc->session->title = "Remise sur le panier";
    if (optPanel_ == "relecture:git") return openReview(*oc);
    review_ = std::make_shared<ReviewUi>();
    ReviewUi& r = *review_;
    r.conv = oc->session->localId;
    r.files = review::parseDiff(kDemoDiff);
    for (File& f : r.files) f.touched = f.path != "src/ancien.ts";
    r.loaded = true;
    r.selected = "src/panier.ts";
    r.loader.repo.git = r.loader.repo.hasCommit = true;
    r.loader.repo.branch = r.loader.repo.base = "main";
    r.loader.repo.remote = "origin";
    r.loader.repo.remoteUrl = "https://github.com/exemple/boutique.git";
    r.comments.push_back({"src/panier.ts", 15, false, "const remise = l.remise ?? 0;", "Refuse une remise négative."});
    r.row = 9;
    if (optPanel_ == "relecture:envoi") {
        openReviewSend();
        r.action = 2;
        r.title = r.message;
    }
}

void App::tickReview() {
    if (!review_) return;
    ReviewUi& r = *review_;
    const int at = indexOfConversation(r.conv);
    if (r.sender.tick(r.runner)) {
        if (r.sender.error.empty()) {
            const std::string done = !r.sender.url.empty() ? "Pull request ouverte."
                                     : r.sender.pushed     ? "Envoyé sur " + r.sender.branch + "."
                                                           : "Commit fait.";
            toast(done);
            r.sending = false;
            if (!r.sender.url.empty()) util::openInShell(r.sender.url);
        }
        r.loader.cancel(r.runner);
        if (at >= 0) reloadReview();
    }
    if (at < 0) {
        if (!r.sender.running()) review_.reset();  // conversation fermée : un envoi en cours va d'abord au bout
        return;
    }
    if (r.loader.tick(r.runner)) {
        r.loaded = true;
        r.widestFor = "?";
        const auto& s = *open_[at]->session;
        r.files = r.loader.repo.git ? r.loader.files : review::filesFromEntries(s.entries, s.cwd);
        const bool mine = std::any_of(r.files.begin(), r.files.end(), [](const File& f) { return f.touched; });
        if (!mine) r.onlyMine = false;
        // Branche créée par un envoi qui a échoué ensuite : le nouvel essai part d'elle.
        if (r.loader.repo.branch == util::trim(r.branch)) r.newBranch = false;
        const auto shown = r.shown();
        if (std::none_of(shown.begin(), shown.end(), [&](const File* f) { return f->path == r.selected; }))
            r.selected = shown.empty() ? std::string() : shown.front()->path, r.row = -1;
    }
    const bool busy = open_[at]->session->state == claude::SessionState::Busy;
    if (r.wasBusy && !busy && !r.sender.running()) reloadReview();
    r.wasBusy = busy;
}

void App::drawReviewDiff() {
    ReviewUi& r = *review_;
    const File* f = r.current();
    const auto& pal = ui::palette();
    if (!f) return;
    if (f->binary || f->lines.empty()) {
        ImGui::TextDisabled("%s", f->binary ? "Fichier binaire." : f->truncated ? "Fichier trop gros pour être affiché." : "Aucune ligne modifiée.");
        return;
    }
    ImGui::PushFont(fontMono, ImGui::GetStyle().FontSizeBase * 0.88f);
    if (r.widestFor != f->path) {
        r.widestFor = f->path;
        r.widest = 0;
        for (auto& l : f->lines) r.widest = std::max(r.widest, std::min<size_t>(untabbed(l.text).size(), 2000));
    }
    const float cw = ImGui::CalcTextSize("0").x, lh = ImGui::GetTextLineHeight() + 4;
    const bool numbers = f->lines.size() > 1 && std::any_of(f->lines.begin(), f->lines.end(), [](auto& l) { return l.kind != '@' && (l.oldNo || l.newNo); });
    const float gutter = numbers ? cw * 12 : cw * 2;
    const float rowW = std::max(ImGui::GetContentRegionAvail().x, gutter + cw * (float)(r.widest + 2));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 0));
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImGuiListClipper clip;
    clip.Begin((int)f->lines.size(), lh);
    while (clip.Step())
        for (int i = clip.DisplayStart; i < clip.DisplayEnd; ++i) {
            const review::Line& l = f->lines[i];
            const ImVec2 p = ImGui::GetCursorScreenPos(), q(p.x + rowW, p.y + lh);
            ImGui::PushID(i);
            const bool click = ImGui::InvisibleButton("##ligne", ImVec2(rowW, lh)) && l.kind != '@';
            const bool hover = ImGui::IsItemHovered() && l.kind != '@';
            ImGui::PopID();
            if (l.kind == '+') dl->AddRectFilled(p, q, ui::col(pal.diffAdd, 0.13f));
            else if (l.kind == '-') dl->AddRectFilled(p, q, ui::col(pal.diffDel, 0.13f));
            else if (l.kind == '@') dl->AddRectFilled(p, q, ui::col(pal.cardBg));
            if (hover) dl->AddRectFilled(p, q, ImGui::GetColorU32(ImGuiCol_HeaderHovered, 0.35f));
            if (i == r.row) dl->AddRect(p, q, ui::col(pal.accent));
            const float ty = p.y + 2;
            if (l.kind == '@') {
                const std::string text = l.newNo ? "ligne " + std::to_string(l.newNo) + (l.text.empty() ? "" : " · " + l.text) : "passage";
                dl->AddText(ImVec2(p.x + cw, ty), ui::col(pal.dim), text.c_str());
                continue;
            }
            char no[32];
            if (numbers) {
                if (l.oldNo) std::snprintf(no, sizeof no, "%5d", l.oldNo), dl->AddText(ImVec2(p.x, ty), ui::col(pal.dim), no);
                if (l.newNo) std::snprintf(no, sizeof no, "%5d", l.newNo), dl->AddText(ImVec2(p.x + cw * 5, ty), ui::col(pal.dim), no);
            }
            const ImVec4 sign = l.kind == '+' ? pal.diffAdd : l.kind == '-' ? pal.diffDel : pal.dim;
            if (l.kind != ' ') dl->AddText(ImVec2(p.x + gutter - cw * 1.2f, ty), ui::col(sign), l.kind == '+' ? "+" : "-");
            dl->AddText(ImVec2(p.x + gutter, ty), ImGui::GetColorU32(ImGuiCol_Text), untabbed(util::truncateUtf8(l.text, 2000)).c_str());
            const bool noted = std::any_of(r.comments.begin(), r.comments.end(), [&](auto& c) { return commentOn(c, f->path, l); });
            if (noted) dl->AddRectFilled(p, ImVec2(p.x + 3, q.y), ui::col(pal.accent));
            if (click) {
                r.row = r.row == i ? -1 : i;
                r.focusComment = r.row >= 0;
                r.draft.clear();
            }
        }
    ImGui::PopStyleVar();
    ImGui::PopFont();
    if (f->truncated) ImGui::TextDisabled("Fichier trop gros : la suite n'est pas affichée.");
}

// Remarque sur la ligne choisie, remarques déjà écrites, remarque générale et envoi à Claude.
void App::drawReviewComments(OpenConversation& oc) {
    ReviewUi& r = *review_;
    const auto& pal = ui::palette();
    const float em = ImGui::GetFontSize();
    const File* f = r.current();
    if (f && r.row >= 0 && r.row < (int)f->lines.size()) {
        const review::Line& l = f->lines[r.row];
        const int no = l.kind == '-' ? l.oldNo : l.newNo;
        const std::string hint = no ? "Remarque sur la ligne " + std::to_string(no) : std::string("Remarque sur cette ligne");
        const float bw = ui::buttonWidth("Ajouter") + ImGui::GetStyle().ItemSpacing.x;
        if (r.focusComment) ImGui::SetKeyboardFocusHere(), r.focusComment = false;
        ImGui::SetNextItemWidth(std::max(em * 6, ImGui::GetContentRegionAvail().x - bw));
        bool add = ImGui::InputTextWithHint("##remarque", hint.c_str(), &r.draft, ImGuiInputTextFlags_EnterReturnsTrue);
        ui::sameLineIfFits(ui::buttonWidth("Ajouter"));
        ImGui::BeginDisabled(util::trim(r.draft).empty());
        add |= ImGui::Button("Ajouter");
        ImGui::EndDisabled();
        if (add && !util::trim(r.draft).empty()) {
            r.comments.push_back({f->path, no, l.kind == '-', l.text, r.draft});
            r.draft.clear();
            r.row = -1;
        }
    } else if (r.comments.empty()) {
        ImGui::TextDisabled("%s", ui::fitText("Cliquez une ligne pour écrire une remarque.", ImGui::GetContentRegionAvail().x).c_str());
    }
    int drop = -1;
    if (!r.comments.empty()) {
        const float h = std::min((float)r.comments.size(), 4.0f) * ImGui::GetFrameHeightWithSpacing();
        ImGui::BeginChild("##remarques", ImVec2(0, h));
        for (int i = 0; i < (int)r.comments.size(); ++i) {
            const review::Comment& c = r.comments[i];
            ImGui::PushID(i);
            if (ui::iconButton("×")) drop = i;
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Retirer la remarque");
            ImGui::SameLine();
            ImGui::AlignTextToFramePadding();
            const std::string name = c.path.substr(c.path.find_last_of('/') + 1) + (c.line ? ":" + std::to_string(c.line) : "");
            ImGui::TextColored(pal.dim, "%s", ui::fitText(name, ImGui::GetContentRegionAvail().x * 0.5f).c_str());
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", c.path.c_str());
            if (ImGui::IsItemClicked()) r.selected = c.path, r.row = -1;
            ImGui::SameLine();
            ImGui::TextUnformatted(ui::fitText(util::firstLine(c.text, 300), ImGui::GetContentRegionAvail().x).c_str());
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", c.text.c_str());
            ImGui::PopID();
        }
        ImGui::EndChild();
    }
    if (drop >= 0) r.comments.erase(r.comments.begin() + drop);

    ui::withMic("##general", 0, [&](float w) {
        ImGui::SetNextItemWidth(w);
        return ImGui::InputTextWithHint("##general", "Remarque générale (facultative)", &r.general);
    });
    const bool some = !r.comments.empty() || !util::trim(r.general).empty();
    const std::string blocked = conversationActionBlocked(oc);
    const std::string label = r.comments.empty() ? "Envoyer à Claude" : "Envoyer à Claude (" + std::to_string(r.comments.size()) + ")";
    ImGui::BeginDisabled(!some || !blocked.empty());
    ui::pushAccentButton();
    if (ui::fitButton((label + "###renvoyer").c_str()) && sendText(oc, review::reviewMessage(r.comments, r.general), {})) {
        r.comments.clear();
        r.general.clear();
        page_ = 0;
        selectTab_ = indexOfConversation(r.conv);
    }
    ui::popAccentButton();
    ImGui::EndDisabled();
    if (some && !blocked.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", blocked.c_str());
    if (r.loader.repo.git) {
        ui::sameLineIfFits(ui::buttonWidth("Commit et envoi…"));
        const bool nothing = r.files.empty() && (r.loader.repo.unsent == 0 || r.loader.repo.remote.empty());
        ImGui::BeginDisabled(nothing || !blocked.empty() || r.loader.running());
        if (ui::fitButton("Commit et envoi…")) openReviewSend();
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("%s", nothing ? "Rien à envoyer." : !blocked.empty() ? blocked.c_str()
                                                                                  : "Commit, envoi sur le dépôt distant ou pull request, après votre accord.");
    }
}

void App::drawReviewWindow() {
    if (!review_) return;
    ReviewUi& r = *review_;
    const int at = indexOfConversation(r.conv);
    if (at < 0) return;
    OpenConversation& oc = *open_[at];
    const auto& pal = ui::palette();
    const float em = ImGui::GetFontSize();
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowSize(ImVec2(std::min(vp->WorkSize.x - 32, em * 68), vp->WorkSize.y * 0.82f), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowPos(vp->GetWorkCenter(), ImGuiCond_FirstUseEver, ImVec2(0.5f, 0.5f));
    if (r.focus) ImGui::SetNextWindowFocus(), r.focus = false;
    bool open = true;
    if (ImGui::Begin("Modifications###relecture", &open, ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoCollapse)) {
        const std::vector<const File*> shown = r.shown();
        int added = 0, removed = 0;
        for (const File* f : shown) added += f->added, removed += f->removed;
        const review::Repo& repo = r.loader.repo;
        std::string head = util::truncateUtf8(oc.session->title, 70);
        if (repo.git) head += " · " + (repo.branch.empty() ? std::string("aucune branche") : repo.branch);
        ImGui::TextDisabled("%s", ui::fitText(head, ImGui::GetContentRegionAvail().x).c_str());
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", (repo.git ? repo.root : oc.session->cwd).c_str());
        if (!shown.empty()) {
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted((std::to_string(shown.size()) + (shown.size() > 1 ? " fichiers" : " fichier")).c_str());
            ImGui::SameLine();
            ImGui::TextColored(pal.diffAdd, "+%d", added);
            ImGui::SameLine();
            ImGui::TextColored(pal.diffDel, "-%d", removed);
            ImGui::SameLine();
        }
        if (std::any_of(r.files.begin(), r.files.end(), [](const File& f) { return f.touched; }) &&
            std::any_of(r.files.begin(), r.files.end(), [](const File& f) { return !f.touched; })) {
            const char* scopes[] = {"Cette conversation", "Tout le dépôt"};
            int scope = r.onlyMine ? 0 : 1;
            ui::sameLineIfFits(ui::buttonWidth(scopes[0]) + ui::buttonWidth(scopes[1]));
            if (ui::segmented("##portee", &scope, scopes, 2)) r.onlyMine = scope == 0;
            ImGui::SameLine();
        }
        ui::sameLineIfFits(ui::buttonWidth("Actualiser"));
        ImGui::BeginDisabled(r.loader.running());
        if (ui::fitChip(r.loader.running() ? "Lecture…###actualiser" : "Actualiser###actualiser")) reloadReview();
        ImGui::EndDisabled();
        if (!r.loader.error.empty()) {
            ImGui::PushStyleColor(ImGuiCol_Text, pal.warn);
            ImGui::TextWrapped("%s", r.loader.error.c_str());
            ImGui::PopStyleColor();
        }
        if (r.loaded && !repo.git && !r.files.empty())
            ImGui::TextDisabled("%s", ui::fitText("Dossier sans git : passages modifiés par Claude, dans l'ordre.", ImGui::GetContentRegionAvail().x).c_str());

        // Zone des remarques : hauteur mesurée à l'image précédente.
        const float bottom = r.loaded ? std::max(reviewBottom_, ImGui::GetFrameHeightWithSpacing() * 3) : 0.0f;
        const float bodyH = std::max(em * 6, ImGui::GetContentRegionAvail().y - bottom);
        if (!r.loaded) {
            ui::spinner((float)now_, pal.accent);
        } else if (shown.empty()) {
            ImGui::BeginChild("##vide", ImVec2(0, bodyH));
            ImGui::TextDisabled("Aucune modification en attente.");
            ImGui::EndChild();
        } else {
            const bool wide = ImGui::GetContentRegionAvail().x > em * 40;
            auto entry = [&](const File& f, float width) {
                const std::string counts = (f.added ? " +" + std::to_string(f.added) : "") + (f.removed ? " -" + std::to_string(f.removed) : "");
                ImGui::PushID(f.path.c_str());
                const ImVec2 p = ImGui::GetCursorScreenPos();
                if (ImGui::Selectable("##fichier", f.path == r.selected, 0, ImVec2(width, 0))) r.selected = f.path, r.row = -1;
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("%s\n%s%s", f.path.c_str(), stateName(f.state), counts.empty() ? "" : (" ·" + counts).c_str());
                ImDrawList* dl = ImGui::GetWindowDrawList();
                dl->AddText(p, ui::col(stateColor(f.state)), stateLetter(f.state));
                const float cw = ImGui::CalcTextSize(counts.c_str()).x;
                const float nameW = width - em * 1.2f - cw;
                dl->AddText(ImVec2(p.x + em * 1.1f, p.y), ImGui::GetColorU32(ImGuiCol_Text),
                            ui::fitText(f.path.substr(f.path.find_last_of('/') + 1), nameW).c_str());
                dl->AddText(ImVec2(p.x + width - cw, p.y), ui::col(pal.dim), counts.c_str());
                ImGui::PopID();
            };
            if (wide) {
                ImGui::BeginChild("##fichiers", ImVec2(em * 16, bodyH), ImGuiChildFlags_Borders);
                for (const File* f : shown) entry(*f, ImGui::GetContentRegionAvail().x);
                ImGui::EndChild();
                ImGui::SameLine();
            } else {
                ImGui::SetNextItemWidth(-FLT_MIN);
                if (ImGui::BeginCombo("##fichiers", ui::fitText(r.selected, ImGui::GetContentRegionAvail().x - em * 3).c_str())) {
                    for (const File* f : shown) entry(*f, std::max(em * 16, ImGui::GetContentRegionAvail().x));
                    ImGui::EndCombo();
                }
            }
            ImGui::BeginChild("##diff", ImVec2(0, wide ? bodyH : std::max(em * 4, bodyH - ImGui::GetFrameHeightWithSpacing())),
                              ImGuiChildFlags_Borders, ImGuiWindowFlags_HorizontalScrollbar);
            drawReviewDiff();
            ImGui::EndChild();
        }
        if (r.loaded) {
            const float y = ImGui::GetCursorPosY();
            drawReviewComments(oc);
            reviewBottom_ = ImGui::GetCursorPosY() - y;
        }
        drawReviewSend(oc);
        if (!r.sending && ImGui::Shortcut(ImGuiKey_Escape)) open = false;
    }
    ImGui::End();
    if (!open && !r.sender.running()) review_.reset();
}

void App::openReviewSend() {
    ReviewUi& r = *review_;
    const review::Repo& repo = r.loader.repo;
    const int at = indexOfConversation(r.conv);
    r.sending = true;
    r.secretsOk = false;
    r.sender = {};
    r.left.clear();
    for (const File& f : r.files)
        if (r.onlyMine && !f.touched) r.left.insert(f.path);
    if (r.message.empty() && at >= 0) r.message = util::truncateUtf8(open_[at]->session->title, 70);
    if (r.branch.empty()) r.branch = review::branchName(r.message);
    r.newBranch = repo.branch.empty() || (repo.onBase() && !repo.remote.empty());
}

void App::drawReviewSend(OpenConversation& oc) {
    ReviewUi& r = *review_;
    if (!r.sending) return;
    const char* kTitle = "Commit et envoi";
    const auto& pal = ui::palette();
    const float em = ImGui::GetFontSize();
    const review::Repo& repo = r.loader.repo;
    if (!ImGui::IsPopupOpen(kTitle)) ImGui::OpenPopup(kTitle);
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->GetWorkCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSizeConstraints(ImVec2(0, 0), ImVec2(FLT_MAX, vp->WorkSize.y - 32));
    ImGui::SetNextWindowSize(ImVec2(std::min(em * 36, vp->WorkSize.x - 32), 0));
    bool open = true;
    if (!ImGui::BeginPopupModal(kTitle, &open, ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove)) {
        if (!open && !r.sender.running()) r.sending = false;
        return;
    }
    const bool working = r.sender.running();
    ImGui::BeginDisabled(working);

    const bool github = repo.remoteUrl.find("github.com") != std::string::npos;
    const char* actions[] = {"Commit", "Commit et envoi", "Pull request"};
    if (repo.remote.empty()) r.action = 0;
    else ui::segmented("##action", &r.action, actions, github ? 3 : 2);
    if (r.action > (github ? 2 : 1)) r.action = 1;

    std::vector<File> chosen;
    if (!r.files.empty()) {
        const float rows = std::min((float)r.files.size(), 6.0f);
        ImGui::BeginChild("##choix", ImVec2(0, rows * ImGui::GetFrameHeightWithSpacing() + em * 0.6f), ImGuiChildFlags_Borders);
        for (const File& f : r.files) {
            bool in = !r.left.count(f.path);
            const std::string shown = ui::fitText(f.path, ImGui::GetContentRegionAvail().x - ImGui::GetFrameHeight() - em);
            if (ImGui::Checkbox((shown + "###" + f.path).c_str(), &in)) {
                if (in) r.left.erase(f.path);
                else r.left.insert(f.path);
                r.secretsOk = false;
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s · %s", f.path.c_str(), stateName(f.state));
            if (in) chosen.push_back(f);
        }
        ImGui::EndChild();
    }
    if (!chosen.empty()) {
        ImGui::TextUnformatted("Message du commit");
        ui::withMic("##message", 0, [&](float w) { return ImGui::InputTextMultiline("##message", &r.message, ImVec2(w, em * 3.6f)); });
    }
    if (repo.unsent > 0 && r.action > 0) {
        ImGui::PushTextWrapPos(0);
        ImGui::TextColored(pal.dim, "%s", repo.unsent > 1 ? (std::to_string(repo.unsent) + " commits déjà faits partiront aussi, sans contrôle des secrets.").c_str()
                                                         : "Un commit déjà fait partira aussi, sans contrôle des secrets.");
        ImGui::PopTextWrapPos();
    }
    if (repo.branch.empty()) r.newBranch = true;
    else ui::checkboxWrapped(("Nouvelle branche, à partir de " + repo.branch).c_str(), &r.newBranch);
    if (r.newBranch) {
        ImGui::SetNextItemWidth(-FLT_MIN);
        ImGui::InputTextWithHint("##branche", "Nom de la branche", &r.branch);
    }
    if (r.action == 2) {
        ImGui::TextUnformatted("Titre et description de la pull request");
        ImGui::SetNextItemWidth(-FLT_MIN);
        ImGui::InputTextWithHint("##titrepr", util::firstLine(r.message, 80).c_str(), &r.title);
        ui::withMic("##corps", 0, [&](float w) { return ImGui::InputTextMultiline("##corps", &r.body, ImVec2(w, em * 4)); });
        ui::checkboxWrapped("Brouillon", &r.prDraft, "La pull request est ouverte sans demander de relecture.");
    }

    const std::string target = r.newBranch ? util::trim(r.branch) : repo.branch;
    std::string blocked;
    if (chosen.empty() && (r.action == 0 || repo.unsent == 0) && r.action != 2) blocked = "Aucun fichier choisi.";
    else if (!chosen.empty() && util::trim(r.message).empty()) blocked = "Le message du commit est vide.";
    else if (target.empty()) blocked = "La branche n'a pas de nom.";
    else if (r.action == 2 && target == repo.base) blocked = "Une pull request part d'une autre branche que " + repo.base + ".";
    else if (r.action == 2 && util::trim(r.title).empty() && util::trim(r.message).empty()) blocked = "La pull request n'a pas de titre.";
    else blocked = conversationActionBlocked(oc);
    for (claude::OrchRun* run : orchRuns_.all())
        if (blocked.empty() && run->active() && claude::workspacesConflict(orchProjectDir(*run), repo.root))
            blocked = "Une orchestration travaille dans ce dépôt.";

    const std::vector<std::string> secrets = review::secretWarnings(chosen);
    if (!secrets.empty()) {
        ImGui::PushTextWrapPos(0);
        ImGui::TextColored(pal.err, "Secrets possibles dans ces fichiers :");
        for (size_t i = 0; i < secrets.size() && i < 5; ++i) ImGui::TextUnformatted(secrets[i].c_str());
        if (secrets.size() > 5) ImGui::Text("et %d autres", (int)secrets.size() - 5);
        ImGui::PopTextWrapPos();
        ui::checkboxWrapped("Continuer quand même", &r.secretsOk);
        if (!r.secretsOk && blocked.empty()) blocked = "Vérifiez d'abord les secrets signalés.";
    }
    if (r.action > 0) {
        ImGui::PushTextWrapPos(0);
        ImGui::TextColored(pal.dim, "Vers %s, branche %s.", repo.remoteUrl.c_str(), target.c_str());
        ImGui::PopTextWrapPos();
    }
    ImGui::EndDisabled();
    if (working) {
        ui::spinner((float)now_, pal.accent);
        ImGui::SameLine();
        ImGui::TextUnformatted(r.sender.what().c_str());
    } else if (!r.sender.error.empty()) {
        ImGui::PushTextWrapPos(0);
        if (r.sender.committed) ImGui::TextUnformatted(r.sender.pushed ? "Le commit est fait et envoyé." : "Le commit est fait.");
        ImGui::TextColored(pal.err, "%s", r.sender.error.c_str());
        if (!r.sender.detail.empty()) ui::plainText(util::truncateUtf8(r.sender.detail, 600), pal.dim);
        ImGui::PopTextWrapPos();
    }
    const char* go = r.action == 0 ? "Faire le commit" : r.action == 1 ? "Envoyer" : "Ouvrir la pull request";
    const float width = ui::buttonWidth("Annuler") + ui::buttonWidth(go) + ImGui::GetStyle().ItemSpacing.x;
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, ImGui::GetContentRegionAvail().x - width));
    ImGui::BeginDisabled(working);
    if (ImGui::Button("Annuler") || (!working && ImGui::IsKeyPressed(ImGuiKey_Escape))) r.sending = false;
    ImGui::EndDisabled();
    ui::sameLineIfFits(ui::buttonWidth(go));
    ImGui::BeginDisabled(working || !blocked.empty() || r.loader.running() || optPanel_ == "relecture:envoi");
    ui::pushAccentButton();
    if (ui::fitButton(go)) {
        review::SendRequest q;
        for (const File& f : chosen) {
            q.paths.push_back(f.path);
            if (!f.oldPath.empty()) q.paths.push_back(f.oldPath);
        }
        q.all = chosen.size() == r.files.size();
        q.message = util::trim(r.message);
        if (r.newBranch) q.newBranch = target;
        q.push = r.action > 0;
        q.pullRequest = r.action == 2;
        q.draft = r.prDraft;
        q.title = util::trim(r.title).empty() ? util::firstLine(q.message, 200) : util::trim(r.title);
        q.body = util::trim(r.body);
        r.sender.start(repo, q);
    }
    ui::popAccentButton();
    ImGui::EndDisabled();
    if (!blocked.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", blocked.c_str());
    if (!r.sending || (!open && !working)) {
        r.sending = false;
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

// Fichiers modifiés par la conversation (puce de l'en-tête) : seules les entrées nouvelles sont lues.
int App::touchedCount(OpenConversation& oc) {
    const auto& s = *oc.session;
    if (oc.touchedAt > s.entries.size()) oc.touchedAt = 0, oc.touched.clear();
    const bool busy = s.state == claude::SessionState::Busy;
    size_t from = oc.touchedAt;
    while (oc.touchedAt < s.entries.size()) {
        const claude::Entry& e = s.entries[oc.touchedAt];
        if (e.kind == claude::EntryKind::ToolUse && !e.toolDone && busy) break;  // son résultat dira s'il a réussi
        ++oc.touchedAt;
    }
    if (from < oc.touchedAt) {
        const std::vector<claude::Entry> fresh(s.entries.begin() + (std::ptrdiff_t)from, s.entries.begin() + (std::ptrdiff_t)oc.touchedAt);
        for (std::string& p : review::touchedPaths(fresh, s.cwd)) oc.touched.insert(std::move(p));
    }
    return (int)oc.touched.size();
}

}  // namespace app
