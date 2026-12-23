// Interface « une chose à la fois » : un choix ou un contenu par écran, grands caractères, tout au clavier.
#include <algorithm>
#include <string>
#include <vector>

#include <imgui.h>
#include <imgui_internal.h>
#include <imgui_stdlib.h>

#include "app/App.h"
#include "claude/Models.h"
#include "ui/StepUi.h"
#include "ui/Theme.h"

namespace app {
using step::Choice;
using step::drawChoices;
using step::drawList;

namespace {

// Corps des lettres, en pixels à l'écran.
constexpr float kText = 26.0f;   // texte des écrans
constexpr float kRead = 30.0f;   // discussion : ses petites mentions (0,8 ×) restent à 24
constexpr float kSmall = 24.0f;  // pied d'écran et notifications : plancher
constexpr float kTitle = 38.0f;

ImVec4 rgbColor(ui::Rgb c) { return ImVec4(c.r / 255.0f, c.g / 255.0f, c.b / 255.0f, 1.0f); }

int pressedDigit() {
    for (int d = 1; d <= 9; ++d)
        if (ImGui::IsKeyPressed((ImGuiKey)(ImGuiKey_1 + d - 1), false) ||
            ImGui::IsKeyPressed((ImGuiKey)(ImGuiKey_Keypad1 + d - 1), false))
            return d;
    return 0;
}

}  // namespace

namespace step {

float textSize(ImFont* font, float em) {
    // La taille d'ImGui est une hauteur de ligne, propre à chaque police : on part de la capitale mesurée
    // (0,716 corps en Arial, à peu près autant ailleurs).
    const ImFontGlyph* h = font->GetFontBaked(100.0f)->FindGlyph('H');
    const float cap = h ? std::clamp((h->Y1 - h->Y0) / 100.0f, 0.5f, 0.75f) : 0.64f;
    return ui::fontPx(em * 0.716f / cap / std::min(1.0f, ImGui::GetStyle().FontScaleMain));
}

int drawChoices(const std::vector<Choice>& choices, bool& focus, bool row) {
    const auto& t = ui::themeRgb();
    const float fs = ImGui::GetFontSize();
    const ImGuiIO& io = ImGui::GetIO();
    std::vector<int> numbers;
    for (const auto& c : choices) numbers.push_back(c.num);
    int chosen = stepDigit(pressedDigit(), io.WantTextInput, io.KeyCtrl || io.KeyAlt || io.KeySuper,
                           ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup), numbers);
    const float avail = ImGui::GetContentRegionAvail().x, gap = ImGui::GetStyle().ItemSpacing.x;
    std::vector<float> widths;
    for (const auto& c : choices) widths.push_back(fs * 2.8f + ImGui::CalcTextSize(c.label.c_str()).x);
    const float spare = stepRowSpare(widths, avail, gap);
    row = row && spare >= 0;
    ImGui::PushStyleColor(ImGuiCol_Button, rgbColor(t.button));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, rgbColor(t.user));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, rgbColor(t.user));
    for (size_t i = 0; i < choices.size(); ++i) {
        const auto& c = choices[i];
        ImGui::PushID(c.num);
        const float width = row ? widths[i] + spare / choices.size() : avail;
        const bool two = !row && !c.detail.empty();
        const float height = std::max(48.0f, two ? fs * 2.6f : fs * 1.9f);
        if (focus) {
            ImGui::SetKeyboardFocusHere();
            ImGui::SetNavCursorVisible(true);
            focus = false;
        }
        if (row && i) ImGui::SameLine();
        if (c.muted) ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
        if (ImGui::Button("##choix", ImVec2(width, height))) chosen = c.num;
        if (c.muted) ImGui::PopStyleColor();
        const ImVec2 a = ImGui::GetItemRectMin();
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const float left = a.x + fs * 2.0f, room = width - fs * 2.4f;
        const float top = a.y + (height - fs * (two ? 2.1f : 1.0f)) * 0.5f;
        const ImU32 ink = c.muted ? ImGui::GetColorU32(ui::palette().dim) : ui::col(rgbColor(t.text));
        dl->AddText(ImVec2(a.x + fs * 0.7f, top), ink, std::to_string(c.num).c_str());
        dl->AddText(ImVec2(left, top), ink, ui::fitText(c.label, room).c_str());
        if (two) dl->AddText(ImVec2(left, top + fs * 1.1f), ink, ui::fitText(c.detail, room).c_str());
        ImGui::PopID();
        if (!row) ImGui::Dummy(ImVec2(0, 2));
    }
    ImGui::PopStyleColor(3);
    return chosen;
}

int drawList(const std::vector<Choice>& all, StepState& st) {
    const int total = (int)all.size();
    const int first = stepPageFirst(total, st.page), size = stepPageSize(total, st.page);
    std::vector<Choice> shown(all.begin() + first, all.begin() + first + size);
    for (int i = 0; i < size; ++i) shown[i].num = i + 1;
    if (stepPageCount(total) > 1)
        shown.push_back({9, "Page suivante (" + std::to_string(st.page % stepPageCount(total) + 1) + " sur " +
                                std::to_string(stepPageCount(total)) + ")"});
    const int n = drawChoices(shown, st.focus);
    if (!n) return -1;
    if (stepPageCount(total) > 1 && n == 9) {
        st.page = (st.page + 1) % stepPageCount(total), st.focus = true;
        return -1;
    }
    return first + n - 1;
}

void title(ImFont* bold, const char* text) {
    ImGui::PushFont(bold, textSize(bold, kTitle));
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextUnformatted(text);
    ImGui::PopTextWrapPos();
    ImGui::PopFont();
    ImGui::Dummy(ImVec2(0, 8));
}

void paragraph(const std::string& text, bool dim) {
    if (dim) ImGui::PushStyleColor(ImGuiCol_Text, ui::palette().dim);
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextUnformatted(text.c_str());
    ImGui::PopTextWrapPos();
    if (dim) ImGui::PopStyleColor();
    ImGui::Dummy(ImVec2(0, 4));
}

}  // namespace step

// Au lancement : `--panel etape:<écran>` ouvre le mode sans toucher aux réglages ; sans `--panel`, le réglage décide ;
// toute autre valeur de `--panel` ouvre l'interface complète.
void App::openStepPanel() {
    static constexpr std::pair<const char*, StepScreen> kPanels[] = {
        {"accueil", StepScreen::Home},     {"projet", StepScreen::Project},   {"ecrire", StepScreen::Write},
        {"lecture", StepScreen::Read},     {"options", StepScreen::Options},  {"modele", StepScreen::Model},
        {"aide", StepScreen::Help},        {"repondre", StepScreen::Answer},  {"confier", StepScreen::GiveProject},
        {"retrouver", StepScreen::Results}, {"regler", StepScreen::Settings}};
    const bool panel = optPanel_.rfind("etape:", 0) == 0;
    step_.on = panel || (optPanel_.empty() && settings_.simpleMode);
    if (!step_.on) return;
    if (!panel) {
        if (!optSend_.empty()) step_.push(StepScreen::Read), step_.adopt = true;
        return;
    }
    for (const auto& [name, screen] : kPanels) {
        if (optPanel_.substr(6) != name) continue;
        if (screen == StepScreen::Write || screen == StepScreen::Read || screen == StepScreen::Options ||
            screen == StepScreen::Model) {
            if (!newConversation(nullptr, optCwd_)) return;
            step_.adopt = true;
        }
        if (screen != StepScreen::Home) step_.push(screen);
    }
}

// Effet immédiat, réglage enregistré ; la discussion ouverte suit d'une interface à l'autre.
void App::setSimpleMode(bool on) {
    settings_.simpleMode = on;
    settings_.save(settingsPath_);
    step_ = StepState{};
    step_.on = step_.adopt = on;
    if (on) {
        showConfig_ = showShortcuts_ = false;
    } else {
        selectTab_ = active_;
        page_ = 0;
    }
}

// Page complète ouverte depuis les écrans (réglages, fonctions non reprises) : Échap ramène.
void App::leaveStepPage(int page) {
    step_.away = true;
    page_ = page;
    toast("Page complète. Échap : revenir à l'accueil.");
}

bool App::stepPageShown() {
    if (!step_.on) return false;
    // ImGui ferme la fenêtre surgissante dès le début de l'image : c'est l'état précédent qui compte.
    const bool popupWas = step_.popup;
    step_.popup = ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup);
    if (step_.away && !ImGui::GetIO().WantTextInput && !popupWas && !step_.popup &&
        ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
        step_.away = false, step_.focus = true, step_.returned = true;
        showConfig_ = false;
        galleryConv_.clear();
        return true;
    }
    return !step_.away;
}

void App::drawStepPage() {
    StepState& st = step_;
    auto find = [&](const std::string& id) -> int {
        for (int i = 0; i < (int)open_.size(); ++i)
            if (open_[i]->session->localId == id) return i;
        return -1;
    };
    if (st.adopt) {
        const int i = selectTab_ >= 0 && selectTab_ < (int)open_.size() ? selectTab_ : active_;
        if (i >= 0 && i < (int)open_.size()) st.conv = open_[i]->session->localId;
        st.adopt = false;
    }
    int index = find(st.conv);
    if (index < 0 && (st.screen() == StepScreen::Read || st.screen() == StepScreen::Write ||
                      st.screen() == StepScreen::Options || st.screen() == StepScreen::Model))
        st.stack = {StepScreen::Home}, st.changed();
    OpenConversation* oc = index >= 0 ? open_[index].get() : nullptr;
    if (oc) active_ = index;

    const bool popup = ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup);
    // Lu avant tout champ : ImGui remettrait le texte à sa valeur de départ.
    const bool returned = st.returned;
    st.returned = false;
    if (!popup && !returned && ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
        st.back();
        ImGui::ClearActiveID();
        return;
    }
    if (!popup && ImGui::IsKeyPressed(ImGuiKey_F1, false) && st.screen() != StepScreen::Help) {
        st.push(StepScreen::Help);
        ImGui::ClearActiveID();
        return;
    }

    const auto& pal = ui::palette();
    const bool reading = st.screen() == StepScreen::Read;
    const float oldBase = ImGui::GetStyle().FontSizeBase;
    const float textPx = step::textSize(fontUi, kText), smallPx = step::textSize(fontUi, kSmall);
    const float bodyPx = reading ? step::textSize(fontUi, kRead) : textPx;
    ImGui::GetStyle().FontSizeBase = bodyPx;
    ImGui::PushFont(fontUi, bodyPx);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(14, 10));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 8.0f);

    const float avail = ImGui::GetContentRegionAvail().x;
    const float width = std::min(avail - 32.0f, reading ? 1100.0f : 760.0f);
    const float left = (avail - width) * 0.5f + ImGui::GetCursorPosX();
    const float footer = st.footerH;
    st.width = width;

    ImGui::SetCursorPosX(left);
    // La notification a sa bande réservée entre l'écran et le pied : elle ne recouvre ni titre ni choix.
    // Hauteur calculée d'après le texte, avant de dessiner : la bande est juste dès la première image.
    st.toastH = 0;
    if (!toasts_.empty()) {
        const ImVec2 pad = ImGui::GetStyle().WindowPadding;
        ImGui::PushFont(fontUi, smallPx);
        st.toastH = ImGui::CalcTextSize(toasts_.back().text.c_str(), nullptr, false, width - 2 * pad.x).y + 2 * pad.y + 12;
        ImGui::PopFont();
    }
    ImGui::BeginChild("##step", ImVec2(width, -(footer + st.toastH)), ImGuiChildFlags_NavFlattened);
    if (st.scrollTop) ImGui::SetScrollY(0), st.scrollTop = false;
    if (!reading && !ImGui::GetIO().WantTextInput) {
        const float by = ImGui::GetWindowHeight() * 0.8f;
        if (ImGui::IsKeyPressed(ImGuiKey_PageDown)) ImGui::SetScrollY(ImGui::GetScrollY() + by);
        if (ImGui::IsKeyPressed(ImGuiKey_PageUp)) ImGui::SetScrollY(ImGui::GetScrollY() - by);
    }
    // Écrans courts : vers le tiers supérieur, d'après la hauteur mesurée à l'image précédente.
    if (!reading) ImGui::Dummy(ImVec2(0, stepTopMargin(ImGui::GetContentRegionAvail().y, st.height)));
    const float top = ImGui::GetCursorPosY();
    auto title = [&](const char* text) { step::title(fontBold, text); };
    auto note = [&](const std::string& text) { step::paragraph(text, true); };
    std::string keys = "Échap : retour     Chiffre : choisir     Entrée : valider     F1 : aide";

    switch (st.screen()) {
    case StepScreen::Home: {
        const int waiting = (int)dashRequests().size();
        title("Que voulez-vous faire ?");
        const std::string pending = !waiting ? std::string("rien n'attend")
                                    : std::to_string(waiting) + (waiting > 1 ? " demandes" : " demande");
        const std::vector<Choice> c{{1, "Discuter avec Claude"},
                                    {2, "Confier un travail"},
                                    {3, "Répondre · " + pending, {}, !waiting},
                                    {4, "Retrouver un résultat"},
                                    {5, "Régler"}};
        switch (drawChoices(c, st.focus)) {
        case 1:
            if (!oc) {
                st.push(StepScreen::Project);
            } else {
                st.push(oc->session->entries.empty() ? StepScreen::Write : StepScreen::Read);
            }
            break;
        case 2: st.push(StepScreen::GiveProject); break;
        case 3: st.push(StepScreen::Answer); break;
        case 4: st.push(StepScreen::Results); break;
        case 5: st.push(StepScreen::Settings); break;
        }
        break;
    }
    case StepScreen::Project: {
        title("Dans quel projet ?");
        std::vector<Choice> c{{0, "Sans projet", ""}};
        std::vector<ws::Folder*> folders{nullptr};
        for (auto& p : workspace_.projects()) {
            c.push_back({0, p->displayPath(), ""});
            folders.push_back(p.get());
        }
        const int i = drawList(c, st);
        if (i >= 0)
            if (OpenConversation* made = newConversation(folders[i])) {
                st.conv = made->session->localId;
                st.replace(StepScreen::Write);
            }
        break;
    }
    case StepScreen::Write: {
        title("Votre message");
        ws::Folder* f = folderOf(*oc);
        note(f ? "Projet : " + f->displayPath() : std::string("Sans projet"));
        if (st.focus) ImGui::SetKeyboardFocusHere(), st.focus = false;
        const bool enter = ImGui::InputTextMultiline(
            "##message", &oc->draft, ImVec2(-1, ImGui::GetFontSize() * 7),
            ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CtrlEnterForNewLine | ImGuiInputTextFlags_WordWrap);
        ImGui::Dummy(ImVec2(0, 8));
        ui::pushAccentButton();
        const bool click = ImGui::Button("Envoyer", ImVec2(-1, std::max(48.0f, ImGui::GetFontSize() * 1.9f)));
        ui::popAccentButton();
        if ((enter || click) && !oc->draft.empty()) {
            sendDraft(*oc);
            if (oc->draft.empty()) oc->scrollToBottom = true, st.replace(StepScreen::Read);
        }
        keys = "Échap : retour     Entrée : envoyer     Ctrl+Entrée : à la ligne     F1 : aide";
        break;
    }
    case StepScreen::Read: {
        const bool busy = oc->session->state == claude::SessionState::Busy || oc->session->state == claude::SessionState::Starting;
        std::vector<Choice> c{{1, "Écrire"}, {2, "Options"}, {3, "Nouvelle discussion"}};
        if (busy) c.push_back({4, "Interrompre"});
        ws::Folder* f = folderOf(*oc);
        ImGui::PushFont(fontUi, smallPx);
        ImGui::TextColored(pal.dim, "%s", ui::fitText((f ? f->displayPath() : std::string("Sans projet")) + " · " +
                                                          claude::modelDisplayName(oc->session->config.model),
                                                      ImGui::GetContentRegionAvail().x).c_str());
        ImGui::PopFont();
        // Une ligne de choix si tout y tient, sinon l'un sous l'autre.
        ImGui::PushFont(fontUi, textPx);
        std::vector<float> widths;
        for (auto& x : c) widths.push_back(ImGui::GetFontSize() * 2.8f + ImGui::CalcTextSize(x.label.c_str()).x);
        const bool row = stepRowSpare(widths, ImGui::GetContentRegionAvail().x, ImGui::GetStyle().ItemSpacing.x) >= 0;
        const float line = std::max(48.0f, ImGui::GetFontSize() * 1.9f) + 2 + ImGui::GetStyle().ItemSpacing.y * 2;
        ImGui::PopFont();
        ImGui::BeginChild("##fil", ImVec2(0, -(line * (row ? 1 : (float)c.size()))), ImGuiChildFlags_NavFlattened);
        ImGui::PushID(oc->session->localId.c_str());
        drawConversation(*oc, true);
        ImGui::PopID();
        ImGui::EndChild();
        ImGui::PushFont(fontUi, textPx);
        const int picked = drawChoices(c, st.focus, true);
        ImGui::PopFont();
        switch (picked) {
        case 1: st.push(StepScreen::Write); break;
        case 2: st.push(StepScreen::Options); break;
        case 3: st.push(StepScreen::Project); break;
        case 4: oc->session->interrupt(); break;
        }
        keys = "Échap : retour     Chiffre : choisir     Page ↑ ↓ : défiler     F1 : aide";
        break;
    }
    case StepScreen::Options: {
        title("Options");
        const std::vector<Choice> c{{1, "Modèle", claude::modelDisplayName(oc->session->config.model)},
                                    {2, "Toutes les fonctions", "La page complète de la discussion"}};
        switch (drawChoices(c, st.focus)) {
        case 1: st.push(StepScreen::Model); break;
        case 2: leaveStepPage(0); break;
        }
        break;
    }
    case StepScreen::Model: {
        title("Quel modèle ?");
        const auto& families = claude::modelFamilies();
        const auto* current = claude::findModelFamily(oc->session->config.model);
        std::vector<Choice> c;
        for (const auto& f : families)
            c.push_back({0, claude::familyLabel(f) + (current == &f ? "  (actuel)" : ""), f.tagline});
        const int i = drawList(c, st);
        if (i >= 0) {
            oc->session->setModel(families[i].alias);
            st.back(), st.back();  // retour à la discussion
        }
        break;
    }
    case StepScreen::Settings: {
        title("Régler");
        const std::vector<Choice> c{{1, "Revenir à l'interface complète", "Quitte le mode simplifié"},
                                    {2, "Ouvrir les réglages", "La page Configuration ; Échap ramène ici"}};
        switch (drawChoices(c, st.focus)) {
        case 1: setSimpleMode(false); break;
        case 2:
            leaveStepPage(0);
            showConfig_ = true, configTab_ = 0;
            break;
        }
        break;
    }
    case StepScreen::Help:
        title("Aide");
        for (const char* line : {"Chaque écran pose une seule question.", "1 à 9 : choisir la réponse portant ce numéro.",
                                 "Flèches ou Tab : passer d'une réponse à l'autre.", "Entrée : valider.",
                                 "Échap : revenir à l'écran précédent.",
                                 "Pendant que vous écrivez, les chiffres sont du texte.",
                                 "Page ↑ ↓ : faire défiler.",
                                 "Quitter ce mode : Accueil, 5 Régler, 1 Revenir à l'interface complète."})
            note(line);
        if (drawChoices({{1, "Revenir", ""}}, st.focus)) st.back();
        break;
    case StepScreen::Answer: drawStepAnswer(keys); break;
    case StepScreen::Reply: drawStepReply(keys); break;
    case StepScreen::GiveProject:
    case StepScreen::GiveGoal:
    case StepScreen::GiveRecap: drawStepGive(keys); break;
    case StepScreen::GiveDone:
        title("Le travail est lancé");
        note("Ses questions arriveront dans « Répondre ».");
        if (drawChoices({{1, "Revenir à l'accueil"}}, st.focus)) st.back();
        break;
    case StepScreen::Results: drawStepResults(); break;
    }
    st.height = ImGui::GetCursorPosY() - top;
    if (!reading && st.overflow) keys += "     Page ↑ ↓ : défiler";
    st.overflow = ImGui::GetScrollMaxY() > 0;
    ImGui::EndChild();

    ImGui::PushFont(fontUi, smallPx);
    ImGui::SetCursorPos(ImVec2(left, ImGui::GetWindowHeight() - footer));  // mesuré à l'image précédente
    const ImVec2 line = ImGui::GetCursorScreenPos();
    st.footerTop = line.y - st.toastH;
    ImGui::GetWindowDrawList()->AddLine(line, ImVec2(line.x + width, line.y), ImGui::GetColorU32(ImGuiCol_Separator));
    ImGui::Dummy(ImVec2(0, 4));
    ImGui::SetCursorPosX(left);
    ImGui::PushStyleColor(ImGuiCol_Text, pal.dim);
    ImGui::PushTextWrapPos(left + width);  // à la ligne plutôt que coupé
    ImGui::TextUnformatted(keys.c_str());
    ImGui::PopTextWrapPos();
    ImGui::PopStyleColor();
    st.footerH = ImGui::GetCursorScreenPos().y - line.y + 6;
    ImGui::PopFont();

    ImGui::PopStyleVar(2);
    ImGui::PopFont();
    ImGui::GetStyle().FontSizeBase = oldBase;
}

}  // namespace app
