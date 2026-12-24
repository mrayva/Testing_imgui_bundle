// editing through mouse and keyboard events, including data that changes underneath
#include "database/grid/grid.h"

#include <cstdio>
#include <map>
#include <memory>
#include <optional>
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

using Cells = std::vector<std::optional<std::string>>;

struct Record {
    std::uint64_t id;
    Cells cells;
};

struct Source : db::GridSource {
    std::vector<Record> rows;
    explicit Source(std::vector<Record> r) : rows(std::move(r)) {}
    int RowCount() const override { return static_cast<int>(rows.size()); }
    std::uint64_t RowId(int row) const override { return rows[row].id; }
    bool IsNull(int row, int column) const override { return !rows[row].cells[column]; }
    std::string_view Text(int row, int column, std::string&) const override {
        const auto& cell = rows[row].cells[column];
        return cell ? std::string_view(*cell) : std::string_view();
    }
    bool Matches(int, std::string_view) const override { return true; }
    std::function<bool(int, int)> Less(const db::GridSort* sorts, int) const override {
        const db::GridSort sort = sorts[0];
        return [this, sort](int a, int b) {
            const auto& x = rows[sort.ascending ? a : b].cells[sort.column];
            const auto& y = rows[sort.ascending ? b : a].cells[sort.column];
            return x.value_or("") < y.value_or("");
        };
    }
};

// columns: id (read only), name (nullable), choice, date
struct Harness {
    db::Grid grid;
    std::vector<Record> data;
    std::vector<db::CellEdit> applied;
    std::map<std::pair<std::uint64_t, int>, ImVec2> at;
    std::string refuse;
    static inline int made = 0;
    const std::string table = "t" + std::to_string(++made);

    explicit Harness(int rows = 5) {
        grid.columns = {{"id", 60.0f}, {"name", 120.0f}, {"choice", 80.0f}, {"date", 120.0f}};
        for (auto& column : grid.columns) column.flags = ImGuiTableColumnFlags_WidthFixed;
        grid.columns[0].readOnly = true;
        grid.columns[1].nullable = true;
        grid.columns[2].options = {"red", "green"};
        grid.columns[3].date = true;
        grid.columns[3].nullable = true;
        grid.selectionEnabled = grid.cellSelection = true;
        for (int i = 1; i <= rows; ++i) {
            data.push_back({static_cast<std::uint64_t>(i),
                            {std::to_string(i), "n" + std::to_string(i), "red", "2026-03-10 08:30"}});
        }
        grid.hooks.drawCell = [this](const db::GridSource& source, int row, int column) {
            const ImVec2 p = ImGui::GetCursorScreenPos();
            at[{source.RowId(row), column}] = {p.x + 20, p.y + 5};
            return false;
        };
        grid.hooks.edit = [this](const std::vector<db::CellEdit>& edits) {
            if (!refuse.empty()) return refuse;
            for (const db::CellEdit& edit : edits) {
                applied.push_back(edit);
                for (Record& r : data) {
                    if (r.id != edit.rowId) continue;
                    if (edit.null) r.cells[edit.column].reset();
                    else r.cells[edit.column] = edit.value;
                }
            }
            publish();
            return std::string();
        };
        grid.hooks.removeRows = [this](const std::vector<std::uint64_t>& ids) {
            std::erase_if(data, [&](const Record& r) { return std::find(ids.begin(), ids.end(), r.id) != ids.end(); });
            publish();
            return std::string();
        };
        publish();
        frames(2);
    }

    void publish() { grid.SetSource(std::make_shared<Source>(data)); }
    const std::optional<std::string>& value(std::uint64_t id, int column) const {
        static const std::optional<std::string> gone = "<gone>";
        for (const Record& r : data) {
            if (r.id == id) return r.cells[column];
        }
        return gone;
    }

    void frame() {
        at.clear(); // only what this frame draws
        ImGui::NewFrame();
        ImGui::SetNextWindowPos({0, 0});
        ImGui::SetNextWindowSize({700, 500});
        ImGui::Begin("w");
        grid.Render(table.c_str());
        ImGui::End();
        ImGui::Render();
    }
    void frames(int count) {
        for (int i = 0; i < count; ++i) frame();
    }
    ImGuiIO& io() { return ImGui::GetIO(); }

    void clickAt(ImVec2 p, int button = 0) {
        io().AddMousePosEvent(p.x, p.y);
        frame();
        io().DeltaTime = 1.0f; // never a double click
        io().AddMouseButtonEvent(button, true);
        frame();
        io().AddMouseButtonEvent(button, false);
        frames(3);
        io().DeltaTime = 1.0f / 60;
    }
    void click(std::uint64_t id, int column, int button = 0) { clickAt(at.at({id, column}), button); }
    void key(ImGuiKey key, ImGuiKey modifier = ImGuiKey_None) {
        if (modifier != ImGuiKey_None) {
            io().AddKeyEvent(modifier, true);
            frame();
        }
        io().AddKeyEvent(key, true);
        frame();
        io().AddKeyEvent(key, false);
        if (modifier != ImGuiKey_None) io().AddKeyEvent(modifier, false);
        frames(4);
    }
    void type(const char* text) {
        for (const char* c = text; *c; ++c) {
            io().AddInputCharacter(*c);
            frame();
        }
        frames(2);
    }
    // the newest open popup
    const ImGuiWindow* popup() const {
        const ImGuiContext& g = *GImGui;
        return g.OpenPopupStack.empty() ? nullptr : g.OpenPopupStack.back().Window;
    }
    // the n-th line of an open menu
    bool pick(int line) {
        const ImGuiWindow* menu = popup();
        if (!menu) return false;
        const ImGuiStyle& style = ImGui::GetStyle();
        const float height = ImGui::GetTextLineHeight();
        clickAt({menu->Pos.x + 20, menu->Pos.y + db::Grid::kMenuPadding + line * (height + db::Grid::kMenuSpacing) + height / 2});
        return true;
    }
    // the n-th button under `lines` lines of text in a dialog
    bool answer(const char* title, int lines, const std::vector<const char*>& buttons, int n) {
        const ImGuiWindow* dialog = ImGui::FindWindowByName(title);
        if (!dialog || !dialog->WasActive) return false;
        const ImGuiStyle& style = ImGui::GetStyle();
        float x = dialog->Pos.x + style.WindowPadding.x;
        for (int i = 0; i < n; ++i) x += ImGui::CalcTextSize(buttons[i]).x + style.FramePadding.x * 2 + style.ItemSpacing.x;
        const float y = dialog->Pos.y + ImGui::GetFrameHeight() + style.WindowPadding.y +
                        lines * (ImGui::GetTextLineHeight() + style.ItemSpacing.y) + ImGui::GetFrameHeight() / 2;
        clickAt({x + 5, y});
        return true;
    }
};

int keys() {
    Harness h;
    h.click(2, 1);
    h.key(ImGuiKey_Enter);
    CHECK(h.grid.Editing());
    h.type("new"); // the value was selected, so it is replaced
    h.key(ImGuiKey_Enter);
    CHECK(!h.grid.Editing());
    CHECK(h.value(2, 1) == "new" && h.applied.size() == 1);
    h.key(ImGuiKey_Enter); // Enter moved down
    CHECK(h.grid.Editing() && h.grid.selection.Contains(3));
    h.key(ImGuiKey_Escape);
    CHECK(!h.grid.Editing() && h.grid.selection.Contains(3)); // Escape only closed the editor
    CHECK(h.applied.size() == 1);

    h.type("xy"); // typing over a cell
    CHECK(h.grid.Editing());
    h.key(ImGuiKey_Tab);
    CHECK(h.value(3, 1) == "xy");
    CHECK(!h.grid.Editing());

    h.click(1, 1);
    h.key(ImGuiKey_F2);
    h.type("away");
    h.click(4, 0); // clicking elsewhere keeps what was typed
    CHECK(!h.grid.Editing() && h.value(1, 1) == "away");

    const size_t before = h.applied.size();
    h.key(ImGuiKey_Enter); // the id column is read only
    CHECK(!h.grid.Editing());
    h.key(ImGuiKey_Delete);
    CHECK(h.applied.size() == before);

    h.click(4, 1);
    h.key(ImGuiKey_Enter);
    h.key(ImGuiKey_Enter); // untouched: nothing is written
    CHECK(h.applied.size() == before);

    h.io().AddMousePosEvent(h.at.at({5, 1}).x, h.at.at({5, 1}).y);
    h.frame();
    for (int i = 0; i < 2; ++i) { // double click
        h.io().AddMouseButtonEvent(0, true);
        h.frame();
        h.io().AddMouseButtonEvent(0, false);
        h.frame();
    }
    h.frames(3);
    CHECK(h.grid.Editing());
    h.key(ImGuiKey_Escape);

    h.refuse = "no"; // a refused change leaves the data alone
    h.click(5, 1);
    h.type("z");
    h.key(ImGuiKey_Enter);
    CHECK(h.value(5, 1) == "n5");
    return 0;
}

int conflicts() {
    Harness h;
    h.click(2, 1);
    h.type("mine");
    h.data[1].cells[1] = "theirs"; // changes underneath
    h.publish();
    h.frames(2);
    CHECK(h.grid.Editing()); // what was typed stays
    h.key(ImGuiKey_Enter);
    CHECK(h.applied.empty()); // asked first
    CHECK(h.answer("Cell changed##grid", 3, {"Keep mine", "Take theirs"}, 1));
    CHECK(!h.grid.Editing() && h.applied.empty() && h.value(2, 1) == "theirs");

    h.click(2, 1);
    h.type("mine");
    h.data[1].cells[1] = "again";
    h.publish();
    h.frames(2);
    h.key(ImGuiKey_Enter);
    CHECK(h.answer("Cell changed##grid", 3, {"Keep mine", "Take theirs"}, 0));
    CHECK(h.value(2, 1) == "mine" && h.applied.size() == 1);

    // untouched while it changed: nothing to ask, nothing to write
    h.click(3, 1);
    h.key(ImGuiKey_Enter);
    h.data[2].cells[1] = "moved on";
    h.publish();
    h.frames(2);
    h.key(ImGuiKey_Enter);
    CHECK(!h.grid.Editing() && h.applied.size() == 1 && h.value(3, 1) == "moved on");

    // the editor follows its row through a sort and new data
    h.click(4, 1);
    h.type("kept");
    const db::GridSort descending{0, false};
    h.grid.SetSort(&descending, 1);
    h.frames(3);
    h.publish();
    h.frames(2);
    CHECK(h.grid.Editing());
    h.type("!");
    h.key(ImGuiKey_Enter);
    CHECK(h.value(4, 1) == "kept!");

    // the row disappears
    h.click(5, 1);
    h.type("lost");
    std::erase_if(h.data, [](const Record& r) { return r.id == 5; });
    h.publish();
    h.frames(2);
    CHECK(!h.grid.Editing());
    CHECK(h.applied.size() == 2);
    return 0;
}

int bulk() {
    Harness h;
    h.click(1, 1);
    h.key(ImGuiKey_DownArrow, ImGuiMod_Shift);
    h.key(ImGuiKey_Delete);
    CHECK(h.value(1, 1) == "" && h.value(2, 1) == "" && h.applied.size() == 2);

    ImGui::SetClipboardText("a\tred\nb\tgreen\n"); // a block from a spreadsheet
    h.click(3, 1);
    h.key(ImGuiKey_V, ImGuiMod_Ctrl);
    CHECK(h.value(3, 1) == "a" && h.value(3, 2) == "red" && h.value(4, 1) == "b" && h.value(4, 2) == "green");

    ImGui::SetClipboardText("same"); // one value fills a block
    h.click(1, 1);
    h.key(ImGuiKey_DownArrow, ImGuiMod_Shift);
    h.key(ImGuiKey_V, ImGuiMod_Ctrl);
    CHECK(h.value(1, 1) == "same" && h.value(2, 1) == "same");

    h.click(3, 1); // the grid's own copy pastes back as it was
    h.key(ImGuiKey_RightArrow, ImGuiMod_Shift);
    h.key(ImGuiKey_C, ImGuiMod_Ctrl);
    h.click(1, 1);
    h.key(ImGuiKey_V, ImGuiMod_Ctrl);
    CHECK(h.value(1, 1) == "a" && h.value(1, 2) == "red");

    h.click(2, 1, 1); // menu: copy cell, copy row, filter, edit, set null, delete
    CHECK(h.popup());
    const ImGuiStyle& style = ImGui::GetStyle();
    const ImGuiWindow* menu = h.popup();
    const float line = ImGui::GetTextLineHeight() + db::Grid::kMenuSpacing;
    const float separator = db::Grid::kMenuSpacing + 1.0f;
    h.clickAt({menu->Pos.x + 20, menu->Pos.y + db::Grid::kMenuPadding + 4 * line + separator + line / 2 - 2});
    CHECK(!h.value(2, 1));

    h.clickAt({h.at.at({1, 1}).x, h.at.at({2, 0}).y}, 1); // a NULL cell is not the caller's to draw
    menu = h.popup();
    CHECK(menu);
    h.clickAt({menu->Pos.x + 20, menu->Pos.y + db::Grid::kMenuPadding + 5 * line + separator + line / 2 - 2});
    CHECK(h.data.size() == 5); // asks first
    CHECK(h.answer("Delete rows?##grid", 1, {"Delete", "Cancel"}, 0));
    CHECK(h.data.size() == 4 && h.value(2, 0) == "<gone>");

    Harness big(60); // a large change is confirmed
    big.click(1, 1);
    big.key(ImGuiKey_A, ImGuiMod_Ctrl);
    big.key(ImGuiKey_Delete);
    CHECK(big.applied.empty());
    CHECK(big.answer("Change cells?##grid", 1, {"Change", "Cancel"}, 1));
    CHECK(big.applied.empty());
    big.key(ImGuiKey_Delete);
    CHECK(big.answer("Change cells?##grid", 1, {"Change", "Cancel"}, 0));
    CHECK(big.applied.size() == 180 && big.value(60, 0) == "60");
    return 0;
}

int pickers() {
    Harness h;
    const ImGuiStyle& style = ImGui::GetStyle();
    h.click(1, 2);
    h.key(ImGuiKey_Enter);
    CHECK(h.grid.Editing());
    CHECK(h.pick(1)); // second choice
    CHECK(!h.grid.Editing() && h.value(1, 2) == "green");

    h.click(1, 3);
    h.key(ImGuiKey_Enter);
    const ImGuiWindow* calendar = h.popup();
    CHECK(calendar);
    // march 2026 starts on a sunday: the 1st ends the first week
    const float side = ImGui::GetFrameHeight() * 1.3f;
    h.clickAt({calendar->Pos.x + style.WindowPadding.x + 6 * (side + style.ItemSpacing.x) + side / 2,
               calendar->Pos.y + style.WindowPadding.y + ImGui::GetFrameHeight() + style.ItemSpacing.y +
                   ImGui::GetFrameHeight() / 2});
    CHECK(h.value(1, 3) == "2026-03-01 08:30"); // the time is kept
    return 0;
}

// a date with a time waits for Save; the parts not touched are written back as they were
int dateAndTime() {
    Harness h;
    h.grid.columns[3].time = true;
    const ImGuiStyle& style = ImGui::GetStyle();
    const float side = ImGui::GetFrameHeight() * 1.3f;
    // the last day of march 2026's first week, a sunday
    const auto firstOfMarch = [&](const ImGuiWindow* picker) {
        h.clickAt({picker->Pos.x + style.WindowPadding.x + 6 * (side + style.ItemSpacing.x) + side / 2,
                   picker->Pos.y + style.WindowPadding.y + ImGui::GetFrameHeight() + style.ItemSpacing.y +
                       ImGui::GetFrameHeight() / 2});
    };
    h.click(1, 3);
    h.key(ImGuiKey_Enter);
    CHECK(h.popup());
    firstOfMarch(h.popup());
    CHECK(h.grid.Editing() && h.applied.empty()); // a day alone does not save
    h.key(ImGuiKey_Enter);
    CHECK(!h.grid.Editing() && h.value(1, 3) == "2026-03-01 08:30");

    // fraction, zone, separator and seconds survive
    h.data[1].cells[3] = "2026-03-10T23:05:09.250+02:00";
    h.publish();
    h.frames(3);
    h.click(2, 3);
    h.key(ImGuiKey_Enter);
    CHECK(h.popup());
    int scrolled = 0; // each list shows the current time: 23 and 05 are below the first screen or not
    for (const ImGuiWindow* window : GImGui->Windows) {
        if (window->Active && std::string(window->Name).find("##hours") != std::string::npos) scrolled += window->Scroll.y > 0;
    }
    CHECK(scrolled == 1);
    firstOfMarch(h.popup());
    h.key(ImGuiKey_Enter);
    CHECK(h.value(2, 3) == "2026-03-01T23:05:09.250+02:00");

    // escape abandons the pick
    h.click(3, 3);
    h.key(ImGuiKey_Enter);
    firstOfMarch(h.popup());
    h.key(ImGuiKey_Escape);
    CHECK(!h.grid.Editing() && h.value(3, 3) == "2026-03-10 08:30");

    // saving what was not touched writes nothing, even if it cannot be read
    const std::size_t before = h.applied.size();
    h.data[3].cells[3] = "soon";
    h.publish();
    h.frames(3);
    h.click(4, 3);
    h.key(ImGuiKey_Enter);
    h.key(ImGuiKey_Enter);
    CHECK(!h.grid.Editing() && h.value(4, 3) == "soon" && h.applied.size() == before);
    return 0;
}

// scrolling the editor out of sight neither writes nor drops what is being typed
int scrolling() {
    for (bool sideways : {true, false}) {
        Harness h(200);
        h.grid.flags = ImGuiTableFlags_ScrollX | ImGuiTableFlags_ScrollY;
        for (int i = 0; i < 8; ++i) h.grid.columns.push_back({"extra" + std::to_string(i), 200.0f, ImGuiTableColumnFlags_WidthFixed});
        for (Record& r : h.data) r.cells.resize(12, "-");
        h.publish();
        h.frames(3);
        h.click(2, 1);
        h.type("half");
        h.io().AddMousePosEvent(300, 300);
        h.frame();
        for (int i = 0; i < 40; ++i) {
            h.io().AddMouseWheelEvent(sideways ? -3.0f : 0.0f, sideways ? 0.0f : -3.0f);
            h.frame();
        }
        h.frames(3);
        CHECK(h.at.count({sideways ? 3u : 4u, 0}) == 0); // the edit is out of sight
        CHECK(h.grid.Editing() && h.applied.empty());
        for (int i = 0; i < 80; ++i) {
            h.io().AddMouseWheelEvent(sideways ? 3.0f : 0.0f, sideways ? 0.0f : 3.0f);
            h.frame();
        }
        h.frames(3);
        h.type("!");
        h.key(ImGuiKey_Enter);
        CHECK(h.value(2, 1) == "half!" && h.applied.size() == 1);
    }
    return 0;
}

int readOnlyWithoutCallback() {
    Harness h;
    h.grid.hooks.edit = nullptr;
    h.click(1, 1);
    h.key(ImGuiKey_Enter);
    h.type("x");
    h.key(ImGuiKey_Delete);
    CHECK(!h.grid.Editing() && h.applied.empty());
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
    int result = keys();
    if (result == 0) result = conflicts();
    if (result == 0) result = bulk();
    if (result == 0) result = pickers();
    if (result == 0) result = dateAndTime();
    if (result == 0) result = scrolling();
    if (result == 0) result = readOnlyWithoutCallback();
    ImGui::DestroyContext();
    return result;
}
