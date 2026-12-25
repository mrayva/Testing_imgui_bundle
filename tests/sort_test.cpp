// sorting applies to the rows on screen at once, can be cleared, and selection follows its row
#include "database/async_table_widget.h"
#include "database/flexbuffer_table_widget.h"
#include "database/reactive_list_widget.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <map>
#include <thread>

#define CHECK(x)                                              \
    do {                                                      \
        if (!(x)) {                                           \
            std::printf("line %d: %s\n", __LINE__, #x);       \
            return 1;                                         \
        }                                                     \
    } while (0)

using Table = db::AsyncTableWidget;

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

static void fill(Table& table, const std::vector<int>& values) {
    table.AddColumn("n");
    table.SetColumnTypedExtractor(0, [](const Table::Row& row) { return row.userData; });
    std::vector<Table::Row> rows;
    for (std::size_t i = 0; i < values.size(); ++i) {
        Table::Row row{{std::to_string(values[i])}};
        row.userData = values[i];
        row.selectionId = static_cast<ImGuiID>(i + 1);
        rows.push_back(std::move(row));
    }
    table.SetData(std::move(rows));
}

static std::string copied(const Table& table) {
    table.CopySelectionToClipboard();
    return ImGui::GetClipboardText();
}

static void wait(const auto& widget) {
    while (widget.IsSorting())
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
}

int main() {
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = {1280, 800};
    io.DeltaTime = 1.0f / 60;
    io.IniFilename = nullptr;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;

    {
        Table table;
        table.EnableSelection(true);
        fill(table, {10, 2, 33});
        for (ImGuiID id = 1; id <= 3; ++id)
            table.GetSelection().SetItemSelected(id, true);
        table.SetSort(0, ImGuiSortDirection_Ascending);
        CHECK(copied(table) == "n\n2\n10\n33\n");
        table.SetSort(0, ImGuiSortDirection_Descending);
        CHECK(copied(table) == "n\n33\n10\n2\n");

        // the selection stays on its row
        table.GetSelection().Clear();
        table.GetSelection().SetItemSelected(2, true); // the row holding 2
        CHECK(table.GetSelectedIndices() == std::vector<int>{2});
        table.SetSort(0, ImGuiSortDirection_Ascending);
        CHECK(table.GetSelectedIndices() == std::vector<int>{0});
    }

    { // one worker: asked while busy, it runs once more, and finishes that even when going
        std::atomic<int> runs{0}, last{0};
        std::atomic<bool> hold{true}, started{false};
        {
            db::Resorter worker;
            worker.Request([&] {
                started = true;
                while (hold) std::this_thread::yield();
                ++runs;
            });
            while (!started) std::this_thread::yield();
            for (int i = 1; i <= 3; ++i) {
                worker.Request([&, i] {
                    last = i;
                    ++runs;
                });
            }
            CHECK(worker.Busy());
            hold = false;
            while (worker.Busy()) std::this_thread::yield();
            CHECK(runs == 2 && last == 3); // the three collapsed into the latest
            worker.Request([&] { ++runs; }); // and it takes more after resting
            while (worker.Busy()) std::this_thread::yield();
            CHECK(runs == 3);
            worker.Request([&] { ++runs; });
        }
        CHECK(runs == 4);
    }

    { // large tables sort on the worker; destroying one mid-sort is safe
        std::vector<int> values(100000);
        for (int i = 0; i < 100000; ++i)
            values[i] = 100000 - i;
        Table table;
        table.EnableSelection(true);
        fill(table, values);
        table.SetSort(0, ImGuiSortDirection_Ascending);
        table.SetSort(0, ImGuiSortDirection_Descending);
        table.SetSort(0, ImGuiSortDirection_Ascending);
        wait(table);
        table.GetSelection().SetItemSelected(100000, true); // holds 1
        CHECK(table.GetSelectedIndices() == std::vector<int>{0});
        table.SetSort(0, ImGuiSortDirection_Descending);
    }

    {
        Collection collection;
        collection.data = {{1, {5.0, 1}}, {2, {50.0, 1}}, {3, {7.0, 1}}};
        db::ReactiveListWidget<Collection> list;
        list.EnableSelection(true);
        list.Refresh(collection);
        list.GetSelection().SetItemSelected(2, true);
        CHECK(list.GetSelectedIndices() == std::vector<int>{1});
        list.SetSort(1, ImGuiSortDirection_Descending);
        CHECK(list.GetSelectedIndices() == std::vector<int>{0});
        list.SetSort(1, ImGuiSortDirection_None);
    }

    { // header clicks: numbers as numbers, third click restores arrival order
        db::FlexbufferTableWidget<4096> table;
        table.AddColumn("n", "N", 100);
        flexbuffers::Builder b;
        b.Map([&] {
            b.Vector("rows", [&] {
                for (int n : {10, 2, 33, 1})
                    b.Map([&] { b.Int("n", n); });
            });
        });
        b.Finish();
        table.Publish(b);
        table.Sync();

        float x = 0, y = 0;
        auto draw = [&] {
            ImGui::NewFrame();
            ImGui::SetNextWindowPos({0, 0});
            ImGui::SetNextWindowSize({1280, 800});
            ImGui::Begin("w");
            const ImVec2 start = ImGui::GetCursorScreenPos();
            x = start.x + 20;
            y = start.y + ImGui::GetTextLineHeightWithSpacing() + ImGui::GetTextLineHeight() * 0.5f +
                ImGui::GetStyle().CellPadding.y;
            table.Render();
            ImGui::End();
            ImGui::Render();
        };
        auto click = [&] {
            io.AddMousePosEvent(x, y);
            draw();
            io.AddMouseButtonEvent(0, true);
            draw();
            io.AddMouseButtonEvent(0, false);
            draw();
            draw();
            io.AddMousePosEvent(600, 600);
            for (int i = 0; i < 30; ++i) // past the double-click time
                draw();
        };
        auto column = [&] {
            std::string out;
            for (std::size_t i = 0; i < table.GetRowCount(); ++i)
                out += table.GetCell(i, 0) + " ";
            return out;
        };
        draw();
        draw();
        CHECK(column() == "10 2 33 1 ");
        click();
        CHECK(column() == "1 2 10 33 ");
        click();
        CHECK(column() == "33 10 2 1 ");
        click();
        CHECK(column() == "10 2 33 1 ");
    }

    ImGui::DestroyContext();
    return 0;
}
