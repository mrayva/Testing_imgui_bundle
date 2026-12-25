#pragma once

#include <vector>
#include <string>
#include <atomic>
#include <exception>
#include <functional>
#include <memory>
#include <utility>
#include <any>
#include <algorithm>
#include <set>
#include <iostream>
#include <mutex>
#include "imgui.h"
#include "grid/grid.h"

namespace db {

/**
 * @brief Async table widget for ImGui with background refresh
 *
 * Uses TYPE ERASURE pattern with double-buffering to display database
 * query results that can be updated in background threads without blocking the UI.
 *
 * MANDATORY: All rows MUST have typed data in userData for sorting to work.
 *
 * Features:
 * - Render holds a lock only long enough to take the current snapshot
 * - Type-safe sorting via typedExtractor (no FooRow structs needed!)
 * - Multi-column sort (Shift+click headers)
 * - ImGuiListClipper for efficient large lists
 * - Frozen header row / frozen left columns
 * - Row selection (single or multi via ImGui MultiSelect API)
 * - Per-row and per-cell background colors
 * - Right-click context menu callback
 * - Scroll-to-row support
 * - Column hide/show, stretch modes, horizontal scroll
 * - Customizable column formatters and renderers
 * - Background refresh support
 *
 * Example (sqlpp23 integration):
 *   struct FooData { int64_t id; std::string name; bool active; };
 *
 *   AsyncTableWidget widget;
 *   widget.AddColumn("ID", 0.3f, ImGuiTableColumnFlags_DefaultSort);
 *   widget.AddColumn("Name");
 *   widget.AddColumn("Active");
 *
 *   widget.SetRefreshCallback([&](auto& rows) {
 *       auto results = db(select(all_of(foo)).from(foo));
 *       for (const auto& sqlppRow : results) {
 *           int64_t id = sqlppRow.Id;
 *           FooData data{id, sqlppRow.Name, sqlppRow.HasFun};
 *           rows.push_back({
 *               .columns = {std::to_string(id), data.name, data.active ? "Yes" : "No"},
 *               .userData = data  // Store typed data!
 *           });
 *       }
 *   });
 *
 *   // Type-safe sorting on ID column
 *   widget.SetColumnTypedExtractor(0, [](const Row& row) {
 *       auto& data = std::any_cast<const FooData&>(row.userData);
 *       return std::any(data.id);  // Sorts as int64, not string!
 *   });
 *
 *   // GUI thread:
 *   widget.Render();
 *
 *   // Background thread:
 *   widget.Refresh(); // Can be called from worker thread
 */
class AsyncTableWidget {
public:
    /**
     * @brief Row type - stores extracted column values
     *
     * This is a generic representation that sqlpp23 query results
     * get converted into. Keeps the render path independent of
     * database types.
     *
     * Supports type erasure: Store the original typed sqlpp23 row
     * in userData for type-safe operations (sorting, custom formatters).
     */
    struct Row {
        // Raw column data as strings (easy to display, compare, filter)
        std::vector<std::string> columns;

        // Optional: Store original typed row (e.g., sqlpp23 result row)
        // This enables type-safe sorting and formatters without FooRow structs!
        std::any userData;

        // Stable identity used by ImGui multi-selection. Zero preserves the
        // legacy display-index fallback for callers that do not set an ID.
        std::uint64_t selectionId = 0;

        // columns with no value: shown as NULL, sorted last
        // kept out of line: most rows have none, and there may be millions of rows
        std::shared_ptr<const std::vector<bool>> nulls;
        void SetNull(size_t column) {
            if (column >= columns.size()) return;
            auto next = nulls ? std::make_shared<std::vector<bool>>(*nulls) : std::make_shared<std::vector<bool>>();
            next->resize(columns.size());
            (*next)[column] = true;
            nulls = std::move(next); // a copy of this row keeps its own
            columns[column].clear();
        }
        bool IsNull(size_t column) const { return nulls && column < nulls->size() && (*nulls)[column]; }

        Row() = default;

        explicit Row(size_t numColumns) : columns(numColumns) {}

        Row(std::initializer_list<std::string> cols) : columns(cols) {}

        // Constructor that stores both strings and typed data
        Row(std::initializer_list<std::string> cols, std::any typedData) : columns(cols), userData(typedData) {}
    };

    /**
     * @brief Cell render function type
     * Return true if custom rendering was done, false to use default
     */
    using CellRenderer = std::function<bool(const Row&, int colIndex)>;

    /**
     * @brief Typed value extractor - extracts typed value from Row.userData
     * REQUIRED for sortable columns to enable type-safe sorting.
     *
     * Example:
     *   [](const Row& row) -> std::any {
     *       auto& data = std::any_cast<const MyData&>(row.userData);
     *       return std::any(data.id);  // Extract int64_t field
     *   }
     */
    using TypedExtractor = std::function<std::any(const Row&)>;

    /**
     * @brief Row color callback - returns background color for a row
     * Return 0 (transparent) to use default alternating colors.
     */
    using RowColorCallback = std::function<ImU32(const Row& row, int rowIndex)>;

    /**
     * @brief Cell color callback - returns background color for a specific cell
     * Return 0 (transparent) to use default.
     */
    using CellColorCallback = std::function<ImU32(const Row& row, int rowIndex, int colIndex)>;

    /**
     * @brief Context menu callback - called when user right-clicks a row
     * Should call ImGui::MenuItem() etc. inside.
     */
    using ContextMenuCallback = std::function<void(const Row& row, int rowIndex)>;

    /**
     * @brief Column configuration with advanced features
     */
    // a picture drawn before a cell's text: a texture, or the part of one between the uvs
    struct CellIcon {
        ImTextureRef texture{}; // none: nothing is drawn
        ImVec2 size{16, 16};    // scaled down to a line of text if taller
        ImVec2 uv0{0, 0}, uv1{1, 1};
    };
    using IconProvider = std::function<CellIcon(const Row&)>;

    struct ColumnConfig {
        std::string header;
        float width = 0.0f; // 0 = auto-size
        ImGuiTableColumnFlags flags = ImGuiTableColumnFlags_None;

        // Optional: Custom text formatter (accesses Row.userData if needed)
        std::function<std::string(const Row&, int colIndex)> formatter;

        // Optional: Custom cell renderer (for icons, colors, buttons, etc.)
        // If returns true, default text rendering is skipped
        CellRenderer cellRenderer;

        // REQUIRED for sortable columns: Typed value extractor
        // Extracts typed values from Row.userData for accurate sorting
        TypedExtractor typedExtractor;

        // Optional: Icon texture for this column's cells
        ImTextureID iconTexture = 0; // nullptr is not valid for ImTextureID (it's unsigned long long)
        ImVec2 iconSize = ImVec2(16, 16);
        IconProvider iconOf; // an icon by row, in place of iconTexture

        // Optional: Enum converter (maps string value to display text)
        std::function<std::string(const std::string&)> enumFormatter;

        ColumnConfig(const std::string& h, float w = 0.0f) : header(h), width(w) {}
    };

    /**
     * @brief Sort spec for multi-column sorting (shared between threads)
     */
    struct SortSpec {
        int columnIndex = -1;
        int direction = ImGuiSortDirection_None; // ImGuiSortDirection_Ascending or _Descending
    };

private:
    // the grid's view of one published set of rows
    class RowsSource final : public GridSource {
    public:
        RowsSource(const AsyncTableWidget& owner, std::vector<Row>&& data)
            : rows(std::move(data)), m_owner(owner) {}

        const std::vector<Row> rows;

        int RowCount() const override { return static_cast<int>(rows.size()); }

        std::uint64_t RowId(int row) const override {
            return SelectionIdForRow(rows[row], static_cast<size_t>(row));
        }

        std::string_view Text(int row, int col, std::string& scratch) const override {
            const Row& data = rows[row];
            if (col >= static_cast<int>(data.columns.size())) {
                return {};
            }
            const ColumnConfig& config = m_owner.m_columns[col];
            if (config.enumFormatter) {
                scratch = config.enumFormatter(data.columns[col]);
                return scratch;
            }
            if (config.formatter) {
                scratch = config.formatter(data, col);
                return scratch;
            }
            return data.columns[col];
        }

        bool IsNull(int row, int col) const override { return rows[row].IsNull(static_cast<size_t>(col)); }

        // the raw value, not what a formatter makes of it
        std::string_view Value(int row, int col, std::string&) const override {
            const auto& cells = rows[row].columns;
            return col < static_cast<int>(cells.size()) ? std::string_view(cells[col]) : std::string_view();
        }

        bool Matches(int row, std::string_view filter) const override {

            for (const auto& cell : rows[row].columns) {
                if (cell.find(filter) != std::string::npos) {
                    return true;
                }
            }
            return false;
        }

        std::function<bool(int, int)> Less(const GridSort* sorts, int count) const override {
            for (int s = 0; s < count; s++) {
                const int col = sorts[s].column;
                if (col < 0 || col >= static_cast<int>(m_owner.m_columns.size())) {
                    return {};
                }
                if (!m_owner.m_columns[col].typedExtractor) {
                    std::cerr << "ERROR: Column '" << m_owner.m_columns[col].header
                              << "' is sortable but has no typedExtractor. Skipping sort.\n";
                    return {};
                }
            }
            // each key is extracted once, not on every comparison
            auto keys = std::make_shared<std::vector<std::vector<std::any>>>(count);
            std::vector<GridSort> specs(sorts, sorts + count);
            for (int s = 0; s < count; s++) {
                (*keys)[s].reserve(rows.size());
                for (const Row& row : rows) {
                    // an extractor need not cope with a missing value
                    (*keys)[s].push_back(row.IsNull(static_cast<size_t>(specs[s].column))
                                             ? std::any{}
                                             : m_owner.m_columns[specs[s].column].typedExtractor(row));
                }
            }
            return [this, keys, specs](int a, int b) {
                for (size_t s = 0; s < specs.size(); s++) {
                    const auto column = static_cast<size_t>(specs[s].column);
                    const int missing = int(rows[a].IsNull(column)) - int(rows[b].IsNull(column));
                    const int cmp = missing != 0 ? missing
                                    : rows[a].IsNull(column)
                                        ? 0
                                        : CompareTypedValues((*keys)[s][a], (*keys)[s][b]);
                    if (cmp != 0) {
                        return specs[s].ascending ? cmp < 0 : cmp > 0;
                    }
                }
                return false; // equal across all sort specs
            };
        }

    private:
        const AsyncTableWidget& m_owner; // column settings; outlives the source
    };

    static const Row& RowOf(const GridSource& source, int row) {
        return static_cast<const RowsSource&>(source).rows[row];
    }

    static const std::vector<Row>& RowsOf(const GridView& view) {
        static const std::vector<Row> none;
        return view.source ? static_cast<const RowsSource&>(*view.source).rows : none;
    }

    void Publish(std::vector<Row>&& rows) {
        m_grid.SetSource(std::make_shared<const RowsSource>(*this, std::move(rows)));
    }

    std::mutex m_writeMutex; // one writer at a time, so an older result cannot land last

    // Column definitions
    std::vector<ColumnConfig> m_columns;

    // Refresh callback (called on background thread)
    std::function<void(std::vector<Row>&)> m_refreshCallback;
    std::function<void(const std::string&)> m_refreshErrorCallback;

    // ImGui table state
    std::string m_tableId;

    // custom renderer and icon; false leaves the text to the grid
    bool DrawCell(const Row& row, int col) const {
        const ColumnConfig& config = m_columns[col];
        if (col >= static_cast<int>(row.columns.size())) {
            return true;
        }
        if (config.cellRenderer && config.cellRenderer(row, col)) {
            return true;
        }
        if (config.iconOf) {
            DrawIcon(config.iconOf(row));
        } else if (config.iconTexture) {
            DrawIcon({config.iconTexture, config.iconSize});
        }
        return false;
    }

    // rows are all one line high, which scrolling relies on: a taller icon is scaled down
    static void DrawIcon(const CellIcon& icon) {
        if ((!icon.texture._TexData && icon.texture._TexID == ImTextureID_Invalid) || icon.size.y <= 0.0f) return;
        const float scale = std::min(1.0f, ImGui::GetTextLineHeight() / icon.size.y);
        ImGui::Image(icon.texture, {icon.size.x * scale, icon.size.y * scale}, icon.uv0, icon.uv1);
        ImGui::SameLine();
    }

public:
    AsyncTableWidget() {
        // Generate unique table ID
        static int s_tableCounter = 0;
        m_tableId = "AsyncTable##" + std::to_string(s_tableCounter++);

        m_grid.flags = ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY |
                       ImGuiTableFlags_Sortable | ImGuiTableFlags_Resizable | ImGuiTableFlags_Reorderable |
                       ImGuiTableFlags_Hideable | ImGuiTableFlags_SortMulti | ImGuiTableFlags_SortTristate |
                       ImGuiTableFlags_SizingFixedFit;
        m_grid.hooks.error = [this](const std::string& message) { ReportRefreshError(message); };
        m_grid.hooks.drawCell = [this](const GridSource& source, int row, int col) {
            return DrawCell(RowOf(source, row), col);
        };
    }

    /**
     * @brief Add a column to the table
     *
     * @param header Column header text
     * @param width Column width (0 = auto). For stretch columns, this is a weight.
     * @param flags ImGui column flags (includes sorting, resizing options)
     * @param formatter Optional custom formatter function
     */
    void AddColumn(const std::string& header, float width = 0.0f,
                   ImGuiTableColumnFlags flags = ImGuiTableColumnFlags_None,
                   std::function<std::string(const Row&, int)> formatter = nullptr) {
        ColumnConfig col(header, width);
        col.flags = flags;
        col.formatter = formatter;
        m_columns.push_back(col);
        m_grid.columns.push_back({header, width, flags});
    }

    /**
     * @brief Set the refresh callback
     *
     * This callback is executed on the background thread and should
     * populate the provided vector with fresh data.
     *
     * @param callback Function that fills vector with updated rows
     */
    void SetRefreshCallback(std::function<void(std::vector<Row>&)> callback) { m_refreshCallback = callback; }

    /**
     * @brief Set callback for refresh failures.
     * The callback runs on the same thread that called Refresh().
     */
    void SetRefreshErrorCallback(std::function<void(const std::string&)> callback) {
        m_refreshErrorCallback = std::move(callback);
    }

    /**
     * @brief Set typed extractor for a column (enables type-safe sorting)
     *
     * Example with sqlpp23:
     *   widget.SetColumnTypedExtractor(0, [](const Row& row) -> std::any {
     *       if (!row.userData.has_value()) return {};
     *       auto& sqlppRow = std::any_cast<const MyResultRow&>(row.userData);
     *       return std::any(static_cast<int64_t>(sqlppRow.Id));
     *   });
     *
     * When a typed extractor is set, sorting uses the extracted typed value
     * instead of comparing strings. This gives accurate numeric sorting!
     */
    void SetColumnTypedExtractor(size_t colIndex, TypedExtractor extractor) {
        if (colIndex < m_columns.size()) {
            m_columns[colIndex].typedExtractor = extractor;
        }
    }

    /**
     * @brief Set ImGui table flags
     */
    void SetTableFlags(ImGuiTableFlags flags) { m_grid.flags = flags; }

    /**
     * @brief Enable search/filter bar
     */
    void EnableFilter(bool enable = true) { m_grid.filterEnabled = enable; }

    /**
     * @brief Enable row selection (single or multi)
     */
    void EnableSelection(bool enable = true) { m_grid.selectionEnabled = enable; }
    // cells become editable once an edit callback is set (needs cell selection). the
    // callback gets the row ids, writes, and refreshes; it returns why it could not
    void SetEditCallback(std::function<std::string(const std::vector<CellEdit>&)> edit) {
        m_grid.hooks.edit = std::move(edit);
    }
    void SetRemoveRowsCallback(std::function<std::string(const std::vector<std::uint64_t>&)> remove) {
        m_grid.hooks.removeRows = std::move(remove);
    }
    // "Go to ..." on columns with Column(i).linkTo set
    // instead of those two: changes wait in the table, with undo and redo, until Save.
    // needs a selectionId on every row that stays with it across refreshes
    // the callback is on the UI thread: write elsewhere, SetData(), then done("")
    void SetSaveCallback(std::function<void(const GridChangeSet&, SaveDone)> save) { m_grid.hooks.save = std::move(save); }
    bool IsSaving() const { return m_grid.Saving(); }
    // what that callback would be given, and whether rows can be added or deleted
    const ChangeLog& Changes() const { return m_grid.Changes(); }
    void AllowRowChanges(bool add, bool remove) {
        m_grid.addRows = add;
        m_grid.deleteRows = remove;
    }
    void SetLinkCallback(std::function<void(const CellLink&)> follow) { m_grid.hooks.follow = std::move(follow); }
    // sort and filter outside the widget: it reports what is wanted, and shows what
    // SetData(rows, query.revision) brings, as ordered there. set before use
    void SetQueryCallback(std::function<void(const GridQuery&)> query) { m_grid.hooks.query = std::move(query); }
    bool IsWaiting() const { return m_grid.Waiting(); }
    // pages of rows from the query callback, which is asked for the first one at once
    void SetPageSize(int size) { m_grid.SetPageSize(size); }
    int Page() const { return m_grid.Page(); }
    void GoToPage(int page) { m_grid.GoToPage(page); }
    void AddValueFilter(ValueFilter filter) { m_grid.AddValueFilter(std::move(filter)); }
    void ClearValueFilters() { m_grid.ClearValueFilters(); }
    // AddValueFilter(ValueFilter::Contains(1, "ab")), Range(...) or OneOf(...)

    // in place of the colors taken from ImGui's style
    void SetColors(const GridColors& colors) { m_grid.colors = colors; }

    void SetExportCallback(std::function<std::string(std::string csv)> save) { m_grid.hooks.exportCsv = std::move(save); }
    std::string Csv() { return m_grid.Csv(); }

    // the current cell's whole value, to read or edit; put it where you like
    void RenderInspector() { m_grid.RenderInspector(); }

    // read-only, nullable, date and/or time, boolean or a list of choices
    GridColumn& Column(size_t index) { return m_grid.columns.at(index); }

    // a frozen column of row numbers; click one to select its row
    void ShowRowNumbers(bool show = true) { m_grid.rowNumbers = show; }
    // cells and ranges with spreadsheet keys and copy, instead of whole rows
    void EnableCellSelection(bool enable = true) { m_grid.selectionEnabled = m_grid.cellSelection = enable; }
    // light up cells that new data changes. rows need an id that stays with them
    void FlashChanges(bool on = true) { m_grid.flashChanges = on; }
    // a Views button that keeps filters, sorts and column layout under a name.
    // changed is given them as text to keep, for LoadViews() next time
    void EnableSavedViews(std::function<void(const std::string&)> changed = {}) {
        m_grid.savedViews = true;
        if (changed) {
            m_grid.hooks.viewsChanged = [changed = std::move(changed)](const std::vector<SavedView>& views) {
                changed(WriteViews(views));
            };
        }
    }
    void LoadViews(std::string_view text) { m_grid.SetViews(ReadViews(text)); }
    void SaveView(std::string name) { m_grid.SaveView(std::move(name)); }
    void ApplyView(std::string name) { m_grid.ApplyView(std::move(name)); }
    // rows of one value of a column together, with subtotals in each group's line.
    // the header's menu chooses the column, or GroupBy() here; -1 for none
    void EnableGrouping(bool on = true) { m_grid.grouping = on; }
    void GroupBy(int column) { m_grid.GroupBy(column); }
    // rows under their parents, by the columns holding each row's id and its
    // parent's; `column` is indented and folds. -1 for none
    void ShowTree(int id, int parent, int column) { m_grid.ShowTree(id, parent, column); }
    // as the header menu's Pin column. needs EnableHorizontalScroll() to hold it
    void PinColumn(int column, bool pinned = true) { m_grid.PinColumn(column, pinned); }

    /**
     * @brief Set frozen columns/rows for scroll freeze
     * @param cols Number of leftmost columns to freeze (0 = none)
     * @param rows Number of topmost rows to freeze (1 = header only, default)
     */
    void SetScrollFreeze(int cols, int rows) {
        m_grid.frozenColumns = cols;
        m_grid.frozenRows = rows;
    }

    /**
     * @brief Set callback for per-row background color
     * Return 0 for default color, or an ImU32 color value.
     */
    void SetRowColorCallback(RowColorCallback callback) {
        m_grid.hooks.rowColor = nullptr;
        if (callback) {
            m_grid.hooks.rowColor = [callback](const GridSource& source, int row, int position) {
                return callback(RowOf(source, row), position);
            };
        }
    }

    /**
     * @brief Set callback for per-cell background color
     * Return 0 for default color, or an ImU32 color value.
     */
    void SetCellColorCallback(CellColorCallback callback) {
        m_grid.hooks.cellColor = nullptr;
        if (callback) {
            m_grid.hooks.cellColor = [callback](const GridSource& source, int row, int position, int col) -> ImU32 {
                const Row& data = RowOf(source, row);
                return col < static_cast<int>(data.columns.size()) ? callback(data, position, col) : 0;
            };
        }
    }

    /**
     * @brief Set right-click context menu callback for rows
     */
    void SetContextMenuCallback(ContextMenuCallback callback) {
        m_grid.hooks.rowMenu = nullptr;
        if (callback) {
            m_grid.hooks.rowMenu = [callback](const GridSource& source, int row, int position) {
                callback(RowOf(source, row), position);
            };
        }
    }

    /**
     * @brief Scroll to a specific row index on next Render()
     */
    void ScrollToRow(int rowIndex) { m_grid.scrollToRow = rowIndex; }

    /**
     * @brief Get selection state (read-only access)
     */
    const GridSelection& GetSelection() const { return m_grid.selection; }

    /**
     * @brief Get mutable selection state
     */
    GridSelection& GetSelection() { return m_grid.selection; }

    /**
     * @brief Clear selection
     */
    void ClearSelection() { m_grid.selection.Clear(); }

    /**
     * @brief Get selected row indices, in row order
     */
    std::vector<int> GetSelectedIndices() const {
        std::vector<int> result;
        if (m_grid.selection.Size == 0) {
            return result;
        }
        const auto view = m_grid.View();
        // one pass over the rows: searching them once per selected id is quadratic
        for (int position = 0; position < view->rows(); ++position) {
            const int row = view->Row(position);
            if (m_grid.selection.Contains(static_cast<std::uint64_t>(view->source->RowId(row)))) {
                result.push_back(position);
            }
        }
        return result;
    }

    /**
     * @brief Render the table (call every frame from GUI thread)
     *
     * Draws the view current when the frame starts.
     * Does not wait for a running refresh, sort or filter.
     */
    void Render() {
        m_grid.Render(m_tableId.c_str());
    }

    /**
     * @brief Refresh data in background (safe to call from any thread)
     *
     * Builds a new row set and publishes it when done.
     * The GUI thread never sees partial updates.
     *
     * Concurrent callers are serialised.
     *
     * The current sort is applied as the rows are published.
     */
    void Refresh() {
        try {
            RefreshImpl();
        } catch (const std::exception& e) {
            ReportRefreshError(e.what());
        } catch (...) {
            ReportRefreshError("unknown refresh failure");
        }
    }

private:
    void RefreshImpl() {
        if (!m_refreshCallback) {
            return; // No refresh callback set
        }

        std::lock_guard<std::mutex> writer(m_writeMutex);
        std::vector<Row> rows;
        m_refreshCallback(rows); // the DB query happens here
        Publish(std::move(rows)); // sorted as the header currently asks
    }


    void ReportRefreshError(const std::string& message) noexcept {
        std::cerr << "AsyncTableWidget refresh failed: " << message << '\n';
        if (m_refreshErrorCallback) {
            try {
                m_refreshErrorCallback(message);
            } catch (...) {
                // Error reporting must not terminate the refresh caller.
            }
        }
    }

public:

    /**
     * @brief Manually set data (useful for initial population or testing)
     */
    void SetData(std::vector<Row>&& rows) {
        std::lock_guard<std::mutex> writer(m_writeMutex);
        Publish(std::move(rows));
    }

    // the answer to a query; dropped if the user has asked for something else since
    void SetData(std::vector<Row>&& rows, std::uint64_t revision, std::int64_t totalRows = -1) {
        std::lock_guard<std::mutex> writer(m_writeMutex);
        m_grid.SetSource(std::make_shared<const RowsSource>(*this, std::move(rows)), revision, totalRows);
    }

    /**
     * @brief Get current row count (from front buffer)
     */
    size_t GetRowCount() const { return static_cast<size_t>(m_grid.View()->rows()); }

    /**
     * @brief Clear all data
     */
    void Clear() {
        std::lock_guard<std::mutex> writer(m_writeMutex);
        Publish(std::vector<Row>{});
    }

    // ==================== Advanced Features Helpers ====================

    /**
     * @brief Get current table flags
     */
    ImGuiTableFlags GetTableFlags() const { return m_grid.flags; }

    /**
     * @brief Enable/disable specific table features
     */
    void EnableSorting(bool enable = true) {
        if (enable) {
            m_grid.flags |= ImGuiTableFlags_Sortable;
        } else {
            m_grid.flags &= ~ImGuiTableFlags_Sortable;
        }
    }

    void EnableResizing(bool enable = true) {
        if (enable) {
            m_grid.flags |= ImGuiTableFlags_Resizable;
        } else {
            m_grid.flags &= ~ImGuiTableFlags_Resizable;
        }
    }

    void EnableReordering(bool enable = true) {
        if (enable) {
            m_grid.flags |= ImGuiTableFlags_Reorderable;
        } else {
            m_grid.flags &= ~ImGuiTableFlags_Reorderable;
        }
    }

    void EnableHorizontalScroll(bool enable = true) {
        if (enable) {
            m_grid.flags |= ImGuiTableFlags_ScrollX;
        } else {
            m_grid.flags &= ~ImGuiTableFlags_ScrollX;
        }
    }

    void EnableColumnHiding(bool enable = true) {
        if (enable) {
            m_grid.flags |= ImGuiTableFlags_Hideable;
        } else {
            m_grid.flags &= ~ImGuiTableFlags_Hideable;
        }
    }

    /**
     * @brief Set column sizing policy
     * @param policy One of: ImGuiTableFlags_SizingFixedFit, SizingFixedSame,
     *               SizingStretchProp, SizingStretchSame
     */
    void SetSizingPolicy(ImGuiTableFlags policy) {
        // Clear existing sizing bits
        m_grid.flags &= ~(ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_SizingFixedSame |
                          ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_SizingStretchSame);
        m_grid.flags |= policy;
    }

    /**
     * @brief Set icon texture for a specific column
     * @param colIndex Column index
     * @param texture ImTextureID (nullptr to remove icon)
     * @param size Icon size in pixels; scaled down to the height of a row
     */
    void SetColumnIcon(size_t colIndex, ImTextureID texture, ImVec2 size = ImVec2(16, 16)) {
        if (colIndex < m_columns.size()) {
            m_columns[colIndex].iconTexture = texture;
            m_columns[colIndex].iconSize = size;
        }
    }

    // an icon that depends on the row. return a CellIcon with no texture for none.
    // called for each cell on screen, every frame; nullptr takes the icons away
    void SetColumnIcons(size_t colIndex, IconProvider provider) {
        if (colIndex < m_columns.size()) {
            m_columns[colIndex].iconOf = std::move(provider);
        }
    }

    /**
     * @brief Set enum formatter for a column (maps values to display text)
     * Example: enum {"0" -> "Inactive", "1" -> "Active"}
     */
    void SetColumnEnumFormatter(size_t colIndex, std::function<std::string(const std::string&)> formatter) {
        if (colIndex < m_columns.size()) {
            m_columns[colIndex].enumFormatter = formatter;
        }
    }

    /**
     * @brief Set custom cell renderer for a column
     * Return true from renderer if you handled rendering, false to use default
     */
    void SetColumnCellRenderer(size_t colIndex, CellRenderer renderer) {
        if (colIndex < m_columns.size()) {
            m_columns[colIndex].cellRenderer = renderer;
        }
    }

    /**
     * @brief Get current sort state (primary sort column)
     */
    int GetSortColumn() const {
        const auto sorts = m_grid.Sorts();
        return sorts.empty() ? -1 : sorts[0].column;
    }

    ImGuiSortDirection GetSortDirection() const {
        const auto sorts = m_grid.Sorts();
        return sorts.empty() ? ImGuiSortDirection_None : static_cast<ImGuiSortDirection>(GetSortSpec(0).direction);
    }

    /**
     * @brief Get full multi-column sort state
     */
    int GetSortSpecCount() const { return static_cast<int>(m_grid.Sorts().size()); }

    SortSpec GetSortSpec(int index) const {
        const auto sorts = m_grid.Sorts();
        if (index < 0 || index >= static_cast<int>(sorts.size())) {
            return {};
        }
        return {sorts[index].column,
                sorts[index].ascending ? ImGuiSortDirection_Ascending : ImGuiSortDirection_Descending};
    }

    /**
     * @brief Programmatically set the sort and re-sort the current rows
     */
    void SetSort(int column, ImGuiSortDirection direction) {
        const GridSort sort{column, direction == ImGuiSortDirection_Ascending};
        m_grid.SetSort(&sort, direction == ImGuiSortDirection_None ? 0 : 1);
    }

    // true while a large sort or filter is still being worked out
    bool IsSorting() const { return m_grid.Busy(); }

    /**
     * @brief Copy selected rows to clipboard as tab-separated text
     */
    void CopySelectionToClipboard() const {
        if (!m_grid.selectionEnabled || m_grid.selection.Size == 0) return;

        const auto view = m_grid.View();
        const std::vector<Row>& rows = RowsOf(*view);

        std::string text;

        // Header row
        for (size_t c = 0; c < m_columns.size(); c++) {
            if (c > 0) text += '\t';
            text += m_columns[c].header;
        }
        text += '\n';

        // Data rows, in table data order
        for (int position = 0; position < view->rows(); ++position) {
            const int index = view->Row(position);
            const Row& row = rows[index];
            if (!m_grid.selection.Contains(SelectionIdForRow(row, static_cast<size_t>(index)))) continue;
            for (size_t c = 0; c < row.columns.size(); c++) {
                if (c > 0) text += '\t';
                text += row.columns[c];
            }
            text += '\n';
        }

        ImGui::SetClipboardText(text.c_str());
    }

private:
    static std::uint64_t SelectionIdForRow(const Row& row, size_t rowIndex) {
        return row.selectionId != 0 ? row.selectionId : static_cast<std::uint64_t>(rowIndex);
    }

    /**
     * @brief Compare two std::any values, returns -1, 0, or 1
     */
    static int CompareTypedValues(const std::any& aVal, const std::any& bVal) {
        if (!aVal.has_value() || !bVal.has_value()) {
            return 0;
        }

        // Try common types in order of likelihood
        if (auto* av = std::any_cast<int64_t>(&aVal)) {
            if (const auto* bv = std::any_cast<int64_t>(&bVal)) {
                return (*av < *bv) ? -1 : (*av > *bv) ? 1 : 0;
            }
            return 0;
        }
        if (auto* av = std::any_cast<int>(&aVal)) {
            if (const auto* bv = std::any_cast<int>(&bVal)) {
                return (*av < *bv) ? -1 : (*av > *bv) ? 1 : 0;
            }
            return 0;
        }
        if (auto* av = std::any_cast<double>(&aVal)) {
            if (const auto* bv = std::any_cast<double>(&bVal)) {
                return (*av < *bv) ? -1 : (*av > *bv) ? 1 : 0;
            }
            return 0;
        }
        if (auto* av = std::any_cast<bool>(&aVal)) {
            if (const auto* bv = std::any_cast<bool>(&bVal)) {
                return (*av < *bv) ? -1 : (*av > *bv) ? 1 : 0;
            }
            return 0;
        }
        if (auto* av = std::any_cast<std::string>(&aVal)) {
            if (const auto* bv = std::any_cast<std::string>(&bVal)) {
                return av->compare(*bv);
            }
            return 0;
        }
        if (auto* av = std::any_cast<std::string_view>(&aVal)) {
            if (const auto* bv = std::any_cast<std::string_view>(&bVal)) {
                return av->compare(*bv);
            }
            return 0;
        }

        std::cerr << "WARNING: Unknown type in typedExtractor, cannot sort.\n";
        return 0;
    }

    // last member: its worker is joined before anything it reads is destroyed
    Grid m_grid;
};

} // namespace db
