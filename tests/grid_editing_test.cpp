// editing through mouse and keyboard events, including data that changes underneath
#include "database/grid/grid.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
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
    h.clickAt({menu->Pos.x + 20, menu->Pos.y + db::Grid::kMenuPadding + 5 * line + separator + line / 2 - 2});
    CHECK(!h.value(2, 1));

    h.clickAt({h.at.at({1, 1}).x, h.at.at({2, 0}).y}, 1); // a NULL cell is not the caller's to draw
    menu = h.popup();
    CHECK(menu);
    h.clickAt({menu->Pos.x + 20, menu->Pos.y + db::Grid::kMenuPadding + 7 * line + separator + line / 2 - 2});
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

// the record alone: what undoes together, and what drops out
int changeLog() {
    db::ChangeLog log;
    log.Begin();
    log.Set(1, 0, "b", false, "a");
    log.Set(2, 0, "b", false, "a");
    log.End();
    CHECK(log.Count() == 2 && log.CanUndo());
    log.Undo();
    CHECK(log.Empty() && log.CanRedo());
    log.Redo();
    CHECK(log.Count() == 2);

    log.Begin();
    log.Set(1, 0, "c", false, "not asked"); // the first "was" stays
    log.End();
    CHECK(log.Find(1, 0)->value == "c" && log.Find(1, 0)->was == "a" && !log.CanRedo());
    log.Begin();
    log.Set(1, 0, "a", false); // back to what the data has
    log.End();
    CHECK(!log.Find(1, 0) && log.Count() == 1);
    log.Begin();
    log.Set(3, 0, "", true, "", false); // NULL is not the empty string
    log.End();
    CHECK(log.Find(3, 0)->null);

    log.Begin();
    const std::uint64_t added = log.Add({std::nullopt, "x"});
    log.End();
    CHECK(db::ChangeLog::IsNew(added));
    log.Begin();
    log.Set(added, 0, "y", false);
    log.Remove(2); // its edit is not saved, but comes back with it
    log.End();
    CHECK(log.Set().edits.size() == 1 && log.Set().removed == std::vector<std::uint64_t>{2});
    CHECK(log.Set().added.size() == 1 && log.Set().added[0][0] == "y" && log.Count() == 3);
    log.Begin();
    log.Set(2, 0, "z", false, "a"); // no editing what is being deleted
    log.End();
    CHECK(log.Find(2, 0)->value == "b");

    log.Discard();
    CHECK(log.Empty());
    log.Undo(); // discarding is a step like any other
    CHECK(log.Count() == 3 && (*log.Added(added))[0] == "y" && log.IsRemoved(2));
    log.Clear();
    CHECK(log.Empty() && !log.CanUndo() && !log.CanRedo());

    for (int i = 0; i < 150; ++i) {
        log.Begin();
        log.Set(1, 0, std::to_string(i), false, "a");
        log.End();
    }
    for (int i = 0; i < 150; ++i) log.Undo();
    CHECK(log.Find(1, 0)->value == "49"); // only so many steps are kept
    return 0;
}

// changes wait in the grid until saved
int pending() {
    Harness h;
    std::vector<db::GridChangeSet> saved;
    h.grid.hooks.save = [&](const db::GridChangeSet& set, const db::SaveDone& done) {
        if (!h.refuse.empty()) return done(h.refuse);
        saved.push_back(set);
        done({});
    };
    h.frames(2);
    const ImVec2 name2 = h.at.at({2, 1}); // a changed cell is no longer the owner's to draw
    const ImVec2 name3 = h.at.at({3, 1});

    h.clickAt(name2);
    h.type("mine");
    h.key(ImGuiKey_Enter);
    CHECK(h.applied.empty() && h.value(2, 1) == "n2"); // nothing written
    CHECK(h.grid.Changes().Count() == 1 && h.grid.Changes().Find(2, 1)->value == "mine");
    CHECK(h.grid.Changes().Find(2, 1)->was == "n2");
    CHECK(!h.at.count({2, 1}) && h.at.count({2, 0}));
    h.clickAt(name2);
    h.key(ImGuiKey_C, ImGuiMod_Ctrl); // what is shown is what is copied
    CHECK(std::string(ImGui::GetClipboardText()) == "mine");

    h.key(ImGuiKey_Z, ImGuiMod_Ctrl);
    CHECK(h.grid.Changes().Empty() && h.at.count({2, 1}));
    h.key(ImGuiKey_Y, ImGuiMod_Ctrl);
    CHECK(h.grid.Changes().Count() == 1);

    // a paste is one step
    h.clickAt(name3);
    h.key(ImGuiKey_DownArrow, ImGuiMod_Shift);
    ImGui::SetClipboardText("both");
    h.key(ImGuiKey_V, ImGuiMod_Ctrl);
    CHECK(h.grid.Changes().Count() == 3);
    h.key(ImGuiKey_Z, ImGuiMod_Ctrl);
    CHECK(h.grid.Changes().Count() == 1);

    // the data changes under a change: it stays, and says what it was made from
    for (Record& r : h.data) {
        if (r.id == 2) r.cells[1] = "theirs";
    }
    h.publish();
    h.frames(2);
    CHECK(h.grid.Changes().Find(2, 1)->was == "n2" && h.grid.Changes().Find(2, 1)->value == "mine");

    // sorting moves the row and its change together
    const db::GridSort down{0, false};
    h.grid.SetSort(&down, 1);
    h.frames(2);
    h.clickAt({name3.x, h.at.at({2, 0}).y}); // row 2 is now where row 4 was
    h.key(ImGuiKey_C, ImGuiMod_Ctrl);
    CHECK(h.grid.selection.Contains(2) && std::string(ImGui::GetClipboardText()) == "mine");
    h.grid.SetSort(nullptr, 0);
    h.frames(2);

    // an added row shows whatever the filter, and takes the cursor
    h.grid.AddValueFilter({1, "n5", false, "n5"});
    h.grid.AddRow();
    h.frames(3);
    CHECK(h.grid.selection.Size == 1 && h.grid.selection.Contains(db::ChangeLog::kNewRow | 1));
    h.type("fresh"); // in its first writable column
    h.key(ImGuiKey_Enter);
    h.grid.ClearValueFilters();
    h.frames(2);
    CHECK(h.grid.Changes().Set().added.size() == 1);
    CHECK(h.grid.Changes().Set().added[0][1] == "fresh" && !h.grid.Changes().Set().added[0][0]);

    // duplicate and delete from the menu; keys are not copied
    const ImVec2 name4 = h.at.at({4, 1});
    const auto menu = [&](int line) {
        h.clickAt(name4, 1);
        const ImGuiWindow* window = h.popup();
        if (!window) return false;
        const float height = ImGui::GetTextLineHeight();
        h.clickAt({window->Pos.x + 20, window->Pos.y + db::Grid::kMenuPadding +
                                           line * (height + db::Grid::kMenuSpacing) +
                                           2 * (db::Grid::kMenuSpacing + 1) + height / 2 - 2});
        return true;
    };
    CHECK(menu(9)); // duplicate
    CHECK(h.grid.Changes().Set().added.size() == 2);
    CHECK(h.grid.Changes().Set().added[1][1] == "n4" && !h.grid.Changes().Set().added[1][0]);
    CHECK(menu(10)); // delete
    CHECK(h.grid.Changes().IsRemoved(4) && h.value(4, 1) == "n4");
    h.clickAt(name4);
    h.key(ImGuiKey_Enter);
    CHECK(!h.grid.Editing()); // not a row on its way out
    CHECK(menu(10)); // restore
    CHECK(!h.grid.Changes().IsRemoved(4));
    CHECK(menu(10));

    h.refuse = "no connection";
    const std::size_t waiting = h.grid.Changes().Count();
    h.grid.Save();
    h.frames(2);
    CHECK(saved.empty() && h.grid.Changes().Count() == waiting);
    h.refuse.clear();
    h.grid.Save();
    h.frames(2);
    CHECK(saved.size() == 1 && h.grid.Changes().Empty() && !h.grid.Changes().CanUndo());
    CHECK(saved[0].edits.size() == 1 && saved[0].edits[0].rowId == 2 && saved[0].edits[0].was == "n2");
    CHECK(saved[0].added.size() == 2 && saved[0].removed == std::vector<std::uint64_t>{4});

    // however many cells, nothing to confirm: it can be undone
    Harness many(150);
    many.grid.hooks.save = [](const db::GridChangeSet&, const db::SaveDone& done) { done({}); };
    many.frames(2);
    many.click(1, 1);
    many.key(ImGuiKey_A, ImGuiMod_Ctrl);
    many.key(ImGuiKey_Delete);
    CHECK(many.grid.Changes().Count() > db::Grid::kConfirmAbove);
    return 0;
}

// a save that answers later, from another thread
int backgroundSave() {
    // done after the grid has gone
    db::SaveDone late;
    {
        Harness gone;
        gone.grid.hooks.save = [&](const db::GridChangeSet&, db::SaveDone answer) { late = std::move(answer); };
        gone.frames(2);
        gone.click(2, 1);
        gone.type("xy");
        gone.key(ImGuiKey_Enter);
        CHECK(!gone.grid.Editing());
        CHECK(gone.grid.Changes().Count() == 1);
        gone.grid.Save();
    }
    CHECK(late);
    late({});
    Harness h;
    db::SaveDone done;
    int calls = 0;
    h.grid.hooks.save = [&](const db::GridChangeSet&, db::SaveDone answer) {
        ++calls;
        done = std::move(answer);
    };
    h.frames(2);
    const ImVec2 name2 = h.at.at({2, 1});
    const ImVec2 name3 = h.at.at({3, 1});
    h.clickAt(name2);
    h.type("mine");
    h.key(ImGuiKey_Enter);

    h.grid.Save();
    h.frames(2);
    CHECK(h.grid.Saving() && calls == 1 && h.grid.Changes().Count() == 1);
    h.grid.Save(); // one at a time
    h.clickAt(name3);
    h.key(ImGuiKey_Enter);
    h.type("x");
    h.key(ImGuiKey_Delete);
    h.key(ImGuiKey_Z, ImGuiMod_Ctrl);
    h.grid.AddRow();
    h.grid.DiscardChanges();
    h.frames(2);
    CHECK(calls == 1 && !h.grid.Editing() && h.grid.Changes().Count() == 1); // all locked
    h.clickAt(name2);
    h.key(ImGuiKey_C, ImGuiMod_Ctrl); // but still there to read
    CHECK(std::string(ImGui::GetClipboardText()) == "mine");

    std::thread([&] { done("the server said no"); }).join();
    h.frames(2);
    CHECK(!h.grid.Saving() && h.grid.Changes().Count() == 1 && h.grid.Changes().CanUndo());

    h.grid.Save(); // again, and this time it takes
    h.frames(2);
    std::thread([&] {
        for (Record& r : h.data) {
            if (r.id == 2) r.cells[1] = "mine";
        }
        h.publish();
        done({});
        done("too late"); // only the first answer counts
    }).join();
    h.frames(2);
    CHECK(!h.grid.Saving() && h.grid.Changes().Empty() && !h.grid.Changes().CanUndo());

    // an owner that drops done: the changes stay, and can be saved again
    h.clickAt(name3);
    h.type("other");
    h.key(ImGuiKey_Enter);
    h.grid.Save();
    h.frames(2);
    CHECK(h.grid.Saving());
    done = nullptr;
    h.frames(2);
    CHECK(!h.grid.Saving() && h.grid.Changes().Count() == 1);

    h.grid.hooks.save = [](const db::GridChangeSet&, const db::SaveDone&) { throw std::runtime_error("boom"); };
    h.grid.Save();
    h.frames(2);
    CHECK(!h.grid.Saving() && h.grid.Changes().Count() == 1);

    return 0;
}

// the view as CSV, and figures under it and of a selection
int exportAndTotals() {
    db::Tally tally;
    for (const char* value : {"2", "3.5", "x", "", "-1", "inf", "7 "}) tally.Add(value);
    CHECK(tally.values == 7 && tally.numbers == 3);
    CHECK(tally.Text(db::Total::Sum) == "Sum 4.5" && tally.Text(db::Total::Average) == "Average 1.5");
    CHECK(tally.Text(db::Total::Min) == "Min -1" && tally.Text(db::Total::Max) == "Max 3.5");
    CHECK(db::Tally{}.Text(db::Total::Sum).empty() && db::Tally{}.Text(db::Total::Count) == "Count 0");

    Harness h(3);
    h.data[0].cells[1] = "a,\"b\"";
    h.data[1].cells[1] = "";
    h.data[2].cells[1].reset();
    h.publish();
    h.frames(2);
    CHECK(h.grid.Csv() == "id,name,choice,date\n"
                          "1,\"a,\"\"b\"\"\",red,2026-03-10 08:30\n"
                          "2,\"\",red,2026-03-10 08:30\n"
                          "3,,red,2026-03-10 08:30\n");

    const db::GridSort down{0, false};
    h.grid.SetSort(&down, 1);
    h.grid.AddValueFilter({1, "", true, "NULL"});
    h.frames(2);
    CHECK(h.grid.Csv() == "id,name,choice,date\n3,,red,2026-03-10 08:30\n");
    h.grid.ClearValueFilters();
    h.frames(2);
    CHECK(h.grid.Csv().find("\n3,") < h.grid.Csv().find("\n1,"));

    // as shown: pending values and added rows, not the rows going
    Harness p(3);
    std::string given;
    p.grid.hooks.save = [](const db::GridChangeSet&, const db::SaveDone& done) { done({}); };
    p.grid.hooks.exportCsv = [&](std::string csv) {
        given = std::move(csv);
        return std::string("written");
    };
    p.frames(2);
    p.click(2, 1);
    p.type("zz");
    p.key(ImGuiKey_Enter);
    p.grid.AddRow();
    p.frames(3);
    p.key(ImGuiKey_Escape);
    CHECK(p.grid.Csv().find("2,zz,") != std::string::npos);
    const std::string shown = p.grid.Csv();
    CHECK(std::count(shown.begin(), shown.end(), '\n') == 5);

    // totals: the column's own, over what passes the filter
    Harness t(4);
    t.grid.columns[0].total = db::Total::Sum;
    const auto drawn = [&] {
        t.frames(3);
        return t.grid.FooterText(0);
    };
    CHECK(drawn() == "Sum 10");
    t.grid.columns[0].total = db::Total::Max;
    CHECK(drawn() == "Max 4");
    t.grid.AddValueFilter({1, "n2", false, "n2"});
    CHECK(drawn() == "Max 2");
    t.grid.ClearValueFilters();
    t.grid.columns[0].total = db::Total::None;
    CHECK(drawn().empty());

    // a large table is added up off the UI thread
    Harness large(30000);
    large.grid.columns[0].total = db::Total::Count;
    large.frames(2);
    for (int i = 0; i < 200 && large.grid.FooterText(0).empty(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        large.frame();
    }
    CHECK(large.grid.FooterText(0) == "Count 30000");

    // the selection adds up beside the row count
    t.click(2, 0);
    CHECK(t.grid.Summary().empty()); // one cell says it itself
    t.key(ImGuiKey_DownArrow, ImGuiMod_Shift);
    CHECK(t.grid.Summary() == "| Sum 5  Average 2.5  Min 2  Max 3");
    return 0;
}

// filters of one column: contains, a range, picked values, by code and by the popup
int columnFilters() {
    using F = db::ValueFilter;
    CHECK(F::Contains(0, "lo").Passes("HeLLo", false) && !F::Contains(0, "lo").Passes("", true));
    const F numbers = F::Range(0, "2", "10");
    CHECK(numbers.Passes("2", false) && numbers.Passes("10", false) && numbers.Passes("9.5", false));
    CHECK(!numbers.Passes("1", false) && !numbers.Passes("11", false) && !numbers.Passes("abc", false));
    const F days = F::Range(0, "2026-03-01", "2026-03-10"); // the last day with its times
    CHECK(days.Passes("2026-03-10 23:59", false) && !days.Passes("2026-03-11", false));
    CHECK(!days.Passes("2026-02-28", false));
    CHECK(F::Range(0, "", "5").Passes("-3", false) && F::Range(0, "5", "").Describe() == " >= 5");
    const F some = F::OneOf(0, {"b", "a"});
    CHECK(some.Passes("a", false) && !some.Passes("c", false) && !some.Passes("", true));
    CHECK(F::OneOf(0, {}, true).Passes("", true) && some.Describe() == " in a, b");

    Harness h(12);
    h.data[4].cells[1].reset();
    h.publish();
    h.frames(2);
    const auto ids = [&] {
        std::string out;
        const auto view = h.grid.View();
        for (int i = 0; i < view->size(); ++i) {
            out += std::to_string(view->source->RowId(view->Row(view->Position(i)))) + " ";
        }
        return out;
    };
    h.grid.AddValueFilter(F::Range(0, "3", "6"));
    h.frames(2);
    CHECK(ids() == "3 4 5 6 ");
    h.grid.AddValueFilter(F::Contains(1, "N")); // filters combine
    h.frames(2);
    CHECK(ids() == "3 4 6 ");
    h.grid.AddValueFilter(F::OneOf(0, {"1", "12"}, false)); // and a column has one
    h.frames(2);
    CHECK(ids() == "1 12 " && h.grid.ValueFilters().size() == 2);
    h.grid.ClearValueFilters();
    h.frames(2);

    // the popup, as the menu asks for it
    h.grid.EditColumnFilter(0);
    h.frames(3);
    CHECK(h.popup());
    h.key(ImGuiKey_Escape);
    CHECK(!h.popup() && h.grid.ValueFilters().empty());

    h.grid.EditColumnFilter(1); // contains: the field has the keyboard, Enter applies
    h.frames(3);
    h.type("n1");
    h.key(ImGuiKey_Enter);
    CHECK(!h.popup() && ids() == "1 10 11 12 ");
    CHECK(h.grid.ValueFilters()[0].kind == F::Kind::Contains);

    h.grid.EditColumnFilter(1); // opens on what is there
    h.frames(3);
    h.key(ImGuiKey_Enter);
    CHECK(ids() == "1 10 11 12 ");
    h.grid.ClearValueFilters();
    h.frames(2);
    // the value list, opened on the values a filter already keeps
    const auto list = []() -> const ImGuiWindow* {
        for (const ImGuiWindow* window : GImGui->Windows) {
            if (window->WasActive && std::string(window->Name).find("/values_") != std::string::npos) return window;
        }
        return nullptr;
    };
    const auto tick = [&](int line) { // the n-th box of the list
        const ImGuiWindow* child = list();
        if (!child) return false;
        const ImGuiStyle& style = ImGui::GetStyle();
        const float side = ImGui::GetFrameHeight();
        h.clickAt({child->Pos.x + style.WindowPadding.x + side / 2,
                   child->Pos.y + style.WindowPadding.y + line * (side + style.ItemSpacing.y) + side / 2});
        return true;
    };
    const auto apply = [&] {
        const ImGuiWindow* child = list();
        const ImGuiWindow* window = h.popup();
        if (!child || !window) return false;
        h.clickAt({window->Pos.x + db::Grid::kMenuPadding + 10,
                   child->Pos.y + child->Size.y + ImGui::GetStyle().ItemSpacing.y + ImGui::GetFrameHeight() / 2});
        return true;
    };
    h.data[4].cells[2] = "green";
    h.publish();
    h.grid.AddValueFilter(F::OneOf(2, {"red", "green"}));
    h.frames(2);
    h.grid.EditColumnFilter(2);
    h.frames(4);
    CHECK(tick(0)); // green, first in order: left out
    CHECK(apply());
    CHECK(!h.popup() && h.grid.ValueFilters()[0].values == std::vector<std::string>{"red"});
    CHECK(h.grid.View()->size() == 11);
    h.grid.EditColumnFilter(2); // green is still offered, unticked
    h.frames(4);
    CHECK(tick(0));
    CHECK(apply());
    CHECK(h.grid.ValueFilters().empty() && h.grid.View()->size() == 12); // nothing left out: no filter
    return 0;
}

// cells that new data changes light up for a moment
int flashing() {
    Harness h(40);
    h.grid.flashChanges = true;
    h.grid.flashSeconds = 1.0f;
    h.frames(3);
    const ImU32 flash = db::GridColors::FromStyle().flash & ~IM_COL32_A_MASK;
    // how many cells are lit: each is one filled rectangle
    const auto lit = [&] {
        h.frame();
        int vertices = 0;
        for (const ImDrawList* list : ImGui::GetDrawData()->CmdLists) {
            for (const ImDrawVert& v : list->VtxBuffer) {
                vertices += (v.col & ~IM_COL32_A_MASK) == flash && (v.col >> IM_COL32_A_SHIFT) > 0 &&
                            (v.col >> IM_COL32_A_SHIFT) < 255;
            }
        }
        return vertices;
    };
    CHECK(lit() == 0); // the first sight of a value is not a change
    h.publish();
    CHECK(lit() == 0); // nor is the same value again
    h.data[1].cells[1] = "changed";
    h.publish();
    const int one = lit();
    CHECK(one > 0);
    h.data[2].cells[1].reset(); // to NULL counts
    h.publish();
    CHECK(lit() == one * 2);
    h.io().DeltaTime = 2.0f; // and it passes
    h.frame();
    h.io().DeltaTime = 1.0f / 60;
    CHECK(lit() == 0);

    const db::GridSort down{0, false}; // rows that move have not changed
    h.grid.SetSort(&down, 1);
    h.frames(2);
    h.publish();
    CHECK(lit() == 0);
    h.grid.SetSort(nullptr, 0);
    h.frames(2);

    // a row out of sight is not followed: no flash on coming back to it
    h.grid.scrollToRow = 39;
    h.frames(3);
    h.data[0].cells[1] = "while away";
    h.publish();
    h.frames(2);
    h.grid.scrollToRow = 0;
    h.frames(1);
    CHECK(lit() == 0);

    h.grid.flashChanges = false;
    h.data[1].cells[1] = "again";
    h.publish();
    CHECK(lit() == 0);
    return 0;
}

// fill down from the keyboard, and by dragging the handle
int fill() {
    Harness h(8);
    h.frames(2);
    const auto name = [&](int id) { return h.value(id, 1).value_or("NULL"); };
    h.click(2, 1);
    h.key(ImGuiKey_DownArrow, ImGuiMod_Shift);
    h.key(ImGuiKey_DownArrow, ImGuiMod_Shift);
    h.key(ImGuiKey_D, ImGuiMod_Ctrl); // the top row down the block
    CHECK(name(2) == "n2" && name(3) == "n2" && name(4) == "n2" && name(5) == "n5");
    h.click(6, 1);
    h.key(ImGuiKey_D, ImGuiMod_Ctrl); // one cell takes the one above
    CHECK(name(6) == "n5");

    // the handle: bottom right of the block
    const auto handle = [&](std::uint64_t id, int column) {
        const ImGuiTable* table = nullptr;
        for (int i = 0; i < GImGui->Tables.GetMapSize(); ++i) {
            const ImGuiTable* t = GImGui->Tables.TryGetMapData(i);
            if (t && t->LastFrameActive == ImGui::GetFrameCount()) table = t;
        }
        const float y = h.at.at({id, column}).y - 5 + ImGui::GetTextLineHeight();
        return ImVec2(table->Columns[column].MaxX - 8, y - 3);
    };
    const auto drag = [&](ImVec2 from, ImVec2 to) {
        h.io().AddMousePosEvent(from.x, from.y);
        h.frame();
        h.io().DeltaTime = 1.0f;
        h.io().AddMouseButtonEvent(0, true);
        h.frame();
        h.io().AddMousePosEvent(to.x, to.y);
        h.frames(3);
        h.io().AddMouseButtonEvent(0, false);
        h.frames(3);
        h.io().DeltaTime = 1.0f / 60;
    };
    h.data[0].cells[1] = "a";
    h.data[1].cells[1] = "b";
    h.publish();
    h.frames(2);
    h.click(1, 1);
    h.key(ImGuiKey_DownArrow, ImGuiMod_Shift);
    drag(handle(2, 1), h.at.at({7, 1})); // two values, over and over
    CHECK(name(3) == "a" && name(4) == "b" && name(5) == "a" && name(6) == "b" && name(7) == "a");
    CHECK(name(8) == "n8" && h.grid.selection.Size == 7); // all of it selected after

    h.click(8, 1);
    drag(handle(8, 1), h.at.at({6, 1})); // upwards too
    CHECK(name(7) == "n8" && name(6) == "n8" && name(5) == "a");

    h.click(3, 1);
    drag(handle(3, 1), h.at.at({3, 2})); // sideways, into a column with choices
    CHECK(h.value(3, 2) == "a");

    h.click(4, 1); // let go inside the block, or Escape on the way: nothing
    const std::size_t before = h.applied.size();
    drag(handle(4, 1), h.at.at({4, 1}));
    const ImVec2 from = handle(4, 1), to = h.at.at({7, 1});
    h.io().AddMousePosEvent(from.x, from.y);
    h.frame();
    h.io().AddMouseButtonEvent(0, true);
    h.frame();
    h.io().AddMousePosEvent(to.x, to.y);
    h.frames(2);
    h.io().AddKeyEvent(ImGuiKey_Escape, true);
    h.frame();
    h.io().AddKeyEvent(ImGuiKey_Escape, false);
    h.io().AddMouseButtonEvent(0, false);
    h.frames(3);
    CHECK(h.applied.size() == before && h.grid.selection.Contains(4));

    h.click(2, 0); // a read only column has none
    h.key(ImGuiKey_DownArrow, ImGuiMod_Shift);
    h.key(ImGuiKey_D, ImGuiMod_Ctrl);
    CHECK(h.applied.size() == before);

    // with pending changes a fill is one step
    Harness p(6);
    p.grid.hooks.save = [](const db::GridChangeSet&, const db::SaveDone& done) { done({}); };
    p.frames(2);
    p.click(1, 1);
    for (int i = 0; i < 4; ++i) p.key(ImGuiKey_DownArrow, ImGuiMod_Shift);
    p.key(ImGuiKey_D, ImGuiMod_Ctrl);
    CHECK(p.grid.Changes().Count() == 4);
    p.key(ImGuiKey_Z, ImGuiMod_Ctrl);
    CHECK(p.grid.Changes().Empty());
    return 0;
}

int savedViews() {
    using F = db::ValueFilter;
    // the text form keeps everything, odd characters included
    db::SavedView odd{"a\tb\\c\n"};
    odd.text = "x\r\ny";
    odd.columns = {{"name", 120.5f, true, db::Total::Count, true}};
    odd.filters = {{"name", F::OneOf(-1, {"b\tc", "", "a"}, true)}, {"id", F::Range(-1, "2", "")}};
    odd.sorts = {{"name", false}};
    CHECK(db::ReadViews(db::WriteViews({odd, {"empty"}})) == (std::vector<db::SavedView>{odd, {"empty"}}));
    CHECK(db::ReadViews("").empty() && db::ReadViews("something else\nview\ta\n").empty());
    // bad lines are passed over
    const auto mended = db::ReadViews("gridviews\t1\ntext\tearly\nview\ta\ncolumn\tn\tnan\t0\t99\nwhere\tn\t9\t0\tv\t\t\n"
                                      "column\tn\twide\t0\t0\nrubbish\n");
    CHECK(mended.size() == 1 && mended[0].filters.empty() && mended[0].columns.size() == 1);
    CHECK(mended[0].columns[0].width == 0.0f && mended[0].columns[0].total == db::Total::None);

    Harness h(12);
    h.grid.flags = ImGuiTableFlags_Resizable | ImGuiTableFlags_Reorderable | ImGuiTableFlags_Hideable |
                   ImGuiTableFlags_Sortable | ImGuiTableFlags_SortMulti | ImGuiTableFlags_SortTristate;
    h.grid.filterEnabled = true;
    h.grid.savedViews = true;
    int changes = 0;
    h.grid.hooks.viewsChanged = [&](const std::vector<db::SavedView>&) { ++changes; };
    h.frames(3);
    const auto table = [] {
        ImGuiTable* found = nullptr;
        for (int i = 0; i < GImGui->Tables.GetMapSize(); ++i) {
            ImGuiTable* t = GImGui->Tables.TryGetMapData(i);
            if (t && t->LastFrameActive == ImGui::GetFrameCount()) found = t;
        }
        return found;
    };
    const auto order = [&] {
        std::string out;
        const ImGuiTable* t = table();
        for (int i = 0; i < t->ColumnsCount; ++i) {
            const int column = t->DisplayOrderToIndex[i];
            if (t->Columns[column].IsEnabled) out += std::to_string(column) + " ";
        }
        return out;
    };
    const auto first = [&] {
        const auto view = h.grid.View();
        return view->size() ? view->source->RowId(view->Row(view->Position(0))) : 0;
    };

    h.grid.SaveView("plain");
    h.frames(2);
    CHECK(changes == 1 && h.grid.Views().size() == 1 && h.grid.Views()[0].columns.size() == 4);

    // arrange it: a filter, a sort, a column moved, one hidden, one widened, a total
    h.grid.AddValueFilter(F::Range(0, "3", "6"));
    const db::GridSort down{0, false};
    h.grid.SetSort(&down, 1);
    ImGui::TableSetColumnDisplayOrder(table(), 2, 0);
    table()->Columns[3].IsUserEnabledNextFrame = false;
    table()->Columns[1].WidthRequest = 200.0f;
    h.grid.columns[0].total = db::Total::Count;
    h.frames(3);
    CHECK(order() == "2 0 1 " && first() == 6);
    h.grid.SaveView("narrow");
    h.frames(2);
    CHECK(h.grid.Views().size() == 2);
    const db::SavedView narrow = h.grid.Views()[1];
    CHECK(narrow.filters.size() == 1 && narrow.sorts.size() == 1 && narrow.columns[0].name == "choice");

    h.grid.ApplyView("plain");
    h.frames(4);
    CHECK(order() == "0 1 2 3 " && first() == 1 && h.grid.View()->size() == 12);
    CHECK(h.grid.ValueFilters().empty() && h.grid.Sorts().empty());
    CHECK(table()->Columns[1].WidthGiven == 120.0f && h.grid.columns[0].total == db::Total::None);

    h.grid.ApplyView("narrow");
    h.frames(4);
    CHECK(order() == "2 0 1 " && first() == 6 && h.grid.View()->size() == 4);
    CHECK(table()->Columns[1].WidthGiven == 200.0f && h.grid.columns[0].total == db::Total::Count);
    CHECK(table()->Columns[0].SortDirection == ImGuiSortDirection_Descending); // the header says so too
    CHECK(h.grid.Sorts() == std::vector<db::GridSort>{down});

    // columns that came and went since
    db::SavedView stale = narrow;
    stale.name = "stale";
    stale.columns.insert(stale.columns.begin(), {"gone", 50.0f, true});
    stale.filters.push_back({"gone", F::Contains(-1, "x")});
    stale.sorts.push_back({"gone", true});
    std::erase_if(stale.columns, [](const db::SavedView::Column& c) { return c.name == "choice"; });
    h.grid.ApplyView("plain");
    h.frames(3);
    h.grid.SetViews({h.grid.Views()[0], stale});
    h.grid.ApplyView("stale");
    h.frames(4);
    CHECK(order() == "0 1 2 " && h.grid.ValueFilters().size() == 1 && h.grid.Sorts().size() == 1);
    h.grid.ApplyView("no such view");
    h.frames(3);
    CHECK(h.grid.View()->size() == 4);

    // saved before the table has been drawn: kept until it has
    Harness later(3);
    later.grid.SetViews({narrow});
    later.grid.flags = h.grid.flags;
    Harness fresh(12);
    fresh.grid.flags = h.grid.flags;
    fresh.grid.SetViews({narrow});
    const std::string name = "fresh" + fresh.table;
    fresh.grid.ApplyView("narrow");
    ImGui::NewFrame();
    ImGui::Begin("w2");
    fresh.grid.Render(name.c_str()); // a table's first frame
    ImGui::End();
    ImGui::Render();
    for (int i = 0; i < 3; ++i) {
        ImGui::NewFrame();
        ImGui::Begin("w2");
        fresh.grid.Render(name.c_str());
        ImGui::End();
        ImGui::Render();
    }
    CHECK(fresh.grid.View()->size() == 4 && fresh.grid.ValueFilters().size() == 1);

    // the button and its popup
    h.grid.RemoveView("stale");
    h.grid.ClearValueFilters();
    h.grid.filterEnabled = false;
    h.grid.selection.Clear();
    h.frames(3);
    const ImGuiStyle& style = ImGui::GetStyle();
    const ImVec2 button{style.WindowPadding.x + ImGui::CalcTextSize("12 rows").x + style.ItemSpacing.x + 8,
                        ImGui::GetFrameHeight() + style.WindowPadding.y + ImGui::GetTextLineHeight() / 2};
    h.clickAt(button);
    CHECK(h.popup());
    h.type("mine");
    h.key(ImGuiKey_Enter);
    CHECK(!h.popup() && h.grid.Views().size() == 2 && h.grid.Views()[1].name == "mine");

    // a server is asked once for all of a view
    Harness served(5);
    std::vector<db::GridQuery> asked;
    served.grid.hooks.query = [&](const db::GridQuery& q) { asked.push_back(q); };
    served.grid.filterEnabled = true;
    served.grid.SetViews({narrow});
    served.frames(3);
    const std::size_t before = asked.size();
    served.grid.ApplyView("narrow");
    served.frames(3);
    CHECK(asked.size() == before + 1 && asked.back().values.size() == 1 && asked.back().sorts.size() == 1);
    return 0;
}

} // namespace

int pinning() {
    Harness h(6);
    h.grid.rowNumbers = true;
    h.grid.savedViews = true;
    h.grid.flags = ImGuiTableFlags_Resizable | ImGuiTableFlags_Reorderable | ImGuiTableFlags_Hideable |
                   ImGuiTableFlags_ScrollX | ImGuiTableFlags_ScrollY;
    h.frames(3);
    const auto table = [] {
        ImGuiTable* found = nullptr;
        for (int i = 0; i < GImGui->Tables.GetMapSize(); ++i) {
            ImGuiTable* t = GImGui->Tables.TryGetMapData(i);
            if (t && t->LastFrameActive == ImGui::GetFrameCount()) found = t;
        }
        return found;
    };
    const auto order = [&] { // the grid's columns, left to right
        std::string out;
        const ImGuiTable* t = table();
        for (int i = 1; i < t->ColumnsCount; ++i) out += std::to_string(t->DisplayOrderToIndex[i] - 1) + " ";
        return out;
    };
    // the last line of the header's menu
    const auto headerMenu = [&](int column) {
        const ImGuiTable* t = table();
        h.clickAt({t->Columns[column + 1].MinX + 10, t->OuterRect.Min.y + ImGui::GetTextLineHeight() / 2}, 1);
        const ImGuiWindow* menu = h.popup();
        if (!menu) return false;
        h.clickAt({menu->Pos.x + 20, menu->Pos.y + menu->Size.y - ImGui::GetStyle().WindowPadding.y -
                                         ImGui::GetTextLineHeight() / 2});
        return true;
    };

    // wider together than the window
    for (int i = 1; i <= 4; ++i) table()->Columns[i].WidthRequest = 200.0f;
    h.frames(3);

    CHECK(headerMenu(2));
    CHECK(h.grid.frozenColumns == 1 && order() == "2 0 1 3 " && h.grid.Pinned(2) && !h.grid.Pinned(0));
    CHECK(!h.popup());
    h.grid.PinColumn(1); // after the one already there
    h.frames(3);
    CHECK(h.grid.frozenColumns == 2 && order() == "2 1 0 3 ");
    h.grid.PinColumn(1); // nothing to do
    h.frames(3);
    CHECK(h.grid.frozenColumns == 2 && order() == "2 1 0 3 ");

    // they stay while the others scroll away
    const auto left = [&](int column) { return table()->Columns[column + 1].MinX; };
    const float pinnedAt = left(1), looseAt = left(0);
    h.click(1, 2); // the keyboard goes right, and the table with it
    for (int i = 0; i < 3; ++i) h.key(ImGuiKey_RightArrow);
    CHECK(left(1) == pinnedAt && left(0) < looseAt);
    const ImGuiTable* t = table();
    CHECK(t->Columns[4].WorkMaxX <= t->InnerClipRect.Max.x + 1.0f); // and the cursor came into view
    h.key(ImGuiKey_LeftArrow); // back beside the pinned ones, not under them
    CHECK(table()->Columns[1].MinX >= table()->Columns[2].MaxX - 1.0f);

    // a view keeps them
    h.grid.SaveView("pinned");
    h.frames(2);
    CHECK(h.grid.Views()[0].columns[0].pinned && h.grid.Views()[0].columns[1].pinned);
    CHECK(!h.grid.Views()[0].columns[2].pinned);
    CHECK(db::ReadViews(db::WriteViews(h.grid.Views())) == h.grid.Views());

    CHECK(headerMenu(2)); // unpin the first: it goes past the other
    CHECK(h.grid.frozenColumns == 1 && order() == "1 2 0 3 " && !h.grid.Pinned(2));
    h.grid.PinColumn(1, false);
    h.frames(3);
    CHECK(h.grid.frozenColumns == 0);
    h.grid.ApplyView("pinned");
    h.frames(4);
    CHECK(h.grid.frozenColumns == 2 && order() == "2 1 0 3 " && h.grid.Pinned(2) && h.grid.Pinned(1));

    // a hidden pinned column still holds its place
    table()->Columns[3].IsUserEnabledNextFrame = false;
    h.frames(3);
    CHECK(h.grid.Pinned(1) && !h.grid.Pinned(0));

    // the last one loose stays so
    table()->Columns[3].IsUserEnabledNextFrame = true;
    h.grid.PinColumn(0);
    h.frames(3);
    CHECK(h.grid.frozenColumns == 3 && !h.grid.Pinned(3));

    // views from before pinning have no field for it
    const auto old = db::ReadViews("gridviews\t1\nview\ta\ncolumn\tid\t60\t0\t0\n");
    CHECK(old.size() == 1 && old[0].columns.size() == 1 && !old[0].columns[0].pinned);

    // a table that does not scroll sideways offers nothing
    Harness still(3);
    still.grid.flags = ImGuiTableFlags_Resizable;
    still.frames(3);
    const ImGuiTable* plain = table();
    still.clickAt({plain->Columns[1].MinX + 10, plain->OuterRect.Min.y + ImGui::GetTextLineHeight() / 2}, 1);
    const ImGuiWindow* menu = still.popup();
    CHECK(menu);
    still.clickAt({menu->Pos.x + 20, menu->Pos.y + menu->Size.y - ImGui::GetStyle().WindowPadding.y -
                                         ImGui::GetTextLineHeight() / 2});
    CHECK(still.grid.frozenColumns == 0);
    return 0;
}

int headerGroups() {
    Harness h(6);
    h.grid.flags = ImGuiTableFlags_Borders | ImGuiTableFlags_Resizable | ImGuiTableFlags_Reorderable |
                   ImGuiTableFlags_Hideable | ImGuiTableFlags_ScrollX | ImGuiTableFlags_ScrollY;
    h.frames(3);
    const auto table = [] {
        ImGuiTable* found = nullptr;
        for (int i = 0; i < GImGui->Tables.GetMapSize(); ++i) {
            ImGuiTable* t = GImGui->Tables.TryGetMapData(i);
            if (t && t->LastFrameActive == ImGui::GetFrameCount()) found = t;
        }
        return found;
    };
    const auto labels = [&] { // the columns under each, as "12 3 "
        std::string out;
        for (const auto& group : h.grid.HeaderGroups()) {
            for (const int column : group.columns) out += std::to_string(column);
            out += " ";
        }
        return out;
    };
    CHECK(h.grid.HeaderGroups().empty());
    const float top = table()->OuterRect.Min.y, bottom = table()->OuterRect.Max.y;

    h.grid.columns[1].group = h.grid.columns[2].group = "who";
    h.grid.columns[3].group = "when";
    h.frames(3);
    CHECK(labels() == "12 3 ");
    // a row of its own above the table, which gives up that much
    const float height = ImGui::GetTextLineHeight() + ImGui::GetStyle().CellPadding.y * 2;
    CHECK(table()->OuterRect.Min.y == top + height && table()->OuterRect.Max.y == bottom);
    CHECK(h.grid.HeaderGroups()[0].min == table()->Columns[1].ClipRect.Min.x);
    CHECK(h.grid.HeaderGroups()[0].max == table()->Columns[2].ClipRect.Max.x);

    ImGui::TableSetColumnDisplayOrder(table(), 0, 1); // dragged into the middle: two labels
    h.frames(3);
    CHECK(labels() == "1 2 3 ");
    ImGui::TableSetColumnDisplayOrder(table(), 0, 0);
    table()->Columns[2].IsUserEnabledNextFrame = false;
    h.frames(3);
    CHECK(labels() == "1 3 ");
    table()->Columns[2].IsUserEnabledNextFrame = true;
    h.frames(3);

    h.grid.PinColumn(1);
    h.frames(3);
    CHECK(labels() == "1 2 3 "); // split at the pinned edge

    // scrolled: a label stays over what is left of its columns, or goes
    h.grid.PinColumn(1, false);
    h.frames(3);
    ImGui::TableSetColumnDisplayOrder(table(), 0, 0); // unpinning left it behind 1
    for (int i = 0; i < 4; ++i) table()->Columns[i].WidthRequest = 400.0f;
    h.frames(3);
    CHECK(labels() == "12 3 " && h.grid.HeaderGroups()[1].min >= h.grid.HeaderGroups()[1].max);
    ImGui::SetScrollX(table()->InnerWindow, 700.0f);
    h.frames(3);
    const auto& who = h.grid.HeaderGroups()[0];
    CHECK(who.min >= table()->InnerClipRect.Min.x && who.max <= table()->InnerClipRect.Max.x && who.min < who.max);

    for (auto& column : h.grid.columns) column.group.clear();
    h.frames(3);
    CHECK(h.grid.HeaderGroups().empty() && table()->OuterRect.Min.y == top);
    return 0;
}

// what was drawn last at a point, over everything in the frame
ImU32 topColor(ImVec2 point) {
    ImU32 color = 0;
    for (const ImDrawList* list : ImGui::GetDrawData()->CmdLists) {
        for (const ImDrawCmd& cmd : list->CmdBuffer) {
            if (point.x < cmd.ClipRect.x || point.x >= cmd.ClipRect.z || point.y < cmd.ClipRect.y ||
                point.y >= cmd.ClipRect.w) {
                continue;
            }
            for (unsigned int i = 0; i + 3 <= cmd.ElemCount; i += 3) {
                const ImDrawVert* v[3];
                for (int k = 0; k < 3; ++k) {
                    v[k] = &list->VtxBuffer[cmd.VtxOffset + list->IdxBuffer[cmd.IdxOffset + i + k]];
                }
                if (ImTriangleContainsPoint(v[0]->pos, v[1]->pos, v[2]->pos, point)) color = v[0]->col;
            }
        }
    }
    return color;
}

// a group's words cross a narrow first column: its border must not cross them
int groupLabelOverBorders() {
    Harness h(6);
    h.grid.grouping = true;
    h.grid.flags |= ImGuiTableFlags_Borders;
    h.grid.columns[0].width = 24.0f;
    h.publish();
    h.grid.GroupBy(2);
    h.frames(3);
    const ImGuiTable* table = nullptr;
    for (int i = 0; i < GImGui->Tables.GetMapSize(); ++i) {
        const ImGuiTable* candidate = GImGui->Tables.TryGetMapData(i);
        if (candidate && candidate->LastFrameActive == GImGui->FrameCount) table = candidate;
    }
    CHECK(table);
    // where the border after the first column is, just above the words of the first group's line
    const float border = table->Columns[0].MaxX;
    const float rowTop = h.at.at({1, 0}).y - 5.0f;
    const float pitch = h.at.at({2, 0}).y - h.at.at({1, 0}).y;
    const ImU32 onRow = topColor({border + 0.5f, rowTop + 1.0f});
    const ImU32 onLine = topColor({border + 0.5f, rowTop - pitch + 1.0f});
    const ImU32 beside = topColor({border + 6.0f, rowTop - pitch + 1.0f});
    CHECK(onRow != topColor({border + 6.0f, rowTop + 1.0f})); // the border is there on a row
    CHECK(onLine == beside && (onLine >> IM_COL32_A_SHIFT) == 0xff); // and patched over on the line
    return 0;
}

int rowGroups() {
    Harness h(9);
    h.grid.grouping = true;
    h.grid.rowNumbers = true; // its header cell is one more thing an ID could collide with
    h.grid.savedViews = true;
    h.grid.flags = ImGuiTableFlags_Resizable | ImGuiTableFlags_Borders | ImGuiTableFlags_ScrollX | ImGuiTableFlags_ScrollY | ImGuiTableFlags_Sortable |
                   ImGuiTableFlags_SortTristate;
    for (int i = 0; i < 9; ++i) h.data[i].cells[2] = i % 3 == 0 ? "red" : i % 3 == 1 ? "green" : "blue";
    h.data[8].cells[2].reset();
    h.grid.columns[0].total = db::Total::Sum;
    h.grid.columns[1].total = db::Total::Count;
    h.publish();
    h.frames(3);
    const auto ids = [&] { // the rows shown, group after group
        std::string out;
        const auto view = h.grid.View();
        for (int i = 0; i < view->size(); ++i) {
            out += std::to_string(view->source->RowId(view->Row(view->Position(i))));
        }
        return out;
    };
    const auto names = [&] {
        std::string out;
        const auto view = h.grid.View();
        if (view->groups) {
            for (const auto& g : *view->groups) {
                out += (g.null ? "-" : g.value) + ":" + std::to_string(g.count) + (g.collapsed ? "* " : " ");
            }
        }
        return out;
    };

    h.grid.GroupBy(2);
    h.frames(3);
    CHECK(names() == "-:1 blue:2 green:3 red:3 " && ids() == "936258147" && h.grid.GroupedBy() == 2);
    CHECK(h.grid.View()->total() == 9);
    CHECK(h.grid.GroupTotalText(1, 0) == "Sum 9" && h.grid.GroupTotalText(3, 0) == "Sum 12");
    CHECK(h.grid.GroupTotalText(2, 1) == "Count 3");
    CHECK(h.grid.FooterText(0) == "Sum 45");
    // a line over each group, the rows after their own
    CHECK(h.at.at({9, 1}).y < h.at.at({3, 1}).y);
    const float row = h.at.at({6, 1}).y - h.at.at({3, 1}).y;
    CHECK(h.at.at({2, 1}).y - h.at.at({6, 1}).y == 2 * row);

    // selection and the keyboard go over the lines as if they were not there
    h.click(6, 1);
    h.key(ImGuiKey_DownArrow);
    CHECK(h.grid.selection.Size == 1 && h.grid.selection.Contains(2));
    h.key(ImGuiKey_DownArrow, ImGuiMod_Shift);
    CHECK(h.grid.selection.Size == 2 && h.grid.selection.Contains(5));

    // a click on a line folds its group; totals and CSV still have the rows
    const ImVec2 blue{h.at.at({3, 1}).x, h.at.at({3, 1}).y - row};
    h.clickAt(blue);
    CHECK(names() == "-:1 blue:2* green:3 red:3 " && ids() == "9258147");
    CHECK(h.grid.View()->size() == 7 && h.grid.View()->total() == 9);
    CHECK(h.grid.FooterText(0) == "Sum 45" && h.grid.GroupTotalText(1, 0) == "Sum 9");
    CHECK(std::ranges::count(h.grid.Csv(), '\n') == 10);
    // as with a filter, the block shrinks to the cursor, which stays on its row
    CHECK(h.grid.selection.Size == 1 && h.grid.selection.Contains(5));
    h.clickAt(blue);
    CHECK(ids() == "936258147");

    // nothing under the mouse is submitted twice: ImGui would put a warning over it
    const float first = h.at.at({9, 1}).y - row;
    for (const ImVec2 over : {blue, h.at.at({3, 1}), ImVec2(30.0f, first), ImVec2(blue.x, first), ImVec2(30.0f, blue.y)}) {
        h.io().AddMousePosEvent(over.x, over.y);
        h.frames(4);
        CHECK(GImGui->HoveredIdPreviousFrameItemCount <= 1);
    }

    h.grid.CollapseGroups(true);
    h.frames(3);
    CHECK(h.grid.View()->size() == 0 && h.grid.View()->total() == 9 && h.at.empty());
    h.grid.ToggleGroup("green");
    h.frames(3);
    CHECK(ids() == "258");
    h.publish(); // folds stay with new data
    h.frames(3);
    CHECK(ids() == "258");
    h.grid.CollapseGroups(false);
    h.frames(3);

    // sorting orders the rows within groups, and the groups when it is by their column
    const db::GridSort down{0, false};
    h.grid.SetSort(&down, 1);
    h.frames(3);
    CHECK(ids() == "963852741");
    const db::GridSort back{2, false};
    h.grid.SetSort(&back, 1);
    h.frames(3);
    CHECK(names() == "red:3 green:3 blue:2 -:1 ");
    h.grid.SetSort(nullptr, 0);
    h.grid.AddValueFilter(db::ValueFilter::Range(0, "4", "9")); // and filtering first
    h.frames(3);
    CHECK(names() == "-:1 blue:1 green:2 red:2 " && h.grid.View()->total() == 6);
    CHECK(h.grid.GroupTotalText(3, 0) == "Sum 11");
    h.grid.ClearValueFilters();
    h.frames(3);

    // a row added is under a line of its own at the end
    h.grid.hooks.edit = nullptr;
    h.grid.hooks.save = [](const db::GridChangeSet&, db::SaveDone) {};
    h.grid.AddRow();
    h.frames(4);
    CHECK(h.grid.View()->size() == 9);
    h.grid.DiscardChanges();
    h.frames(3);

    // a view keeps the grouping
    h.grid.SaveView("by choice");
    h.frames(2);
    CHECK(h.grid.Views()[0].groupBy == "choice");
    CHECK(db::ReadViews(db::WriteViews(h.grid.Views())) == h.grid.Views());
    h.grid.GroupBy(-1);
    h.frames(3);
    CHECK(!h.grid.View()->groups && ids() == "123456789");
    h.grid.ApplyView("by choice");
    h.frames(3);
    CHECK(h.grid.GroupedBy() == 2 && names() == "-:1 blue:2 green:3 red:3 ");

    // whole rows selected, ImGui's way: folding is not a click on empty space
    Harness rows(9);
    rows.grid.cellSelection = false;
    rows.grid.grouping = true;
    for (int i = 0; i < 9; ++i) rows.data[i].cells[2] = i < 5 ? "a" : "b";
    rows.publish();
    rows.grid.GroupBy(2);
    rows.frames(3);
    rows.click(7, 1);
    CHECK(rows.grid.selection.Size == 1 && rows.grid.selection.Contains(7));
    rows.clickAt({rows.at.at({1, 1}).x, rows.at.at({1, 1}).y - (rows.at.at({2, 1}).y - rows.at.at({1, 1}).y)});
    CHECK(rows.grid.View()->size() == 4);
    CHECK(rows.grid.selection.Size == 1 && rows.grid.selection.Contains(7));
    rows.click(8, 1);
    CHECK(rows.grid.selection.Size == 1 && rows.grid.selection.Contains(8));

    // many rows: grouped on the worker, and every line reachable
    Harness big(50000);
    big.grid.grouping = true;
    for (int i = 0; i < 50000; ++i) big.data[i].cells[2] = "g" + std::to_string(i % 100);
    big.publish();
    big.grid.GroupBy(2);
    while (big.grid.Busy()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    big.frames(3);
    CHECK(big.grid.View()->groups && big.grid.View()->groups->size() == 100);
    big.grid.scrollToRow = 49999;
    big.frames(4);
    CHECK(big.at.count({big.grid.View()->source->RowId(big.grid.View()->Row(big.grid.View()->Position(49999))), 1}));
    return 0;
}

int treeRows() {
    // columns: id, name, parent ("" for a root)
    Harness h(8);
    h.grid.rowNumbers = true;
    h.grid.columns[2] = {"parent", 80.0f};
    h.grid.columns[2].flags = ImGuiTableColumnFlags_WidthFixed;
    h.grid.columns[0].total = db::Total::Sum;
    const char* parents[] = {"", "1", "1", "2", "2", "", "6", "gone"};
    for (int i = 0; i < 8; ++i) h.data[i].cells[2] = parents[i];
    h.publish();
    const auto ids = [&] {
        std::string out;
        const auto view = h.grid.View();
        for (int i = 0; i < view->size(); ++i) {
            out += std::to_string(view->source->RowId(view->Row(view->Position(i))));
        }
        return out;
    };
    const auto depths = [&] {
        std::string out;
        const auto view = h.grid.View();
        if (view->tree) {
            for (const auto& row : *view->tree) out += std::to_string(row.depth) + (row.collapsed ? "*" : "");
        }
        return out;
    };
    h.grid.ShowTree(0, 2, 1);
    h.frames(3);
    // children under their parent; a parent that is not there makes a root
    CHECK(ids() == "12453678" && depths() == "01221010");
    CHECK(h.grid.FooterText(0) == "Sum 36");
    CHECK(h.at.at({4, 1}).x > h.at.at({2, 1}).x && h.at.at({2, 1}).x > h.at.at({1, 1}).x);
    CHECK(h.at.at({3, 1}).x == h.at.at({2, 1}).x); // a leaf lines up with its siblings

    // the arrow folds, without opening an editor however fast it is clicked
    const auto arrow = [&](std::uint64_t id) {
        return ImVec2(h.at.at({id, 1}).x - 20 - ImGui::GetTextLineHeight() / 2, h.at.at({id, 1}).y);
    };
    h.clickAt(arrow(2));
    CHECK(ids() == "123678" && depths() == "01*1010" && h.grid.View()->total() == 8);
    CHECK(h.grid.FooterText(0) == "Sum 36" && std::ranges::count(h.grid.Csv(), '\n') == 9);
    CHECK(h.grid.selection.Contains(2));
    h.io().AddMousePosEvent(arrow(2).x, arrow(2).y);
    h.frame();
    for (int i = 0; i < 2; ++i) { // a double click
        h.io().AddMouseButtonEvent(0, true);
        h.frame();
        h.io().AddMouseButtonEvent(0, false);
        h.frame();
    }
    h.frames(3);
    CHECK(!h.grid.Editing() && ids() == "123678"); // folded and unfolded again

    h.grid.CollapseGroups(true);
    h.frames(3);
    CHECK(ids() == "168");
    h.grid.ToggleRow("1");
    h.frames(3);
    CHECK(ids() == "12368");
    h.publish(); // folds stay with new data
    h.frames(3);
    CHECK(ids() == "12368");

    // a filter keeps what its rows are under, and unfolds
    h.grid.AddValueFilter(db::ValueFilter::Range(0, "4", "4"));
    h.frames(3);
    CHECK(ids() == "124" && depths() == "012" && h.grid.View()->total() == 1);
    CHECK(h.grid.FooterText(0) == "Sum 4");
    h.grid.ClearValueFilters();
    h.frames(3);
    CHECK(ids() == "12368"); // as it was folded
    h.grid.CollapseGroups(false);
    h.frames(3);

    // sorting is among siblings
    const db::GridSort down{0, false};
    h.grid.SetSort(&down, 1);
    h.frames(3);
    CHECK(ids() == "86713254");
    h.grid.SetSort(nullptr, 0);
    h.frames(3);

    // parents in a circle still show, each once
    h.data[0].cells[2] = "4";
    h.data[7].cells[2] = "8"; // its own parent
    h.publish();
    h.frames(3);
    CHECK(h.grid.View()->size() == 8 && ids() == "67812453");

    // grouping gives way to the tree
    h.grid.grouping = true;
    h.grid.GroupBy(1);
    CHECK(h.grid.GroupedBy() == -1);
    h.grid.ShowTree(0, 2, -1);
    h.frames(3);
    CHECK(!h.grid.View()->tree && ids() == "12345678");

    // whole rows selected: the arrow still folds, with the tree in the first column too
    Harness rows(3);
    rows.grid.cellSelection = false;
    rows.data[1].cells[2] = rows.data[2].cells[2] = "1";
    rows.publish();
    rows.grid.ShowTree(0, 2, 0);
    rows.frames(3);
    rows.clickAt({rows.at.at({1, 0}).x - 20 - ImGui::GetTextLineHeight() / 2, rows.at.at({1, 0}).y});
    CHECK(rows.grid.View()->size() == 1);
    CHECK(rows.at.at({1, 0}).x > 0);

    // many rows, deep: on the worker, and no recursion to run out of
    Harness big(50000);
    big.grid.columns[2] = {"parent", 80.0f};
    big.grid.columns[2].flags = ImGuiTableColumnFlags_WidthFixed;
    for (int i = 0; i < 50000; ++i) big.data[i].cells[2] = i ? std::to_string(i) : "";
    big.publish();
    big.grid.ShowTree(0, 2, 1);
    while (big.grid.Busy()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    big.frames(3);
    CHECK(big.grid.View()->tree && big.grid.View()->size() == 50000 && big.grid.View()->tree->back().depth == 49999);
    return 0;
}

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
    if (result == 0) result = changeLog();
    if (result == 0) result = pending();
    if (result == 0) result = backgroundSave();
    if (result == 0) result = exportAndTotals();
    if (result == 0) result = columnFilters();
    if (result == 0) result = flashing();
    if (result == 0) result = fill();
    if (result == 0) result = savedViews();
    if (result == 0) result = pinning();
    if (result == 0) result = headerGroups();
    if (result == 0) result = rowGroups();
    if (result == 0) result = groupLabelOverBorders();
    if (result == 0) result = treeRows();
    ImGui::DestroyContext();
    return result;
}
