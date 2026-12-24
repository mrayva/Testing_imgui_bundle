// filtering and sorting of large tables happen off the UI thread and land correctly;
// columns out of view cost nothing
#include "database/async_table_widget.h"
#include "database/flexbuffer_table_widget.h"
#include "database/reactive_list_widget.h"
#include "imgui_internal.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <map>
#include <memory>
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
    long total1() const { return 42; }
    double total2() const { return 0; }
    auto begin() const { return data.begin(); }
    auto end() const { return data.end(); }
};

template <typename Widget>
static void show(Widget& widget) {
    ImGui::NewFrame();
    ImGui::SetNextWindowPos({0, 0});
    ImGui::SetNextWindowSize({1280, 800});
    ImGui::Begin("w");
    widget.Render();
    ImGui::End();
    ImGui::Render();
}

template <typename Widget>
static void finish(Widget& widget) {
    while (widget.IsBusy())
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
}

static int flexAndReactive() {
    ImGuiIO& io = ImGui::GetIO();

    { // a large frame is decoded on a worker, and wide tables scroll sideways
        auto table = std::make_unique<db::FlexbufferTableWidget<(8u << 20)>>();
        for (int c = 0; c < 30; ++c)
            table->AddColumn("c" + std::to_string(c), "c" + std::to_string(c), 120.0f);
        flexbuffers::Builder b;
        b.Map([&] {
            b.Vector("rows", [&] {
                for (int r = 0; r < 30000; ++r)
                    b.Map([&] { b.Int("c0", r); });
            });
        });
        b.Finish();
        CHECK(b.GetSize() > table->kInlineDecodeBytes);
        CHECK(table->Publish(b));
        table->Sync();
        finish(*table);
        CHECK(table->GetRowCount() == 30000);
        CHECK(table->GetCell(29999, 0) == "29999");

        for (int i = 0; i < 4; ++i)
            show(*table);
        io.AddMousePosEvent(400, 300);
        for (int i = 0; i < 100; ++i) {
            io.AddMouseWheelEvent(-3.0f, 0);
            show(*table);
        }
        float scrolled = 0;
        for (ImGuiWindow* window : GImGui->Windows)
            scrolled = std::max(scrolled, window->Scroll.x);
        CHECK(scrolled > 1000);

        // destroyed while the next frame is still being decoded
        CHECK(table->Publish(b));
        table->Sync();
    }

    { // only rows on screen are formatted, until a filter needs all of them
        Collection collection;
        for (std::size_t i = 1; i <= 100000; ++i)
            collection.data[i] = {1.5, static_cast<long>(i)};
        std::atomic<int> formatted{0};
        db::ReactiveListWidget<Collection> list;
        list.EnableFilter(true);
        list.SetElem2Formatter([&formatted](long v) {
            ++formatted;
            return std::to_string(v);
        });
        list.Refresh(collection);
        CHECK(formatted == 0);
        show(list);
        show(list);
        CHECK(formatted > 0 && formatted < 200);
        const int onScreen = formatted;
        show(list);
        CHECK(formatted == onScreen); // idle frames format nothing

        // the totals row sits under the scrolling rows, inside the window
        const ImGuiWindow* window = ImGui::FindWindowByName("w");
        CHECK(window != nullptr);
        CHECK(window->ScrollMax.y == 0.0f);

        // and takes its own space, so what follows is not drawn over
        ImVec2 footerMin, footerMax;
        ImGui::NewFrame();
        ImGui::SetNextWindowPos({0, 0});
        ImGui::SetNextWindowSize({1280, 800});
        ImGui::Begin("w");
        list.Render();
        footerMin = ImGui::GetItemRectMin();
        footerMax = ImGui::GetItemRectMax();
        const float next = ImGui::GetCursorScreenPos().y;
        ImGui::End();
        ImGui::Render();
        CHECK(footerMax.y - footerMin.y == ImGui::GetTextLineHeight() + ImGui::GetStyle().CellPadding.y * 2);
        CHECK(next >= footerMax.y);
        CHECK(footerMax.y <= 800.0f);

        io.AddMousePosEvent(60, 35);
        io.AddMouseButtonEvent(0, true);
        show(list);
        io.AddMouseButtonEvent(0, false);
        show(list);
        for (const char c : std::string("99999")) {
            io.AddInputCharacter(c);
            show(list);
        }
        while (list.IsSorting())
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        show(list);
        CHECK(formatted >= 100000);
        std::set<int> positions;
        list.SetRowColorCallback([&](const auto& row, int position) {
            if (row.elem2Str == "99999")
                positions.insert(position);
            return ImU32{0};
        });
        show(list);
        CHECK(positions == std::set<int>{99998});
    }
    return 0;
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

// a missing value sorts last, is not handed to the extractor and filters apart from ""
static int missingValues() {
    Table table;
    table.AddColumn("n", 100.0f);
    table.SetColumnTypedExtractor(0, [](const Table::Row& row) -> std::any { return std::stoi(row.columns[0]); });
    table.SetRefreshCallback([](auto& rows) {
        for (const char* value : {"3", "1", "2"}) rows.push_back(Table::Row{{value}});
        rows[1].SetNull(0);
    });
    table.Refresh();
    table.SetSort(0, ImGuiSortDirection_Ascending);
    settle(table);
    std::string order;
    table.SetRowColorCallback([&](const Table::Row& row, int) {
        order += row.IsNull(0) ? "-" : row.columns[0];
        return ImU32{0};
    });
    frame(table);
    CHECK(order == "23-");
    table.SetSort(0, ImGuiSortDirection_Descending);
    settle(table);
    order.clear();
    frame(table);
    CHECK(order == "-32");

    // flexbuffers: a missing key and a null are both no value
    db::FlexbufferTableWidget<(1u << 16)> flex;
    flex.AddColumn("v", "v", 100.0f);
    flexbuffers::Builder b;
    b.Map([&] {
        b.Vector("rows", [&] {
            b.Map([&] { b.Null("v"); });
            b.Map([&] { b.Int("v", 2); });
            b.Map([&] { b.Int("other", 0); });
            b.Map([&] { b.Int("v", 1); });
        });
    });
    b.Finish();
    CHECK(flex.Publish(b));
    flex.Sync();
    for (int i = 0; i < 3; ++i) show(flex);
    ImGuiIO& io = ImGui::GetIO();
    ImVec2 header;
    for (int i = 0; i < GImGui->Tables.GetMapSize(); ++i) {
        const ImGuiTable* t = GImGui->Tables.TryGetMapData(i);
        if (t && t->LastFrameActive == ImGui::GetFrameCount())
            header = {t->OuterRect.Min.x + 30, t->OuterRect.Min.y + 8};
    }
    io.AddMousePosEvent(header.x, header.y); // ascending
    show(flex);
    io.AddMouseButtonEvent(0, true);
    show(flex);
    io.AddMouseButtonEvent(0, false);
    for (int i = 0; i < 4; ++i) show(flex);
    CHECK(flex.GetCell(0, 0) == "1");
    CHECK(flex.GetCell(1, 0) == "2");
    CHECK(flex.GetCell(2, 0).empty() && flex.GetCell(3, 0).empty());
    return 0;
}

// a value of many lines or many bytes takes one line of one row
static int longValues() {
    using db::Grid;
    CHECK(Grid::CellLine("one\ntwo") == "one" && Grid::CellLine("one\r\ntwo") == "one");
    CHECK(Grid::CellLine("\nbelow").empty() && Grid::CellLine("plain") == "plain");
    CHECK(Grid::CellLine(std::string(100000, 'x')).size() == Grid::kCellBytes);
    // a two-byte character across the limit is left out whole
    const std::string wide = std::string(Grid::kCellBytes - 1, 'x') + "\xc3\xa9 and more";
    CHECK(Grid::CellLine(wide).size() == Grid::kCellBytes - 1);

    Table table;
    table.AddColumn("value", 200.0f);
    std::string lines;
    for (int i = 0; i < 200; ++i) lines += "line\n";
    std::vector<Table::Row> rows = {{{"short"}}, {{lines}}, {{std::string(1 << 20, 'y')}}, {{"last"}}};
    for (int i = 0; i < 4; ++i) rows[i].selectionId = i + 1;
    table.SetData(std::move(rows));
    std::map<int, float> top;
    table.SetColumnCellRenderer(0, [&](const Table::Row& row, int) {
        top[static_cast<int>(row.selectionId)] = ImGui::GetCursorScreenPos().y;
        return false; // the grid draws the text
    });
    for (int i = 0; i < 3; ++i) frame(table);
    CHECK(top.size() == 4);
    const float height = top[2] - top[1];
    CHECK(height < 40.0f && top[3] - top[2] == height && top[4] - top[3] == height);
    CHECK(ImGui::GetDrawData()->TotalVtxCount < 40000); // not a megabyte of glyphs

    // hovering shows the rest
    ImGui::GetIO().AddMousePosEvent(40.0f, top[2] + 5.0f);
    for (int i = 0; i < 3; ++i) frame(table);
    bool tooltip = false;
    for (const ImGuiWindow* window : GImGui->Windows) {
        tooltip = tooltip || (window->Active && (window->Flags & ImGuiWindowFlags_Tooltip));
    }
    CHECK(tooltip);
    ImGui::GetIO().AddMousePosEvent(-1.0f, -1.0f);
    frame(table);
    return 0;
}

// boolean columns are checkboxes; the inspector shows and edits the current cell
struct Editable {
    Table table;
    std::vector<std::string> flags{"true", "0", "No", ""}, names{"ann", "bob", "cy", "di"};
    std::vector<db::CellEdit> edits;
    ImVec2 flag[4], name[4], inspector;

    Editable() {
        table.AddColumn("flag", 100.0f, ImGuiTableColumnFlags_WidthFixed);
        table.AddColumn("name", 100.0f, ImGuiTableColumnFlags_WidthFixed);
        table.Column(0).boolean = true;
        table.EnableCellSelection(true);
        table.SetEditCallback([this](const std::vector<db::CellEdit>& changes) -> std::string {
            for (const db::CellEdit& edit : changes) {
                edits.push_back(edit);
                (edit.column == 0 ? flags : names)[edit.rowId - 1] = edit.value;
            }
            publish();
            return {};
        });
        for (int column = 0; column < 2; ++column) {
            table.SetColumnCellRenderer(column, [this](const Table::Row& row, int col) {
                const ImVec2 p = ImGui::GetCursorScreenPos();
                (col == 0 ? flag : name)[row.selectionId - 1] = {p.x, p.y + 5};
                return false;
            });
        }
        publish();
        frames(3);
    }
    void publish() {
        std::vector<Table::Row> rows;
        for (int i = 0; i < 4; ++i) {
            Table::Row row{{flags[i], names[i]}};
            row.selectionId = i + 1;
            if (i == 3 && flags[i].empty()) row.SetNull(0);
            rows.push_back(std::move(row));
        }
        table.SetData(std::move(rows));
    }
    void frames(int count) {
        for (int i = 0; i < count; ++i) {
            ImGui::NewFrame();
            ImGui::SetNextWindowPos({0, 0});
            ImGui::SetNextWindowSize({800, 600});
            ImGui::Begin("editable");
            if (ImGui::BeginChild("t", ImVec2(0, 200))) table.Render();
            ImGui::EndChild();
            inspector = ImGui::GetCursorScreenPos();
            table.RenderInspector();
            ImGui::End();
            ImGui::Render();
        }
    }
    void click(ImVec2 p) {
        ImGuiIO& io = ImGui::GetIO();
        io.DeltaTime = 1.0f;
        io.AddMousePosEvent(p.x, p.y);
        frames(1);
        io.AddMouseButtonEvent(0, true);
        frames(1);
        io.AddMouseButtonEvent(0, false);
        frames(3);
        io.DeltaTime = 1.0f / 60;
    }
    void key(ImGuiKey k) {
        ImGui::GetIO().AddKeyEvent(k, true);
        frames(1);
        ImGui::GetIO().AddKeyEvent(k, false);
        frames(3);
    }
    void type(const char* text) {
        for (const char* c = text; *c; ++c) {
            ImGui::GetIO().AddInputCharacter(*c);
            frames(1);
        }
        frames(2);
    }
    // the checkbox sits in the middle of its column
    ImVec2 box(int row) { return {flag[row].x + 50.0f, flag[row].y}; }
    // the inspector's text field, under its title; past the end of a short value
    ImVec2 field() { return {inspector.x + 300.0f, inspector.y + 35.0f}; }
};

static int booleansAndInspector() {
    using db::Grid;
    CHECK(Grid::ReadBool("t") == true && Grid::ReadBool("No") == false && !Grid::ReadBool("maybe"));
    CHECK(Grid::OtherBool("1") == "0" && Grid::OtherBool("FALSE") == "TRUE" && Grid::OtherBool("x").empty());

    Editable e;
    e.click(e.box(0)); // on the box: toggles, in the same spelling
    CHECK(e.edits.size() == 1 && e.flags[0] == "false");
    e.click({e.flag[1].x + 4.0f, e.flag[1].y}); // beside it: only selects
    CHECK(e.edits.size() == 1);
    e.key(ImGuiKey_Space);
    CHECK(e.edits.size() == 2 && e.flags[1] == "1");
    e.key(ImGuiKey_Enter);
    CHECK(e.edits.size() == 3 && e.flags[1] == "0");
    e.type("x"); // nothing to type into
    CHECK(e.edits.size() == 3);
    e.key(ImGuiKey_Delete); // there is no empty boolean
    CHECK(e.edits.size() == 3);

    // the inspector edits the whole value of the current cell
    e.click(e.name[0]);
    e.click(e.field());
    e.type("e");
    CHECK(e.edits.size() == 3); // not until applied
    ImGui::GetIO().AddKeyEvent(ImGuiMod_Ctrl, true);
    e.frames(1);
    e.key(ImGuiKey_Enter);
    ImGui::GetIO().AddKeyEvent(ImGuiMod_Ctrl, false);
    e.frames(2);
    CHECK(e.edits.size() == 4 && e.names[0] == "anne");

    // typed text stays with its cell when another is selected
    e.click(e.name[1]);
    e.click(e.field());
    e.type("by");
    e.click(e.name[2]);
    e.click(e.field()); // still bob's field
    e.type("!");
    ImGui::GetIO().AddKeyEvent(ImGuiMod_Ctrl, true);
    e.frames(1);
    e.key(ImGuiKey_Enter);
    ImGui::GetIO().AddKeyEvent(ImGuiMod_Ctrl, false);
    e.frames(2);
    CHECK(e.edits.size() == 5 && e.edits.back().rowId == 2 && e.names[1] == "bobby!" && e.names[2] == "cy");

    // untouched, it follows the data
    e.click(e.name[2]);
    e.click(e.field());
    e.names[2] = "new";
    e.publish();
    e.frames(3);
    e.click(e.field());
    e.type("er");
    ImGui::GetIO().AddKeyEvent(ImGuiMod_Ctrl, true);
    e.frames(1);
    e.key(ImGuiKey_Enter);
    ImGui::GetIO().AddKeyEvent(ImGuiMod_Ctrl, false);
    e.frames(2);
    CHECK(e.names[2] == "newer");

    // a read-only column does not toggle
    e.table.Column(0).readOnly = true;
    const std::size_t before = e.edits.size();
    e.click(e.box(2));
    e.key(ImGuiKey_Space);
    CHECK(e.edits.size() == before);
    return 0;
}

int main() {
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = {1280, 800};
    io.DeltaTime = 1.0f / 60;
    io.IniFilename = nullptr;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    int result = run();
    if (result == 0)
        result = flexAndReactive();
    if (result == 0)
        result = missingValues();
    if (result == 0)
        result = longValues();
    if (result == 0)
        result = booleansAndInspector();
    ImGui::DestroyContext();
    return result;
}
