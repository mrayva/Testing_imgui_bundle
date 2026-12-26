#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <exception>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <mutex>
#include <numeric>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "imgui.h"
#include "imgui_internal.h"

#include "../sorted_rows.h"
#include "changes.h"
#include "editing.h"
#include "filter.h"
#include "grid_source.h"
#include "selection.h"
#include "totals.h"
#include "views.h"

namespace db {

struct GridColumn {
    std::string header;
    float width = 0.0f; // 0 = auto
    ImGuiTableColumnFlags flags = ImGuiTableColumnFlags_None;
    // editing
    bool readOnly = false;
    bool nullable = false;                    // offers Set NULL
    bool date = false;                        // edited with a calendar, as YYYY-MM-DD
    bool time = false;                        // a time picker, HH:MM[:SS]; with date, both
    bool boolean = false;                     // a checkbox, for true/false, t/f, yes/no and 1/0
    std::vector<std::string> options = {};    // edited by picking one of these
    // what this column's values point at, for "Go to ..." (needs hooks.follow)
    std::string linkTo = {};
    // shown under the column, over the rows that pass the filter. also set from the menu
    Total total = Total::None;
    // a name over the header, shared by the columns beside it that have the same one
    std::string group;
};


// what the user wants to see, for an owner that sorts and filters itself
struct GridQuery {
    std::uint64_t revision = 0; // give it back with the rows: older answers are dropped
    std::vector<GridSort> sorts;
    std::string filter; // the filter box, as applied
    std::vector<ValueFilter> values;
    int page = 0;     // from 0
    int pageSize = 0; // 0: all rows
};

// what the grid paints itself; everything else it draws is ImGui's style. an app with its own
// theme sets Grid::colors from it
struct GridColors {
    ImU32 footer, footerText; // the totals line
    ImU32 editing, conflict;  // behind the cell being edited; conflict: it changed underneath
    ImU32 warning;            // why a change did not happen
    ImU32 link;               // linked values and their header marks
    ImU32 changed, added, removed; // behind what is waiting to be saved
    ImU32 flash;                   // behind a value that just changed, fading out

    // from the style as it is now, light or dark
    static GridColors FromStyle() {
        const ImVec4& window = ImGui::GetStyleColorVec4(ImGuiCol_WindowBg);
        const bool dark = window.x * 0.299f + window.y * 0.587f + window.z * 0.114f < 0.5f;
        const ImU32 warning = dark ? IM_COL32(255, 153, 77, 255) : IM_COL32(170, 80, 0, 255);
        return {ImGui::GetColorU32(ImGuiCol_TableHeaderBg),
                ImGui::GetColorU32(ImGuiCol_Text),
                ImGui::GetColorU32(ImGuiCol_Header),
                (warning & ~IM_COL32_A_MASK) | (100u << IM_COL32_A_SHIFT),
                warning,
                ImGui::GetColorU32(ImGuiCol_TextLink),
                IM_COL32(230, 180, 40, 70),
                IM_COL32(60, 190, 90, 60),
                IM_COL32(220, 70, 60, 80),
                IM_COL32(40, 170, 230, 150)};
    }
};

// how hooks.save says it is done: empty, or why nothing was written. any thread, once
using SaveDone = std::function<void(std::string error)>;

// what the grid and a running save share. the save may outlive the grid
struct SaveState {
    std::mutex mutex;
    bool finished = false;
    std::string error;

    void Finish(std::string why) {
        std::lock_guard<std::mutex> lock(mutex);
        if (finished) return;
        finished = true;
        error = std::move(why);
    }
};

// a cell of a linking column that the user followed
struct CellLink {
    std::uint64_t rowId = 0;
    int column = -1;
    std::string value;
};

// what a grid shows: a source, the order of its rows, and which of them pass the filter.
// immutable once published
// the rows of one value of the column the grid is grouped by
struct RowGroup {
    std::string value;
    bool null = false;
    int start = 0, count = 0; // its rows in GridView::all, folded or not
    int first = 0;            // display index of the first one shown, or of what follows
    bool collapsed = false;
};

// a row's place in a tree
struct TreeRow {
    int depth = 0;
    bool children = false;
    bool collapsed = false;
};

// which columns make a tree of the rows: each row's id, the id of its parent (empty
// or NULL for a root), and the column drawn indented. column -1: no tree
struct TreeColumns {
    int id = -1, parent = -1, column = -1;
    bool operator==(const TreeColumns&) const = default;
};

struct GridView {
    std::shared_ptr<const GridSource> source;
    std::int64_t offset = 0;    // rows on the pages before this one
    std::uint64_t answered = 0; // the query these rows are for
    std::shared_ptr<const std::vector<int>> order; // position -> source row; null: as is
    std::shared_ptr<const std::vector<int>> shown; // display index -> position; null: all
    std::string filter;
    std::vector<ValueFilter> values;    // and each of these
    std::uint64_t filterGeneration = 0; // moves when filter or values do
    std::uint64_t sortGeneration = 0;
    int added = 0; // rows at the end that are not in the data yet: shown whatever the filter

    // grouped: all has the rows that pass the filter, group after group, and shown
    // leaves out those of collapsed groups
    std::shared_ptr<const std::vector<int>> matched; // what passed the filter, ungrouped
    std::shared_ptr<const std::vector<int>> all;
    std::shared_ptr<const std::vector<RowGroup>> groups; // null: not grouped
    int groupBy = -1;
    std::uint64_t groupGeneration = 0; // moves when the column, the tree or a fold does

    // a tree: all has the rows in tree order, those passing the filter and what they
    // are under, and shown leaves out what is under a collapsed row
    TreeColumns treeColumns;
    std::shared_ptr<const std::vector<TreeRow>> forest; // as all; null: not a tree
    std::shared_ptr<const std::vector<TreeRow>> tree;   // by display index
    bool filtered() const { return matched != nullptr; }

    // moves when rows change place for another reason than sorting
    std::uint64_t Moves() const { return filterGeneration + groupGeneration; }
    // with collapsed rows too
    GridView Whole() const {
        GridView whole = *this;
        if (all) whole.shown = all;
        return whole;
    }
    // rows that count: not those of a filtered tree that are only there to hold others
    int total() const {
        if (forest && matched) return static_cast<int>(matched->size()) + added;
        return all ? static_cast<int>(all->size()) + added : size();
    }

    int rows() const { return source ? source->RowCount() : 0; }
    int size() const { return shown ? static_cast<int>(shown->size()) + added : rows(); }
    int Position(int displayIndex) const {
        if (!shown) return displayIndex;
        const int matched = static_cast<int>(shown->size());
        return displayIndex < matched ? (*shown)[displayIndex] : rows() - added + (displayIndex - matched);
    }
    int Row(int position) const {
        return order && position < static_cast<int>(order->size()) ? (*order)[position] : position;
    }
};

/**
 * @brief Draws a GridSource and handles its input.
 *
 * Selection is by whole rows, or with cellSelection by a block of cells that follows
 * the mouse and the keyboard as a spreadsheet does.
 *
 * The UI thread never sorts or filters a large table itself: a worker builds the next
 * view and the previous one stays on screen until it is ready.
 */
class Grid {
public:
    static constexpr int kMaxSorts = 4;
    static constexpr int kMaxColumns = 511; // ImGui asserts past its limit

    // optional drawing hooks; row is a source row, position its place in the sort order
    struct Hooks {
        // return true if the cell is drawn and needs no text
        std::function<bool(const GridSource&, int row, int col)> drawCell;
        std::function<ImU32(const GridSource&, int row, int position)> rowColor;
        std::function<ImU32(const GridSource&, int row, int position, int col)> cellColor;
        std::function<void(const GridSource&, int row, int position)> rowMenu;
        std::function<void(const std::string&)> error; // a sort or filter failed
        std::function<void()> status; // extra text after the row count
        // a row pinned under the table, for totals
        std::function<std::string_view(const GridSource&, int col)> footer;
        // makes cells editable (with cellSelection). the owner writes the changes and
        // then publishes new data; it returns why it could not, or nothing. called on
        // the UI thread, so it must not block
        std::function<std::string(const std::vector<CellEdit>&)> edit;
        std::function<std::string(const std::vector<std::uint64_t>&)> removeRows;
        // set it (instead of edit and removeRows) and changes wait, marked, until the
        // user saves them all, with undo and redo meanwhile. rows are told apart by
        // RowId, which must stay with a row across data sets. called on the UI thread,
        // so write elsewhere: publish the new data, then call done(""), or done(why) if
        // nothing was written. until then the changes stay and nothing can be edited.
        // letting every copy of done go without calling it counts as a failure
        std::function<void(const GridChangeSet&, SaveDone done)> save;
        std::function<void(const CellLink&)> follow;
        // set it for an Export CSV button: given Csv(), says where it went. on the UI
        // thread, so a large one is for a worker to write
        std::function<std::string(std::string csv)> exportCsv;
        // the saved views after one is added or removed, to keep (see WriteViews).
        // on the UI thread
        std::function<void(const std::vector<SavedView>&)> viewsChanged;
        // set it and the grid stops sorting and filtering: it says what is wanted and
        // shows whatever SetSource() then brings, in that order. called on the thread
        // that made the change (usually the UI thread), so it must not block. set it
        // before the grid is used
        std::function<void(const GridQuery&)> query;
    };

    std::vector<GridColumn> columns;
    Hooks hooks;
    ImGuiTableFlags flags = ImGuiTableFlags_None;
    bool filterEnabled = false;
    bool selectionEnabled = false;
    bool cellSelection = false; // with selectionEnabled: cells and ranges, not whole rows
    bool cellMenu = true;       // with selectionEnabled: copy and filter on right click
    bool addRows = true;        // with hooks.save: rows can be added and duplicated
    bool deleteRows = true;     // and marked for deletion
    bool rowNumbers = false;    // a frozen first column; clicking a number selects the row
    // a Views button: the arrangement of the grid (filters, sorts, column order,
    // widths, hidden columns and totals) kept under a name and brought back
    bool savedViews = false;
    // the header's menu can group rows by a column, with subtotals in each group's
    // line. not for a grid with hooks.query
    bool grouping = false;
    // light up a cell on screen when new data brings it another value. needs a RowId
    // that stays with a row
    bool flashChanges = false;
    float flashSeconds = 1.5f;
    // the leftmost columns, which stay put when the rest scroll sideways
    // (ImGuiTableFlags_ScrollX). with pinMenu the header's menu moves a column in
    // among them or out again
    int frozenColumns = 0;
    bool pinMenu = true;
    int frozenRows = 1;
    int scrollToRow = -1; // display index, on the next Render()
    std::optional<GridColors> colors; // unset: from ImGui's style
    GridSelection selection; // selected rows; with cells, the rows the block touches

    // new rows, shown sorted and filtered as currently asked. any thread; the view is
    // built here, so call it off the UI thread for large data
    void SetSource(std::shared_ptr<const GridSource> source) {
        std::lock_guard<std::mutex> build(m_buildMutex);
        {
            std::lock_guard<std::mutex> lock(m_stateMutex);
            m_source = std::move(source);
            if (m_waiting) Answered();
        }
        Build();
    }

    // the answer to a query: ignored when the user has asked for something else since
    // totalRows is for paging: how many rows the pages have between them, if known
    void SetSource(std::shared_ptr<const GridSource> source, std::uint64_t revision,
                   std::int64_t totalRows = -1) {
        std::lock_guard<std::mutex> build(m_buildMutex);
        {
            std::lock_guard<std::mutex> lock(m_stateMutex);
            if (revision < m_queryRevision) return;
            m_source = std::move(source);
            m_totalRows = totalRows;
            Answered();
        }
        Build();
    }

    // paging, for a grid with hooks.query: rows come a page at a time. asks for the
    // first page straight away. 0 turns it off
    void SetPageSize(int size) {
        if (!hooks.query) return;
        {
            std::lock_guard<std::mutex> lock(m_stateMutex);
            size = std::max(0, size);
            if (size == m_pageSize) return;
            // stay with the rows now at the top
            m_page = size > 0 ? static_cast<int>(static_cast<std::int64_t>(m_page) * m_pageSize / size) : 0;
            m_pageSize = size;
        }
        SendQuery();
    }

    void GoToPage(int page) {
        {
            std::lock_guard<std::mutex> lock(m_stateMutex);
            if (m_pageSize == 0) return;
            if (m_totalRows >= 0) page = std::min(page, LastPage());
            page = std::max(0, page);
            if (page == m_page) return;
            m_page = page;
        }
        SendQuery();
    }

    int Page() const {
        std::lock_guard<std::mutex> lock(m_stateMutex);
        return m_page;
    }

    int PageSize() const {
        std::lock_guard<std::mutex> lock(m_stateMutex);
        return m_pageSize;
    }

    // true from a query until its rows arrive
    bool Waiting() const {
        std::lock_guard<std::mutex> lock(m_stateMutex);
        return m_waiting;
    }

    std::shared_ptr<const GridView> View() const {
        std::lock_guard<std::mutex> lock(m_viewMutex);
        return m_view;
    }

    // small tables are re-sorted before this returns
    void SetSort(const GridSort* sorts, int count) {
        if (StoreSorts(sorts, count)) {
            RequestBuild();
        }
    }

    std::vector<GridSort> Sorts() const {
        std::lock_guard<std::mutex> lock(m_stateMutex);
        return m_sorts;
    }

    // one filter per column; a new one replaces it
    void AddValueFilter(ValueFilter filter) {
        {
            std::lock_guard<std::mutex> lock(m_stateMutex);
            std::erase_if(m_values, [&](const ValueFilter& f) { return f.column == filter.column; });
            m_values.push_back(std::move(filter));
            ++m_filterGeneration;
        }
        RequestBuild();
    }

    void RemoveValueFilter(int column) {
        {
            std::lock_guard<std::mutex> lock(m_stateMutex);
            if (!std::erase_if(m_values, [&](const ValueFilter& f) { return f.column == column; })) return;
            ++m_filterGeneration;
        }
        RequestBuild();
    }

    void ClearValueFilters() {
        if (DropValueFilters()) RequestBuild();
    }

    std::vector<ValueFilter> ValueFilters() const {
        std::lock_guard<std::mutex> lock(m_stateMutex);
        return m_values;
    }

    // the whole value of the current cell, to read or edit, wherever the owner puts it.
    // needs cellSelection. text being edited stays with its cell until applied or reverted.
    // UI thread
    // the view as shown: its rows in order, the columns that are not hidden, left to
    // right, with changes not yet saved and without rows marked for deletion. a NULL is
    // empty, an empty string "". paged grids have only the page. UI thread
    std::string Csv() {
        const auto view = std::make_shared<const GridView>(Shown(View())->Whole());
        std::vector<int> order = m_exportColumns;
        if (order.empty()) { // not drawn yet
            for (int i = 0; i < static_cast<int>(columns.size()); ++i) order.push_back(i);
        }
        std::string out, scratch;
        for (std::size_t i = 0; i < order.size(); ++i) {
            if (i > 0) out += ',';
            const std::string& header = columns[order[i]].header;
            AppendCsv(out, std::string_view(header).substr(0, header.find("##")));
        }
        out += '\n';
        for (int idx = 0; view->source && idx < view->size(); ++idx) {
            const int row = view->Row(view->Position(idx));
            if (!m_changes.Empty() && m_changes.IsRemoved(view->source->RowId(row))) continue;
            for (std::size_t i = 0; i < order.size(); ++i) {
                if (i > 0) out += ',';
                if (view->source->IsNull(row, order[i])) continue;
                const std::string_view value = view->source->Value(row, order[i], scratch);
                if (value.empty()) out += "\"\"";
                else AppendCsv(out, value);
            }
            out += '\n';
        }
        return out;
    }

    void RenderInspector() {

        ImGui::PushID(this);
        Inspector();
        ImGui::PopID();
    }

    static constexpr float kMenuPadding = 12.0f, kMenuSpacing = 8.0f;
    static constexpr std::size_t kConfirmAbove = 100; // cells changed at once without asking
    // the true and false spellings a boolean column understands
    static constexpr std::pair<std::string_view, std::string_view> kBooleans[] = {
        {"true", "false"}, {"True", "False"}, {"TRUE", "FALSE"}, {"t", "f"},
        {"1", "0"},        {"yes", "no"},     {"Yes", "No"},     {"YES", "NO"}};

    static std::optional<bool> ReadBool(std::string_view value) {
        for (const auto& [yes, no] : kBooleans) {
            if (value == yes) return true;
            if (value == no) return false;
        }
        return std::nullopt;
    }

    // the opposite, spelled the same way
    static std::string OtherBool(std::string_view value) {
        for (const auto& [yes, no] : kBooleans) {
            if (value == yes) return std::string(no);
            if (value == no) return std::string(yes);
        }
        return {};
    }

    static constexpr std::size_t kCellBytes = 512;      // drawn in a cell
    static constexpr std::size_t kTooltipBytes = 4000;  // shown on hovering one
    static constexpr int kTooltipLines = 30;

    // at most this many bytes, without splitting a UTF-8 character
    static std::string_view Cut(std::string_view value, std::size_t bytes) {
        if (value.size() <= bytes) return value;
        while (bytes > 0 && (static_cast<unsigned char>(value[bytes]) & 0xC0) == 0x80) --bytes;
        return value.substr(0, bytes);
    }

    // what a cell shows of a value: its first line, or as much of it as fits the limit.
    // a row stays one line high and a huge value costs no more than a short one
    static std::string_view CellLine(std::string_view value) {
        const std::string_view line = Cut(value, kCellBytes);
        return line.substr(0, line.find_first_of("\r\n"));
    }

    bool Editing() const { return m_editor.Active(); }
    // opens the filter editor of a column, as its menu entry does
    void EditColumnFilter(int column) { m_openFilter = column; }
    // the figure under a column, and those of the selected block, as shown
    std::string FooterText(int column) const { return TotalText(column); }
    const std::string& Summary() const { return HasRange() ? m_summary : m_noSummary; }

    // the saved views. UI thread, like the calls below
    const std::vector<SavedView>& Views() const { return m_views; }
    void SetViews(std::vector<SavedView> views) { m_views = std::move(views); }
    // the grid as it is now, replacing a view of the same name. done on the next
    // Render(), which knows the columns as laid out
    void SaveView(std::string name) {
        if (!name.empty()) m_viewToSave = std::move(name);
    }
    // on the next Render() too. columns the view does not know keep their place after
    // the others, and what it says of columns no longer there is passed over
    void ApplyView(std::string name) { m_viewToApply = std::move(name); }
    void RemoveView(std::string_view name) {
        if (std::erase_if(m_views, [&](const SavedView& view) { return view.name == name; })) ViewsChanged();
    }

    // as the header's menu does, on the next Render(). a column pinned goes after the
    // ones already there. UI thread
    void PinColumn(int column, bool pinned = true) { m_toPin = {column, pinned}; }
    bool Pinned(int column) const {
        return column >= 0 && column < static_cast<int>(m_pinned.size()) && m_pinned[column];
    }

    // rows under their parents: `column` is indented and has the arrow that folds.
    // takes the place of grouping; rows are not moved by changes not yet saved. a
    // filter keeps what matching rows are under, and unfolds all while it lasts. not
    // for a grid with hooks.query. -1 for column takes the tree away. UI thread
    void ShowTree(int id, int parent, int column) {
        const int count = static_cast<int>(columns.size());
        if (hooks.query || id >= count || parent >= count || column >= count) return;
        const TreeColumns tree = column < 0 || id < 0 || parent < 0 ? TreeColumns{} : TreeColumns{id, parent, column};
        {
            std::lock_guard<std::mutex> lock(m_stateMutex);
            if (tree == m_tree) return;
            m_tree = tree;
            m_groupBy = -1;
            m_allCollapsed = false;
            m_folded.clear();
            ++m_groupGeneration;
        }
        RequestBuild();
    }
    TreeColumns Tree() const {
        std::lock_guard<std::mutex> lock(m_stateMutex);
        return m_tree;
    }
    // folds or unfolds what is under a row, by its id
    void ToggleRow(const std::string& id) {
        {
            std::lock_guard<std::mutex> lock(m_stateMutex);
            if (m_tree.column < 0) return;
            const std::pair<bool, std::string> key{false, id};
            if (!m_folded.erase(key)) m_folded.insert(key);
            ++m_groupGeneration;
        }
        RequestBuild();
    }

    // rows of the same value of a column together, under a line that folds them. -1
    // for none. UI thread
    void GroupBy(int column) {
        if (hooks.query || column >= static_cast<int>(columns.size())) return;
        {
            std::lock_guard<std::mutex> lock(m_stateMutex);
            column = std::max(column, -1);
            if (column == m_groupBy || m_tree.column >= 0) return;
            m_groupBy = column;
            m_allCollapsed = false;
            m_folded.clear();
            ++m_groupGeneration;
        }
        RequestBuild();
    }
    int GroupedBy() const {
        std::lock_guard<std::mutex> lock(m_stateMutex);
        return m_groupBy;
    }
    // folds or unfolds the group of a value, as a click on its line does
    void ToggleGroup(const std::string& value, bool null = false) {
        {
            std::lock_guard<std::mutex> lock(m_stateMutex);
            if (m_groupBy < 0) return;
            const std::pair<bool, std::string> key{null, null ? std::string() : value};
            if (!m_folded.erase(key)) m_folded.insert(key);
            ++m_groupGeneration;
        }
        RequestBuild();
    }
    // every group, or every row of a tree
    void CollapseGroups(bool collapse) {
        {
            std::lock_guard<std::mutex> lock(m_stateMutex);
            if (m_groupBy < 0 && m_tree.column < 0) return;
            m_allCollapsed = collapse;
            m_folded.clear();
            ++m_groupGeneration;
        }
        RequestBuild();
    }
    // a group's figure under a column, as shown on its line
    std::string GroupTotalText(int group, int column) const {
        const std::shared_ptr<const GridView> view = View();
        std::lock_guard<std::mutex> lock(m_totalsMutex);
        if (!view->groups || m_groupTotalsOf != view->groups) return {};
        const auto it = m_groupTotals.find(column);
        if (it == m_groupTotals.end() || group < 0 || group >= static_cast<int>(it->second.size())) return {};
        return it->second[group].Text(columns[column].total);
    }

    // a label of the group row: the columns it is over, and where it was drawn
    struct HeaderGroup {
        std::vector<int> columns; // left to right
        float min = 0.0f, max = 0.0f; // the part of them on screen
    };
    const std::vector<HeaderGroup>& HeaderGroups() const { return m_groups; }

    // what hooks.save would be given. UI thread
    const ChangeLog& Changes() const { return m_changes; }
    bool Saving() const { return m_saving != nullptr; } // until a Render() after done
    void DiscardChanges() {
        if (!Saving()) m_changes.Discard();
    }
    void Undo() {
        if (!Saving()) m_changes.Undo();
    }
    void Redo() {
        if (!Saving()) m_changes.Redo();
    }
    // an empty row at the end, and the cursor on it
    void AddRow() {
        if (!hooks.save || !addRows || Saving()) return;
        m_changes.Begin();
        m_goTo = m_changes.Add(ChangeLog::Values(columns.size()));
        m_changes.End();
    }
    // does nothing with a cell still being edited: it is not among the changes yet
    void Save() {
        if (!hooks.save || m_changes.Empty() || Saving() || Editing()) return;
        m_notice.clear();
        auto state = std::make_shared<SaveState>();
        // the last copy of done to go reports a save that never finished
        const std::shared_ptr<void> abandoned(nullptr, [state](void*) { state->Finish("The save did not finish."); });
        m_saving = state;
        try {
            hooks.save(m_changes.Set(), [state, abandoned](std::string error) { state->Finish(std::move(error)); });
        } catch (const std::exception& e) {
            state->Finish(e.what());
        }
    }

    // true while the worker is building a view
    bool Busy() const { return m_worker.Busy(); }

    void Render(const char* tableId) {
        m_colors = colors ? *colors : GridColors::FromStyle();
        FinishSave();
        bool apply = true;
        if (filterEnabled) {
            ImGui::PushID(tableId); // several grids can share a window
            ImGui::InputText("Filter", m_filterBuffer, sizeof(m_filterBuffer));
            // a server is asked once, when the field is left, not on every keystroke
            apply = !hooks.query || ImGui::IsItemDeactivatedAfterEdit();
            ImGui::SameLine();
            if (ImGui::Button("Clear")) {
                m_filterBuffer[0] = '\0';
                apply = true;
                const bool dropped = DropValueFilters(); // one request for both
                if (StoreFilter({}) || dropped) RequestBuild();
            }
            ImGui::PopID();
        }
        FilterChips(tableId);
        if (apply && StoreFilter(filterEnabled ? std::string_view(m_filterBuffer) : std::string_view())) {
            RequestBuild();
        }

        // the rows fell short of the page asked for, say after a delete
        bool overrun = false;
        {
            std::lock_guard<std::mutex> lock(m_stateMutex);
            overrun = !m_waiting && m_pageSize > 0 && m_totalRows >= 0 && m_page > LastPage();
        }
        if (overrun) GoToPage(std::numeric_limits<int>::max());

        const std::shared_ptr<const GridView> base = View();
        std::shared_ptr<const GridView> view = Shown(base);
        int size = view->size();

        const bool paged = PageSize() > 0;
        if (paged) {
            Pager(tableId, size - view->added);
        } else if (selectionEnabled && selection.Size > 0) {
            ImGui::Text("%d rows (%d selected)", view->total(), selection.Size);
        } else {
            ImGui::Text("%d rows", view->total());
        }

        if (Waiting()) {
            ImGui::SameLine();
            ImGui::TextDisabled("loading...");
        }

        if (hooks.status) {
            hooks.status();
        }
        if (cellSelection) SelectionSummary(view);
        if (hooks.exportCsv) {
            ImGui::PushID(tableId);
            ImGui::SameLine();
            if (ImGui::SmallButton("Export CSV")) m_exported = hooks.exportCsv(Csv());
            if (!m_exported.empty()) {
                ImGui::SameLine();
                ImGui::TextDisabled("%s", m_exported.c_str());
            }
            ImGui::PopID();
        }
        if (savedViews) ViewsMenu(tableId);
        if (hooks.save) {
            ChangeBar(tableId);
            view = Shown(base); // as the buttons left it
            size = view->size();
        }
        m_base = base->source.get();
        if (flashChanges) BeginFlashes(base->source);
        if (!m_notice.empty()) {
            ImGui::PushID(tableId);
            if (ImGui::SmallButton("x##notice")) m_notice.clear();
            ImGui::SameLine();
            ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(m_colors.warning), "%s", m_notice.c_str());
            ImGui::PopID();
        }

        m_offset = rowNumbers ? 1 : 0; // table column = grid column + this
        const int columnCount = std::min(static_cast<int>(columns.size()), kMaxColumns - m_offset);
        if (columnCount < static_cast<int>(columns.size())) {

            ImGui::SameLine();
            ImGui::TextDisabled("(first %d of %d columns)", columnCount, static_cast<int>(columns.size()));
        }
        // the footer is drawn under the scrolling area, so it stays put
        bool totals = false;
        for (int col = 0; col < columnCount; ++col) totals = totals || columns[col].total != Total::None;
        if (totals) RequestTotals(base);
        const bool footer = (hooks.footer || totals) && base->source;

        const float footerHeight =
            footer ? ImGui::GetTextLineHeight() + ImGui::GetStyle().CellPadding.y * 2 : 0.0f;
        // the group row is drawn over the table once the columns are laid out
        bool grouped = false;
        for (int col = 0; col < columnCount; ++col) grouped = grouped || !columns[col].group.empty();
        const float groupHeight =
            grouped ? ImGui::GetTextLineHeight() + ImGui::GetStyle().CellPadding.y * 2 : 0.0f;
        m_groups.clear();
        if (grouped && columnCount > 0) {
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 0.0f));
            ImGui::Dummy(ImVec2(0.0f, groupHeight));
            ImGui::PopStyleVar();
        }
        if (columnCount == 0 ||
            !ImGui::BeginTable(tableId, columnCount + m_offset, flags, ImVec2(0.0f, footer ? -footerHeight : 0.0f))) {
            return;
        }

        if (rowNumbers) {
            ImGui::TableSetupColumn("##rownumbers", ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_NoResize |
                                                        ImGuiTableColumnFlags_NoHeaderLabel |
                                                        ImGuiTableColumnFlags_NoSort | ImGuiTableColumnFlags_NoReorder |
                                                        ImGuiTableColumnFlags_NoHide);
        }
        for (int col = 0; col < columnCount; ++col) {
            ImGui::TableSetupColumn(columns[col].header.c_str(), columns[col].flags, columns[col].width);
        }
        // row numbers switched on after the first draw land at the far end
        if (rowNumbers) {
            ImGuiTable* table = ImGui::GetCurrentTable();
            if (!table->IsInitializing && table->Columns[0].DisplayOrder != 0) ImGui::TableSetColumnDisplayOrder(table, 0, 0);
        }
        if (m_toPin) Pin(columnCount); // both before the layout
        if (m_viewToApply || m_viewToSave) ArrangeViews(columnCount);
        ImGui::TableSetupScrollFreeze(frozenColumns + m_offset, frozenRows);
        ImGui::TableHeadersRow();
        for (int col = 0; col < columnCount; ++col) {
            if (!columns[col].linkTo.empty() && ImGui::TableSetColumnIndex(col + m_offset)) LinkMarker(col);
        }
        if (rowNumbers && ImGui::TableSetColumnIndex(0)) {
            // as wide as the last number, so it does not grow while scrolling
            char widest[16];
            std::snprintf(widest, sizeof(widest), "%d", view->rows());
            ImGui::Dummy(ImVec2(std::max(ImGui::CalcTextSize(widest).x, 20.0f), 0.0f));
        }
        ReadSortClicks();
        ReadPins(columnCount);
        if (pinMenu || grouping) HeaderMenu(columnCount);

        const bool popupOpen = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
        ReadMouse(popupOpen);
        m_exportColumns.clear();
        {
            const ImGuiTable* table = ImGui::GetCurrentTable();
            for (int order = 0; order < columnCount + m_offset; ++order) {
                const int column = table->DisplayOrderToIndex[order];
                if (column >= m_offset && table->Columns[column].IsEnabled) m_exportColumns.push_back(column - m_offset);
            }
        }
        const bool rowSelection = selectionEnabled && !cellSelection;
        const bool cellMode = selectionEnabled && cellSelection;
        if (cellMode) {
            BeginCells(*view, columnCount);
        }
        if (m_goTo) { // a row just added: it is in this view, near the end
            for (int idx = size - 1; idx >= 0; --idx) {
                if (IdAt(*view, idx) != m_goTo) continue;
                if (cellMode && !m_shownColumns.empty()) {
                    int column = m_shownColumns.front();
                    for (const int c : m_shownColumns) {
                        if (CanEdit(c)) {
                            column = c;
                            break;
                        }
                    }
                    MoveTo(*view, idx, column, false);
                    m_scrollToCursor = true;
                    m_hasKeyboard = true;
                } else {
                    scrollToRow = idx;
                }
                break;
            }
            m_goTo = 0;
        }

        ImGuiMultiSelectIO* multiSelect = nullptr;
        if (rowSelection) {
            multiSelect = ImGui::BeginMultiSelect(ImGuiMultiSelectFlags_ClearOnEscape |
                                                      ImGuiMultiSelectFlags_ClearOnClickVoid |
                                                      ImGuiMultiSelectFlags_BoxSelect1d,
                                                  selection.Size, size);
            // sorting and filtering move rows, so the shift-click anchor index means nothing
            if (view->sortGeneration != m_drawnSortGeneration || view->Moves() != m_drawnFilterGeneration) {
                multiSelect->RangeSrcReset = true;
                m_drawnSortGeneration = view->sortGeneration;
                m_drawnFilterGeneration = view->Moves();
            }
            Apply(*view, *multiSelect);
        }

        if (m_editor.Active()) {
            FollowEditor(*view);
        }

        ImGuiListClipper clipper;
        // past 2^23 pixels a float cannot place rows exactly and the clipper asserts
        // while measuring one. very large tables, or a view still scrolled that far when
        // fewer rows arrive, reuse the height measured earlier
        const float fontSize = ImGui::GetFontSize();
        const bool measured = m_rowFontSize == fontSize;
        const float rowHeight =
            measured ? m_rowHeight : ImGui::GetTextLineHeight() + ImGui::GetStyle().CellPadding.y * 2;
        const Lines lines(*view); // rows, and the lines of groups between them
        const bool huge = (measured && lines.count() * rowHeight > 8388608.0f) || ImGui::GetScrollY() > 4194304.0f;
        clipper.Begin(lines.count(), huge ? rowHeight : -1.0f);
        // the shift-click anchor has to stay submitted when scrolled out of view
        if (multiSelect && multiSelect->RangeSrcItem >= 0 && multiSelect->RangeSrcItem < size) {
            clipper.IncludeItemByIndex(lines.Of(static_cast<int>(multiSelect->RangeSrcItem)));
        }
        // another page: its top, and nothing selected on a page no longer shown
        if (paged && view->answered != m_drawnAnswered) {
            m_drawnAnswered = view->answered;
            selection.Clear();
            ImGui::SetScrollY(0.0f);
        }
        if (scrollToRow >= 0 && scrollToRow < size) {
            const int line = lines.Of(scrollToRow);
            clipper.IncludeItemsByIndex(line, line + 1);
            ImGui::SetScrollY(line * ImGui::GetTextLineHeightWithSpacing());
            scrollToRow = -1;
        }
        // and so does the cell the keyboard just moved to
        if (cellMode && m_scrollToCursor && m_cursor.row >= 0 && m_cursor.row < size) {
            clipper.IncludeItemByIndex(lines.Of(m_cursor.row));
        }
        // and the row being edited, or its editor would lose the keyboard
        if (m_editor.Active() && m_editRow >= 0 && m_editRow < size) {
            clipper.IncludeItemByIndex(lines.Of(m_editRow));
        }
        while (clipper.Step()) {
            int above = lines.HeadersBefore(clipper.DisplayStart);
            for (int line = clipper.DisplayStart; line < clipper.DisplayEnd; ++line) {
                if (above < lines.headers && lines.Header(above) == line) {
                    GroupLine(*view, above++, columnCount);
                } else {
                    RenderRow(*view, line - above, columnCount);
                }
            }
        }
        if (!huge && clipper.ItemsHeight > 0.0f) {
            m_rowHeight = clipper.ItemsHeight;
            m_rowFontSize = fontSize;
        }

        if (multiSelect) {
            multiSelect = ImGui::EndMultiSelect();
            Apply(*view, *multiSelect);
        }
        if (cellMode) {
            EndCells(*view);
        }
        if (selectionEnabled) {
            HandleKeys(*view, popupOpen);
        }
        std::vector<FooterCell> cells;
        ImRect bounds;
        if (footer) {
            const ImGuiTable* table = ImGui::GetCurrentTable();
            bounds = table->OuterRect;
            for (int col = 0; col < columnCount; ++col) {
                const ImGuiTableColumn& column = table->Columns[col + m_offset];
                if (column.IsEnabled) {
                    cells.push_back({col, column.WorkMinX, column.ClipRect.Min.x, column.ClipRect.Max.x});
                }
            }
        }
        if (grouped) {
            const ImGuiTable* table = ImGui::GetCurrentTable();
            bounds = table->OuterRect;
            ReadGroups(*table, columnCount);
        }
        ImGuiWindow* rowsWindow = ImGui::GetCurrentTable()->InnerWindow;
        ImGui::EndTable();
        DrawGroupLabels(*rowsWindow->DrawList);
        // only now is its size known, for a table without a scroll area of its own
        m_tableRect = ImRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
        DrawDialogs(tableId, *view);
        DrawColumnFilter(tableId);
        if (grouped) DrawGroups(bounds, groupHeight); // before the footer moves the cursor
        if (footer) {
            DrawFooter(*base->source, cells, bounds, footerHeight);
        }
    }

private:
    void FinishSave() {
        if (!m_saving) return;
        std::string error;
        {
            std::lock_guard<std::mutex> lock(m_saving->mutex);
            if (!m_saving->finished) return;
            error = std::move(m_saving->error);
        }
        m_saving.reset();
        if (error.empty()) {
            m_changes.Clear();
        } else {
            m_notice = std::move(error); // the changes are still there to try again
        }
    }

    struct TotalsWanted {
        std::shared_ptr<const GridView> view;
        std::vector<int> columns;
    };

    // asks again only when the rows or the columns totalled have changed. they are worked
    // out from the data, not the changes waiting, off the UI thread when there is much of it
    void RequestTotals(const std::shared_ptr<const GridView>& view) {
        std::vector<int> wanted;
        for (int col = 0; col < static_cast<int>(columns.size()) && col < kMaxColumns; ++col) {
            if (columns[col].total != Total::None) wanted.push_back(col);
        }
        {
            std::lock_guard<std::mutex> lock(m_totalsMutex);
            if (view == m_totalsWanted.view && wanted == m_totalsWanted.columns) return;
            m_totalsWanted = {view, std::move(wanted)};
        }
        const auto job = [this] { AddUp(); };
        if (view->total() <= static_cast<int>(Resorter::kInlineRows) && !m_totalsWorker.Busy()) {
            job();
        } else {
            m_totalsWorker.Request(job);
        }
    }

    void AddUp() {
        TotalsWanted wanted;
        {
            std::lock_guard<std::mutex> lock(m_totalsMutex);
            wanted = m_totalsWanted;
        }
        std::map<int, Tally> result;
        std::map<int, std::vector<Tally>> grouped;
        GridView view = wanted.view->Whole();
        if (view.forest && view.matched) view.shown = view.matched;
        std::string scratch;
        Guarded([&] {
            for (const int col : wanted.columns) {
                Tally& tally = result[col];
                for (int idx = 0; view.source && idx < view.size(); ++idx) {
                    const int row = view.Row(view.Position(idx));
                    if (!view.source->IsNull(row, col)) tally.Add(view.source->Value(row, col, scratch));
                }
                if (!view.groups || !view.source) continue;
                std::vector<Tally>& each = grouped[col];
                each.resize(view.groups->size());
                for (std::size_t g = 0; g < each.size(); ++g) {
                    const RowGroup& group = (*view.groups)[g];
                    for (int i = group.start; i < group.start + group.count; ++i) {
                        const int row = view.Row((*view.all)[i]);
                        if (!view.source->IsNull(row, col)) each[g].Add(view.source->Value(row, col, scratch));
                    }
                }
            }
        });
        std::lock_guard<std::mutex> lock(m_totalsMutex);
        m_totals = std::move(result);
        m_groupTotals = std::move(grouped);
        m_groupTotalsOf = view.groups;
    }

    // empty until worked out; the last figure stays up while a new one is on its way
    std::string TotalText(int column) const {
        std::lock_guard<std::mutex> lock(m_totalsMutex);
        const auto it = m_totals.find(column);
        return it == m_totals.end() ? std::string() : it->second.Text(columns[column].total);
    }

    // as a spreadsheet's status bar does, for a block of more than one cell
    void SelectionSummary(const std::shared_ptr<const GridView>& view) {
        if (!HasRange() || (m_anchor.row == m_cursor.row && m_anchor.column == m_cursor.column)) {
            m_summary.clear();
            m_summed.reset();
            return;
        }
        const int top = std::min(m_anchor.row, m_cursor.row), bottom = std::max(m_anchor.row, m_cursor.row);
        const int a = Slot(m_anchor.column), b = Slot(m_cursor.column);
        const int left = std::min(a, b), right = std::max(a, b);
        if (bottom >= view->size() || right >= static_cast<int>(m_shownColumns.size())) return; // until next frame
        const std::array<std::int64_t, 4> block{top, bottom, left, right};
        if (view != m_summed || block != m_summedBlock || m_shownColumns != m_summedColumns) {
            m_summed = view;
            m_summedBlock = block;
            m_summedColumns = m_shownColumns;
            m_summary.clear();
            const std::int64_t cells = static_cast<std::int64_t>(bottom - top + 1) * (right - left + 1);
            Tally tally;
            std::string scratch;
            for (int idx = top; cells <= kSummedCells && idx <= bottom; ++idx) {
                const int row = view->Row(view->Position(idx));
                for (int slot = left; slot <= right; ++slot) {
                    const int col = m_shownColumns[slot];
                    if (!view->source->IsNull(row, col)) tally.Add(view->source->Value(row, col, scratch));
                }
            }
            if (cells > kSummedCells) {
                m_summary = std::to_string(cells) + " cells";
            } else if (tally.numbers > 1) {
                for (const Total total : {Total::Sum, Total::Average, Total::Min, Total::Max}) {
                    m_summary += (m_summary.empty() ? "| " : "  ") + tally.Text(total);
                }
            }
        }
        if (!m_summary.empty()) {
            ImGui::SameLine();
            ImGui::TextUnformatted(m_summary.c_str());
        }
    }

    // ---- column filters ----

    struct ValuesWanted {
        std::shared_ptr<const GridView> view;
        int column = -1;
        std::uint64_t asked = 0;
    };

    struct ValuesFound {
        std::uint64_t asked = 0;
        std::vector<std::string> values; // each once, numbers in number order first
        bool null = false, tooMany = false;
    };

    // a source that answers queries has only a page here: its values would mislead
    bool CanPickValues(int column) const { return !hooks.query || !columns[column].options.empty(); }

    void OpenColumnFilter(int column) {
        m_filtering = {};
        m_filtering.column = column;
        for (const ValueFilter& f : ValueFilters()) {
            if (f.column != column) continue;
            m_filtering.existing = f;
            m_filtering.had = true;
        }
        const ValueFilter& f = m_filtering.existing;
        if (m_filtering.had) {
            if (f.kind == ValueFilter::Kind::Range) {
                m_filtering.from = f.value;
                m_filtering.to = f.upTo;
                m_filtering.mode = 1;
            } else if (f.kind == ValueFilter::Kind::OneOf) {
                m_filtering.mode = 2;
            } else if (!f.null) {
                m_filtering.text = f.value;
            }
        }
        if (!CanPickValues(column)) return;
        const std::uint64_t asked = ++m_valuesAsked;
        const std::shared_ptr<const GridView> view = View();
        {
            std::lock_guard<std::mutex> lock(m_valuesMutex);
            m_valuesWanted = {view, column, asked};
        }
        const auto job = [this] { FindValues(); };
        if (view->rows() <= static_cast<int>(Resorter::kInlineRows) && !m_valuesWorker.Busy()) {
            job();
        } else {
            m_valuesWorker.Request(job);
        }
    }

    // the column's values among the rows the other filters let through
    void FindValues() {
        ValuesWanted wanted;
        {
            std::lock_guard<std::mutex> lock(m_valuesMutex);
            wanted = m_valuesWanted;
        }
        ValuesFound found;
        found.asked = wanted.asked;
        GridView others = *wanted.view;
        std::erase_if(others.values, [&](const ValueFilter& f) { return f.column == wanted.column; });
        std::set<std::string, std::less<>> values;
        Guarded([&] {
            std::string scratch;
            // options are offered even before any row has them
            if (wanted.column < static_cast<int>(columns.size())) {
                values.insert(columns[wanted.column].options.begin(), columns[wanted.column].options.end());
            }
            for (int row = 0; !hooks.query && others.source && row < others.rows() && !found.tooMany; ++row) {
                if (!Passes(others, row, scratch)) continue;
                if (others.source->IsNull(row, wanted.column)) {
                    found.null = true;
                    continue;
                }
                const std::string_view value = others.source->Value(row, wanted.column, scratch);
                if (values.find(value) == values.end()) values.emplace(value);
                found.tooMany = values.size() > kPickValues;
            }
        });
        if (!found.tooMany) {
            found.values.assign(values.begin(), values.end());
            std::stable_sort(found.values.begin(), found.values.end(), [](const std::string& a, const std::string& b) {
                double x = 0, y = 0;
                const bool left = ReadNumber(a, x), right = ReadNumber(b, y);
                return left && right ? x < y : left && !right;
            });
        }
        std::lock_guard<std::mutex> lock(m_valuesMutex);
        m_valuesFound = std::move(found);
    }

    void DrawColumnFilter(const char* tableId) {
        ImGui::PushID(tableId);
        if (m_openFilter >= 0 && m_openFilter < static_cast<int>(columns.size())) {
            OpenColumnFilter(m_openFilter);
            ImGui::OpenPopup("column filter");
        }
        m_openFilter = -1;
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(kMenuPadding, kMenuPadding));
        const bool open = ImGui::BeginPopup("column filter");
        ImGui::PopStyleVar();
        if (open) {
            ColumnFilterEditor();
            if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
        }
        ImGui::PopID();
    }

    void ColumnFilterEditor() {
        FilterDraft& draft = m_filtering;
        const std::string& header = columns[draft.column].header;
        ImGui::TextDisabled("Filter %.*s", static_cast<int>(std::min(header.find("##"), header.size())), header.c_str());
        const bool pick = CanPickValues(draft.column);
        ImGui::RadioButton("Contains", &draft.mode, 0);
        ImGui::SameLine();
        ImGui::RadioButton("Range", &draft.mode, 1);
        if (pick) {
            ImGui::SameLine();
            ImGui::RadioButton("Values", &draft.mode, 2);
        }
        const float width = ImGui::GetFontSize() * 18;
        bool entered = false;
        const auto field = [&](const char* label, std::string& text) {
            ImGui::SetNextItemWidth(width);
            entered |= ImGui::InputTextWithHint(label, label + 2, &text, ImGuiInputTextFlags_EnterReturnsTrue);
        };
        ValuesFound found;
        bool ready = false;
        if (draft.mode == 2) {
            {
                std::lock_guard<std::mutex> lock(m_valuesMutex);
                ready = m_valuesFound.asked == m_valuesAsked;
                if (ready) found = m_valuesFound;
            }
            PickValues(draft, found, ready, width, entered);
        } else if (draft.mode == 1) {
            if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
            field("##From", draft.from);
            field("##To", draft.to);
        } else {
            if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
            field("##Text", draft.text);
        }

        const bool usable = draft.mode != 2 || (ready && !found.tooMany);
        ImGui::BeginDisabled(!usable);
        const bool apply = ImGui::Button("Apply") || (entered && usable);
        ImGui::EndDisabled();
        ImGui::SameLine();
        const bool remove = ImGui::Button("Remove filter");
        if (apply) {
            if (draft.mode == 0 && !draft.text.empty()) {
                AddValueFilter(ValueFilter::Contains(draft.column, draft.text));
            } else if (draft.mode == 1 && !(draft.from.empty() && draft.to.empty())) {
                AddValueFilter(ValueFilter::Range(draft.column, draft.from, draft.to));
            } else if (draft.mode == 2 && !(draft.excluded.empty() && !draft.excludeNull)) {
                std::vector<std::string> kept;
                for (const std::string& value : found.values) {
                    if (!draft.excluded.count(value)) kept.push_back(value);
                }
                AddValueFilter(ValueFilter::OneOf(draft.column, std::move(kept), found.null && !draft.excludeNull));
            } else {
                RemoveValueFilter(draft.column); // nothing left out
            }
        }
        if (remove) RemoveValueFilter(draft.column);
        if (apply || remove) ImGui::CloseCurrentPopup();
    }

    struct FilterDraft {
        int column = -1, mode = 0; // contains, range, values
        std::string text, from, to, search;
        std::set<std::string, std::less<>> excluded;
        bool excludeNull = false, had = false, chosen = false;
        ValueFilter existing;
    };

    // a checklist, everything ticked unless the filter in place says otherwise
    void PickValues(FilterDraft& draft, const ValuesFound& found, bool ready, float width, bool& entered) {
        if (!ready) {
            ImGui::TextDisabled("Looking...");
            return;
        }
        if (found.tooMany) {
            ImGui::TextDisabled("More than %zu values: use Contains or Range.", kPickValues);
            return;
        }
        if (!draft.chosen) {
            draft.chosen = true;
            if (draft.had && draft.existing.kind == ValueFilter::Kind::OneOf) {
                for (const std::string& value : found.values) {
                    if (!draft.existing.Passes(value, false)) draft.excluded.insert(value);
                }
                draft.excludeNull = found.null && !draft.existing.null;
            }
        }
        ImGui::SetNextItemWidth(width);
        entered |= ImGui::InputTextWithHint("##search", "Search", &draft.search, ImGuiInputTextFlags_EnterReturnsTrue);
        const ValueFilter search = ValueFilter::Contains(draft.column, draft.search);
        std::vector<const std::string*> shown;
        for (const std::string& value : found.values) {
            if (draft.search.empty() || search.Passes(value, false)) shown.push_back(&value);
        }
        // all and none act on what the search leaves
        if (ImGui::SmallButton("All")) {
            for (const std::string* value : shown) draft.excluded.erase(*value);
            draft.excludeNull = false;
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("None")) {
            for (const std::string* value : shown) draft.excluded.insert(*value);
            draft.excludeNull = found.null;
        }
        if (ImGui::BeginChild("values", ImVec2(width, ImGui::GetFrameHeightWithSpacing() * 8), ImGuiChildFlags_Borders)) {
            if (found.null) {
                bool ticked = !draft.excludeNull;
                if (ImGui::Checkbox("(NULL)", &ticked)) draft.excludeNull = !ticked;
            }
            ImGuiListClipper clipper;
            clipper.Begin(static_cast<int>(shown.size()));
            while (clipper.Step()) {
                for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
                    const std::string& value = *shown[i];
                    ImGui::PushID(i);
                    bool ticked = !draft.excluded.count(value);
                    const std::string line(CellLine(value));
                    if (ImGui::Checkbox("##pick", &ticked)) {
                        if (ticked) draft.excluded.erase(value);
                        else draft.excluded.insert(value);
                    }
                    ImGui::SameLine();
                    ImGui::TextUnformatted(line.empty() ? "(empty)" : line.c_str());
                    ImGui::PopID();
                }
            }
        }
        ImGui::EndChild();
    }

    // ---- flashing ----

    // what a cell held when last drawn
    struct Seen {
        std::size_t hash = 0;
        std::uint64_t data = 0;  // the data set it was read from
        std::uint64_t frame = 0; // when last on screen
        double changed = -1.0e9;
    };
    struct CellHash {
        std::size_t operator()(const std::pair<std::uint64_t, int>& cell) const {
            return std::hash<std::uint64_t>()(cell.first * 1099511628211ull + static_cast<std::uint64_t>(cell.second));
        }
    };

    void BeginFlashes(const std::shared_ptr<const GridSource>& data) {
        ++m_flashFrame;
        if (data != m_flashSource) {
            m_flashSource = data; // held, or a new one could turn up at its address
            ++m_flashData;
        }
        m_now = ImGui::GetTime();
        // forget what has not been on screen for a while
        if (m_flashFrame % 600 == 0) {
            std::erase_if(m_seen, [this](const auto& entry) { return entry.second.frame + 1 < m_flashFrame; });
        }
    }

    // the row being drawn: some are submitted off screen, to measure them or keep an anchor
    static bool OnScreen() {
        const float top = ImGui::GetCursorScreenPos().y;
        const ImRect& clip = ImGui::GetCurrentTable()->InnerClipRect;
        return top + ImGui::GetTextLineHeight() > clip.Min.y && top < clip.Max.y;
    }

    // the colour for a cell of the data, or 0. only cells on screen are followed, so the
    // cost does not grow with the table, and one scrolled back to does not flash for
    // what happened while it was away
    ImU32 Flash(int row, int column) {
        auto [it, first] = m_seen.try_emplace({m_base->RowId(row), column});
        Seen& seen = it->second;
        const bool watched = !first && seen.frame + 1 >= m_flashFrame;
        if (!watched || seen.data != m_flashData) {
            const std::size_t hash =
                m_base->IsNull(row, column)
                    ? 1
                    : std::hash<std::string_view>()(m_base->Value(row, column, m_scratch)) * 2;
            if (watched && hash != seen.hash) seen.changed = m_now;
            if (!watched) seen.changed = -1.0e9;
            seen.hash = hash;
            seen.data = m_flashData;
        }
        seen.frame = m_flashFrame;
        const double left = 1.0 - (m_now - seen.changed) / std::max(flashSeconds, 0.01f);
        if (left <= 0.0) return 0;
        const ImU32 alpha = static_cast<ImU32>(((m_colors.flash & IM_COL32_A_MASK) >> IM_COL32_A_SHIFT) * left);
        return (m_colors.flash & ~IM_COL32_A_MASK) | (alpha << IM_COL32_A_SHIFT);
    }

    // the data's view with the waiting changes over it
    std::shared_ptr<const GridView> Shown(const std::shared_ptr<const GridView>& base) {
        if (m_changes.Empty() || !base->source) return base;
        if (base != m_shownBase || m_changes.Revision() != m_shownRevision) {
            auto next = std::make_shared<GridView>(*base);
            next->source = std::make_shared<const ChangedSource>(base->source, m_changes);
            next->added = next->source->RowCount() - base->source->RowCount();
            m_shownBase = base;
            m_shownRevision = m_changes.Revision();
            m_shown = std::move(next);
        }
        return m_shown;
    }

    void ChangeBar(const char* tableId) {
        ImGui::PushID(tableId);
        const auto button = [](const char* label, bool enabled) {
            ImGui::SameLine();
            ImGui::BeginDisabled(!enabled);
            const bool clicked = ImGui::SmallButton(label);
            ImGui::EndDisabled();
            return clicked;
        };
        if (addRows && button("Add row", !Saving())) AddRow();
        const bool waiting = !m_changes.Empty();
        if (waiting || m_changes.CanUndo() || m_changes.CanRedo()) {
            ImGui::SameLine();
            ImGui::Text(Saving() ? "| saving %zu..." : "| %zu unsaved", m_changes.Count());
            const bool idle = !Saving();
            if (button("Save", idle && waiting)) Save();
            if (button("Discard", idle && waiting)) DiscardChanges();
            if (button("Undo", idle && m_changes.CanUndo())) Undo();
            if (button("Redo", idle && m_changes.CanRedo())) Redo();
        }
        ImGui::PopID();
    }

    // new values for cells, as one step. the data's values are noted as they are first changed
    void Record(const std::vector<CellEdit>& edits) {
        std::set<std::uint64_t> wanted;
        for (const CellEdit& edit : edits) {
            if (!ChangeLog::IsNew(edit.rowId) && !m_changes.Find(edit.rowId, edit.column)) wanted.insert(edit.rowId);
        }
        const std::shared_ptr<const GridView> view = View();
        std::map<std::uint64_t, int> rows;
        for (int row = 0; row < view->rows() && rows.size() < wanted.size(); ++row) {
            const std::uint64_t id = view->source->RowId(row);
            if (wanted.count(id)) rows.emplace(id, row);
        }
        std::string scratch;
        m_changes.Begin();
        for (const CellEdit& edit : edits) {
            std::string was;
            bool wasNull = false;
            if (const auto it = rows.find(edit.rowId); it != rows.end()) {
                wasNull = view->source->IsNull(it->second, edit.column);
                if (!wasNull) was = view->source->Value(it->second, edit.column, scratch);
            } else if (wanted.count(edit.rowId)) {
                continue; // the row has gone
            }
            m_changes.Set(edit.rowId, edit.column, edit.value, edit.null, std::move(was), wasNull);
        }
        m_changes.End();
    }

    // what a menu asked for, done once the rows are drawn
    enum class RowAction { None, Add, Duplicate, Delete, Restore, Revert };

    void RunAction(const GridView& view) {
        const RowAction action = std::exchange(m_action, RowAction::None);
        if (action == RowAction::None || Saving()) return;
        if (action == RowAction::Add) {
            AddRow();
            return;
        }
        if (action == RowAction::Revert) {
            if (!HasRange()) return;
            const int top = std::min(m_anchor.row, m_cursor.row), bottom = std::max(m_anchor.row, m_cursor.row);
            const int a = Slot(m_anchor.column), b = Slot(m_cursor.column);
            m_changes.Begin();
            for (int idx = top; idx <= bottom && idx < view.size(); ++idx) {
                for (int slot = std::min(a, b); slot <= std::max(a, b); ++slot) {
                    m_changes.Revert(IdAt(view, idx), m_shownColumns[slot]);
                }
            }
            m_changes.End();
            return;
        }
        // copies are made of what is there before any row is added
        std::vector<ChangeLog::Values> copies;
        std::vector<std::uint64_t> ids;
        std::string scratch;
        for (int idx = 0; idx < view.size(); ++idx) {
            const int row = view.Row(view.Position(idx));
            const std::uint64_t id = view.source->RowId(row);
            if (!selection.Contains(id)) continue;
            ids.push_back(id);
            if (action != RowAction::Duplicate) continue;
            ChangeLog::Values values(columns.size());
            for (int col = 0; col < static_cast<int>(columns.size()) && col < kMaxColumns; ++col) {
                // a read only value is the source's to give, a key above all
                if (!columns[col].readOnly && !view.source->IsNull(row, col)) {
                    values[col] = std::string(view.source->Value(row, col, scratch));
                }
            }
            copies.push_back(std::move(values));
        }
        m_changes.Begin();
        for (ChangeLog::Values& values : copies) m_goTo = m_changes.Add(std::move(values));
        if (action == RowAction::Delete) {
            for (const std::uint64_t id : ids) m_changes.Remove(id);
        } else if (action == RowAction::Restore) {
            for (const std::uint64_t id : ids) m_changes.Restore(id);
        }
        m_changes.End();
    }

    void ChangeMenuItems(const GridSource& source, int row) {
        ImGui::Separator();
        ImGui::BeginDisabled(Saving());
        if (cellSelection && HasRange()) {
            bool changed = false;
            const int top = std::min(m_anchor.row, m_cursor.row), bottom = std::max(m_anchor.row, m_cursor.row);
            const int a = Slot(m_anchor.column), b = Slot(m_cursor.column);
            const std::shared_ptr<const GridView> view = Shown(View());
            for (int idx = top; idx <= bottom && idx < view->size() && !changed; ++idx) {
                for (int slot = std::min(a, b); slot <= std::max(a, b); ++slot) {
                    changed = changed || m_changes.Find(IdAt(*view, idx), m_shownColumns[slot]);
                }
            }
            if (ImGui::MenuItem("Revert", nullptr, false, changed)) m_action = RowAction::Revert;
        }
        const std::string count = std::to_string(selection.Size) + " row(s)";
        if (addRows) {
            if (ImGui::MenuItem("Add row")) m_action = RowAction::Add;
            if (selection.Size > 0 && ImGui::MenuItem(("Duplicate " + count).c_str())) m_action = RowAction::Duplicate;
        }
        if (deleteRows && selection.Size > 0) {
            if (m_changes.IsRemoved(source.RowId(row))) {
                if (ImGui::MenuItem(("Restore " + count).c_str())) m_action = RowAction::Restore;
            } else if (ImGui::MenuItem(("Delete " + count).c_str())) {
                m_action = RowAction::Delete;
            }
        }
        ImGui::EndDisabled();
    }

    // one label for each run of shown columns of a group. a run ends at the pinned
    // edge as well, past which the columns scroll on their own
    void ReadGroups(const ImGuiTable& table, int columnCount) {
        bool open = false; // the last label can take the next column
        for (int order = 0; order < table.ColumnsCount; ++order) {
            const int index = table.DisplayOrderToIndex[order];
            const int column = index - m_offset;
            if (order == table.FreezeColumnsRequest) open = false;
            if (column < 0 || column >= columnCount || !table.Columns[index].IsEnabled) continue;
            const std::string& group = columns[column].group;
            if (group.empty()) {
                open = false;
                continue;
            }
            if (!open || columns[m_groups.back().columns.front()].group != group) {
                m_groups.push_back({{}, std::numeric_limits<float>::max(), std::numeric_limits<float>::lowest()});
                open = true;
            }
            HeaderGroup& label = m_groups.back();
            label.columns.push_back(column);
            const ImRect& clip = table.Columns[index].ClipRect;
            if (clip.Min.x < clip.Max.x) { // scrolled out of sight otherwise
                label.min = std::min(label.min, clip.Min.x);
                label.max = std::max(label.max, clip.Max.x);
            }
        }
    }

    void DrawGroups(const ImRect& table, float height) {
        const ImVec2 min(table.Min.x, table.Min.y - height);
        const ImVec2 max(table.Max.x, table.Min.y);
        ImDrawList* draw = ImGui::GetWindowDrawList();
        draw->AddRectFilled(min, max, ImGui::GetColorU32(ImGuiCol_TableHeaderBg));
        const ImU32 border = ImGui::GetColorU32(ImGuiCol_TableBorderLight);
        const float padding = ImGui::GetStyle().CellPadding.x;
        for (const HeaderGroup& label : m_groups) {
            if (label.min >= label.max) continue;
            draw->AddLine({label.min, min.y}, {label.min, max.y}, border);
            draw->AddLine({label.max, min.y}, {label.max, max.y}, border);
            const std::string& text = columns[label.columns.front()].group;
            const ImVec2 size = ImGui::CalcTextSize(text.c_str());
            // centred on what shows of it, so it is there however far that is scrolled
            const float left = std::max(label.min + padding, (label.min + label.max - size.x) * 0.5f);
            const float right = label.max - padding;
            if (left >= right) continue;
            ImGui::RenderTextEllipsis(draw, {left, min.y + ImGui::GetStyle().CellPadding.y}, {right, max.y}, right,
                                      text.c_str(), nullptr, &size);
        }
    }

    struct FooterCell {

        int column;
        float textX, clipMin, clipMax;
    };

    // follows the columns' widths, order and horizontal scroll
    void DrawFooter(const GridSource& source, const std::vector<FooterCell>& cells, const ImRect& table,
                    float height) {
        const ImVec2 min(table.Min.x, table.Max.y);
        const ImVec2 max(table.Max.x, table.Max.y + height);
        ImDrawList* draw = ImGui::GetWindowDrawList();
        draw->AddRectFilled(min, max, m_colors.footer);
        for (const FooterCell& cell : cells) {
            std::string_view text = hooks.footer ? hooks.footer(source, cell.column) : std::string_view();
            std::string total; // the owner's word goes before ours
            if (text.empty() && columns[cell.column].total != Total::None) {
                total = TotalText(cell.column);
                text = total;
            }
            draw->PushClipRect({cell.clipMin, min.y}, {cell.clipMax, max.y}, true);
            draw->AddText({cell.textX, min.y + ImGui::GetStyle().CellPadding.y},
                          m_colors.footerText, text.data(), text.data() + text.size());
            draw->PopClipRect();
        }
        // take the space, so what follows starts below the footer
        ImGui::SetCursorScreenPos(min);
        ImGui::Dummy(ImVec2(max.x - min.x, height));
    }

    void RenderRow(const GridView& view, int idx, int columnCount) {
        const GridSource& source = *view.source;
        const int position = view.Position(idx);
        const int row = view.Row(position);

        ImGui::TableNextRow();
        const std::uint64_t id = m_changes.Empty() ? 0 : source.RowId(row);
        const bool isNew = row >= view.rows() - view.added;
        const bool removed = id && m_changes.IsRemoved(id);
        if (isNew || removed) {
            ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg1, removed ? m_colors.removed : m_colors.added);
        } else if (hooks.rowColor) {
            if (const ImU32 color = hooks.rowColor(*m_base, row, position)) {

                ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg1, color);
            }
        }

        const bool cellMode = selectionEnabled && cellSelection;
        bool needSelectable = selectionEnabled && !cellSelection;
        const bool rowChosen = cellMode && !HasRange() && selection.Size > 0 && selection.Contains(source.RowId(row));
        if (rowNumbers && ImGui::TableSetColumnIndex(0)) {
            if (needSelectable) {
                needSelectable = false;
                RowSelectable(view, idx, row, position);
                ImGui::SameLine(0.0f, 0.0f);
            }
            if (cellMode) {
                NumberSelectable(view, idx);
            }
            if (isNew) {
                ImGui::TextDisabled("+");
            } else {
                ImGui::TextDisabled("%lld", static_cast<long long>(view.offset + idx + 1));
            }

        }
        for (int col = 0; col < columnCount; ++col) {
            // columns scrolled out of view or hidden cost nothing
            const bool visible = ImGui::TableSetColumnIndex(col + m_offset);

            const bool scrollTarget =
                cellMode && m_scrollToCursor && idx == m_cursor.row && col == m_cursor.column;
            const bool edited = m_editor.Active() && idx == m_editRow && col == m_editor.Column();
            if (!visible && !scrollTarget && !edited) {

                continue;
            }
            ImU32 background = 0;
            if (m_filling) {
                if (Under(ImGui::GetCurrentTable()->Columns[col + m_offset], ImGui::GetCursorScreenPos().y)) {
                    m_fillTo = {idx, col, 0};
                }
            }
            const CellChange* change = id ? m_changes.Find(id, col) : nullptr;
            bool stale = false; // the data changed under the user's change
            if (change && !removed) {
                stale = m_base->IsNull(row, col) != change->wasNull ||
                        (!change->wasNull && m_base->Value(row, col, m_scratch) != change->was);
                background = stale ? m_colors.conflict : m_colors.changed;
            } else if (hooks.cellColor && !isNew && !removed) {
                background = hooks.cellColor(*m_base, row, position, col);
            }
            if (flashChanges && !isNew && OnScreen()) {
                if (const ImU32 flash = Flash(row, col)) {
                    background = background ? ImAlphaBlendColors(background, flash) : flash;
                }
            }
            if (m_filling && InFill(idx, col)) { // where the drag would fill
                const ImU32 fill = ImGui::GetColorU32(ImGuiCol_Header, 0.6f);
                background = background ? ImAlphaBlendColors(background, fill) : fill;
            }
            if (background) {
                ImGui::TableSetBgColor(ImGuiTableBgTarget_CellBg, background);
            }
            if (needSelectable) { // in the first cell on screen; it spans the row
                needSelectable = false;
                RowSelectable(view, idx, row, position);
                ImGui::SameLine(0.0f, 0.0f);
            }
            const float textTop = ImGui::GetCursorScreenPos().y;
            std::string_view whole; // a value the cell does not show in full
            if (cellMode) {
                CellInput(view, idx, row, position, col, rowChosen, background);
            }
            if (view.tree && col == view.treeColumns.column) TreeArrow(view, idx, row, textTop);
            if (removed) ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
            if (edited) {
                DrawEditor(view, idx);
            } else if (source.IsNull(row, col)) {
                ImGui::TextDisabled("NULL");

            } else if (hooks.drawCell && !change && !isNew && !removed && hooks.drawCell(*m_base, row, col)) {
            } else if (columns[col].boolean && ReadBool(source.Value(row, col, m_scratch))) {
                BoolCell(source, row, col, textTop);
            } else {
                const std::string_view text = source.Text(row, col, m_scratch);
                const std::string_view line = CellLine(text);
                const bool linked = !columns[col].linkTo.empty() && !removed;
                if (linked) ImGui::PushStyleColor(ImGuiCol_Text, m_colors.link);
                ImGui::TextUnformatted(line.data(), line.data() + line.size());
                if (linked) ImGui::PopStyleColor();
                if (line.size() < text.size() || text.size() > 50) whole = text; // or cut off by the column
            }
            if (removed) ImGui::PopStyleColor();
            if (stale && !edited && Under(ImGui::GetCurrentTable()->Columns[col + m_offset], textTop)) {
                const std::string now = m_base->IsNull(row, col)
                                            ? "NULL"
                                            : std::string(CellLine(m_base->Value(row, col, m_scratch)));
                ImGui::SetTooltip("Changed by someone else since you edited it. Now: %s", now.c_str());
                whole = {};
            }
            const bool onHandle = cellMode && !edited && DrawFillHandle(idx, col, textTop);
            bool onArrow = false;
            if (!edited && !onHandle && CanFollow(source, row, col)) {
                const bool current = cellMode && idx == m_cursor.row && col == m_cursor.column;
                if (current || Under(ImGui::GetCurrentTable()->Columns[col + m_offset], textTop)) {
                    onArrow = LinkButton(source, row, col, textTop);
                }
            }
            if (!whole.empty() && !onArrow && !ImGui::IsMouseDown(ImGuiMouseButton_Left) &&
                Under(ImGui::GetCurrentTable()->Columns[col + m_offset], textTop)) {
                ValueTooltip(whole);
            }
        }

        if (!selectionEnabled) {
            RowMenu(source, idx, row, position, -1);
        }
    }

    // a checkbox no taller than the text, drawn and hit-tested by hand like the link arrow.
    // it must be called for a value ReadBool() knows
    void BoolCell(const GridSource& source, int row, int column, float textTop) {
        const std::string_view value = source.Value(row, column, m_scratch);
        const ImGuiTable* table = ImGui::GetCurrentTable();
        const ImGuiTableColumn& bounds = table->Columns[column + m_offset];
        const float side = ImGui::GetTextLineHeight();
        const ImVec2 min(ImMax(bounds.WorkMinX, IM_TRUNC((bounds.WorkMinX + bounds.WorkMaxX - side) * 0.5f)), textTop);
        const ImVec2 max(min.x + side, min.y + side);
        const bool editable = CanEdit(column) && !(!m_changes.Empty() && m_changes.IsRemoved(source.RowId(row)));
        const bool hovered = editable && m_mouseOnTable && ImGui::IsMouseHoveringRect(min, max);
        ImDrawList* draw = ImGui::GetWindowDrawList();
        draw->AddRectFilled(min, max, ImGui::GetColorU32(hovered ? ImGuiCol_FrameBgHovered : ImGuiCol_FrameBg));
        draw->AddRect(min, max, ImGui::GetColorU32(ImGuiCol_TextDisabled)); // or an empty one is invisible
        if (*ReadBool(value)) {
            const float pad = IM_TRUNC(side / 6.0f);
            ImGui::RenderCheckMark(draw, ImVec2(min.x + pad, min.y + pad),
                                   ImGui::GetColorU32(editable ? ImGuiCol_CheckMark : ImGuiCol_TextDisabled),
                                   side - pad * 2);
        }
        ImGui::Dummy(ImVec2(side, side));
        const ImGuiIO& io = ImGui::GetIO();
        if (hovered && !m_editor.Active() && !io.KeyShift && !io.KeyCtrl && !io.KeySuper &&
            ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            m_toggle = CellEdit{source.RowId(row), column, OtherBool(value), false};
        }
    }

    // ---- links ----

    // a small arrow after the header's name, saying the column leads somewhere
    void LinkMarker(int column) {
        ImGuiTable* table = ImGui::GetCurrentTable();
        ImGuiTableColumn& bounds = table->Columns[column + m_offset];
        const std::string& header = columns[column].header;
        const float side = ImGui::GetTextLineHeight() * 0.6f;
        const float after = bounds.WorkMinX +
                            ImGui::CalcTextSize(header.c_str(), header.c_str() + header.size(), true).x +
                            ImGui::GetStyle().ItemInnerSpacing.x;
        // the column is sized to fit it, when it sizes itself
        bounds.ContentMaxXHeadersIdeal = ImMax(bounds.ContentMaxXHeadersIdeal, after + side);
        const ImVec2 min(ImMin(after, bounds.WorkMaxX - side),
                         ImGui::GetCursorScreenPos().y + (ImGui::GetTextLineHeight() - side) * 0.5f);
        const ImVec2 max(min.x + side, min.y + side);
        ImDrawList* draw = ImGui::GetWindowDrawList();
        const ImU32 color = m_colors.link;
        draw->AddLine(ImVec2(min.x, max.y), ImVec2(max.x, min.y), color, 1.5f);
        draw->AddLine(ImVec2(min.x + side * 0.3f, min.y), ImVec2(max.x, min.y), color, 1.5f);
        draw->AddLine(ImVec2(max.x, min.y), ImVec2(max.x, max.y - side * 0.3f), color, 1.5f);
        if (ImGui::IsWindowHovered() && table->InnerClipRect.Contains(ImGui::GetMousePos()) &&
            ImGui::IsMouseHoveringRect(min, max)) {
            ImGui::SetTooltip("References %s", columns[column].linkTo.c_str());
        }
    }

    bool CanFollow(const GridSource& source, int row, int column) const {
        return hooks.follow && column >= 0 && column < static_cast<int>(columns.size()) &&
               !columns[column].linkTo.empty() && !source.IsNull(row, column);
    }

    void Follow(const GridSource& source, int row, int column) {
        std::string scratch;
        hooks.follow({source.RowId(row), column, std::string(source.Value(row, column, scratch))});
    }

    // an arrow at the right edge of the cell. drawn and hit-tested by hand: it must not
    // move the layout cursor
    bool LinkButton(const GridSource& source, int row, int column, float textTop) {
        const ImGuiTable* table = ImGui::GetCurrentTable();
        const float side = ImGui::GetTextLineHeight();
        const ImVec2 min(table->Columns[column + m_offset].WorkMaxX - side, textTop);
        const ImVec2 max(min.x + side, min.y + side);
        const bool hovered = ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) &&
                             table->InnerClipRect.Contains(ImGui::GetMousePos()) &&
                             ImGui::IsMouseHoveringRect(min, max);
        ImDrawList* draw = ImGui::GetWindowDrawList();
        draw->AddRectFilled(min, max, ImGui::GetColorU32(ImGuiCol_FrameBg)); // over long text
        ImGui::RenderArrow(draw, min, ImGui::GetColorU32(hovered ? ImGuiCol_Text : ImGuiCol_TextDisabled),
                           ImGuiDir_Right, 0.8f);
        if (hovered) {
            ImGui::SetTooltip("Go to %s", columns[column].linkTo.c_str());
            if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) Follow(source, row, column);
        }
        return hovered;
    }

    static void ValueTooltip(std::string_view value) {
        std::string_view shown = Cut(value, kTooltipBytes);
        std::size_t end = shown.find('\n');
        for (int line = 1; line < kTooltipLines && end != std::string_view::npos; ++line) {
            end = shown.find('\n', end + 1);
        }
        if (end != std::string_view::npos) shown = shown.substr(0, end);
        if (!ImGui::BeginTooltip()) return;
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 35);
        ImGui::TextUnformatted(shown.data(), shown.data() + shown.size());
        if (shown.size() < value.size()) ImGui::TextDisabled("... %zu bytes in all", value.size());
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }

    void RowSelectable(const GridView& view, int idx, int row, int position) {
        ImGui::SetNextItemSelectionUserData(idx);
        const bool selected = selection.Contains(view.source->RowId(row));
        char label[32];
        std::snprintf(label, sizeof(label), "##row%d", idx);
        ImGui::Selectable(label, selected,
                          ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap);
        // the row spans every column: note which one the menu was opened on
        if (ImGui::IsMouseReleased(ImGuiMouseButton_Right) && ImGui::IsItemHovered()) {
            m_menuColumn = ImGui::TableGetHoveredColumn() - m_offset;
        }
        RowMenu(*view.source, idx, row, position, -1);
    }

    // column -1: the one under the mouse when a whole row's menu opened
    void RowMenu(const GridSource& source, int idx, int row, int position, int column) {
        const bool builtIn = selectionEnabled && cellMenu;
        if (!hooks.rowMenu && !builtIn) {
            return;
        }
        // tied to the row's id: the menu must not move on to whatever lands here next
        char id[64];
        std::snprintf(id, sizeof(id), "ctx##%llu_%d_%d", static_cast<unsigned long long>(source.RowId(row)), idx, column);
        // the popup takes its padding as it opens
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(kMenuPadding, kMenuPadding));
        const bool open = ImGui::BeginPopupContextItem(id);
        ImGui::PopStyleVar();
        if (open) {
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(kMenuSpacing, kMenuSpacing));
            if (builtIn) {
                CellMenuItems(source, row, column >= 0 ? column : m_menuColumn);
                if (hooks.rowMenu) ImGui::Separator();
            }
            if (hooks.rowMenu && !ChangeLog::IsNew(source.RowId(row))) hooks.rowMenu(*m_base, row, position);
            if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) ImGui::CloseCurrentPopup();
            ImGui::PopStyleVar();
            ImGui::EndPopup();
        }
    }

    void CellMenuItems(const GridSource& source, int row, int column) {
        const bool cell = column >= 0 && column < static_cast<int>(columns.size());
        std::string scratch;
        if (ImGui::MenuItem("Copy cell", nullptr, false, cell)) {
            const std::string value(source.IsNull(row, column) ? std::string_view() : source.Text(row, column, scratch));
            ImGui::SetClipboardText(value.c_str());
        }
        if (ImGui::MenuItem("Copy row")) {
            std::string csv;
            const int count = std::min(static_cast<int>(columns.size()), kMaxColumns);
            for (int col = 0; col < count; ++col) {
                if (col > 0) csv += ',';
                if (!source.IsNull(row, col)) AppendCsv(csv, source.Text(row, col, scratch));
            }
            ImGui::SetClipboardText(csv.c_str());
        }
        // a value not saved yet is not in the data to filter by
        const bool saved = cell && !ChangeLog::IsNew(source.RowId(row)) && !m_changes.Find(source.RowId(row), column);
        if (ImGui::MenuItem("Filter by value", nullptr, false, saved)) {
            ValueFilter filter{column, {}, source.IsNull(row, column), "NULL"};
            if (!filter.null) {
                filter.label = source.Text(row, column, scratch);
                filter.value = source.Value(row, column, scratch);
            }
            AddValueFilter(std::move(filter));
        }
        if (ImGui::MenuItem("Filter column...", nullptr, false, cell)) m_openFilter = column;
        if (cell && CanFollow(source, row, column)) {
            const std::string label = "Go to " + columns[column].linkTo;
            if (ImGui::MenuItem(label.c_str())) Follow(source, row, column);
        }
        if (cellSelection && (hooks.edit || hooks.save)) {
            ImGui::Separator();
            if (ImGui::MenuItem("Edit", "Enter", false, CanEdit(column))) m_startEdit = true;
            bool nullable = false;
            for (const int c : m_shownColumns) {
                nullable = nullable || (CanEdit(c) && columns[c].nullable && InRange(m_cursor.row, c));
            }
            if (HasRange() && ImGui::MenuItem("Set NULL", nullptr, false, nullable)) {
                m_nullRequested = true;
            }
            if (HasRange() && ImGui::MenuItem("Fill down", "Ctrl+D", false, CanFillDown())) m_fillDownRequested = true;
        }
        if (hooks.save) {
            if (selectionEnabled) ChangeMenuItems(source, row);
        } else if (hooks.removeRows && selectionEnabled && selection.Size > 0) {
            const std::string label = "Delete " + std::to_string(selection.Size) + " row(s)";
            if (ImGui::MenuItem(label.c_str())) m_removeRequested = true;
        }
        ImGui::Separator();
        if (cell && ImGui::BeginMenu("Total")) {
            for (int i = 0; i < static_cast<int>(std::size(kTotalNames)); ++i) {
                const Total total = static_cast<Total>(i);
                if (ImGui::MenuItem(kTotalNames[i], nullptr, columns[column].total == total)) columns[column].total = total;
            }
            ImGui::EndMenu();
        }
        if (ImGui::MenuItem("Copy all as CSV")) ImGui::SetClipboardText(Csv().c_str());
    }

    // ---- pinned columns ----

    void Pin(int columnCount) {
        ImGuiTable* table = ImGui::GetCurrentTable();
        if (table->IsInitializing) return; // its defaults would go over the move
        const auto [column, pinned] = *m_toPin;
        m_toPin.reset();
        if (column < 0 || column >= columnCount) return;
        const int count = std::clamp(frozenColumns, 0, columnCount);
        const int place = table->Columns[column + m_offset].DisplayOrder - m_offset;
        if ((place < count) == pinned) return;
        // to the edge of the pinned ones, which then moves past it
        ImGui::TableSetColumnDisplayOrder(table, column + m_offset, m_offset + (pinned ? count : count - 1));
        frozenColumns = count + (pinned ? 1 : -1);
    }

    // which columns are pinned as laid out now: the order can be dragged and reset
    void ReadPins(int columnCount) {
        const ImGuiTable* table = ImGui::GetCurrentTable();
        m_pinned.resize(columnCount);
        for (int col = 0; col < columnCount; ++col) {
            m_pinned[col] = table->Columns[col + m_offset].DisplayOrder < frozenColumns + m_offset;
        }
    }

    // entries under ImGui's own in the header's menu
    void HeaderMenu(int columnCount) {
        ImGuiTable* table = ImGui::GetCurrentTable();
        if (!table->IsContextPopupOpen) return;
        const bool pins = pinMenu && (table->Flags & ImGuiTableFlags_ScrollX);
        const bool tree = Tree().column >= 0;
        const bool groups = grouping && !hooks.query && !tree;
        const int column = table->ContextPopupColumn - m_offset;
        if ((!pins && !groups && !tree) || column < 0 || column >= columnCount || !ImGui::TableBeginContextMenuPopup(table)) return;
        ImGui::Separator();
        if (tree) {
            if (ImGui::MenuItem("Expand all rows")) CollapseGroups(false);
            if (ImGui::MenuItem("Collapse all rows")) CollapseGroups(true);
        }
        if (groups) {
            const int by = GroupedBy();
            if (ImGui::MenuItem(by == column ? "Stop grouping" : "Group by this column")) {
                GroupBy(by == column ? -1 : column);
            }
            if (by >= 0) {
                if (ImGui::MenuItem("Expand all groups")) CollapseGroups(false);
                if (ImGui::MenuItem("Collapse all groups")) CollapseGroups(true);
            }
        }
        if (pins) {
            const bool pinned = Pinned(column);
            // with every column pinned there would be nothing left to scroll
            const bool room = pinned || std::count(m_pinned.begin(), m_pinned.end(), false) > 1;
            if (ImGui::MenuItem(pinned ? "Unpin column" : "Pin column", nullptr, false, room)) PinColumn(column, !pinned);
        }
        ImGui::EndPopup();
    }

    // ---- tree rows ----

    // where a row's arrow is, or would be
    float TreeLeft(const GridView& view, int idx, int column) const {
        const int depth = idx < static_cast<int>(view.tree->size()) ? (*view.tree)[idx].depth : 0;
        return ImGui::GetCurrentTable()->Columns[column + m_offset].WorkMinX + depth * ImGui::GetTextLineHeight();
    }

    bool OverTreeArrow(const GridView& view, int idx, int column, float textTop) const {
        if (!view.tree || column != view.treeColumns.column || view.filtered() ||
            idx >= static_cast<int>(view.tree->size()) || !(*view.tree)[idx].children) {
            return false;
        }
        const float left = TreeLeft(view, idx, column);
        return Under(ImGui::GetCurrentTable()->Columns[column + m_offset], textTop) && m_mouse.x >= left &&
               m_mouse.x < left + ImGui::GetTextLineHeight();
    }

    // indents the cell by the row's depth and draws its arrow
    void TreeArrow(const GridView& view, int idx, int row, float textTop) {
        const int column = view.treeColumns.column;
        const float step = ImGui::GetTextLineHeight();
        const float left = TreeLeft(view, idx, column);
        const TreeRow at = idx < static_cast<int>(view.tree->size()) ? (*view.tree)[idx] : TreeRow{};
        if (at.children) {
            const bool over = OverTreeArrow(view, idx, column, textTop);
            ImGui::RenderArrow(ImGui::GetWindowDrawList(), {left, textTop},
                               ImGui::GetColorU32(over ? ImGuiCol_Text : ImGuiCol_TextDisabled),
                               at.collapsed ? ImGuiDir_Right : ImGuiDir_Down, 0.7f);
            if (over && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                std::string scratch;
                ToggleRow(std::string(view.source->Value(row, view.treeColumns.id, scratch)));
            }
        }
        // a leaf lines up with its siblings that have an arrow
        ImGui::SetCursorScreenPos({left + step, textTop});
    }

    // ---- row groups ----

    // the table's lines: the rows, by display index, and a line over each group. rows
    // not yet in the data have one of their own after the last
    struct Lines {
        const GridView& view;
        int groups = 0, headers = 0, rows = 0;

        explicit Lines(const GridView& of) : view(of), rows(of.size()) {
            if (!view.groups) return;
            groups = static_cast<int>(view.groups->size());
            headers = groups + (view.added > 0 ? 1 : 0);
        }
        int count() const { return rows + headers; }
        int First(int header) const {
            return header < groups ? (*view.groups)[header].first : rows - view.added;
        }
        int Header(int header) const { return First(header) + header; } // its line
        // headers on lines before this one
        int HeadersBefore(int line) const {
            int low = 0, high = headers;
            while (low < high) {
                const int middle = (low + high) / 2;
                if (Header(middle) < line) low = middle + 1;
                else high = middle;
            }
            return low;
        }
        // the line of a row
        int Of(int row) const {
            int low = 0, high = headers;
            while (low < high) {
                const int middle = (low + high) / 2;
                if (First(middle) <= row) low = middle + 1;
                else high = middle;
            }
            return row + low;
        }
    };

    struct GroupLabel {
        ImRect clip, patch; // patch: what it covers of the borders
        float top = 0.0f, right = 0.0f;
        ImU32 fill = 0;
        ImGuiDir arrow = ImGuiDir_None;
        std::string words;
    };

    // the header's colour, lighter, over what the window is
    static ImU32 GroupLineColor() {
        const ImGuiStyle& style = ImGui::GetStyle();
        const auto over = [](ImVec4 under, const ImVec4& top, float alpha) {
            under.x += (top.x - under.x) * alpha;
            under.y += (top.y - under.y) * alpha;
            under.z += (top.z - under.z) * alpha;
            return under;
        };
        const ImVec4& child = style.Colors[ImGuiCol_ChildBg];
        ImVec4 color = over(style.Colors[ImGuiCol_WindowBg], child, child.w);
        const ImVec4& header = style.Colors[ImGuiCol_TableHeaderBg];
        color = over(color, header, header.w * 0.6f);
        color.w = 1.0f;
        return ImGui::ColorConvertFloat4ToU32(color);
    }

    // ImGui draws column borders as the table ends, over everything in its rows
    void DrawGroupLabels(ImDrawList& draw) {
        const ImU32 ink = ImGui::GetColorU32(ImGuiCol_Text);
        const float height = ImGui::GetTextLineHeight();
        for (const GroupLabel& label : m_groupLabels) {
            draw.PushClipRect(label.clip.Min, label.clip.Max);
            draw.AddRectFilled(label.patch.Min, label.patch.Max, label.fill);
            if (label.arrow != ImGuiDir_None) {
                ImGui::RenderArrow(&draw, {label.patch.Min.x, label.top}, ink, label.arrow, 0.7f);
            }
            draw.PushClipRect({label.patch.Min.x, label.patch.Min.y}, {label.right, label.patch.Max.y}, true);
            draw.AddText({label.patch.Min.x + height, label.top}, ink, label.words.c_str());
            draw.PopClipRect();
            draw.PopClipRect();
        }
        m_groupLabels.clear();
    }

    // a group's line: what it is of and how many, then its totals under their columns.
    // those of columns the words cover are added to the words. a click folds it
    void GroupLine(const GridView& view, int header, int columnCount) {
        const bool isNew = !view.groups || header >= static_cast<int>(view.groups->size());
        const RowGroup* group = isNew ? nullptr : &(*view.groups)[header];
        ImGui::TableNextRow();
        // opaque, so that the words drawn after the table can be backed by the same colour
        const ImU32 fill = GroupLineColor();
        ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg1, fill);
        const ImGuiTable* table = ImGui::GetCurrentTable();
        const float height = ImGui::GetTextLineHeight();

        std::string words = "New rows";
        if (group && view.groupBy >= 0 && view.groupBy < columnCount) {
            words = columns[view.groupBy].header + ": ";
            words += group->null ? std::string_view("NULL") : CellLine(group->value);
            words += " (" + std::to_string(group->count) + ")";
        }

        float top = 0.0f, left = 0.0f, end = 0.0f;
        float clipTop = 0.0f, clipBottom = 0.0f; // the rows' area, under what is frozen
        bool placed = false;
        std::vector<std::pair<int, std::string>> under; // totals drawn in their own column
        for (int order = 0; order < table->ColumnsCount; ++order) {
            const int index = table->DisplayOrderToIndex[order];
            const int column = index - m_offset;
            if (column < 0 || column >= columnCount || !table->Columns[index].IsEnabled) continue;
            const ImGuiTableColumn& bounds = table->Columns[index];
            if (!placed) {
                placed = true;
                ImGui::TableSetColumnIndex(index);
                top = ImGui::GetCursorScreenPos().y;
                ImGui::Dummy(ImVec2(0.0f, height)); // as high as a row, which the clipper counts on
                clipTop = ImGui::GetCurrentWindow()->ClipRect.Min.y;
                clipBottom = ImGui::GetCurrentWindow()->ClipRect.Max.y;
                // words stay in view when the columns scroll sideways
                left = std::max(bounds.WorkMinX, table->InnerClipRect.Min.x + ImGui::GetStyle().CellPadding.x);
                end = left + height + ImGui::CalcTextSize(words.c_str()).x;
            }
            if (!group || columns[column].total == Total::None) continue;
            std::string total = GroupTotalText(header, column);
            if (total.empty()) continue;
            if (bounds.WorkMinX > end + height) {
                under.emplace_back(index, std::move(total));
            } else {
                words += "   " + columns[column].header + " " + total;
                end = left + height + ImGui::CalcTextSize(words.c_str()).x;
            }
        }
        if (!placed) return;

        const float right = under.empty() ? table->InnerClipRect.Max.x
                                          : table->Columns[under.front().first].WorkMinX - ImGui::GetStyle().CellPadding.x;
        ImGui::TablePushBackgroundChannel(); // across the columns, not clipped to one
        const float padding = ImGui::GetStyle().CellPadding.y;
        const ImRect line(table->InnerClipRect.Min.x, top - padding, table->InnerClipRect.Max.x, top + height + padding);
        // a scope of their own: a bare number is the ID of a header cell with no label
        ImGui::PushID("group line");
        const ImGuiID id = ImGui::GetID(isNew ? -1 : header);
        ImGui::PopID();
        ImGui::PushClipRect(line.Min, line.Max, true);
        bool hovered = false, held = false;
        if (group && ImGui::ItemAdd(line, id, nullptr, ImGuiItemFlags_NoNav) &&
            ImGui::ButtonBehavior(line, id, &hovered, &held, ImGuiButtonFlags_PressedOnClick)) {
            ToggleGroup(group->value, group->null);
        }
        if (hovered || held) m_cellClicked = true; // not a press on empty space
        // the words are drawn after the table, over its column borders
        GroupLabel label;
        label.clip = ImRect(table->InnerClipRect.Min.x, clipTop, table->InnerClipRect.Max.x, clipBottom);
        // inside the lines above and below the row, which stay
        label.patch = ImRect(left, line.Min.y + 1.0f, std::min(end + padding, std::max(left, right)), line.Max.y - 1.0f);
        label.top = top;
        label.right = std::max(left, right);
        label.fill = fill;
        label.arrow = group ? (group->collapsed ? ImGuiDir_Right : ImGuiDir_Down) : ImGuiDir_None;
        label.words = std::move(words);
        m_groupLabels.push_back(std::move(label));
        ImGui::PopClipRect();
        ImGui::TablePopBackgroundChannel();

        for (const auto& [index, total] : under) {
            if (ImGui::TableSetColumnIndex(index)) ImGui::TextUnformatted(total.c_str());
        }
        ImGui::TableSetColumnIndex(under.empty() ? table->DisplayOrderToIndex[table->ColumnsCount - 1] : under.back().first);
    }

    // ---- saved views ----

    void ViewsChanged() {
        if (hooks.viewsChanged) hooks.viewsChanged(m_views);
    }

    void ViewsMenu(const char* tableId) {
        ImGui::PushID(tableId);
        ImGui::SameLine();
        if (ImGui::SmallButton("Views")) {
            m_viewName[0] = '\0';
            ImGui::OpenPopup("##views");
        }
        if (ImGui::BeginPopup("##views")) {
            std::string removed;
            for (const SavedView& view : m_views) {
                ImGui::PushID(view.name.c_str());
                if (ImGui::SmallButton("x")) removed = view.name;
                ImGui::SetItemTooltip("Remove this view");
                ImGui::SameLine();
                if (ImGui::Selectable(view.name.c_str())) ApplyView(view.name);
                ImGui::PopID();
            }
            if (m_views.empty()) ImGui::TextDisabled("No saved views");
            ImGui::Separator();
            if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 12);
            const bool entered = ImGui::InputTextWithHint("##name", "name of this view", m_viewName,
                                                          sizeof(m_viewName), ImGuiInputTextFlags_EnterReturnsTrue);
            ImGui::SameLine();
            ImGui::BeginDisabled(m_viewName[0] == '\0');
            if ((ImGui::Button("Save") || entered) && m_viewName[0] != '\0') {
                SaveView(m_viewName);
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndDisabled();
            ImGui::EndPopup();
            if (!removed.empty()) RemoveView(removed);
        }
        ImGui::PopID();
    }

    // between the column setup and the layout, where the table's columns can be read
    // and changed
    void ArrangeViews(int columnCount) {
        ImGuiTable* table = ImGui::GetCurrentTable();
        // a new table puts its own defaults over anything set now: a frame later
        if (table->IsInitializing) return;
        if (m_viewToApply) {
            for (const SavedView& view : m_views) {
                if (view.name != *m_viewToApply) continue;
                Arrange(table, view, columnCount);
                break;
            }
            m_viewToApply.reset();
        }
        if (m_viewToSave) {
            SavedView view = Arrangement(table, std::move(*m_viewToSave));
            m_viewToSave.reset();
            const auto same = std::find_if(m_views.begin(), m_views.end(),
                                           [&](const SavedView& v) { return v.name == view.name; });
            if (same != m_views.end()) *same = std::move(view);
            else m_views.push_back(std::move(view));
            ViewsChanged();
        }
    }

    SavedView Arrangement(const ImGuiTable* table, std::string name) const {
        SavedView view{std::move(name)};
        for (int order = 0; order < table->ColumnsCount; ++order) {
            const int index = table->DisplayOrderToIndex[order];
            if (index < m_offset) continue;
            const ImGuiTableColumn& shown = table->Columns[index];
            const GridColumn& column = columns[index - m_offset];
            const bool fixed = shown.Flags & ImGuiTableColumnFlags_WidthFixed;
            view.columns.push_back({column.header, fixed ? std::max(shown.WidthRequest, 0.0f) : 0.0f,
                                    !shown.IsUserEnabledNextFrame, column.total, order - m_offset < frozenColumns});
        }
        std::lock_guard<std::mutex> lock(m_stateMutex);
        view.text = m_filter;
        if (m_groupBy >= 0 && m_groupBy < static_cast<int>(columns.size())) view.groupBy = columns[m_groupBy].header;
        for (const ValueFilter& filter : m_values) {
            if (filter.column >= 0 && filter.column < static_cast<int>(columns.size())) {
                view.filters.push_back({columns[filter.column].header, filter});
                view.filters.back().filter.column = -1;
            }
        }
        for (const GridSort& sort : m_sorts) {
            if (sort.column >= 0 && sort.column < static_cast<int>(columns.size())) {
                view.sorts.push_back({columns[sort.column].header, sort.ascending});
            }
        }
        return view;
    }

    void Arrange(ImGuiTable* table, const SavedView& view, int columnCount) {
        const auto find = [&](const std::string& name, const std::vector<bool>* taken) {
            for (int col = 0; col < columnCount; ++col) {
                if (columns[col].header == name && (!taken || !(*taken)[col])) return col;
            }
            return -1;
        };

        std::vector<bool> placed(columnCount); // headers can repeat
        int order = m_offset, pinned = 0;
        for (const SavedView::Column& saved : view.columns) {
            const int col = find(saved.name, &placed);
            if (col < 0) continue;
            placed[col] = true;
            ImGui::TableSetColumnDisplayOrder(table, col + m_offset, order++);
            ImGuiTableColumn& shown = table->Columns[col + m_offset];
            if ((table->Flags & ImGuiTableFlags_Hideable) && !(shown.Flags & ImGuiTableColumnFlags_NoHide)) {
                shown.IsUserEnabled = shown.IsUserEnabledNextFrame = !saved.hidden;
            }
            if (saved.width > 0.0f && (table->Flags & ImGuiTableFlags_Resizable) &&
                (shown.Flags & ImGuiTableColumnFlags_WidthFixed)) {
                shown.WidthRequest = saved.width;
                shown.AutoFitQueue = 0; // or a column still being fitted would take it back
            }
            columns[col].total = saved.total;
            if (saved.pinned) ++pinned; // saved left to right, so these came first
        }
        frozenColumns = pinned;

        std::vector<GridSort> sorts;
        for (const SavedView::Sort& saved : view.sorts) {
            const int col = find(saved.column, nullptr);
            if (col >= 0 && sorts.size() < kMaxSorts) sorts.push_back({col, saved.ascending});
        }
        // the arrows in the header, which would otherwise sort back
        for (ImGuiTableColumn& shown : table->Columns) {
            shown.SortOrder = -1;
            shown.SortDirection = ImGuiSortDirection_None;
        }
        for (std::size_t i = 0; i < sorts.size(); ++i) {
            ImGuiTableColumn& shown = table->Columns[sorts[i].column + m_offset];
            shown.SortOrder = static_cast<ImGuiTableColumnIdx>(i);
            shown.SortDirection = sorts[i].ascending ? ImGuiSortDirection_Ascending : ImGuiSortDirection_Descending;
        }
        table->IsSortSpecsDirty = table->IsSettingsDirty = true;
        m_headerHasSort = !sorts.empty();

        std::vector<ValueFilter> values;
        for (const SavedView::Filter& saved : view.filters) {
            const int col = find(saved.column, nullptr);
            if (col < 0) continue;
            values.push_back(saved.filter);
            values.back().column = col;
        }

        const std::string text = filterEnabled ? view.text.substr(0, sizeof(m_filterBuffer) - 1) : std::string();
        std::snprintf(m_filterBuffer, sizeof(m_filterBuffer), "%s", text.c_str());
        bool changed = false;
        {
            std::lock_guard<std::mutex> lock(m_stateMutex);
            if (text != m_filter || values != m_values) {
                m_filter = text;
                m_values = std::move(values);
                ++m_filterGeneration;
                changed = true;
            }
            const int by = grouping && !hooks.query && m_tree.column < 0 && !view.groupBy.empty() ? find(view.groupBy, nullptr) : -1;
            if (by != m_groupBy) {
                m_groupBy = by;
                m_allCollapsed = false;
                m_folded.clear();
                ++m_groupGeneration;
                changed = true;
            }
            if (sorts != m_sorts) {
                m_sorts = std::move(sorts);
                ++m_sortGeneration;
                changed = true;
            }
        }
        if (changed) RequestBuild(); // one for all of it, so a server is asked once
    }

    void FilterChips(const char* tableId) {
        const std::vector<ValueFilter> values = ValueFilters();
        const int by = GroupedBy();
        if (values.empty() && (by < 0 || by >= static_cast<int>(columns.size()))) return;
        ImGui::PushID(tableId);
        if (by >= 0 && by < static_cast<int>(columns.size())) {
            const std::string label = "Grouped by " + columns[by].header + "  x##group";
            if (ImGui::SmallButton(label.c_str())) GroupBy(-1);
            if (!values.empty()) ImGui::SameLine();
        }
        for (std::size_t i = 0; i < values.size(); ++i) {
            const ValueFilter& filter = values[i];
            std::string label = filter.column < static_cast<int>(columns.size()) ? columns[filter.column].header : "?";
            // a long value must not push the other filters off screen
            const std::string what = filter.Describe();
            const std::string_view line = CellLine(what);
            label += line.size() > 44 || line.size() < what.size() ? std::string(Cut(line, 41)) + "..." : what;
            label += "  x##value" + std::to_string(filter.column);
            if (i > 0) ImGui::SameLine();
            if (ImGui::SmallButton(label.c_str())) RemoveValueFilter(filter.column);
            if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) m_openFilter = filter.column;
            ImGui::SetItemTooltip("Click to remove, right click to change");
        }
        ImGui::PopID();
    }

    // ---- inspector ----

    struct Inspected {
        std::shared_ptr<const GridView> view; // what was last read
        std::uint64_t rowId = 0;
        int column = -1;
        int row = -1; // display index in view; -1: not shown
        std::string original, current, buffer;
        bool wasNull = false, isNull = false;
        int version = 0; // of buffer, when replaced from outside: the field starts over

        bool Dirty() const { return column >= 0 && (wasNull ? !buffer.empty() : buffer != original); }
        bool Changed() const { return isNull != wasNull || (!isNull && current != original); }
    };

    // follows the cursor, and the data under it, reading only when one of them moved
    void Inspect() {
        const std::shared_ptr<const GridView> view = Shown(View());
        Inspected& at = m_inspected;
        const bool moved = !at.Dirty() && HasRange() && (m_cursor.id != at.rowId || m_cursor.column != at.column);
        if (moved) {
            at = {};
            at.rowId = m_cursor.id;
            at.column = m_cursor.column;
        } else if (!at.Dirty() && !HasRange()) {
            at = {};
            return;
        }
        // typed back to what it was, while the data went elsewhere: nothing of the user's left
        const auto reload = [&] {
            if (at.buffer != at.current) ++at.version;
            at.buffer = at.original = at.current;
            at.wasNull = at.isNull;
        };
        if (!at.Dirty() && at.Changed()) reload();
        if (at.column < 0 || (!moved && view == at.view)) return;

        const auto holds = [&](int idx) {
            return idx >= 0 && idx < view->size() && IdAt(*view, idx) == at.rowId;
        };
        int row = holds(moved ? m_cursor.row : at.row) ? (moved ? m_cursor.row : at.row) : -1;
        for (int idx = 0; row < 0 && idx < view->size(); ++idx) {
            if (holds(idx)) row = idx;
        }
        const bool dirty = at.Dirty();
        at.view = view;
        at.row = row;
        if (row < 0) return;
        const int source = view->Row(view->Position(row));
        std::string scratch;
        at.isNull = view->source->IsNull(source, at.column);
        at.current = at.isNull ? std::string() : std::string(view->source->Value(source, at.column, scratch));
        if (!dirty) {
            reload();
        } else if (!at.Changed()) {
            at.original = at.current;
            at.wasNull = at.isNull;
        }
    }

    void Inspector() {
        Inspect();
        Inspected& at = m_inspected;
        if (at.column < 0 || at.column >= static_cast<int>(columns.size())) {
            ImGui::TextDisabled("Select a cell to see its value.");
            return;
        }
        const GridColumn& column = columns[at.column];
        ImGui::TextUnformatted(column.header.c_str());
        if (at.row >= 0) {
            ImGui::SameLine();
            ImGui::TextDisabled("(row %lld)", static_cast<long long>(at.view->offset + at.row + 1));
        }
        ImGui::Separator();
        if (at.row < 0) {
            ImGui::TextDisabled("This row is no longer shown.");
            if (at.Dirty()) {
                ImGui::TextWrapped("You had typed: %s", at.buffer.c_str());
                if (ImGui::Button("Discard")) at = {};
            }
            return;
        }

        const bool editable = CanEdit(at.column) && !m_changes.IsRemoved(at.rowId);
        // a choice is made at once; there is nothing to apply
        const auto choose = [&](const std::string& value) { Request({{at.rowId, at.column, value, false}}); };
        const std::optional<bool> boolean = column.boolean && !at.isNull ? ReadBool(at.current) : std::nullopt;
        if (boolean) {
            bool checked = *boolean;
            ImGui::BeginDisabled(!editable);
            if (ImGui::Checkbox(at.current.c_str(), &checked)) choose(OtherBool(at.current));
            ImGui::EndDisabled();
        } else if (column.boolean || !column.options.empty()) {
            std::vector<std::string> options = column.options;
            if (options.empty()) options = {"true", "false"};
            ImGui::BeginDisabled(!editable);
            ImGui::SetNextItemWidth(-FLT_MIN);
            if (ImGui::BeginCombo("##choice", at.isNull ? "NULL" : at.current.c_str())) {
                for (const std::string& option : options) {
                    if (ImGui::Selectable(option.c_str(), !at.isNull && option == at.current)) choose(option);
                }
                ImGui::EndCombo();
            }
            ImGui::EndDisabled();
        } else {
            if (at.isNull) ImGui::TextDisabled("NULL");
            const float buttons = ImGui::GetFrameHeightWithSpacing() + ImGui::GetTextLineHeightWithSpacing() +
                                  (at.Dirty() && at.Changed() ? ImGui::GetTextLineHeightWithSpacing() * 2 : 0.0f);
            const float height = std::max(ImGui::GetContentRegionAvail().y - buttons,
                                          ImGui::GetTextLineHeight() * 4);
            // one field per cell, or it would carry its undo history to the next
            ImGui::PushID(at.column);
            ImGui::PushID(static_cast<int>(at.rowId));
            ImGui::PushID(at.version);
            ImGui::InputTextMultiline("##value", &at.buffer, ImVec2(-FLT_MIN, height),
                                      editable ? 0 : ImGuiInputTextFlags_ReadOnly);
            const bool entered = ImGui::IsItemFocused() && ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_Enter);
            ImGui::PopID();
            ImGui::PopID();
            ImGui::PopID();
            if (!editable) return;
            if (at.Dirty()) {
                if (at.Changed()) {
                    const std::string_view theirs = CellLine(at.current);
                    ImGui::TextWrapped("Changed while you were editing. Now: %s",
                                       at.isNull ? "NULL" : std::string(theirs).c_str());
                }
                const bool apply = ImGui::Button(at.Changed() ? "Overwrite" : "Apply") || entered;
                ImGui::SameLine();
                if (ImGui::Button("Revert")) {
                    at.buffer = at.original = at.current;
                    at.wasNull = at.isNull;
                    ++at.version;
                } else if (apply && (hooks.edit || hooks.save)) {
                    Request({{at.rowId, at.column, at.buffer, false}});
                    if (m_notice.empty()) { // refused text stays, to be corrected
                        at.original = at.current = at.buffer;
                        at.wasNull = at.isNull = false;
                    }
                }
                // below the field: nothing above it may move while it is being used
                if (HasRange() && (m_cursor.id != at.rowId || m_cursor.column != at.column)) {
                    ImGui::TextDisabled("Apply or revert to see the selected cell.");
                }
                return;
            }
        }
        if (editable && column.nullable && !at.isNull && ImGui::Button("Set NULL")) {
            Request({{at.rowId, at.column, {}, true}});
        }
    }

    // ---- row selection ----

    // ids of the shown rows first..last
    static std::vector<std::uint64_t> Ids(const GridView& view, int first, int last) {
        std::vector<std::uint64_t> ids;
        ids.reserve(static_cast<size_t>(std::max(0, last - first + 1)));
        for (int idx = first; idx <= last; ++idx) {
            ids.push_back(view.source->RowId(view.Row(view.Position(idx))));
        }
        return ids;
    }

    void Apply(const GridView& view, const ImGuiMultiSelectIO& io) {
        for (const ImGuiSelectionRequest& request : io.Requests) {
            if (request.Type == ImGuiSelectionRequestType_SetAll) {
                if (request.Selected && view.size() > 0) {
                    selection.Assign(Ids(view, 0, view.size() - 1));
                } else {
                    selection.Clear();
                }
            } else if (request.Type == ImGuiSelectionRequestType_SetRange) {
                selection.SetItemsSelected(Ids(view, static_cast<int>(request.RangeFirstItem),
                                               static_cast<int>(request.RangeLastItem)),
                                           request.Selected);
            }
        }
    }

    // ---- cell selection ----

    struct Cell {
        int row = -1;    // display index
        int column = -1; // column index, wherever it has been dragged to
        std::uint64_t id = 0;
    };

    bool HasRange() const { return m_cursor.row >= 0; }

    int Slot(int column) const { // place among the shown columns, left to right
        return column >= 0 && column < static_cast<int>(m_slots.size()) ? m_slots[column] : 0;
    }

    void DropRange() {
        m_anchor = {};
        m_cursor = {};
        m_dragging = false;
        m_scrollToCursor = false;
    }

    static std::uint64_t IdAt(const GridView& view, int idx) {
        return view.source->RowId(view.Row(view.Position(idx)));
    }

    // carry the block over to a view other than the one it was made in
    void Follow(const GridView& view) {
        const bool sameOrder =
            view.sortGeneration == m_rangeSortGeneration && view.Moves() == m_rangeFilterGeneration;
        const auto stays = [&](const Cell& cell) {
            return cell.row < view.size() && IdAt(view, cell.row) == cell.id;
        };
        m_rangeSortGeneration = view.sortGeneration;
        m_rangeFilterGeneration = view.Moves();
        m_dragging = false;
        m_filling = false; // the rows it was dragged over have moved
        if (sameOrder && stays(m_anchor) && stays(m_cursor)) {
            m_rangeChanged = true; // rows in between may be different ones
            return;
        }
        // otherwise it shrinks to the cursor cell, wherever that row went
        int found = stays(m_cursor) ? m_cursor.row : -1;
        for (int idx = 0; found < 0 && idx < view.size(); ++idx) {
            if (IdAt(view, idx) == m_cursor.id) found = idx;
        }
        if (found < 0) {
            DropRange();
            selection.Clear();
            return;
        }
        m_cursor.row = found;
        m_anchor = m_cursor;
        m_rangeChanged = true;
    }

    void BeginCells(const GridView& view, int columnCount) {
        const ImGuiTable* table = ImGui::GetCurrentTable();
        m_shownColumns.clear();
        for (int order = 0; order < columnCount + m_offset; ++order) {
            const int column = table->DisplayOrderToIndex[order];
            if (column >= m_offset && table->Columns[column].IsEnabled) m_shownColumns.push_back(column - m_offset);
        }
        m_slots.assign(static_cast<std::size_t>(columnCount), 0);
        for (int slot = 0; slot < static_cast<int>(m_shownColumns.size()); ++slot) {
            m_slots[m_shownColumns[slot]] = slot;
        }
        if (selection.Revision() != m_rangeRevision) {
            DropRange(); // the caller changed the selection
            m_rangeRevision = selection.Revision();
        }
        if (HasRange() && m_rangeSource != view.source.get()) {
            Follow(view);
        } else if (HasRange() && (view.sortGeneration != m_rangeSortGeneration || view.Moves() != m_rangeFilterGeneration)) {
            Follow(view);
        }
        m_rangeSource = view.source.get();
        if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) m_dragging = false;
        m_cellClicked = false;
    }

    void MoveTo(const GridView& view, int idx, int column, bool extend) {
        m_cursor = {idx, column, IdAt(view, idx)};
        if (!extend || m_anchor.row < 0) m_anchor = m_cursor;
        m_rangeSortGeneration = view.sortGeneration;
        m_rangeFilterGeneration = view.Moves();
        m_rangeChanged = true;
    }

    bool InRange(int idx, int column) const {
        if (!HasRange() || idx < std::min(m_anchor.row, m_cursor.row) || idx > std::max(m_anchor.row, m_cursor.row)) {
            return false;
        }
        const int slot = Slot(column), a = Slot(m_anchor.column), b = Slot(m_cursor.column);
        return slot >= std::min(a, b) && slot <= std::max(a, b);
    }

    // selection colour, mouse and menu of one cell. only a cell the mouse or a menu is on
    // becomes an ImGui item: an item in every visible cell was most of the frame
    void CellInput(const GridView& view, int idx, int row, int position, int column, bool rowChosen,
                   ImU32 background) {
        const ImGuiTable* table = ImGui::GetCurrentTable();
        const bool selected = HasRange() ? InRange(idx, column) : rowChosen;
        const float textTop = ImGui::GetCursorScreenPos().y;
        const ImGuiTableColumn& bounds = table->Columns[column + m_offset];
        const float top = textTop - ImGui::GetStyle().CellPadding.y;
        const float bottom = textTop + ImGui::GetTextLineHeight() + ImGui::GetStyle().CellPadding.y;
        const bool under = Under(bounds, textTop);
        const bool behindPopup = !under && m_popupOpen && Under(bounds, textTop, true);
        const bool hasMenu = m_popupOpen && idx == m_menuIdx && column == m_menuCellColumn;
        const bool item = under || behindPopup || hasMenu;
        if (item) {
            char label[48];
            std::snprintf(label, sizeof(label), "##cell%d_%d", idx, column);
            ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true); // the arrows are ours
            ImGui::Selectable(label, selected, ImGuiSelectableFlags_AllowOverlap);
            ImGui::PopItemFlag();
            ImGui::SameLine(0.0f, 0.0f);
        } else if (selected) {
            const ImU32 highlight = ImGui::GetColorU32(ImGuiCol_Header);
            ImGui::TableSetBgColor(ImGuiTableBgTarget_CellBg,
                                   background ? ImAlphaBlendColors(background, highlight) : highlight);
        }

        if (m_editor.Active() && idx == m_editRow && column == m_editor.Column()) {
            m_cellClicked = m_cellClicked || under; // the editor has the mouse here
        } else if (OverFillHandle(idx, column, textTop) && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            m_filling = true;
            m_fillTo = {idx, column, 0};
            m_cellClicked = true;
        } else if (under && CanEdit(column) && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) &&
                   !OverTreeArrow(view, idx, column, textTop) &&
                   !(columns[column].boolean && !view.source->IsNull(row, column))) {
            MoveTo(view, idx, column, false);
            m_startEdit = true;
            m_cellClicked = true;
        } else if (under && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            MoveTo(view, idx, column, ImGui::GetIO().KeyShift);

            m_dragging = true;
            m_draggingRows = false;
            m_cellClicked = true;
        } else if ((under || behindPopup) && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
            if (!InRange(idx, column)) MoveTo(view, idx, column, false);
            m_cellClicked = true;
        } else if (under && m_dragging && !m_draggingRows && (m_cursor.row != idx || m_cursor.column != column)) {
            MoveTo(view, idx, column, true);
        }
        if (item) {
            if (ImGui::IsMouseReleased(ImGuiMouseButton_Right) && (under || behindPopup)) {
                m_menuIdx = idx; // stays an item while its menu is open
                m_menuCellColumn = column;
            }
            RowMenu(*view.source, idx, row, position, column);
        }

        if (m_scrollToCursor && idx == m_cursor.row && column == m_cursor.column) {
            const ImRect& clip = table->InnerClipRect;
            const float header = (bottom - top) * frozenRows;
            if (top < clip.Min.y + header) {
                ImGui::SetScrollY(ImGui::GetScrollY() + (top - clip.Min.y - header));
            } else if (bottom > clip.Max.y) {
                ImGui::SetScrollY(ImGui::GetScrollY() + (bottom - clip.Max.y));
            }
            if (flags & ImGuiTableFlags_ScrollX) {
                // or the right edge of the frozen columns
                float left = rowNumbers ? std::max(clip.Min.x, table->Columns[0].MaxX) : clip.Min.x;
                const int slot = Slot(column);
                for (int i = 0; i < slot && Pinned(m_shownColumns[i]); ++i) {
                    left = std::max(left, table->Columns[m_shownColumns[i] + m_offset].MaxX);
                }
                if (!Pinned(column) && bounds.MinX < left) {
                    ImGui::SetScrollX(ImGui::GetScrollX() + (bounds.MinX - left));
                } else if (bounds.MaxX > clip.Max.x) {
                    ImGui::SetScrollX(ImGui::GetScrollX() + (bounds.MaxX - clip.Max.x));
                }
            }
            m_scrollToCursor = false;
        }
    }

    // is the mouse over this column of the row whose text starts at textTop
    bool Under(const ImGuiTableColumn& bounds, float textTop, bool behindPopup = false) const {
        if (!(behindPopup ? m_mouseBehindPopup : m_mouseOnTable)) return false;
        const float padding = ImGui::GetStyle().CellPadding.y;
        return m_mouse.y >= textTop - padding && m_mouse.y < textTop + ImGui::GetTextLineHeight() + padding &&
               m_mouse.x >= bounds.MinX && m_mouse.x < bounds.MaxX;
    }

    void ReadMouse(bool popupOpen) {
        const ImGuiTable* table = ImGui::GetCurrentTable();
        m_mouse = ImGui::GetMousePos();
        const bool inside = table->InnerClipRect.Contains(m_mouse);
        m_popupOpen = popupOpen;
        m_mouseOnTable = inside && ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
        m_mouseBehindPopup = inside && popupOpen &&
                             ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem |
                                                    ImGuiHoveredFlags_AllowWhenBlockedByPopup);
    }

    // the whole row, from the anchor's row when extending
    void SelectRow(const GridView& view, int idx, bool extend) {
        if (m_shownColumns.empty()) return;
        if (extend && m_anchor.row >= 0) {
            m_anchor.column = m_shownColumns.front();
        } else {
            MoveTo(view, idx, m_shownColumns.front(), false);
        }
        MoveTo(view, idx, m_shownColumns.back(), true);
    }

    void NumberSelectable(const GridView& view, int idx) {
        const float textTop = ImGui::GetCursorScreenPos().y;
        if (!Under(ImGui::GetCurrentTable()->Columns[0], textTop)) return;
        char label[32];
        std::snprintf(label, sizeof(label), "##number%d", idx);
        ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);
        ImGui::Selectable(label, false, ImGuiSelectableFlags_AllowOverlap);
        ImGui::PopItemFlag();
        ImGui::SameLine(0.0f, 0.0f);
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            SelectRow(view, idx, ImGui::GetIO().KeyShift);
            m_dragging = m_draggingRows = true;
            m_cellClicked = true;
        } else if (ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
            m_cellClicked = true;
        } else if (m_dragging && m_draggingRows && m_cursor.row != idx) {
            SelectRow(view, idx, true);
        }
    }

    void EndCells(const GridView& view) {
        const ImGuiTable* table = ImGui::GetCurrentTable();
        const bool hovered = ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
        // a press on empty space clears; the scrollbars are not empty space
        if (!m_cellClicked && hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left) &&
            table->InnerClipRect.Contains(ImGui::GetMousePos())) {
            DropRange();
            selection.Clear();
        }
        // dragging past an edge scrolls
        if (m_dragging || m_filling) {
            const ImVec2 mouse = ImGui::GetMousePos();
            const ImRect& clip = table->InnerClipRect;
            const float step = ImGui::GetTextLineHeightWithSpacing();
            if (mouse.y < clip.Min.y) ImGui::SetScrollY(ImGui::GetScrollY() - step);
            if (mouse.y > clip.Max.y) ImGui::SetScrollY(ImGui::GetScrollY() + step);
            if (mouse.x < clip.Min.x) ImGui::SetScrollX(ImGui::GetScrollX() - step);
            if (mouse.x > clip.Max.x) ImGui::SetScrollX(ImGui::GetScrollX() + step);
        }
    }

    // ---- keyboard ----

    // inside the table window: it has the keyboard after a press on it
    void HandleKeys(const GridView& view, bool popupOpen) {
        // a click in a menu or dialog is not a click elsewhere
        if (!popupOpen && (ImGui::IsMouseClicked(ImGuiMouseButton_Left) || ImGui::IsMouseClicked(ImGuiMouseButton_Right))) {
            m_hasKeyboard = ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) &&
                            m_tableRect.Contains(ImGui::GetMousePos());
        }
        // the Enter or Escape that closed the editor is not for the grid as well
        const bool keys = m_hasKeyboard && !popupOpen && !m_editor.Active() &&
                          m_editEndedFrame != ImGui::GetFrameCount() && !ImGui::GetIO().WantTextInput;
        if (cellSelection && keys) {
            HandleCellKeys(view);
        }
        if (cellSelection && m_rangeChanged) {
            m_rangeChanged = false;
            if (HasRange()) {
                selection.Assign(Ids(view, std::min(m_anchor.row, m_cursor.row),
                                     std::max(m_anchor.row, m_cursor.row)));
            }
            m_rangeRevision = selection.Revision();
        }
        if (keys && ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_C)) {
            Copy(view);
        }
        if (cellSelection && keys && (hooks.edit || hooks.save)) {
            HandleEditKeys(view);
        }
        if (keys && hooks.save) {
            if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_Z)) Undo();
            if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_Y) ||
                ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_Z)) {
                Redo();
            }
        }
        RunAction(view);
        if (std::exchange(m_fillDownRequested, false)) FillDown(view);
        if (m_filling && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            m_filling = false;
            Fill(view);
        }
        if (m_nullRequested) {
            m_nullRequested = false;
            if (HasRange()) Request(SelectedEdits(view, true));
        }
        if (m_toggle) {
            const CellEdit edit = std::move(*m_toggle);
            m_toggle.reset();
            Request({edit});
        }
        if (m_removeRequested) {
            m_removeRequested = false;
            for (int position = 0; position < view.rows(); ++position) {
                const std::uint64_t id = view.source->RowId(view.Row(position));
                if (selection.Contains(id)) m_pendingRemoval.push_back(id);
            }
        }
        if (m_startEdit) {
            m_startEdit = false;

            StartEdit(view, nullptr);
        }
    }

    void HandleCellKeys(const GridView& view) {
        const int lastRow = view.size() - 1;
        const int lastSlot = static_cast<int>(m_shownColumns.size()) - 1;
        if (lastRow < 0 || lastSlot < 0) return;

        if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_A)) {
            MoveTo(view, 0, m_shownColumns.front(), false);
            MoveTo(view, lastRow, m_shownColumns.back(), true);
            return;
        }
        if (!HasRange()) return;
        if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
            if (std::exchange(m_filling, false)) return; // only the drag
            DropRange();
            selection.Clear();
            return;
        }

        const ImGuiIO& io = ImGui::GetIO();
        const bool toEdge = io.KeyCtrl || io.KeySuper;
        const int page = std::max(1, static_cast<int>(ImGui::GetWindowHeight() /
                                                      ImGui::GetTextLineHeightWithSpacing()) - 1);
        int row = m_cursor.row;
        int slot = Slot(m_cursor.column);
        if (ImGui::IsKeyPressed(ImGuiKey_UpArrow)) row = toEdge ? 0 : row - 1;
        else if (ImGui::IsKeyPressed(ImGuiKey_DownArrow)) row = toEdge ? lastRow : row + 1;
        else if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow)) slot = toEdge ? 0 : slot - 1;
        else if (ImGui::IsKeyPressed(ImGuiKey_RightArrow)) slot = toEdge ? lastSlot : slot + 1;
        else if (ImGui::IsKeyPressed(ImGuiKey_PageUp)) row -= page;
        else if (ImGui::IsKeyPressed(ImGuiKey_PageDown)) row += page;
        else if (ImGui::IsKeyPressed(ImGuiKey_Home)) slot = 0;
        else if (ImGui::IsKeyPressed(ImGuiKey_End)) slot = lastSlot;
        else return;
        MoveTo(view, std::clamp(row, 0, lastRow), m_shownColumns[std::clamp(slot, 0, lastSlot)], io.KeyShift);
        m_scrollToCursor = true;
    }

    // ---- clipboard ----

    static void AppendCsv(std::string& out, std::string_view value) {
        if (value.find_first_of(",\"\r\n") == std::string_view::npos) {
            out += value;
            return;
        }
        out += '"';
        for (const char c : value) {
            if (c == '"') out += '"';
            out += c;
        }
        out += '"';
    }

    static std::string_view CopyText(const GridSource& source, int row, int col, std::string& scratch) {
        return source.IsNull(row, col) ? std::string_view() : source.Text(row, col, scratch);
    }

    // cells: one cell as it is, a block as CSV. rows: a header line and tab-separated rows
    void Copy(const GridView& view) {
        std::string out;
        std::string scratch;
        if (cellSelection) {
            if (!HasRange()) return;
            const int top = std::min(m_anchor.row, m_cursor.row), bottom = std::max(m_anchor.row, m_cursor.row);
            const int a = Slot(m_anchor.column), b = Slot(m_cursor.column);
            const bool one = top == bottom && a == b;
            for (int idx = top; idx <= bottom; ++idx) {
                const int row = view.Row(view.Position(idx));
                for (int slot = std::min(a, b); slot <= std::max(a, b); ++slot) {
                    const std::string_view text = CopyText(*view.source, row, m_shownColumns[slot], scratch);
                    if (one) {
                        out += text;
                        continue;
                    }
                    if (slot > std::min(a, b)) out += ',';
                    AppendCsv(out, text);
                }
                if (!one) out += '\n';
            }
        } else {
            if (selection.Size == 0) return;
            const int columnCount = std::min(static_cast<int>(columns.size()), kMaxColumns);
            for (int col = 0; col < columnCount; ++col) {
                if (col > 0) out += '\t';
                out += columns[col].header;
            }
            out += '\n';
            for (int position = 0; position < view.rows(); ++position) {
                const int row = view.Row(position);
                if (!selection.Contains(view.source->RowId(row))) continue;
                for (int col = 0; col < columnCount; ++col) {
                    if (col > 0) out += '\t';
                    out += CopyText(*view.source, row, col, scratch);
                }
                out += '\n';
            }
        }
        if (cellSelection) m_lastBlockCopy = out;
        ImGui::SetClipboardText(out.c_str());
    }

    // ---- editing ----

    bool CanEdit(int column) const {
        return selectionEnabled && cellSelection && (hooks.edit || hooks.save) && !Saving() && column >= 0 &&
               column < static_cast<int>(columns.size()) && !columns[column].readOnly;
    }

    // opens the editor on the cursor cell
    void StartEdit(const GridView& view, const std::string* typed) {
        if (!HasRange() || !CanEdit(m_cursor.column) || m_cursor.row >= view.size()) return;
        const int row = view.Row(view.Position(m_cursor.row));
        if (!m_changes.Empty() && m_changes.IsRemoved(view.source->RowId(row))) return;
        const GridColumn& column = columns[m_cursor.column];
        std::string scratch;
        const bool null = view.source->IsNull(row, m_cursor.column);
        const std::string_view value = null ? std::string_view() : view.source->Value(row, m_cursor.column, scratch);
        std::vector<std::string> options = column.options;
        if (column.boolean) {
            if (!null && ReadBool(value)) { // nothing to type: the other one
                m_toggle = CellEdit{view.source->RowId(row), m_cursor.column, OtherBool(value), false};
                return;
            }
            if (options.empty()) options = {"true", "false"};
        }
        const CellEditor::Kind kind = !options.empty()           ? CellEditor::Kind::Options
                                      : column.date && column.time ? CellEditor::Kind::DateTime
                                      : column.date               ? CellEditor::Kind::Date
                                      : column.time               ? CellEditor::Kind::Time
                                                                  : CellEditor::Kind::Text;
        m_editor.Start(view.source->RowId(row), m_cursor.column, kind, value, null, typed, &options,
                       column.nullable);
        m_editRow = m_cursor.row;
        m_anchor = m_cursor;
        m_rangeChanged = true;
        m_scrollToCursor = true;
        m_notice.clear();
    }

    void HandleEditKeys(const GridView& view) {
        if (!HasRange()) return;
        const ImGuiIO& io = ImGui::GetIO();
        if (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false) ||
            ImGui::IsKeyPressed(ImGuiKey_F2, false) ||
            (columns[m_cursor.column].boolean && ImGui::IsKeyPressed(ImGuiKey_Space, false))) {
            StartEdit(view, nullptr);
        } else if (ImGui::IsKeyPressed(ImGuiKey_Delete, false) || ImGui::IsKeyPressed(ImGuiKey_Backspace, false)) {
            Request(SelectedEdits(view, false));
        } else if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_V)) {
            Paste(view);
        } else if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_D)) {
            FillDown(view);
        } else if (!io.KeyCtrl && !io.KeySuper && !io.InputQueueCharacters.empty()) {
            // typing over a cell replaces its value
            std::string typed;
            for (const ImWchar c : io.InputQueueCharacters) {
                if (c < 32 || c == 127) continue;
                char utf8[5] = {};
                ImTextCharToUtf8(utf8, c);
                typed += utf8;
            }
            if (!typed.empty() && CanEdit(m_cursor.column) && columns[m_cursor.column].options.empty() &&
                !columns[m_cursor.column].date && !columns[m_cursor.column].time &&
                !columns[m_cursor.column].boolean) {
                StartEdit(view, &typed);
            }
        }
    }

    // empty, or NULL, for every writable cell of the block that is not already so
    std::vector<CellEdit> SelectedEdits(const GridView& view, bool null) const {
        std::vector<CellEdit> edits;
        std::string scratch;
        const int top = std::min(m_anchor.row, m_cursor.row), bottom = std::max(m_anchor.row, m_cursor.row);
        const int a = Slot(m_anchor.column), b = Slot(m_cursor.column);
        for (int idx = top; idx <= bottom; ++idx) {
            const int row = view.Row(view.Position(idx));
            for (int slot = std::min(a, b); slot <= std::max(a, b); ++slot) {
                const int column = m_shownColumns[slot];
                if (!CanEdit(column) || (null && !columns[column].nullable)) continue;
                if (!null && columns[column].boolean) continue; // there is no empty boolean
                const bool isNull = view.source->IsNull(row, column);
                if (isNull || (!null && view.source->Value(row, column, scratch).empty())) continue;
                edits.push_back({view.source->RowId(row), column, {}, null});
            }
        }
        return edits;
    }

    // a copied block fills cells from the top left of the selection; one value fills a
    // selected block, or opens the selected cell with it
    void Paste(const GridView& view) {
        const char* clipboard = ImGui::GetClipboardText();
        if (!clipboard || !*clipboard || !HasRange()) return;
        const bool own = !m_lastBlockCopy.empty() && m_lastBlockCopy == clipboard;
        const bool block = own || std::string_view(clipboard).find('\t') != std::string_view::npos;
        const auto values = ParseDelimited(clipboard, block && !own ? '\t' : ',');
        std::string single = clipboard;
        while (!single.empty() && (single.back() == '\n' || single.back() == '\r')) single.pop_back();

        const int top = std::min(m_anchor.row, m_cursor.row), bottom = std::max(m_anchor.row, m_cursor.row);
        const int a = Slot(m_anchor.column), b = Slot(m_cursor.column);
        const int left = std::min(a, b), right = std::max(a, b);
        if (!block && top == bottom && left == right) {
            StartEdit(view, &single);
            return;
        }
        std::vector<CellEdit> edits;
        std::string scratch;
        const int rows = block ? static_cast<int>(values.size()) : bottom - top + 1;
        for (int r = 0; r < rows && top + r < view.size(); ++r) {
            const int row = view.Row(view.Position(top + r));
            const int width = block ? static_cast<int>(values[r].size()) : right - left + 1;
            for (int c = 0; c < width && left + c < static_cast<int>(m_shownColumns.size()); ++c) {
                const int column = m_shownColumns[left + c];
                if (!CanEdit(column)) continue;
                const std::string& value = block ? values[r][c] : single;
                if (!view.source->IsNull(row, column) && view.source->Value(row, column, scratch) == value) continue;
                edits.push_back({view.source->RowId(row), column, value, false});
            }
        }
        Request(std::move(edits));
    }

    // ---- fill ----

    // rows and shown columns, first and last
    struct Block {
        int top, bottom, left, right;
    };

    Block Selected() const {
        const int a = Slot(m_anchor.column), b = Slot(m_cursor.column);
        return {std::min(m_anchor.row, m_cursor.row), std::max(m_anchor.row, m_cursor.row), std::min(a, b),
                std::max(a, b)};
    }

    bool CanFill() const {
        if (!selectionEnabled || !cellSelection || !HasRange() || m_editor.Active()) return false;
        const Block block = Selected();
        for (int slot = block.left; slot <= block.right && slot < static_cast<int>(m_shownColumns.size()); ++slot) {
            if (CanEdit(m_shownColumns[slot])) return true;
        }
        return false;
    }

    bool CanFillDown() const {
        return CanFill() && (m_anchor.row != m_cursor.row || m_cursor.row > 0); // or nothing above to take
    }

    // the handle sits in the block's bottom right cell, clear of the column's resize grip
    bool OverFillHandle(int idx, int column, float textTop) const {
        if (!m_mouseOnTable || !CanFill()) return false;
        const Block block = Selected();
        if (idx != block.bottom || Slot(column) != block.right) return false;
        const ImRect handle = FillHandle(column, textTop);
        return handle.Contains(m_mouse);
    }

    ImRect FillHandle(int column, float textTop) const {
        const ImGuiTableColumn& bounds = ImGui::GetCurrentTable()->Columns[column + m_offset];
        const float bottom = textTop + ImGui::GetTextLineHeight() + ImGui::GetStyle().CellPadding.y;
        return {bounds.MaxX - 13.0f, bottom - 9.0f, bounds.MaxX - 4.0f, bottom};
    }

    // true when the mouse is on it, so nothing under it answers
    bool DrawFillHandle(int idx, int column, float textTop) {
        if (!CanFill()) return false;
        const Block block = Selected();
        if (idx != block.bottom || Slot(column) != block.right) return false;
        const bool over = m_filling || OverFillHandle(idx, column, textTop);
        ImRect handle = FillHandle(column, textTop);
        handle.Expand(over ? 0.0f : -1.5f);
        ImGui::GetWindowDrawList()->AddRectFilled(handle.Min, handle.Max,
                                                  ImGui::GetColorU32(over ? ImGuiCol_Text : ImGuiCol_CheckMark));
        if (over && !m_filling) ImGui::SetTooltip("Drag to fill");
        return over && !m_filling;
    }

    // what a drag to m_fillTo adds to the block: rows if the mouse left its rows, else
    // columns if it left its columns
    std::optional<Block> FillTarget() const {
        if (!m_filling || !HasRange() || m_fillTo.row < 0) return std::nullopt;
        const Block b = Selected();
        const int slot = Slot(m_fillTo.column);
        if (m_fillTo.row > b.bottom) return Block{b.bottom + 1, m_fillTo.row, b.left, b.right};
        if (m_fillTo.row < b.top) return Block{m_fillTo.row, b.top - 1, b.left, b.right};
        if (slot > b.right) return Block{b.top, b.bottom, b.right + 1, slot};
        if (slot < b.left) return Block{b.top, b.bottom, slot, b.left - 1};
        return std::nullopt;
    }

    bool InFill(int idx, int column) const {
        const std::optional<Block> t = FillTarget();
        const int slot = Slot(column);
        return t && idx >= t->top && idx <= t->bottom && slot >= t->left && slot <= t->right;
    }

    // the target takes the source's values, over and over in both directions
    bool Repeat(const GridView& view, const Block& from, const Block& to) {
        const std::int64_t cells = static_cast<std::int64_t>(to.bottom - to.top + 1) * (to.right - to.left + 1);
        if (cells > kFilledCells) {
            m_notice = "Too many cells to fill at once.";
            return false;
        }
        const auto wrap = [](int at, int first, int last) {
            const int size = last - first + 1;
            return first + ((at - first) % size + size) % size;
        };
        std::vector<CellEdit> edits;
        std::string scratch, other;
        for (int idx = to.top; idx <= to.bottom && idx < view.size(); ++idx) {
            const int row = view.Row(view.Position(idx));
            const int source = view.Row(view.Position(wrap(idx, from.top, from.bottom)));
            for (int slot = to.left; slot <= to.right && slot < static_cast<int>(m_shownColumns.size()); ++slot) {
                const int column = m_shownColumns[slot];
                const int take = m_shownColumns[wrap(slot, from.left, from.right)];
                if (!CanEdit(column)) continue;
                const bool null = view.source->IsNull(source, take);
                if (null && !columns[column].nullable) continue;
                const std::string value =
                    null ? std::string() : std::string(view.source->Value(source, take, scratch));
                const bool wasNull = view.source->IsNull(row, column);
                if (null == wasNull && (null || view.source->Value(row, column, other) == value)) continue;
                edits.push_back({view.source->RowId(row), column, value, null});
            }
        }
        Request(std::move(edits));
        return true;
    }

    // the dragged handle was let go: fill, and select all of it
    void Fill(const GridView& view) {
        m_filling = true; // FillTarget() reads it
        const std::optional<Block> to = FillTarget();
        m_filling = false;
        if (!to || !CanFill()) return;
        const Block from = Selected();
        if (!Repeat(view, from, *to)) return;
        const Block all{std::min(from.top, to->top), std::max(from.bottom, to->bottom), std::min(from.left, to->left),
                        std::max(from.right, to->right)};
        if (all.bottom >= view.size() || all.right >= static_cast<int>(m_shownColumns.size())) return;
        MoveTo(view, all.top, m_shownColumns[all.left], false);
        MoveTo(view, all.bottom, m_shownColumns[all.right], true);
    }

    // the block's top row down the rest of it; a single row takes the one above
    void FillDown(const GridView& view) {
        if (!CanFillDown()) return;
        Block block = Selected();
        const int from = block.top == block.bottom ? block.top - 1 : block.top;
        if (block.top != block.bottom) ++block.top;
        Repeat(view, {from, from, block.left, block.right}, block);
    }

    // large changes are confirmed first
    void Request(std::vector<CellEdit> edits) {
        if (edits.empty()) return;
        if (edits.size() > kConfirmAbove && !hooks.save) {
            m_pendingEdits = std::move(edits);
        } else {
            Apply(edits);
        }
    }

    void Apply(const std::vector<CellEdit>& edits) {
        if (hooks.save) {
            if (Saving()) {
                m_notice = "Not changed: a save is running.";
                return;
            }
            Record(edits);
        } else if (hooks.edit) {
            m_notice = hooks.edit(edits);
        }
    }

    // where the edited row is now; without it the edit cannot go on
    void FollowEditor(const GridView& view) {
        const auto holds = [&](int idx) {
            return idx >= 0 && idx < view.size() && IdAt(view, idx) == m_editor.RowId();
        };
        if (!holds(m_editRow)) {
            const int before = m_editRow;
            m_editRow = -1;
            for (int idx = 0; m_editRow < 0 && idx < view.size(); ++idx) {
                if (holds(idx)) m_editRow = idx;
            }
            if (m_editRow >= 0 && before >= 0) m_scrollToCursor = true;
        }
        if (m_editRow < 0) {
            m_notice = "Edit dropped, the row is no longer shown. You had typed: " + m_editor.Result();
            m_editor.Stop();
            m_conflictOpen = false;
            return;
        }
        const int row = view.Row(view.Position(m_editRow));
        std::string scratch;
        const bool null = view.source->IsNull(row, m_editor.Column());
        m_editor.Observe(null ? std::string_view() : view.source->Value(row, m_editor.Column(), scratch), null);
    }

    void DrawEditor(const GridView& view, int idx) {
        ImGui::TableSetBgColor(ImGuiTableBgTarget_CellBg, m_editor.Conflicted() ? m_colors.conflict : m_colors.editing);
        if (m_conflictOpen) { // waiting for an answer
            const std::string_view line = CellLine(m_editor.Result());
            ImGui::TextUnformatted(line.data(), line.data() + line.size());
            return;
        }
        const CellEditor::Outcome outcome = m_editor.Draw();
        if (m_editor.Conflicted() && ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Changed to %s while you were editing", m_editor.Theirs().c_str());
        }
        if (outcome == CellEditor::Outcome::Open) return;
        m_editEndedFrame = ImGui::GetFrameCount();
        if (outcome == CellEditor::Outcome::Commit && m_editor.Changes()) {
            if (m_editor.Conflicted()) {
                m_conflictOpen = true; // the user chooses
                return;
            }
            CommitEdit();
        }
        // Enter and Tab move on, as in a spreadsheet
        if (outcome == CellEditor::Outcome::Commit && HasRange() &&
            (m_editor.MoveRows() || m_editor.MoveColumns())) {
            const int slot = std::clamp(Slot(m_editor.Column()) + m_editor.MoveColumns(), 0,
                                        static_cast<int>(m_shownColumns.size()) - 1);
            MoveTo(view, std::clamp(idx + m_editor.MoveRows(), 0, view.size() - 1), m_shownColumns[slot], false);
            m_scrollToCursor = true;
        }
        m_editor.Stop();
    }

    void CommitEdit() {
        const bool null = m_editor.SetsNull();
        Apply({{m_editor.RowId(), m_editor.Column(), null ? std::string() : m_editor.Result(), null}});
    }

    void DrawDialogs(const char* tableId, const GridView&) {
        ImGui::PushID(tableId);
        if (m_conflictOpen && !m_editor.Conflicted()) { // it changed back
            CommitEdit();
            m_editor.Stop();
            m_conflictOpen = false;
        }
        Dialog("Cell changed##grid", m_conflictOpen, [&] {
            ImGui::Text("This cell changed while you were editing it.");
            ImGui::Text("Now: %s", m_editor.Theirs().c_str());
            ImGui::Text("Yours: %s", m_editor.SetsNull() ? "NULL" : m_editor.Result().c_str());
            const bool mine = ImGui::Button("Keep mine");
            ImGui::SameLine();
            const bool theirs = ImGui::Button("Take theirs");
            if (mine) CommitEdit();
            if (mine || theirs) {
                m_editor.Stop();
                m_conflictOpen = false;
            }
            return mine || theirs;
        });
        Dialog("Change cells?##grid", !m_pendingEdits.empty(), [&] {
            ImGui::Text("Change %zu cells?", m_pendingEdits.size());
            const bool yes = ImGui::Button("Change");
            ImGui::SameLine();
            const bool no = ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape, false);
            if (yes) Apply(m_pendingEdits);
            if (yes || no) m_pendingEdits.clear();
            return yes || no;
        });
        Dialog("Delete rows?##grid", !m_pendingRemoval.empty(), [&] {
            ImGui::Text("Delete %zu row(s)? This cannot be undone.", m_pendingRemoval.size());
            const bool yes = ImGui::Button("Delete");
            ImGui::SameLine();
            const bool no = ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape, false);
            if (yes && hooks.removeRows) m_notice = hooks.removeRows(m_pendingRemoval);
            if (yes || no) m_pendingRemoval.clear();
            return yes || no;
        });
        ImGui::PopID();
    }

    // body returns true once answered
    template <typename Body>
    static void Dialog(const char* title, bool wanted, Body&& body) {
        if (wanted && !ImGui::IsPopupOpen(title)) ImGui::OpenPopup(title);
        if (ImGui::BeginPopupModal(title, nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
            if (!wanted || body()) ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
        }
    }

    void ReadSortClicks
() {
        ImGuiTableSortSpecs* specs = ImGui::TableGetSortSpecs();
        if (!specs || !specs->SpecsDirty) {
            return;
        }
        GridSort sorts[kMaxSorts];
        const int count = std::min(specs->SpecsCount, kMaxSorts);
        for (int i = 0; i < count; ++i) {
            sorts[i] = {specs->Specs[i].ColumnIndex - m_offset,
                        specs->Specs[i].SortDirection == ImGuiSortDirection_Ascending};
        }
        // a new table reports "no sort": that must not undo one set in code
        if (count > 0 || m_headerHasSort) {
            SetSort(sorts, count); // shows from the next frame
        }
        m_headerHasSort = count > 0;
        specs->SpecsDirty = false;
    }

    bool StoreSorts(const GridSort* sorts, int count) {
        std::lock_guard<std::mutex> lock(m_stateMutex);
        std::vector<GridSort> next(sorts, sorts + std::clamp(count, 0, kMaxSorts));
        if (next == m_sorts) {
            return false;
        }
        m_sorts = std::move(next);
        ++m_sortGeneration;
        return true;
    }

    bool StoreFilter(std::string_view filter) {
        std::lock_guard<std::mutex> lock(m_stateMutex);
        if (filter == m_filter) {
            return false;
        }
        m_filter = filter;
        ++m_filterGeneration;
        return true;
    }

    // small tables at once; large ones, or a build already running, go to the worker
    void RequestBuild() {
        if (hooks.query) {
            {
                std::lock_guard<std::mutex> lock(m_stateMutex);
                m_page = 0; // sorted or filtered anew: from the start
            }
            SendQuery();
            return;
        }
        if (View()->rows() <= static_cast<int>(Resorter::kInlineRows)) {
            std::unique_lock<std::mutex> build(m_buildMutex, std::try_to_lock);
            if (build.owns_lock()) {
                Build();
                return;
            }
        }
        m_worker.Request([this] {
            std::lock_guard<std::mutex> build(m_buildMutex);
            Build();
        });
    }

    // no lock is held while the owner runs: it may answer before returning
    void SendQuery() {
        GridQuery query;
        {
            std::lock_guard<std::mutex> lock(m_stateMutex);
            query = {++m_queryRevision, m_sorts, m_filter, m_values, m_page, m_pageSize};
            m_waiting = true;
        }
        hooks.query(query);
    }

    // with m_stateMutex held: the rows just set are what was last asked for
    void Answered() {
        m_waiting = false;
        m_answered = m_queryRevision;
        m_pageStart = static_cast<std::int64_t>(m_page) * m_pageSize;
    }

    // with m_stateMutex held, and a known total
    int LastPage() const {
        return m_totalRows > 0 ? static_cast<int>((m_totalRows - 1) / m_pageSize) : 0;
    }

    void Pager(const char* tableId, int rows) {
        int page, pageSize;
        std::int64_t total;
        {
            std::lock_guard<std::mutex> lock(m_stateMutex);
            page = m_page;
            pageSize = m_pageSize;
            total = m_totalRows;
        }
        const int last = total >= 0 ? static_cast<int>(std::max<std::int64_t>(total - 1, 0) / pageSize) : -1;
        // without a total, a full page means there may be another
        const bool more = last >= 0 ? page < last : rows >= pageSize;
        const auto button = [this](const char* label, bool enabled, int to) {
            ImGui::BeginDisabled(!enabled);
            if (ImGui::SmallButton(label)) GoToPage(to);
            ImGui::EndDisabled();
            ImGui::SameLine();
        };
        ImGui::PushID(tableId);
        button("<<", page > 0, 0);
        button("<", page > 0, page - 1);
        if (last >= 0) {
            ImGui::Text("Page %d of %d (%lld rows)", page + 1, last + 1, static_cast<long long>(total));
        } else {
            ImGui::Text("Page %d", page + 1);
        }
        ImGui::SameLine();
        button(">", more, page + 1);
        button(">>", last >= 0 && more, last);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(ImGui::GetStyle().FramePadding.x, 0.0f));
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 5);
        const std::string current = std::to_string(pageSize);
        if (ImGui::BeginCombo("##pagesize", current.c_str())) {
            for (const int option : {10, 25, 50, 100, 200, 500}) {
                if (ImGui::Selectable(std::to_string(option).c_str(), option == pageSize)) SetPageSize(option);
            }
            ImGui::EndCombo();
        }
        ImGui::SetItemTooltip("Rows per page");
        ImGui::PopStyleVar();
        if (selectionEnabled && selection.Size > 0) {
            ImGui::SameLine();
            ImGui::Text("(%d selected)", selection.Size);
        }
        ImGui::PopID();
    }

    bool DropValueFilters() {
        std::lock_guard<std::mutex> lock(m_stateMutex);
        if (m_values.empty()) return false;
        m_values.clear();
        ++m_filterGeneration;
        return true;
    }

    // the groups of view.groupBy, in that column's order, and view.all: the rows of
    // each together, in the order they had
    static std::shared_ptr<std::vector<RowGroup>> GroupRows(GridView& view, const std::vector<GridSort>& sorts) {
        struct Hash {
            using is_transparent = void;
            std::size_t operator()(std::string_view text) const { return std::hash<std::string_view>{}(text); }
        };
        const GridSource& source = *view.source;
        const int column = view.groupBy;
        const int rows = view.matched ? static_cast<int>(view.matched->size()) : view.rows();
        std::unordered_map<std::string, int, Hash, std::equal_to<>> found;
        std::vector<RowGroup> groups;
        std::vector<int> sample, groupOf(rows); // a source row of each, and each row's
        int nulls = -1;
        std::string scratch;
        for (int i = 0; i < rows; ++i) {
            const int row = view.Row(view.matched ? (*view.matched)[i] : i);
            int group = -1;
            if (source.IsNull(row, column)) {
                if (nulls < 0) {
                    nulls = static_cast<int>(groups.size());
                    groups.push_back({{}, true});
                    sample.push_back(row);
                }
                group = nulls;
            } else {
                const std::string_view value = source.Value(row, column, scratch);
                const auto it = found.find(value);
                if (it != found.end()) {
                    group = it->second;
                } else {
                    group = static_cast<int>(groups.size());
                    found.emplace(value, group);
                    groups.push_back({std::string(value)});
                    sample.push_back(row);
                }
            }
            ++groups[group].count;
            groupOf[i] = group;
        }

        GridSort sort{column, true};
        for (const GridSort& s : sorts) {
            if (s.column == column) sort.ascending = s.ascending;
        }
        std::vector<int> by(groups.size()), place(groups.size());
        std::iota(by.begin(), by.end(), 0);
        const auto less = source.Less(&sort, 1);
        std::stable_sort(by.begin(), by.end(), [&](int a, int b) {
            if (less) return less(sample[a], sample[b]);
            const RowGroup& x = groups[sort.ascending ? a : b];
            const RowGroup& y = groups[sort.ascending ? b : a];
            return x.null != y.null ? x.null : x.value < y.value;
        });

        auto ordered = std::make_shared<std::vector<RowGroup>>();
        ordered->reserve(groups.size());
        int start = 0;
        for (std::size_t i = 0; i < by.size(); ++i) {
            RowGroup& group = groups[by[i]];
            group.start = start;
            start += group.count;
            place[by[i]] = group.start;
            ordered->push_back(std::move(group));
        }
        auto all = std::make_shared<std::vector<int>>(rows);
        for (int i = 0; i < rows; ++i) (*all)[place[groupOf[i]]++] = view.matched ? (*view.matched)[i] : i;
        view.all = std::move(all);
        return ordered;
    }

    // view.all: every row that passes the filter, and what it is under, each after its
    // parent and among its siblings in the order they had. view.forest: where each is
    static void BuildTree(GridView& view) {
        const GridSource& source = *view.source;
        const int rows = view.rows();
        std::string scratch;
        std::unordered_map<std::string, int> ids; // to position; the first of an id has it
        ids.reserve(rows);
        for (int position = 0; position < rows; ++position) {
            const int row = view.Row(position);
            if (!source.IsNull(row, view.treeColumns.id)) {
                ids.emplace(std::string(source.Value(row, view.treeColumns.id, scratch)), position);
            }
        }
        std::vector<int> parent(rows, -1);
        std::string key;
        for (int position = 0; position < rows; ++position) {
            const int row = view.Row(position);
            if (source.IsNull(row, view.treeColumns.parent)) continue;
            key = source.Value(row, view.treeColumns.parent, scratch);
            if (key.empty()) continue;
            const auto it = ids.find(key);
            if (it != ids.end() && it->second != position) parent[position] = it->second;
        }
        std::vector<char> kept(rows, view.matched ? 0 : 1);
        if (view.matched) {
            for (int position : *view.matched) {
                for (; position >= 0 && !kept[position]; position = parent[position]) kept[position] = 1;
            }
        }
        // the children of each as a list, in order
        std::vector<int> first(rows, -1), next(rows, -1);
        for (int position = rows - 1; position >= 0; --position) {
            const int under = parent[position];
            if (!kept[position] || under < 0) continue;
            next[position] = first[under];
            first[under] = position;
        }

        auto all = std::make_shared<std::vector<int>>();
        auto forest = std::make_shared<std::vector<TreeRow>>();
        std::vector<char> seen(rows, 0);
        std::vector<std::pair<int, int>> stack; // position, depth
        std::vector<int> children;
        const auto walk = [&](int root) {
            seen[root] = 1;
            stack.emplace_back(root, 0);
            while (!stack.empty()) {
                const auto [position, depth] = stack.back();
                stack.pop_back();
                children.clear();
                for (int child = first[position]; child >= 0; child = next[child]) {
                    if (!seen[child]) children.push_back(child);
                }
                all->push_back(position);
                forest->push_back({depth, !children.empty()});
                for (auto it = children.rbegin(); it != children.rend(); ++it) {
                    seen[*it] = 1;
                    stack.emplace_back(*it, depth + 1);
                }
            }
        };
        for (int position = 0; position < rows; ++position) {
            if (kept[position] && parent[position] < 0) walk(position);
        }
        // rows whose parents go round in a circle are under no root: start one of them
        for (int position = 0; position < rows; ++position) {
            if (kept[position] && !seen[position]) walk(position);
        }
        view.all = std::move(all);
        view.forest = std::move(forest);
    }

    // view.shown and view.tree: view.all without what is under a collapsed row
    static void FoldTree(GridView& view, const std::set<std::pair<bool, std::string>>& folded, bool allCollapsed) {
        // a filter unfolds, or what it found could be out of sight
        if (view.matched || (folded.empty() && !allCollapsed)) {
            view.shown = view.all;
            view.tree = view.forest;
            return;
        }
        auto shown = std::make_shared<std::vector<int>>();
        auto tree = std::make_shared<std::vector<TreeRow>>();
        std::string scratch;
        std::pair<bool, std::string> key{false, {}};
        int under = -1; // rows deeper than this are folded away
        for (std::size_t i = 0; i < view.all->size(); ++i) {
            TreeRow at = (*view.forest)[i];
            if (under >= 0 && at.depth > under) continue;
            under = -1;
            const int position = (*view.all)[i];
            if (at.children) {
                key.second = view.source->Value(view.Row(position), view.treeColumns.id, scratch);
                at.collapsed = allCollapsed != folded.contains(key);
                if (at.collapsed) under = at.depth;
            }
            shown->push_back(position);
            tree->push_back(at);
        }
        view.shown = std::move(shown);
        view.tree = std::move(tree);
    }

    // view.shown: view.all without the collapsed groups
    static void Fold(GridView& view, std::vector<RowGroup>& groups,
                     const std::set<std::pair<bool, std::string>>& folded, bool allCollapsed) {
        bool any = false;
        for (RowGroup& group : groups) {
            group.collapsed = allCollapsed != folded.contains({group.null, group.value});
            any = any || group.collapsed;
        }
        std::shared_ptr<std::vector<int>> shown;
        if (any) shown = std::make_shared<std::vector<int>>();
        for (RowGroup& group : groups) {
            group.first = any ? static_cast<int>(shown->size()) : group.start;
            if (any && !group.collapsed) {
                shown->insert(shown->end(), view.all->begin() + group.start,
                              view.all->begin() + group.start + group.count);
            }
        }
        if (any) view.shown = std::move(shown);
        else view.shown = view.all;
    }

    // call with m_buildMutex held, so an older view cannot land last
    void Build() {
        auto next = std::make_shared<GridView>();
        std::vector<GridSort> sorts;
        std::set<std::pair<bool, std::string>> folded;
        bool allCollapsed = false;
        {
            std::lock_guard<std::mutex> lock(m_stateMutex);
            next->source = m_source;
            next->offset = m_pageStart;
            next->answered = m_answered;
            next->filter = m_filter;
            next->values = m_values;
            next->filterGeneration = m_filterGeneration;
            next->sortGeneration = m_sortGeneration;
            next->groupBy = m_groupBy;
            next->treeColumns = m_tree;
            next->groupGeneration = m_groupGeneration;
            sorts = m_sorts;
            folded = m_folded;
            allCollapsed = m_allCollapsed;
        }
        const std::shared_ptr<const GridView> previous = View();
        const bool sameOrder =
            previous->source == next->source && previous->sortGeneration == next->sortGeneration;

        // a source that answers queries is shown as it comes
        const bool served = static_cast<bool>(hooks.query);
        if (sameOrder) {
            next->order = previous->order;
        } else if (!served && next->source && !sorts.empty()) {
            Guarded([&] {
                if (auto less = next->source->Less(sorts.data(), static_cast<int>(sorts.size()))) {
                    next->order = std::make_shared<const std::vector<int>>(
                        SortedOrder(next->rows(), less));
                }
            });
        }

        if (!served && next->source && (!next->filter.empty() || !next->values.empty())) {
            if (sameOrder && previous->filterGeneration == next->filterGeneration) {
                next->matched = previous->matched;
            } else {
                Guarded([&] {
                    auto shown = std::make_shared<std::vector<int>>();
                    const int rows = next->rows();
                    std::string scratch;
                    for (int position = 0; position < rows; ++position) {
                        if (Passes(*next, next->Row(position), scratch)) {

                            shown->push_back(position);
                        }
                    }
                    next->matched = std::move(shown);
                });
            }
        }
        next->shown = next->matched;

        if (!served && next->source && next->treeColumns.column >= 0) {
            Guarded([&] {
                // a fold alone leaves the rows where they are
                if (sameOrder && previous->filterGeneration == next->filterGeneration && previous->forest &&
                    previous->treeColumns == next->treeColumns) {
                    next->all = previous->all;
                    next->forest = previous->forest;
                } else {
                    BuildTree(*next);
                }
                FoldTree(*next, folded, allCollapsed);
            });
        } else if (!served && next->source && next->groupBy >= 0) {
            Guarded([&] {
                std::shared_ptr<std::vector<RowGroup>> groups;
                // a fold alone leaves the rows where they are
                if (sameOrder && previous->filterGeneration == next->filterGeneration && previous->groups &&
                    previous->groupBy == next->groupBy) {
                    next->all = previous->all;
                    groups = std::make_shared<std::vector<RowGroup>>(*previous->groups);
                } else {
                    groups = GroupRows(*next, sorts);
                }
                Fold(*next, *groups, folded, allCollapsed);
                next->groups = std::move(groups);
            });
        }

        std::shared_ptr<const GridView> published = std::move(next);
        std::lock_guard<std::mutex> lock(m_viewMutex);
        m_view.swap(published);
    }

    static bool Passes(const GridView& view, int row, std::string& scratch) {
        const GridSource& source = *view.source;
        for (const ValueFilter& filter : view.values) {
            const bool null = source.IsNull(row, filter.column);
            if (!filter.Passes(null ? std::string_view() : source.Value(row, filter.column, scratch), null)) return false;
        }
        return view.filter.empty() || source.Matches(row, view.filter);
    }

    template <typename Fn>
    void Guarded(Fn&& fn) {
        std::string error;
        try {
            fn();
            return;
        } catch (const std::exception& e) {
            error = e.what();
        } catch (...) {
            error = "unknown sort or filter failure";
        }
        if (hooks.error) {
            hooks.error(error);
        }
    }

    // what the next view is built from
    mutable std::mutex m_stateMutex;
    std::shared_ptr<const GridSource> m_source;
    std::string m_filter;
    std::vector<ValueFilter> m_values;
    int m_groupBy = -1;
    TreeColumns m_tree;
    bool m_allCollapsed = false;
    std::set<std::pair<bool, std::string>> m_folded; // the other way than the rest: NULL?, value
    std::uint64_t m_groupGeneration = 0;
    std::uint64_t m_filterGeneration = 0;
    std::vector<GridSort> m_sorts;
    std::uint64_t m_sortGeneration = 0;
    std::uint64_t m_queryRevision = 0;
    bool m_waiting = false;
    int m_page = 0, m_pageSize = 0;
    std::int64_t m_totalRows = -1;
    std::int64_t m_pageStart = 0; // of m_source in the whole
    std::uint64_t m_answered = 0;
    std::uint64_t m_drawnAnswered = 0;

    std::mutex m_buildMutex; // one build at a time
    mutable std::mutex m_viewMutex;
    std::shared_ptr<const GridView> m_view = std::make_shared<const GridView>();

    // UI thread only
    char m_filterBuffer[256] = "";
    std::string m_scratch;
    std::uint64_t m_drawnSortGeneration = 0;
    std::uint64_t m_drawnFilterGeneration = 0;
    int m_offset = 0;      // table columns before the grid's first
    int m_menuColumn = -1; // where a row's menu was opened
    bool m_draggingRows = false;
    bool m_headerHasSort = false;
    float m_rowHeight = 0.0f; // of m_rowFontSize
    float m_rowFontSize = 0.0f;
    bool m_hasKeyboard = false;
    Cell m_anchor, m_cursor;
    std::vector<int> m_shownColumns; // as on screen, left to right
    std::vector<int> m_slots;        // column -> its place in m_shownColumns
    ImVec2 m_mouse;                  // this frame's, while drawing rows
    bool m_mouseOnTable = false, m_mouseBehindPopup = false, m_popupOpen = false;
    int m_menuIdx = -1, m_menuCellColumn = -1; // the cell whose menu was last opened
    const void* m_rangeSource = nullptr;
    std::uint64_t m_rangeSortGeneration = 0;
    std::uint64_t m_rangeFilterGeneration = 0;
    std::uint64_t m_rangeRevision = 0;
    bool m_rangeChanged = false;
    bool m_dragging = false;
    bool m_cellClicked = false;
    bool m_scrollToCursor = false;

    ImRect m_tableRect; // as drawn last frame
    CellEditor m_editor;
    int m_editRow = -1; // display index of the edited row
    int m_editEndedFrame = -1;
    bool m_startEdit = false, m_nullRequested = false, m_removeRequested = false;
    bool m_conflictOpen = false;
    Inspected m_inspected;
    GridColors m_colors{}; // this frame's
    std::optional<CellEdit> m_toggle; // a checkbox clicked this frame
    std::vector<CellEdit> m_pendingEdits;
    std::vector<std::uint64_t> m_pendingRemoval;
    std::string m_notice; // why the last change did not happen
    std::string m_lastBlockCopy;
    ChangeLog m_changes;
    std::shared_ptr<SaveState> m_saving; // while one runs
    std::shared_ptr<const GridView> m_shownBase, m_shown; // the data's view, and with changes over it
    std::uint64_t m_shownRevision = 0;
    const GridSource* m_base = nullptr; // this frame's data, for the owner's hooks
    std::uint64_t m_goTo = 0;           // id of a row just added
    RowAction m_action = RowAction::None;

    static constexpr std::int64_t kSummedCells = 200000; // more would be felt while dragging
    std::vector<int> m_exportColumns;                    // as last drawn, left to right
    std::string m_exported;                              // what exportCsv said
    std::shared_ptr<const GridView> m_summed;            // what m_summary is of
    std::array<std::int64_t, 4> m_summedBlock{};
    std::vector<int> m_summedColumns;
    std::string m_summary;
    const std::string m_noSummary;
    mutable std::mutex m_totalsMutex;
    TotalsWanted m_totalsWanted;
    std::map<int, Tally> m_totals;
    std::map<int, std::vector<Tally>> m_groupTotals; // by column, then group
    std::shared_ptr<const std::vector<RowGroup>> m_groupTotalsOf;
    std::vector<GroupLabel> m_groupLabels; // this frame's, for after the table

    std::unordered_map<std::pair<std::uint64_t, int>, Seen, CellHash> m_seen;
    std::shared_ptr<const GridSource> m_flashSource;
    std::uint64_t m_flashData = 0, m_flashFrame = 0;
    double m_now = 0.0;
    static constexpr std::int64_t kFilledCells = 100000;
    bool m_filling = false, m_fillDownRequested = false; // the fill handle is held
    Cell m_fillTo;                                       // the cell it was dragged to
    static constexpr std::size_t kPickValues = 1000; // a longer list is no way to choose
    int m_openFilter = -1;                           // column whose filter was asked for
    FilterDraft m_filtering;
    std::uint64_t m_valuesAsked = 0;
    std::mutex m_valuesMutex;
    ValuesWanted m_valuesWanted;
    ValuesFound m_valuesFound;

    std::vector<SavedView> m_views;
    std::optional<std::string> m_viewToSave, m_viewToApply;
    std::vector<HeaderGroup> m_groups;           // as last drawn
    std::optional<std::pair<int, bool>> m_toPin; // column, and whether to
    std::vector<bool> m_pinned;                  // by column, as last drawn
    char m_viewName[64] = "";

    // last members: their threads are joined before anything they read is destroyed
    Resorter m_worker;
    Resorter m_totalsWorker;
    Resorter m_valuesWorker;
};

} // namespace db

