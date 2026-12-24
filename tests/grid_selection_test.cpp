// cell ranges and row selection, driven by mouse and keyboard events
#include "database/grid/grid.h"

#include <cstdio>
#include <map>
#include <memory>
#include <string>
#include <vector>

#define CHECK(x)                                              \
    do {                                                      \
        if (!(x)) {                                           \
            std::printf("line %d: %s\n", __LINE__, #x);       \
            return 1;                                         \
        }                                                     \
    } while (0)

namespace {

// cell text is "<value>:<column>"; ids do not fit 32 bits
struct Source : db::GridSource {
    std::vector<int> values;
    int columns = 4;
    int nullEvery = 0; // column 2 of every such value has none
    bool IsNull(int row, int column) const override { return nullEvery && column == 2 && values[row] % nullEvery == 0; }
    int RowCount() const override { return static_cast<int>(values.size()); }
    std::uint64_t RowId(int row) const override { return (std::uint64_t{1} << 40) + values[row]; }
    std::string_view Text(int row, int column, std::string& scratch) const override {
        scratch = std::to_string(values[row]) + ":" + std::to_string(column);
        if (values[row] == 7 && column == 1) scratch = "a,\"b\"";
        return scratch;
    }
    bool Matches(int row, std::string_view filter) const override {
        return std::to_string(values[row]).find(filter) != std::string::npos;
    }
    std::function<bool(int, int)> Less(const db::GridSort* sorts, int) const override {
        const bool ascending = sorts[0].ascending;
        return [this, ascending](int a, int b) { return ascending ? values[a] < values[b] : values[b] < values[a]; };
    }
};

std::shared_ptr<Source> numbers(int count) {
    auto source = std::make_shared<Source>();
    for (int i = 0; i < count; ++i) source->values.push_back(i);
    return source;
}

struct Harness {
    db::Grid grid;
    std::map<std::pair<int, int>, ImVec2> at; // (value, column) -> where it was drawn
    static inline int made = 0;
    const std::string table = "t" + std::to_string(++made); // its own scroll position

    explicit Harness(bool cells, int rows = 1000) {
        for (const char* name : {"a", "b", "c", "d"}) grid.columns.push_back({name, 100.0f, ImGuiTableColumnFlags_WidthFixed});
        grid.selectionEnabled = true;
        grid.cellSelection = cells;
        grid.flags |= ImGuiTableFlags_ScrollX;
        grid.hooks.drawCell = [this](const db::GridSource& source, int row, int column) {
            const ImVec2 p = ImGui::GetCursorScreenPos();
            at[{static_cast<const Source&>(source).values[row], column}] = {p.x + 30, p.y + 5};
            return false;
        };
        grid.SetSource(numbers(rows));
        frame();
        frame();
    }

    void frame() {
        at.clear();
        ImGui::NewFrame();
        ImGui::SetNextWindowPos({0, 0});
        ImGui::SetNextWindowSize({600, 400});
        ImGui::Begin("w");
        grid.Render(table.c_str());
        ImGui::End();
        ImGui::Render();
    }

    ImGuiIO& io() { return ImGui::GetIO(); }

    void move(int value, int column) {
        const ImVec2 p = at.at({value, column});
        io().AddMousePosEvent(p.x, p.y);
        frame();
    }
    void button(int which, bool down) {
        io().AddMouseButtonEvent(which, down);
        frame();
    }
    void click(int value, int column, int which = 0) {
        move(value, column);
        io().DeltaTime = 1.0f; // never a double click
        button(which, true);
        button(which, false);
        frame(); // queued events land a frame at a time
        frame();
        io().DeltaTime = 1.0f / 60;
    }
    void key(ImGuiKey key, ImGuiKey modifier = ImGuiKey_None) {
        if (modifier != ImGuiKey_None) {
            io().AddKeyEvent(modifier, true);
            frame();
        }
        io().AddKeyEvent(key, true);
        frame();
        io().AddKeyEvent(key, false);
        if (modifier != ImGuiKey_None) io().AddKeyEvent(modifier, false);
        frame();
        frame();
        frame();
    }
    std::string copy() {
        ImGui::SetClipboardText("");
        key(ImGuiKey_C, ImGuiMod_Ctrl);
        return ImGui::GetClipboardText();
    }
    bool selected(int value) const { return grid.selection.Contains((std::uint64_t{1} << 40) + value); }
};

int cellRanges() {
    Harness h(true);
    CHECK(h.copy().empty()); // nothing selected, and the table has no keyboard yet

    h.click(2, 1);
    CHECK(h.grid.selection.Size == 1 && h.selected(2));
    CHECK(h.copy() == "2:1"); // one cell as it is

    h.key(ImGuiKey_DownArrow);
    CHECK(h.copy() == "3:1");
    h.key(ImGuiKey_RightArrow, ImGuiMod_Shift);
    h.key(ImGuiKey_DownArrow, ImGuiMod_Shift);
    CHECK(h.copy() == "3:1,3:2\n4:1,4:2\n");
    CHECK(h.grid.selection.Size == 2 && h.selected(3) && h.selected(4));

    h.click(1, 0);
    h.move(1, 0);
    h.button(0, true); // drag
    h.move(2, 0);
    h.move(3, 2);
    h.button(0, false);
    h.move(5, 3); // released: moving on changes nothing
    CHECK(h.grid.selection.Size == 3 && h.selected(1) && h.selected(3));
    CHECK(h.copy() == "1:0,1:1,1:2\n2:0,2:1,2:2\n3:0,3:1,3:2\n");

    h.click(6, 1);
    h.io().AddKeyEvent(ImGuiMod_Shift, true);
    h.frame(); // the modifier lands first
    h.click(7, 0);
    h.io().AddKeyEvent(ImGuiMod_Shift, false);
    h.frame();
    CHECK(h.copy() == "6:0,6:1\n7:0,\"a,\"\"b\"\"\"\n"); // csv quoting

    h.click(6, 0, 1); // right click inside the range keeps it, and opens the menu
    CHECK(h.grid.selection.Size == 2);
    h.key(ImGuiKey_Escape); // closes the menu only
    CHECK(h.grid.selection.Size == 2);
    h.key(ImGuiKey_Escape);
    CHECK(h.grid.selection.Size == 0);
    h.click(8, 0, 1); // outside, it selects the cell
    CHECK(h.grid.selection.Size == 1 && h.selected(8));
    h.click(12, 3, 1); // with the menu still open the selection moves with it
    CHECK(h.grid.selection.Size == 1 && h.selected(12));
    h.key(ImGuiKey_Escape);

    h.click(2, 2);
    h.key(ImGuiKey_End);
    CHECK(h.copy() == "2:3");
    h.key(ImGuiKey_Home);
    CHECK(h.copy() == "2:0");
    h.key(ImGuiKey_DownArrow, ImGuiMod_Ctrl); // to the last row, which is scrolled into view
    CHECK(h.copy() == "999:0");
    CHECK(h.at.count({999, 0}) == 1 && h.at.at({999, 0}).y < 400);
    h.key(ImGuiKey_UpArrow, ImGuiMod_Ctrl);
    CHECK(h.at.count({0, 0}) == 1);
    h.key(ImGuiKey_PageDown);
    CHECK(h.selected(0) == false && h.grid.selection.Size == 1);

    h.key(ImGuiKey_A, ImGuiMod_Ctrl);
    CHECK(h.grid.selection.Size == 1000);

    // the cell follows its row through a sort
    h.key(ImGuiKey_Escape);
    h.click(2, 1);
    const db::GridSort descending{0, false};
    h.grid.SetSort(&descending, 1);
    h.frame();
    CHECK(h.copy() == "2:1");
    CHECK(h.selected(2) && h.grid.selection.Size == 1);
    h.key(ImGuiKey_UpArrow); // descending: 3 is above 2
    CHECK(h.copy() == "3:1");

    // and new data; a row that is gone takes the selection with it
    h.grid.SetSource(numbers(1000));
    h.frame();
    CHECK(h.copy() == "3:1");
    h.grid.SetSource(numbers(2));
    h.frame();
    CHECK(h.grid.selection.Size == 0);

    // a caller clearing the selection clears the block too
    h.click(1, 1);
    h.grid.selection.Clear();
    h.frame();
    CHECK(h.copy().empty());

    // a click on empty space clears
    h.click(1, 1);
    h.io().AddMousePosEvent(200, 300);
    h.frame();
    h.button(0, true);
    h.button(0, false);
    CHECK(h.grid.selection.Size == 0);
    return 0;
}

// a million rows are taller than a float can place exactly
int bottomOfAMillion() {
    Harness h(true, 1000000);
    h.click(2, 1);
    h.key(ImGuiKey_DownArrow, ImGuiMod_Ctrl);
    CHECK(h.copy() == "999999:1");
    CHECK(h.at.count({999999, 1}) == 1);
    h.key(ImGuiKey_UpArrow);
    CHECK(h.copy() == "999998:1");
    h.grid.SetSource(numbers(100)); // far fewer rows while still scrolled down there
    h.frame();
    h.frame();
    h.frame();
    CHECK(h.at.count({99, 0}) == 1);
    return 0;
}

// clicks the n-th entry of the open menu
bool pick(Harness& h, int entry) {
    ImGuiContext& g = *GImGui;
    if (g.OpenPopupStack.empty() || !g.OpenPopupStack[0].Window) return false;
    const ImGuiWindow* menu = g.OpenPopupStack[0].Window;
    const float line = ImGui::GetTextLineHeight();
    h.io().AddMousePosEvent(menu->Pos.x + 20, menu->Pos.y + db::Grid::kMenuPadding + entry * (line + db::Grid::kMenuSpacing) + line / 2);
    h.frame();
    h.button(0, true);
    h.button(0, false);
    h.frame();
    h.frame();
    return true;
}

int menuAndFilters() {
    for (bool cells : {true, false}) {
        Harness h(cells, 100);
        auto source = numbers(100);
        source->nullEvery = 10;
        h.grid.SetSource(source);
        h.frame();
        CHECK(h.at.count({0, 2}) == 0); // NULL is not drawn by the caller

        h.click(3, 1, 1);
        h.frame();
        CHECK(pick(h, 0)); // copy cell
        CHECK(std::string(ImGui::GetClipboardText()) == "3:1");

        h.click(7, 1, 1);
        h.frame();
        CHECK(pick(h, 1)); // copy row, as csv
        CHECK(std::string(ImGui::GetClipboardText()) == "7:0,\"a,\"\"b\"\"\",7:2,7:3");

        h.click(3, 0, 1);
        h.frame();
        CHECK(pick(h, 2)); // filter by value
        CHECK(h.grid.View()->size() == 1);
        CHECK(h.grid.ValueFilters().size() == 1 && h.grid.ValueFilters()[0].value == "3:0");
        h.grid.RemoveValueFilter(0);
        h.frame();
        CHECK(h.grid.View()->size() == 100);

        // NULL filters on the missing value, not on empty text
        db::ValueFilter missing{2, "", true, "NULL"};
        h.grid.AddValueFilter(missing);
        CHECK(h.grid.View()->size() == 10);
        h.grid.AddValueFilter({1, "20:1", false, "20:1"}); // filters combine
        CHECK(h.grid.View()->size() == 1);
        h.grid.AddValueFilter({1, "21:1", false, "21:1"}); // one per column
        CHECK(h.grid.View()->size() == 0 && h.grid.ValueFilters().size() == 2);
        h.grid.ClearValueFilters();
        CHECK(h.grid.View()->size() == 100);
    }
    return 0;
}

int rowNumbers() {
    for (bool cells : {true, false}) {
        Harness h(cells);
        h.grid.rowNumbers = true;
        h.frame();
        h.frame();
        const auto number = [&](int value) {
            const ImVec2 p = h.at.at({value, 0});
            h.io().AddMousePosEvent(15, p.y);
            h.frame();
            h.io().DeltaTime = 1.0f;
            h.button(0, true);
            h.button(0, false);
            h.frame();
            h.frame();
            h.io().DeltaTime = 1.0f / 60;
        };
        CHECK(h.at.at({0, 0}).x > 40); // the numbers come first
        number(2);
        CHECK(h.grid.selection.Size == 1 && h.selected(2));
        h.io().AddKeyEvent(ImGuiMod_Shift, true);
        h.frame();
        number(4);
        h.io().AddKeyEvent(ImGuiMod_Shift, false);
        h.frame();
        CHECK(h.grid.selection.Size == 3 && h.selected(3));
        if (!cells) continue;
        CHECK(h.copy() == "2:0,2:1,2:2,2:3\n3:0,3:1,3:2,3:3\n4:0,4:1,4:2,4:3\n"); // whole rows

        // dragging down the numbers takes rows
        h.io().AddMousePosEvent(15, h.at.at({5, 0}).y);
        h.frame();
        h.button(0, true);
        h.io().AddMousePosEvent(15, h.at.at({8, 0}).y);
        h.frame();
        h.frame();
        h.button(0, false);
        h.frame();
        CHECK(h.grid.selection.Size == 4 && h.selected(5) && h.selected(8));

        // keys and sorting see the same columns as without numbers
        h.click(2, 1);
        h.key(ImGuiKey_Home);
        CHECK(h.copy() == "2:0");
        h.key(ImGuiKey_End);
        CHECK(h.copy() == "2:3");
    }
    return 0;
}

int rowSelection() {
    Harness h(false);
    h.click(1, 0);
    CHECK(h.grid.selection.Size == 1 && h.selected(1));
    h.io().AddKeyEvent(ImGuiMod_Shift, true);
    h.frame(); // the modifier lands first
    h.click(3, 0);
    h.io().AddKeyEvent(ImGuiMod_Shift, false);
    h.frame();
    CHECK(h.grid.selection.Size == 3);
    CHECK(h.copy() == "a\tb\tc\td\n1:0\t1:1\t1:2\t1:3\n2:0\t2:1\t2:2\t2:3\n3:0\t3:1\t3:2\t3:3\n");
    h.key(ImGuiKey_A, ImGuiMod_Ctrl);
    CHECK(h.grid.selection.Size == 1000);
    h.key(ImGuiKey_Escape);
    CHECK(h.grid.selection.Size == 0);
    return 0;
}

} // namespace

int main() {
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = {1280, 800};
    io.DeltaTime = 1.0f / 60;
    io.IniFilename = nullptr;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    int result = cellRanges();
    if (result == 0) result = rowSelection();
    if (result == 0) result = bottomOfAMillion();
    if (result == 0) result = menuAndFilters();
    if (result == 0) result = rowNumbers();
    ImGui::DestroyContext();
    return result;
}
