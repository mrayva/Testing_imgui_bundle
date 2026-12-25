// an owner that sorts and filters itself, and following linked values
#include "database/grid/grid.h"

#include <algorithm>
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

// two columns: a number, and the customer it belongs to (none for multiples of 5)
struct Source : db::GridSource {
    std::vector<int> values;
    explicit Source(std::vector<int> v) : values(std::move(v)) {}
    int RowCount() const override { return static_cast<int>(values.size()); }
    std::uint64_t RowId(int row) const override { return static_cast<std::uint64_t>(values[row]); }
    bool IsNull(int row, int column) const override { return column == 1 && values[row] % 5 == 0; }
    std::string_view Text(int row, int column, std::string& scratch) const override {
        scratch = column == 0 ? std::to_string(values[row]) : "c" + std::to_string(values[row] % 3);
        return scratch;
    }
    // a server-side grid must never ask these
    bool Matches(int, std::string_view) const override { return false; }
    std::function<bool(int, int)> Less(const db::GridSort*, int) const override {
        return [](int, int) -> bool { throw std::runtime_error("sorted on the client"); };
    }
};

struct Harness {
    db::Grid grid;
    std::vector<db::GridQuery> asked;
    std::vector<db::CellLink> followed;
    std::vector<std::string> errors;
    std::map<std::pair<int, int>, ImVec2> at;
    std::vector<int> order; // rows as drawn
    static inline int made = 0;
    const std::string table = "t" + std::to_string(++made);

    explicit Harness(bool server, bool cells = true) {
        grid.columns = {{"n", 80.0f, ImGuiTableColumnFlags_WidthFixed}, {"who", 80.0f, ImGuiTableColumnFlags_WidthFixed}};
        grid.columns[1].linkTo = "customers";
        grid.flags = ImGuiTableFlags_Sortable | ImGuiTableFlags_SortTristate | ImGuiTableFlags_ScrollY;
        grid.filterEnabled = true;
        grid.selectionEnabled = true;
        grid.cellSelection = cells;
        grid.hooks.follow = [this](const db::CellLink& link) { followed.push_back(link); };
        grid.hooks.error = [this](const std::string& e) { errors.push_back(e); };
        if (server) grid.hooks.query = [this](const db::GridQuery& q) { asked.push_back(q); };
        grid.hooks.drawCell = [this](const db::GridSource& source, int row, int column) {
            const ImVec2 p = ImGui::GetCursorScreenPos();
            const int value = static_cast<const Source&>(source).values[row];
            at[{value, column}] = {p.x + 10, p.y + 5};
            if (column == 0) order.push_back(value);
            return false;
        };
        grid.SetSource(std::make_shared<Source>(std::vector<int>{1, 2, 3, 4, 5}));
        frames(3);
    }

    void frame() {
        at.clear();
        order.clear();
        ImGui::NewFrame();
        ImGui::SetNextWindowPos({0, 0});
        ImGui::SetNextWindowSize({600, 400});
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
        io().DeltaTime = 1.0f;
        io().AddMouseButtonEvent(button, true);
        frame();
        io().AddMouseButtonEvent(button, false);
        frames(3);
        io().DeltaTime = 1.0f / 60;
    }
    ImRect tableRect() const {
        for (int i = 0; i < GImGui->Tables.GetMapSize(); ++i) {
            const ImGuiTable* t = GImGui->Tables.TryGetMapData(i);
            if (t && t->LastFrameActive == ImGui::GetFrameCount()) return t->OuterRect;
        }
        return {};
    }
    void clickHeader() {
        const ImRect r = tableRect();
        clickAt({r.Min.x + 20, r.Min.y + 8});
    }
    // the filter box is the first thing in the window
    void typeFilter(const char* text) {
        clickAt({40, 35}); // below the title bar
        for (const char* c = text; *c; ++c) {
            io().AddInputCharacter(*c);
            frame();
        }
        frames(2);
    }
    void key(ImGuiKey key) {
        io().AddKeyEvent(key, true);
        frame();
        io().AddKeyEvent(key, false);
        frames(3);
    }
    void answer(std::vector<int> rows, std::uint64_t revision) {
        grid.SetSource(std::make_shared<Source>(std::move(rows)), revision);
        frames(2);
    }
};

int serverSide() {
    Harness h(true);
    CHECK(h.asked.empty()); // the first rows are the owner's business

    h.clickHeader();
    CHECK(h.asked.size() == 1 && h.asked[0].sorts.size() == 1 && h.asked[0].sorts[0].ascending);
    CHECK(h.grid.Waiting());
    h.clickHeader(); // descending, before the first answer
    CHECK(h.asked.size() == 2 && !h.asked[1].sorts[0].ascending);
    h.answer({1, 2, 3}, h.asked[0].revision); // too late: dropped
    CHECK(h.grid.Waiting() && h.grid.View()->rows() == 5);
    h.answer({9, 7, 8}, h.asked[1].revision);
    CHECK(!h.grid.Waiting() && (h.order == std::vector<int>{9, 7, 8})); // exactly as sent

    h.typeFilter("ab");
    CHECK(h.asked.size() == 2); // not on every keystroke
    h.key(ImGuiKey_Enter);
    CHECK(h.asked.size() == 3 && h.asked[2].filter == "ab");
    h.answer({9, 7}, h.asked[2].revision);
    CHECK(h.order.size() == 2); // not filtered again here

    h.grid.AddValueFilter({1, "c0", false, "c0"});
    CHECK(h.asked.size() == 4 && h.asked[3].values.size() == 1 && h.asked[3].values[0].value == "c0");
    h.answer({9}, h.asked[3].revision);
    CHECK(h.order == std::vector<int>{9});

    h.clickAt(h.at.at({9, 0}), 1); // the menu needs nothing from the server
    h.key(ImGuiKey_Escape);
    CHECK(h.errors.empty()); // the source was never sorted here
    CHECK(h.asked.size() == 4);
    return 0;
}

int paging() {
    Harness h(true);
    h.grid.rowNumbers = true;
    h.grid.SetPageSize(3);
    CHECK(h.asked.size() == 1 && h.asked[0].page == 0 && h.asked[0].pageSize == 3);
    h.grid.SetSource(std::make_shared<Source>(std::vector<int>{1, 2, 3}), h.asked[0].revision, 8);
    h.frames(2);
    CHECK(h.grid.View()->offset == 0);

    h.grid.selection.SetItemSelected(2, true);
    h.grid.GoToPage(1);
    CHECK(h.asked.size() == 2 && h.asked[1].page == 1 && h.grid.Waiting());
    CHECK(h.grid.View()->offset == 0); // the old rows keep their numbers until then
    h.answer({4, 5, 6}, h.asked[1].revision); // no total: unknown from here
    CHECK(h.grid.View()->offset == 3 && h.grid.selection.Size == 0);

    // a refresh of the same page keeps the selection
    h.grid.selection.SetItemSelected(5, true);
    h.grid.SetSource(std::make_shared<Source>(std::vector<int>{4, 5, 6}));
    h.frames(2);
    CHECK(h.grid.selection.Size == 1 && h.grid.View()->offset == 3);

    // past the end is the last page, once the total is known
    h.grid.GoToPage(2);
    h.grid.SetSource(std::make_shared<Source>(std::vector<int>{7, 8}), h.asked.back().revision, 8);
    h.frames(2);
    h.grid.GoToPage(99);
    CHECK(h.grid.Page() == 2 && h.asked.size() == 3);

    // a new page size stays with the rows now at the top
    h.grid.SetPageSize(2);
    CHECK(h.asked.back().page == 3 && h.asked.back().pageSize == 2);

    // rows went away: ask for what is now the last page
    h.answer({}, h.asked.back().revision);
    h.grid.SetSource(std::make_shared<Source>(std::vector<int>{}), h.asked.back().revision, 3);
    h.frames(2);
    CHECK(h.asked.back().page == 1 && h.grid.Page() == 1);
    h.answer({3}, h.asked.back().revision);

    // sorting starts from the first page again
    h.clickHeader();
    CHECK(h.asked.back().sorts.size() == 1 && h.asked.back().page == 0 && h.grid.Page() == 0);
    CHECK(h.errors.empty());
    return 0;
}

int links() {
    for (bool cells : {true, false}) {
        Harness h(false, cells);
        const ImVec2 who = h.at.at({2, 1});
        // the arrow sits at the right edge of the hovered cell
        const float left = who.x - 10, right = left + 80 - ImGui::GetTextLineHeight() / 2;
        h.io().AddMousePosEvent(right, who.y);
        h.frames(2);
        h.clickAt({right, who.y});
        CHECK(h.followed.size() == 1);
        CHECK(h.followed[0].rowId == 2 && h.followed[0].column == 1 && h.followed[0].value == "c2");

        h.clickAt(h.at.at({3, 1}), 1); // and from the menu, after copy cell, row and filter
        const ImGuiContext& g = *GImGui;
        CHECK(!g.OpenPopupStack.empty());
        const ImGuiWindow* menu = g.OpenPopupStack.back().Window;
        const float line = ImGui::GetTextLineHeight() + db::Grid::kMenuSpacing;
        h.clickAt({menu->Pos.x + 20, menu->Pos.y + db::Grid::kMenuPadding + 4 * line + line / 3});
        CHECK(h.followed.size() == 2 && h.followed[1].rowId == 3 && h.followed[1].value == "c0");

        h.clickAt({right, h.at.at({4, 0}).y + 17}); // row 5 has no value to follow
        CHECK(h.followed.size() == 2);
    }
    return 0;
}

// the grid's own colours follow the style, and can be set
int themed() {
    Harness h(false);
    h.grid.hooks.footer = [](const db::GridSource&, int) { return std::string_view("total"); };
    const auto drawn = [&](ImU32 color) {
        h.frame();
        for (const ImDrawList* list : ImGui::GetDrawData()->CmdLists) {
            for (const ImDrawVert& vertex : list->VtxBuffer) {
                if (vertex.col == color) return true;
            }
        }
        return false;
    };
    const db::GridColors dark = db::GridColors::FromStyle();
    ImGui::StyleColorsLight();
    const db::GridColors light = db::GridColors::FromStyle();
    CHECK(light.footer != dark.footer && light.footerText != dark.footerText && light.warning != dark.warning);
    CHECK(drawn(light.footer) && !drawn(dark.footer));
    ImGui::StyleColorsDark();
    h.frames(2);

    db::GridColors own = dark;
    own.footer = IM_COL32(1, 2, 3, 255);
    h.grid.colors = own;
    CHECK(drawn(own.footer));
    h.grid.colors.reset();
    CHECK(!drawn(own.footer) && drawn(dark.footer));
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
    int result = serverSide();
    if (result == 0) result = links();
    if (result == 0) result = paging();
    if (result == 0) result = themed();
    ImGui::DestroyContext();
    return result;
}
