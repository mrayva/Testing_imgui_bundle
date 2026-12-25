// icons in cells: one per value, never taller than a row
#include "database/async_table_widget.h"

#include <cstdio>
#include <map>
#include <string>
#include <vector>

#define CHECK(x)                                                \
    do {                                                        \
        if (!(x)) {                                             \
            std::fprintf(stderr, "line %d: %s\n", __LINE__, #x); \
            return 1;                                           \
        }                                                       \
    } while (0)

namespace {

struct Drawn {
    int count = 0;
    float width = 0.0f, height = 0.0f; // of the last one
};

// one frame
void frame(db::AsyncTableWidget& widget) {
    ImGui::NewFrame();
    ImGui::SetNextWindowPos({0, 0});
    ImGui::SetNextWindowSize({800, 600});
    ImGui::Begin("w", nullptr, ImGuiWindowFlags_NoDecoration);
    widget.Render();
    ImGui::End();
    ImGui::Render();
}

// the quads drawn with each of the textures made up here
std::map<ImTextureID, Drawn> images() {
    std::map<ImTextureID, Drawn> found;
    const ImDrawData* data = ImGui::GetDrawData();
    for (const ImDrawList* list : data->CmdLists) {
        for (const ImDrawCmd& cmd : list->CmdBuffer) {
            if (cmd.TexRef._TexData) continue; // the font's
            const ImTextureID id = cmd.TexRef._TexID;
            for (unsigned int i = 0; i + 6 <= cmd.ElemCount; i += 6) {
                const unsigned int start = cmd.IdxOffset + i;
                const ImVec2 a = list->VtxBuffer[cmd.VtxOffset + list->IdxBuffer[start]].pos;
                const ImVec2 c = list->VtxBuffer[cmd.VtxOffset + list->IdxBuffer[start + 2]].pos;
                Drawn& drawn = found[id];
                ++drawn.count;
                drawn.width = c.x - a.x;
                drawn.height = c.y - a.y;
            }
        }
    }
    return found;
}

int run() {
    db::AsyncTableWidget widget;
    widget.AddColumn("name", 100.0f);
    widget.AddColumn("kind", 150.0f);
    std::map<std::string, float> tops;
    widget.SetColumnCellRenderer(0, [&](const db::AsyncTableWidget::Row& row, int) {
        tops[row.columns[0]] = ImGui::GetCursorScreenPos().y;
        return false;
    });
    std::vector<db::AsyncTableWidget::Row> rows;
    const char* kinds[] = {"tall", "wide", "none", "tall"};
    for (int i = 0; i < 4; ++i) {
        rows.push_back({{std::to_string(i), kinds[i]}});
        rows.back().selectionId = static_cast<std::uint64_t>(i + 1);
    }
    widget.SetData(std::move(rows));
    for (int i = 0; i < 3; ++i) frame(widget);
    const float pitch = tops.at("1") - tops.at("0");

    widget.SetColumnIcons(1, [](const db::AsyncTableWidget::Row& row) -> db::AsyncTableWidget::CellIcon {
        if (row.columns[1] == "tall") return {ImTextureRef(ImTextureID(111)), {64, 64}};
        if (row.columns[1] == "wide") return {ImTextureRef(ImTextureID(222)), {128, 64}};
        return {};
    });
    for (int i = 0; i < 3; ++i) frame(widget);
    const float line = ImGui::GetFontSize();
    auto drawn = images();
    CHECK(drawn.size() == 2);
    CHECK(drawn[111].count == 2 && drawn[222].count == 1);
    CHECK(drawn[111].height == line && drawn[111].width == line);
    CHECK(drawn[222].height == line && drawn[222].width == 2 * line); // the shape is kept
    for (int i = 1; i < 4; ++i) CHECK(tops.at(std::to_string(i)) - tops.at(std::to_string(i - 1)) == pitch);

    // one icon for the whole column, held to the same height; a small one is left alone
    widget.SetColumnIcons(1, nullptr);
    widget.SetColumnIcon(1, ImTextureID(333), {40, 40});
    for (int i = 0; i < 3; ++i) frame(widget);
    drawn = images();
    CHECK(drawn.size() == 1 && drawn[333].count == 4 && drawn[333].height == line);
    CHECK(tops.at("3") - tops.at("2") == pitch);
    widget.SetColumnIcon(1, ImTextureID(333), {8, 6});
    frame(widget);
    drawn = images();
    CHECK(drawn[333].width == 8 && drawn[333].height == 6);
    return 0;
}

} // namespace

int main() {
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = {800, 600};
    io.DeltaTime = 1.0f / 60;
    io.IniFilename = nullptr;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    const int result = run();
    ImGui::DestroyContext();
    return result;
}
