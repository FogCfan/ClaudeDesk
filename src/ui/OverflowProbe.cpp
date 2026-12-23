#include "ui/OverflowProbe.h"

#include <cmath>
#include <fstream>

#include <imgui.h>
#include <imgui_internal.h>
#include <nlohmann/json.hpp>

#include "app/ClickProbe.h"
#include "util/Paths.h"

namespace ui::overflow {

void watch() { app::probe::watchItems(); }

std::vector<Found> collect() {
    ImGuiContext& g = *ImGui::GetCurrentContext();
    const ImGuiViewport* screen = ImGui::GetMainViewport();
    std::vector<Found> out;
    auto report = [&](const ImGuiWindow* w, const char* kind, float right, float limit) {
        const float px = excess(right, limit, false);
        if (px <= 0) return;
        Found f{w->Name, kind, "", px, limit, w->Pos.y};
        float y = 0;
        if (std::string label = app::probe::widest(w, limit, y); !label.empty()) f.element = label, f.y = y;
        out.push_back(f);
    };
    for (ImGuiWindow* w : g.Windows) {
        if (!w->Active || w->Hidden || w->SkipItems || w->Collapsed) continue;
        // La zone de découpe de la fenêtre, puis celles des parentes (un enfant peut dépasser de son hôte).
        std::vector<float> edges;
        bool parentScrolls = false;
        for (const ImGuiWindow* p = w; p; p = (p->Flags & ImGuiWindowFlags_ChildWindow) ? p->ParentWindow : nullptr) {
            if (p != w && (p->Flags & ImGuiWindowFlags_HorizontalScrollbar)) parentScrolls = true;
            if (!parentScrolls) edges.push_back(p->InnerClipRect.Max.x);
        }
        const float limit = visibleRight(screen->Pos.x + screen->Size.x, edges);
        if (!(w->Flags & ImGuiWindowFlags_HorizontalScrollbar)) report(w, "contenu", w->DC.CursorMaxPos.x, limit);
        // Barre de menus : hors du contenu ; ImGui garde l'abscisse qui suit le dernier menu.
        if (w->Flags & ImGuiWindowFlags_MenuBar)
            report(w, "menu", w->Pos.x + w->DC.MenuBarOffset.x - g.Style.ItemSpacing.x,
                   std::min(w->MenuBarRect().Max.x, screen->Pos.x + screen->Size.x));
    }
    for (int n = 0; n < g.Tables.GetMapSize(); ++n) {
        ImGuiTable* t = g.Tables.TryGetMapData(n);
        if (!t || t->LastFrameActive != g.FrameCount || (t->Flags & ImGuiTableFlags_ScrollX)) continue;
        for (int c = 0; c < t->ColumnsCount; ++c) {
            const ImGuiTableColumn& col = t->Columns[c];
            if (!col.IsEnabled || !col.IsVisibleX) continue;
            report(t->OuterWindow, "colonne", std::max(col.ContentMaxXFrozen, col.ContentMaxXUnfrozen),
                   col.WorkMaxX + t->CellPaddingX);
        }
    }
    return out;
}

void write(const std::string& path) {
    nlohmann::json list = nlohmann::json::array();
    for (const Found& f : collect())
        list.push_back({{"fenetre", f.window}, {"genre", f.kind}, {"element", f.element},
                        {"px", std::lround(f.px)}, {"y", std::lround(f.y)}});
    std::ofstream(util::pathFromUtf8(path), std::ios::binary)
        << list.dump(1, ' ', false, nlohmann::json::error_handler_t::replace);
}

}  // namespace ui::overflow
