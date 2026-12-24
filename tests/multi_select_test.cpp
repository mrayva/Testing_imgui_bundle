// keyboard and mouse selection across all three widgets picks the rows on screen
#include "database/async_table_widget.h"
#include "database/flexbuffer_table_widget.h"
#include "database/reactive_list_widget.h"

#include <cstdio>
#include <functional>
#include <map>

struct Collection {
    using elem1_type = double;
    using elem2_type = long;
    using total1_type = long;
    using total2_type = double;
    using id_type = std::size_t;
    struct Rec {
        double lastElem1;
        long lastElem2;
    };
    std::map<std::size_t, Rec> data;
    std::size_t size() const { return data.size(); }
    long total1() const { return 0; }
    double total2() const { return 0; }
    auto begin() const { return data.begin(); }
    auto end() const { return data.end(); }
};

static void frame(const std::function<void()>& body) {
    ImGui::NewFrame();
    ImGui::SetNextWindowPos({0, 0});
    ImGui::SetNextWindowSize({1280, 800});
    ImGui::Begin("w");
    body();
    ImGui::End();
    ImGui::Render();
}

// rows are clicked by position: the first row sits under the header row
static int run(const char* name, const std::function<void()>& render,
               ImGuiSelectionBasicStorage& selection, const std::function<bool()>& idsRight) {
    ImGuiIO& io = ImGui::GetIO();
    float top = 0, left = 0, step = 0;
    auto draw = [&] {
        frame([&] {
            const ImVec2 start = ImGui::GetCursorScreenPos();
            left = start.x + 10;
            step = ImGui::GetTextLineHeight() + ImGui::GetStyle().CellPadding.y * 2;
            // "N rows" text line, then the table's header row
            top = start.y + ImGui::GetTextLineHeightWithSpacing() + step;
            render();
        });
    };
    auto click = [&](int row) {
        io.AddMousePosEvent(left, top + step * row + step * 0.5f);
        draw();
        io.AddMouseButtonEvent(0, true);
        draw();
        io.AddMouseButtonEvent(0, false);
        draw();
        draw();
    };
    draw();
    draw();
    click(2);
    if (selection.Size != 1) {
        std::printf("%s: click selected %d\n", name, selection.Size);
        return 1;
    }
    io.AddKeyEvent(ImGuiMod_Shift, true);
    io.AddKeyEvent(ImGuiKey_LeftShift, true);
    draw(); // the modifier lands a frame before the mouse moves
    click(5);
    io.AddKeyEvent(ImGuiKey_LeftShift, false);
    io.AddKeyEvent(ImGuiMod_Shift, false);
    draw();
    if (selection.Size != 4) {
        std::printf("%s: shift-click selected %d, expected 4\n", name, selection.Size);
        return 1;
    }
    io.AddKeyEvent(ImGuiMod_Ctrl, true);
    io.AddKeyEvent(ImGuiKey_A, true);
    draw();
    draw();
    io.AddKeyEvent(ImGuiKey_A, false);
    io.AddKeyEvent(ImGuiMod_Ctrl, false);
    draw();
    if (selection.Size != 10 || !idsRight()) {
        std::printf("%s: ctrl+a selected %d, expected the 10 row ids\n", name, selection.Size);
        return 1;
    }
    return 0;
}

static bool hasIds(const ImGuiSelectionBasicStorage& s) {
    for (ImGuiID id = 101; id <= 110; ++id)
        if (!s.Contains(id))
            return false;
    return true;
}

template <typename F> static int withContext(F&& f) {
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = {1280, 800};
    io.DeltaTime = 1.0f / 60;
    io.IniFilename = nullptr;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    const int rc = f();
    ImGui::DestroyContext();
    return rc;
}

int main() {
    int rc = withContext([] {
        db::AsyncTableWidget w;
        w.AddColumn("ID");
        w.EnableSelection(true);
        std::vector<db::AsyncTableWidget::Row> rows;
        for (int i = 101; i <= 110; ++i) {
            db::AsyncTableWidget::Row r{{std::to_string(i)}};
            r.selectionId = i;
            rows.push_back(r);
        }
        w.SetData(std::move(rows));
        return run("async", [&] { w.Render(); }, w.GetSelection(),
                   [&] { return hasIds(w.GetSelection()); });
    });
    rc |= withContext([] {
        Collection c;
        for (std::size_t i = 101; i <= 110; ++i)
            c.data[i] = {1.0, 1};
        db::ReactiveListWidget<Collection> w;
        w.EnableSelection(true);
        w.Refresh(c);
        return run("reactive", [&] { w.Render(); }, w.GetSelection(),
                   [&] { return hasIds(w.GetSelection()); });
    });
    rc |= withContext([] {
        db::FlexbufferTableWidget<4096> w;
        w.AddColumn("id", "ID");
        w.EnableSelection(true);
        flexbuffers::Builder b;
        b.Map([&] {
            b.Vector("rows", [&] {
                for (int i = 101; i <= 110; ++i)
                    b.Map([&] { b.Int("id", i); });
            });
        });
        b.Finish();
        w.Publish(b);
        w.Sync();
        return run("flexbuffer", [&] { w.Render(); }, w.GetSelection(),
                   [&] { return hasIds(w.GetSelection()); });
    });
    return rc;
}
