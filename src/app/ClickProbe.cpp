#include "app/ClickProbe.h"

#include <algorithm>
#include <deque>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include <imgui.h>
#include <imgui_internal.h>

namespace app::probe {

namespace {
std::string capturePath;
}
void requestCapture(const std::string& path) { capturePath = path; }
std::string takeCapture() { return std::exchange(capturePath, {}); }

#ifdef IMGUI_ENABLE_TEST_ENGINE

namespace {

struct Item {
    ImGuiID id = 0;
    ImRect rect, clip;
    ImGuiWindow* window = nullptr;
    ImGuiItemFlags flags = 0;
    std::string label;
};

ImGuiContext* context = nullptr;
ImGuiContext* watching = nullptr;  // éléments retenus seulement (ni clics ni clavier)
std::vector<Item> items;  // l'image en cours, puis la dernière image complète une fois rendue
std::deque<std::function<void(ImGuiIO&)>> pending;  // un lot d'événements par image
int frames = 0, phase = 0, phaseFrame = 0;
std::string lastError;

void add(ImGuiContext& g, ImGuiID id, const ImRect& bb, ImGuiItemFlags flags) {
    ImGuiWindow* w = g.CurrentWindow;
    if (w) items.push_back({id, bb, w->ClipRect, w, flags, {}});
}

bool matches(const std::string& label, const std::string& wanted) {
    std::string shown = label;
    if (wanted.rfind("##", 0) != 0) shown = shown.substr(0, shown.find("##"));
    if (!wanted.empty() && wanted.back() == '*') return shown.rfind(wanted.substr(0, wanted.size() - 1), 0) == 0;
    return shown == wanted;
}

const Item* find(const Target& t) {
    int n = 0;
    for (const Item& i : items) {
        if (i.label.empty() || !i.window->WasActive || i.window->Hidden || !matches(i.label, t.label)) continue;
        if (!t.window.empty() && std::string(i.window->Name).find(t.window) == std::string::npos) continue;
        if (++n >= t.rank) return &i;
    }
    return nullptr;
}

// Partie réellement visible d'un élément : ce que la fenêtre ne coupe pas.
bool visiblePart(const Item& i, ImRect& out) {
    out = i.rect;
    out.ClipWithFull(i.clip);
    const ImVec2 size = ImGui::GetIO().DisplaySize;
    out.ClipWithFull(ImRect(0, 0, size.x, size.y));
    return out.GetWidth() >= 1.0f && out.GetHeight() >= 1.0f;
}

std::string shortName(const ImGuiWindow* w) {
    std::string n = w ? w->Name : "rien";
    return n.substr(0, n.find('/'));
}

std::string quoted(const Target& t) { return "« " + t.label + " »"; }

void step(int to) { phase = to, phaseFrame = frames; }
bool settled(int n = 3) { return frames - phaseFrame >= n; }

Result fail(const std::string& why) { return {true, why}; }

// Échec peut-être passager (élément pas encore là, bouton grisé un instant) : on retente jusqu'au délai.
Result retry(const std::string& why, bool timedOut) {
    lastError = why;
    step(0);
    return {timedOut, why};
}

ImGuiKey keyNamed(const std::string& n) {
    if (n.size() == 1 && n[0] >= 'A' && n[0] <= 'Z') return (ImGuiKey)(ImGuiKey_A + (n[0] - 'A'));
    if (n.size() == 1 && n[0] >= '0' && n[0] <= '9') return (ImGuiKey)(ImGuiKey_0 + (n[0] - '0'));
    for (int k = ImGuiKey_NamedKey_BEGIN; k < ImGuiKey_NamedKey_END; ++k)
        if (n == ImGui::GetKeyName((ImGuiKey)k)) return (ImGuiKey)k;
    return ImGuiKey_None;
}

}  // namespace

void name(const char* label) {
    ImGuiContext& g = *ImGui::GetCurrentContext();
    if (&g != context) return;
    add(g, g.LastItemData.ID, g.LastItemData.Rect, g.LastItemData.ItemFlags);
    if (!items.empty()) items.back().label = label;
}

void enable() {
    if (context) return;
    context = ImGui::GetCurrentContext();
    context->TestEngineHookItems = true;
    pending.push_back([](ImGuiIO& io) { io.AddFocusEvent(true); });
}

bool enabled() { return context != nullptr; }

void watchItems() {
    if (context || watching) return;
    watching = ImGui::GetCurrentContext();
    watching->TestEngineHookItems = true;
}

std::string widest(const ImGuiWindow* window, float limit, float& y) {
    const Item* best = nullptr;
    for (const Item& i : items)
        if (i.window == window && !i.label.empty() && i.rect.Max.x > limit && (!best || i.rect.Max.x > best->rect.Max.x))
            best = &i;
    if (!best) return {};
    y = best->rect.Min.y;
    return best->label;
}

void feed() {
    if (watching && ImGui::GetCurrentContext() == watching) items.clear();
    if (!context || ImGui::GetCurrentContext() != context) return;
    ++frames;
    items.clear();
    context->InputEventsQueue.resize(0);  // ce que le système a envoyé ne compte pas
    if (pending.empty()) return;
    pending.front()(ImGui::GetIO());
    pending.pop_front();
}

void reset() {
    step(0);
    lastError.clear();
}

Result click(const Target& t, bool timedOut) {
    ImGuiContext& g = *context;
    if (phase == 3) return {pending.empty() && settled(), {}};
    if (!settled()) return {};
    const Item* i = find(t);
    if (!i) return retry(quoted(t) + " absent de l'écran", timedOut);
    if (i->flags & ImGuiItemFlags_Disabled) return retry(quoted(t) + " est grisé", timedOut);
    ImRect r;
    if (!visiblePart(*i, r)) return retry(quoted(t) + " est hors de l'écran (à faire défiler)", timedOut);
    const ImVec2 at = r.GetCenter();
    if (phase == 0) {
        pending.push_back([at](ImGuiIO& io) { io.AddMousePosEvent(at.x, at.y); });
        step(1);
        return {};
    }
    // La souris y est depuis quelques images : ImGui dit qui la reçoit vraiment. Un champ de saisie actif retient le
    // survol jusqu'au clic : on juge alors sur la fenêtre survolée.
    ImGuiWindow* over = g.HoveredWindow;
    const bool sameWindow = over && (over == i->window || (i->id && over->ChildId == i->id));
    const bool held = g.ActiveId != 0 && g.ActiveId != i->id;
    const ImGuiWindow* modal = ImGui::GetTopMostPopupModal();
    const bool behindModal = modal && !ImGui::IsWindowWithinBeginStackOf(i->window, const_cast<ImGuiWindow*>(modal));
    const bool reached = !behindModal && ((i->id && g.HoveredId == i->id) || (held && sameWindow) || (!i->id && sameWindow));
    if (!reached)
        return retry(quoted(t) + " est recouvert (la souris atteint « " + shortName(behindModal ? modal : over) + " »)",
                     timedOut);
    pending.push_back([](ImGuiIO& io) { io.AddMouseButtonEvent(0, true); });
    pending.push_back([](ImGuiIO& io) { io.AddMouseButtonEvent(0, false); });
    step(3);
    return {};
}

Result see(const Target& t, bool wanted, bool timedOut) {
    if (!settled(5)) return {};
    const Item* i = find(t);
    ImRect r;
    const bool shown = i && visiblePart(*i, r);
    if (shown == wanted) return {true, {}};
    const std::string why = quoted(t) + (wanted ? (i ? " est hors de l'écran" : " absent de l'écran") : " est à l'écran");
    return {timedOut, why};
}

Result type(const std::string& text, bool timedOut) {
    if (phase == 1) return {pending.empty() && settled(), {}};
    if (!settled()) return {};
    if (!ImGui::GetIO().WantTextInput) return retry("aucun champ de saisie actif", timedOut);
    pending.push_back([text](ImGuiIO& io) { io.AddInputCharactersUTF8(text.c_str()); });
    step(1);
    return {};
}

Result key(const std::string& chord) {
    if (phase == 1) return {pending.empty() && settled(), {}};
    if (!settled()) return {};
    std::vector<ImGuiKey> mods;
    size_t from = 0, plus;
    while ((plus = chord.find('+', from)) != std::string::npos) {
        const std::string m = chord.substr(from, plus - from);
        from = plus + 1;
        // « Ctrl » est la touche des raccourcis : Cmd sous macOS, où ImGui échange Ctrl et Super à l'entrée.
        if (m == "Ctrl" || m == "Cmd")
            mods.push_back(ImGui::GetIO().ConfigMacOSXBehaviors ? ImGuiMod_Super : ImGuiMod_Ctrl);
        else if (m == "Shift") mods.push_back(ImGuiMod_Shift);
        else if (m == "Alt") mods.push_back(ImGuiMod_Alt);
        else return fail("touche inconnue : " + chord);
    }
    const ImGuiKey k = keyNamed(chord.substr(from));
    if (k == ImGuiKey_None) return fail("touche inconnue : " + chord);
    for (const bool down : {true, false})
        pending.push_back([mods, k, down](ImGuiIO& io) {
            for (ImGuiKey m : mods) io.AddKeyEvent(m, down);
            io.AddKeyEvent(k, down);
        });
    step(1);
    return {};
}

#else

void enable() {}
void watchItems() {}
std::string widest(const ImGuiWindow*, float, float&) { return {}; }
bool enabled() { return false; }
void feed() {}
void reset() {}
static Result unavailable() { return {true, "les vrais clics demandent un build Debug"}; }
Result click(const Target&, bool) { return unavailable(); }
Result see(const Target&, bool, bool) { return unavailable(); }
Result type(const std::string&, bool) { return unavailable(); }
Result key(const std::string&) { return unavailable(); }

#endif

}  // namespace app::probe

#ifdef IMGUI_ENABLE_TEST_ENGINE
// Points d'accroche déclarés par imgui_internal.h, appelés seulement si TestEngineHookItems est levé.
void ImGuiTestEngineHook_ItemAdd(ImGuiContext* ctx, ImGuiID id, const ImRect& bb, const ImGuiLastItemData* data) {
    if ((ctx == app::probe::context || ctx == app::probe::watching) && data) app::probe::add(*ctx, id, bb, data->ItemFlags);
}
void ImGuiTestEngineHook_ItemInfo(ImGuiContext* ctx, ImGuiID id, const char* label, ImGuiItemStatusFlags) {
    if ((ctx != app::probe::context && ctx != app::probe::watching) || !label) return;
    for (auto it = app::probe::items.rbegin(); it != app::probe::items.rend(); ++it)
        if (it->id == id) {
            it->label = label;
            return;
        }
}
void ImGuiTestEngineHook_Log(ImGuiContext*, const char*, ...) {}
const char* ImGuiTestEngine_FindItemDebugLabel(ImGuiContext*, ImGuiID) { return nullptr; }
#endif
