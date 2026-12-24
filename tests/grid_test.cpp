// filtering and sorting of large tables happen off the UI thread and land correctly;
// columns out of view cost nothing
#include "database/async_table_widget.h"
#include "imgui_internal.h"

#include <chrono>
#include <cstdio>
#include <set>
#include <string>
#include <thread>

#define CHECK(x)                                              \
    do {                                                      \
        if (!(x)) {                                           \
            std::printf("line %d: %s\n", __LINE__, #x);       \
            return 1;                                         \
        }                                                     \
    } while (0)

using Table = db::AsyncTableWidget;

static void frame(Table& table) {
    ImGui::NewFrame();
    ImGui::SetNextWindowPos({0, 0});
    ImGui::SetNextWindowSize({1280, 800});
    ImGui::Begin("w");
    table.Render();
    ImGui::End();
    ImGui::Render();
}

static void settle(Table& table) {
    while (table.IsSorting())
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    frame(table);
}

static std::vector<Table::Row> numbered(int count) {
    std::vector<Table::Row> rows;
    for (int i = 0; i < count; ++i) {
        Table::Row row{{std::to_string(i)}};
        row.userData = i;
        row.selectionId = static_cast<ImGuiID>(i + 1);
        rows.push_back(std::move(row));
    }
    return rows;
}

// the sorted positions the row colour callback is asked about, i.e. the rows drawn
static std::set<int> drawn(Table& table) {
    std::set<int> positions;
    table.SetRowColorCallback([&](const Table::Row&, int position) {
        positions.insert(position);
        return ImU32{0};
    });
    frame(table);
    table.SetRowColorCallback(nullptr);
    return positions;
}

static std::string copyAll(Table& table, int rows) {
    for (int id = 1; id <= rows; ++id)
        table.GetSelection().SetItemSelected(static_cast<ImGuiID>(id), true);
    table.CopySelectionToClipboard();
    table.ClearSelection();
    return ImGui::GetClipboardText();
}

static int run() {
    ImGuiIO& io = ImGui::GetIO();

    { // typing into the filter of a large table, with a sort on
        constexpr int kRows = 100000;
        Table table;
        table.AddColumn("n");
        table.EnableFilter(true);
        table.SetColumnTypedExtractor(0, [](const Table::Row& row) { return row.userData; });
        table.SetData(numbered(kRows));
        table.SetSort(0, ImGuiSortDirection_Descending);
        settle(table);
        CHECK(drawn(table).count(0) == 1);

        io.AddMousePosEvent(60, 35);
        io.AddMouseButtonEvent(0, true);
        frame(table);
        io.AddMouseButtonEvent(0, false);
        frame(table);
        CHECK(ImGui::GetActiveID() != 0);
        for (const char c : std::string("9999")) {
            io.AddInputCharacter(c);
            frame(table);
        }
        settle(table);
        // 9999, 19999, ... 89999, and 99990 to 99999
        const auto positions = drawn(table);
        CHECK(positions.size() == 19);
        CHECK(*positions.begin() == 0); // 99999, first in descending order
        CHECK(positions.count(kRows - 1 - 9999) == 1);

        // new data keeps both the filter and the sort
        table.SetData(numbered(10000));
        const auto after = drawn(table);
        CHECK(after == std::set<int>{0}); // only 9999, now at the top

        table.SetSort(0, ImGuiSortDirection_None); // back to arrival order
        settle(table);
        CHECK(drawn(table) == std::set<int>{9999});
    }

    { // clearing a sort, and selection ids under filtering
        Table table;
        table.AddColumn("n");
        table.EnableSelection(true);
        table.SetColumnTypedExtractor(0, [](const Table::Row& row) { return row.userData; });
        table.SetData(numbered(3));
        table.SetSort(0, ImGuiSortDirection_Descending);
        CHECK(copyAll(table, 3) == "n\n2\n1\n0\n");
        CHECK(table.GetSortColumn() == 0);
        CHECK(table.GetSortDirection() == ImGuiSortDirection_Descending);
        table.SetSort(0, ImGuiSortDirection_None);
        CHECK(copyAll(table, 3) == "n\n0\n1\n2\n");
        CHECK(table.GetSortColumn() == -1);
    }

    { // columns out of view are not formatted, and rows can still be clicked there
        Table table;
        std::set<int> formatted;
        for (int c = 0; c < 60; ++c) {
            table.AddColumn("c" + std::to_string(c), 120.0f, ImGuiTableColumnFlags_None,
                            [&formatted](const Table::Row&, int col) {
                                formatted.insert(col);
                                return std::string("x");
                            });
        }
        table.EnableSelection(true);
        table.EnableHorizontalScroll(true);
        std::vector<Table::Row> rows(3, Table::Row(60));
        for (int i = 0; i < 3; ++i)
            rows[i].selectionId = static_cast<ImGuiID>(i + 1);
        table.SetData(std::move(rows));
        for (int i = 0; i < 4; ++i)
            frame(table);
        formatted.clear();
        frame(table);
        CHECK(formatted.count(0) == 1);
        CHECK(formatted.size() < 20);

        io.AddMousePosEvent(400, 300);
        for (int i = 0; i < 100; ++i) {
            io.AddMouseWheelEvent(-3.0f, 0);
            frame(table);
        }
        frame(table);
        formatted.clear();
        frame(table);
        CHECK(formatted.count(59) == 1);
        CHECK(formatted.count(0) == 0);

        // "3 rows" line, header row, then the second data row
        const float step = ImGui::GetTextLineHeight() + ImGui::GetStyle().CellPadding.y * 2;
        io.AddMousePosEvent(400, 27 + ImGui::GetTextLineHeightWithSpacing() + step * 2.5f);
        frame(table);
        io.AddMouseButtonEvent(0, true);
        frame(table);
        io.AddMouseButtonEvent(0, false);
        frame(table);
        frame(table);
        CHECK(table.GetSelection().Size == 1);
    }

    { // more columns than ImGui allows
        Table table;
        for (int c = 0; c < 600; ++c)
            table.AddColumn("c" + std::to_string(c), 40.0f);
        table.EnableHorizontalScroll(true);
        table.SetData(std::vector<Table::Row>(2, Table::Row(600)));
        frame(table);
        frame(table);
    }

    { // destroyed while the worker is still filtering and sorting
        Table table;
        table.AddColumn("n");
        table.SetColumnTypedExtractor(0, [](const Table::Row& row) { return row.userData; });
        table.SetData(numbered(200000));
        table.SetSort(0, ImGuiSortDirection_Descending);
        table.SetSort(0, ImGuiSortDirection_Ascending);
    }
    return 0;
}

int main() {
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = {1280, 800};
    io.DeltaTime = 1.0f / 60;
    io.IniFilename = nullptr;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    const int result = run();
    ImGui::DestroyContext();
    return result;
}
