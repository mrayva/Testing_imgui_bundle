#pragma once

#include <vector>
#include <string>
#include <atomic>
#include <functional>
#include <algorithm>
#include <set>
#include <sstream>
#include <iomanip>
#include <cstring>
#include <memory>
#include <mutex>
#include <type_traits>
#include "imgui.h"
#include <array>
#include <unordered_map>
#include "grid/grid.h"

namespace db {

/**
 * @brief C++20 concept for collections compatible with ReactiveListWidget
 *
 * Any collection exposing these types and methods can be used:
 *   - elem1_type, elem2_type, total1_type, total2_type, id_type
 *   - size(), total1(), total2(), begin(), end()
 */
template <typename C>
concept ReactiveCollection = requires(const C& c) {
    typename C::elem1_type;
    typename C::elem2_type;
    typename C::total1_type;
    typename C::total2_type;
    typename C::id_type;
    { c.size() } -> std::convertible_to<std::size_t>;
    { c.total1() } -> std::convertible_to<typename C::total1_type>;
    { c.total2() } -> std::convertible_to<typename C::total2_type>;
    { c.begin() };
    { c.end() };
};

/**
 * @brief Reactive list widget for ImGui — typed, snapshot rendering
 *
 * Displays a ReactiveTwoFieldCollection as a 3-column table (ID, Elem1, Elem2)
 * with a totals footer row. Uses compile-time typed columns instead of type-erased
 * std::any, drawn by the shared Grid. Rows are formatted when they are first shown or
 * filtered, so formatters must be safe to call from several threads.
 *
 * @tparam CollectionT A type satisfying the ReactiveCollection concept
 *
 * Features:
 * - Render holds a lock only long enough to take the current snapshot
 * - Compile-time typed sorting (no std::any)
 * - Multi-column sort with tristate (Shift+click)
 * - ImGuiListClipper for virtualized large lists
 * - Frozen header row
 * - Row selection (ImGui MultiSelect API)
 * - Per-row and per-cell background color callbacks
 * - Right-click context menu callback
 * - Filter/search bar
 * - Scroll-to-row support
 * - Copy selection to clipboard
 * - Totals row pinned under the table
 * - Customizable column headers, widths, and string formatters
 */
template <typename CollectionT>
    requires ReactiveCollection<CollectionT>
class ReactiveListWidget {
public:
    using id_type    = typename CollectionT::id_type;
    using elem1_type = typename CollectionT::elem1_type;
    using elem2_type = typename CollectionT::elem2_type;
    using total1_type = typename CollectionT::total1_type;
    using total2_type = typename CollectionT::total2_type;

    struct SnapshotRow {
        id_type    id;
        elem1_type elem1;
        elem2_type elem2;
        std::string idStr;
        std::string elem1Str;
        std::string elem2Str;
    };

    struct SnapshotTotals {
        total1_type total1{};
        total2_type total2{};
        std::string total1Str;
        std::string total2Str;
        std::size_t count = 0;
    };

    using RowColorCallback  = std::function<ImU32(const SnapshotRow& row, int rowIndex)>;
    using CellColorCallback = std::function<ImU32(const SnapshotRow& row, int rowIndex, int colIndex)>;
    using ContextMenuCallback = std::function<void(const SnapshotRow& row, int rowIndex)>;

    struct SortSpec {
        int columnIndex = -1;
        int direction   = ImGuiSortDirection_None;
    };

    ReactiveListWidget() {
        static int s_counter = 0;
        m_tableId = "ReactiveList##" + std::to_string(s_counter++);
        m_grid.flags = ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY |
                       ImGuiTableFlags_Sortable | ImGuiTableFlags_Resizable | ImGuiTableFlags_Reorderable |
                       ImGuiTableFlags_Hideable | ImGuiTableFlags_SortMulti | ImGuiTableFlags_SortTristate |
                       ImGuiTableFlags_SizingFixedFit;
        for (int c = 0; c < 3; ++c) {
            m_grid.columns.push_back({m_headers[c], m_widths[c], ImGuiTableColumnFlags_None});
        }
        m_grid.hooks.footer = [](const GridSource& source, int col) -> std::string_view {
            const SnapshotTotals& totals = static_cast<const RowsSource&>(source).totals;
            return col == 0 ? std::string_view("TOTALS")
                   : std::string_view(col == 1 ? totals.total1Str : totals.total2Str);
        };
    }

    // ---- Column configuration ----

    void SetColumnHeaders(const std::string& idHeader, const std::string& elem1Header,
                          const std::string& elem2Header) {
        m_headers[0] = idHeader;
        m_headers[1] = elem1Header;
        m_headers[2] = elem2Header;
        for (int c = 0; c < 3; ++c) m_grid.columns[c].header = m_headers[c];
    }

    void SetColumnWidths(float idWidth, float elem1Width, float elem2Width) {
        m_widths[0] = idWidth;
        m_widths[1] = elem1Width;
        m_widths[2] = elem2Width;
        for (int c = 0; c < 3; ++c) m_grid.columns[c].width = m_widths[c];
    }

    // ---- String formatters ----


    void SetIdFormatter(std::function<std::string(id_type)> fn) { m_idFmt = std::move(fn); }
    void SetElem1Formatter(std::function<std::string(elem1_type)> fn) { m_elem1Fmt = std::move(fn); }
    void SetElem2Formatter(std::function<std::string(elem2_type)> fn) { m_elem2Fmt = std::move(fn); }
    void SetTotal1Formatter(std::function<std::string(total1_type)> fn) { m_total1Fmt = std::move(fn); }
    void SetTotal2Formatter(std::function<std::string(total2_type)> fn) { m_total2Fmt = std::move(fn); }

    // ---- Feature toggles ----

    void EnableFilter(bool enable = true)    { m_grid.filterEnabled = enable; }
    void EnableSelection(bool enable = true) { m_grid.selectionEnabled = enable; }
    // a frozen column of row numbers; click one to select its row
    void ShowRowNumbers(bool show = true) { m_grid.rowNumbers = show; }
    // cells and ranges with spreadsheet keys and copy, instead of whole rows
    void EnableCellSelection(bool enable = true) { m_grid.selectionEnabled = m_grid.cellSelection = enable; }
    void SetTableFlags(ImGuiTableFlags flags) { m_grid.flags = flags; }

    void SetScrollFreeze(int cols, int rows) {
        m_grid.frozenColumns = cols;
        m_grid.frozenRows = rows;
    }

    // re-sorts the rows on screen; also applies to every later Refresh()
    void SetSort(int columnIndex, ImGuiSortDirection direction) {
        const GridSort sort{columnIndex, direction == ImGuiSortDirection_Ascending};
        m_grid.SetSort(&sort, direction == ImGuiSortDirection_None ? 0 : 1);
    }

    // true while a large sort or filter is still being worked out
    bool IsSorting() const { return m_grid.Busy(); }

    // ---- Callbacks ----

    void SetRowColorCallback(RowColorCallback cb) {
        m_grid.hooks.rowColor = nullptr;
        if (cb) {
            m_grid.hooks.rowColor = [this, cb](const GridSource& source, int row, int position) {
                return cb(RowFor(source, row), position);
            };
        }
    }
    void SetCellColorCallback(CellColorCallback cb) {
        m_grid.hooks.cellColor = nullptr;
        if (cb) {
            m_grid.hooks.cellColor = [this, cb](const GridSource& source, int row, int position, int col) {
                return cb(RowFor(source, row), position, col);
            };
        }
    }
    void SetContextMenuCallback(ContextMenuCallback cb) {
        m_grid.hooks.rowMenu = nullptr;
        if (cb) {
            m_grid.hooks.rowMenu = [this, cb](const GridSource& source, int row, int position) {
                cb(RowFor(source, row), position);
            };
        }
    }

    // ---- Scroll / selection ----

    void ScrollToRow(int rowIndex) { m_grid.scrollToRow = rowIndex; }
    const GridSelection& GetSelection() const { return m_grid.selection; }
    GridSelection& GetSelection() { return m_grid.selection; }
    void ClearSelection() { m_grid.selection.Clear(); }

    std::vector<int> GetSelectedIndices() const {
        std::vector<int> result;
        if (m_grid.selection.Size == 0) {
            return result;
        }
        const auto view = m_grid.View();
        // one pass over the rows: searching them once per selected id is quadratic
        for (int position = 0; position < view->rows(); ++position) {
            if (m_grid.selection.Contains(static_cast<std::uint64_t>(view->source->RowId(view->Row(position))))) {
                result.push_back(position);
            }
        }
        return result;
    }

    // ---- Data flow ----


    /**
     * @brief Snapshot the collection and publish it.
     * Call from a background thread or before Render().
     */
    void Refresh(const CollectionT& collection) {
        std::lock_guard<std::mutex> writer(m_writeMutex);
        std::vector<Values> rows;
        SnapshotTotals totals;

        {
        // writers of a collection that offers a read lock wait until the copy is done
        [[maybe_unused]] auto guard = [&] {
            if constexpr (requires { collection.read_lock(); }) {
                return collection.read_lock();
            } else {
                return 0;
            }
        }();

        rows.reserve(collection.size());
        for (auto it = collection.begin(); it != collection.end(); ++it) {
            rows.push_back({it->first, it->second.lastElem1, it->second.lastElem2});
        }

        totals.total1 = collection.total1();
        totals.total2 = collection.total2();
        totals.count  = collection.size();
        }
        totals.total1Str = FormatTotal1(totals.total1);
        totals.total2Str = FormatTotal2(totals.total2);

        m_grid.SetSource(std::make_shared<const RowsSource>(*this, std::move(rows), std::move(totals)));
    }

    /**
     * @brief Render the table. Call every frame from the GUI thread.
     * Draws the view current when the frame starts.
     */
    void Render() { m_grid.Render(m_tableId.c_str()); }

    // ---- Utility ----

    void CopySelectionToClipboard() const {
        if (!m_grid.selectionEnabled || m_grid.selection.Size == 0) return;

        const auto view = m_grid.View();

        std::string text;
        text += m_headers[0] + '\t' + m_headers[1] + '\t' + m_headers[2] + '\n';

        for (int position = 0; position < view->rows(); ++position) {
            const int row = view->Row(position);
            if (!m_grid.selection.Contains(static_cast<std::uint64_t>(view->source->RowId(row)))) continue;
            const Values& values = static_cast<const RowsSource&>(*view->source).rows[row];
            text += FormatId(values.id) + '\t' + FormatElem1(values.elem1) + '\t' +
                    FormatElem2(values.elem2) + '\n';
        }

        ImGui::SetClipboardText(text.c_str());
    }

    size_t GetRowCount() const { return static_cast<size_t>(m_grid.View()->rows()); }

private:
    // ---- Formatting helpers ----

    std::string FormatId(id_type v) const {
        if (m_idFmt) return m_idFmt(v);
        return DefaultFormat(v);
    }
    std::string FormatElem1(elem1_type v) const {
        if (m_elem1Fmt) return m_elem1Fmt(v);
        return DefaultFormat(v);
    }
    std::string FormatElem2(elem2_type v) const {
        if (m_elem2Fmt) return m_elem2Fmt(v);
        return DefaultFormat(v);
    }
    std::string FormatTotal1(total1_type v) const {
        if (m_total1Fmt) return m_total1Fmt(v);
        return DefaultFormat(v);
    }
    std::string FormatTotal2(total2_type v) const {
        if (m_total2Fmt) return m_total2Fmt(v);
        return DefaultFormat(v);
    }

    template <typename T>
    static std::string DefaultFormat(T v) {
        if constexpr (std::is_floating_point_v<T>) {
            std::ostringstream oss;
            oss << std::fixed << std::setprecision(2) << v;
            return oss.str();
        } else if constexpr (std::is_integral_v<T>) {
            return std::to_string(v);
        } else {
            std::ostringstream oss;
            oss << v;
            return oss.str();
        }
    }

    // ---- Rows ----

    struct Values {
        id_type    id;
        elem1_type elem1;
        elem2_type elem2;
    };
    using Cells = std::array<std::string, 3>;

    Cells Format(const Values& v) const {
        return {FormatId(v.id), FormatElem1(v.elem1), FormatElem2(v.elem2)};
    }

    // one Refresh(): the typed values, in collection order
    class RowsSource final : public GridSource {
    public:
        RowsSource(const ReactiveListWidget& owner, std::vector<Values>&& data, SnapshotTotals&& sums)
            : rows(std::move(data)), totals(std::move(sums)), m_owner(owner) {}

        const std::vector<Values> rows;
        const SnapshotTotals totals;

        int RowCount() const override { return static_cast<int>(rows.size()); }
        std::uint64_t RowId(int row) const override { return static_cast<std::uint64_t>(rows[row].id); }

        // only rows that reach the screen are formatted, and kept while they stay around
        const Cells& Shown(int row) const {
            if (m_shown.size() > 512) m_shown.clear();
            auto [it, added] = m_shown.try_emplace(row);
            if (added) it->second = m_owner.Format(rows[row]);
            return it->second;
        }

        std::string_view Text(int row, int col, std::string& scratch) const override {
            scratch = Shown(row)[col];
            return scratch;
        }

        // formats the one column, so it is safe off the UI thread
        std::string_view Value(int row, int col, std::string& scratch) const override {
            const Values& v = rows[row];
            switch (col) {
                case 0: scratch = m_owner.FormatId(v.id); break;
                case 1: scratch = m_owner.FormatElem1(v.elem1); break;
                case 2: scratch = m_owner.FormatElem2(v.elem2); break;
                default: scratch.clear(); break;
            }
            return scratch;
        }

        // the first filter over these rows formats them all, on the thread building the view
        bool Matches(int row, std::string_view filter) const override {
            std::call_once(m_formatOnce, [this] {
                m_text.reserve(rows.size());
                for (const Values& v : rows) m_text.push_back(m_owner.Format(v));
            });
            for (const std::string& cell : m_text[row]) {
                if (cell.find(filter) != std::string::npos) return true;
            }
            return false;
        }

        std::function<bool(int, int)> Less(const GridSort* sorts, int count) const override {
            std::vector<GridSort> specs(sorts, sorts + count);
            return [this, specs](int left, int right) {
                const Values& a = rows[left];
                const Values& b = rows[right];
                for (const auto& spec : specs) {
                    int cmp = 0;
                    switch (spec.column) {
                        case 0: cmp = CompareValues(a.id, b.id); break;
                        case 1: cmp = CompareValues(a.elem1, b.elem1); break;
                        case 2: cmp = CompareValues(a.elem2, b.elem2); break;
                        default: break;
                    }
                    if (cmp != 0) return spec.ascending ? cmp < 0 : cmp > 0;
                }
                return false;
            };
        }

    private:
        const ReactiveListWidget& m_owner; // formatters; outlives the source
        mutable std::unordered_map<int, Cells> m_shown; // UI thread only
        mutable std::once_flag m_formatOnce;
        mutable std::vector<Cells> m_text; // for filtering
    };

    // what the callbacks are given
    SnapshotRow RowFor(const GridSource& source, int row) const {
        const auto& rows = static_cast<const RowsSource&>(source);
        const Values& v = rows.rows[row];
        const Cells& cells = rows.Shown(row);
        return {v.id, v.elem1, v.elem2, cells[0], cells[1], cells[2]};
    }

    template <typename T>
    static int CompareValues(const T& a, const T& b) {
        if constexpr (requires { a < b; }) {
            if (a < b) return -1;
            if (b < a) return 1;
            return 0;
        } else {
            return 0;
        }
    }

    // ---- Members ----

    std::mutex m_writeMutex; // one Refresh() at a time, so an older result cannot land last

    // Table config
    std::string m_tableId;
    std::string m_headers[3] = {"ID", "Elem1", "Elem2"};
    float       m_widths[3]  = {80.0f, 150.0f, 150.0f};

    // Formatters
    std::function<std::string(id_type)>    m_idFmt;
    std::function<std::string(elem1_type)> m_elem1Fmt;
    std::function<std::string(elem2_type)> m_elem2Fmt;
    std::function<std::string(total1_type)> m_total1Fmt;
    std::function<std::string(total2_type)> m_total2Fmt;

    // last member: its worker is joined before anything it reads is destroyed
    Grid m_grid;
};

} // namespace db

