#include "ui/Dictation.h"

#include <imgui.h>
#include <imgui_internal.h>

#include "util/Shortcuts.h"
#include "ui/Anim.h"
#include "ui/Icons.h"
#include "ui/Theme.h"
#include "util/Strings.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(__APPLE__)
#include <objc/message.h>
#include <objc/runtime.h>
#endif

namespace ui {

namespace {

ImGuiID focusField = 0;     // champ à activer à la prochaine image (bouton micro cliqué)
bool pending = false;       // dictée demandée, en attente du clavier
int readyFrames = 0;        // images écoulées avec un champ actif
double askedAt = -1;
std::string composition, simulated;
bool simulateClick = false;

bool startSystemDictation() {
#ifdef _WIN32
    INPUT in[4] = {};
    const WORD keys[4] = {VK_LWIN, 'H', 'H', VK_LWIN};
    for (int i = 0; i < 4; ++i) {
        in[i].type = INPUT_KEYBOARD;
        in[i].ki.wVk = keys[i];
        if (i >= 2) in[i].ki.dwFlags = KEYEVENTF_KEYUP;
    }
    return SendInput(4, in, sizeof(INPUT)) == 4;
#elif defined(__APPLE__)
    // [NSApp startDictation:nil] : l'action du menu Édition › Démarrer la dictée, sur le champ actif.
    using Get = id (*)(Class, SEL);
    using Responds = BOOL (*)(id, SEL, SEL);
    using Action = void (*)(id, SEL, id);
    Class cls = objc_getClass("NSApplication");
    if (!cls) return false;
    id app = reinterpret_cast<Get>(objc_msgSend)(cls, sel_registerName("sharedApplication"));
    SEL start = sel_registerName("startDictation:");
    if (!app || !reinterpret_cast<Responds>(objc_msgSend)(app, sel_registerName("respondsToSelector:"), start)) return false;
    reinterpret_cast<Action>(objc_msgSend)(app, start, nullptr);
    return true;
#else
    return false;
#endif
}

}  // namespace

bool dictationAvailable() {
#if defined(_WIN32) || defined(__APPLE__)
    return true;
#else
    return false;
#endif
}

std::string dictationHelp() {
#ifdef __APPLE__
    return util::shortcutText("Dicter (Ctrl+Maj+M)\nOuvre la dictée de macOS : parlez, le texte s'écrit ici. Échap pour l'arrêter.");
#else
    return "Dicter (Ctrl+Maj+M)\nOuvre la saisie vocale de Windows (Win+H) : parlez, le texte s'écrit ici.";
#endif
}

bool withMic(const char* id, float width, const std::function<bool(float)>& field) {
    if (width <= 0) width = ImGui::GetContentRegionAvail().x;
    if (!dictationAvailable()) return field(width);
    const ImGuiID fid = ImGui::GetID(id);
    const float b = ImGui::GetFrameHeight(), gap = 2.0f;
    ImGui::BeginGroup();
    if (focusField == fid) {
        ImGui::SetKeyboardFocusHere();
        focusField = 0;
        requestDictation();
    }
    const bool result = field(std::max(b * 2, width - b - gap));
    ImGui::SameLine(0, gap);
    ImGui::PushID(id);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    if (ImGui::InvisibleButton("##mic", ImVec2(b, b)) || (simulateClick && ImGui::GetFrameCount() > 30)) focusField = fid, simulateClick = false;
    const bool hov = ImGui::IsItemHovered();
    if (hov) ImGui::SetTooltip("%s", dictationHelp().c_str());
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (hov) dl->AddRectFilled(p, ImVec2(p.x + b, p.y + b), ImGui::GetColorU32(ImGuiCol_FrameBgHovered), ImGui::GetStyle().FrameRounding);
    const float s = b * 0.6f;
    drawIcon(dl, Icon::Mic, ImVec2(p.x + (b - s) * 0.5f, p.y + (b - s) * 0.5f), s,
             ImGui::GetColorU32(hov ? ImGuiCol_Text : ImGuiCol_TextDisabled));
    ImGui::PopID();
    ImGui::EndGroup();
    return result;
}

void requestDictation() {
    pending = true;
    readyFrames = 0;
    askedAt = -1;
}

void setComposition(const char* text) { composition = text ? text : ""; }

void simulateDictation(const std::string& text, bool clickFirst) {
    simulated = text;
    simulateClick = clickFirst;
}

bool tickDictation(double now) {
    ImGuiContext& g = *ImGui::GetCurrentContext();
    ImGuiIO& io = ImGui::GetIO();
    if (!io.WantTextInput) composition.clear();
    // Un seul caractère : touche morte (^, ¨), rien à montrer.
    if (composition.size() > 2) {
        const ImVec2 at(g.PlatformImeData.InputPos.x, g.PlatformImeData.InputPos.y + g.PlatformImeData.InputLineHeight + 4);
        const float wrap = ImGui::GetFontSize() * 24;
        const ImVec2 sz = ImGui::CalcTextSize(composition.c_str(), nullptr, false, wrap);
        const ImVec2 lim = ImGui::GetMainViewport()->Size;
        const ImVec2 p(std::max(4.0f, std::min(at.x, lim.x - sz.x - 12)), std::min(at.y, lim.y - sz.y - 12));
        ImDrawList* dl = ImGui::GetForegroundDrawList();
        dl->AddRectFilled(ImVec2(p.x - 6, p.y - 4), ImVec2(p.x + sz.x + 6, p.y + sz.y + 4), ImGui::GetColorU32(ImGuiCol_PopupBg), 5);
        dl->AddRect(ImVec2(p.x - 6, p.y - 4), ImVec2(p.x + sz.x + 6, p.y + sz.y + 4), ImGui::GetColorU32(ImGuiCol_Border), 5);
        dl->AddText(ImGui::GetFont(), ImGui::GetFontSize(), p, ImGui::GetColorU32(ImGuiCol_TextDisabled), composition.c_str(), nullptr, wrap);
    }
    if (pending || focusField || simulateClick) anim::markBusy();  // au repos, l'interface ne se redessine presque plus
    if (!pending) return true;
    if (askedAt < 0) askedAt = now;
    // Le champ doit avoir reçu le clavier côté système aussi (SDL_StartTextInput part à la fin de l'image), et les touches
    // du raccourci être relâchées : sous Windows, Ctrl+Maj encore enfoncées changeraient Win+H en autre chose.
    const bool ready = io.WantTextInput && g.ActiveId && !io.KeyCtrl && !io.KeyShift && !io.KeyAlt && !io.KeySuper;
    readyFrames = ready ? readyFrames + 1 : 0;
    if (readyFrames >= 3) {
        pending = false;
        // Activé par programme, un champ d'une ligne se sélectionne en entier : la dictée effacerait son contenu.
        if (ImGuiInputTextState* st = ImGui::GetInputTextState(g.ActiveId); st && st->HasSelection()) st->ClearSelection();
        if (!simulated.empty()) {
            io.AddInputCharactersUTF8(simulated.c_str());
            return true;
        }
        return startSystemDictation();
    }
    if (now - askedAt > 4.0) return pending = false;
    return true;
}

}  // namespace ui
