#pragma once

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "imgui.h"
#include "imgui_internal.h"

#include "../sorted_rows.h"
#include "grid_source.h"

namespace db {

struct GridColumn {
    std::string header;
    float width = 0.0f; // 0 = auto
    ImGuiTableColumnFlags flags = ImGuiTableColumnFlags_None;
};

// what a grid shows: a source, the order of its rows, and which of them pass the filter.
// immutable once published
struct GridView {
    std::shared_ptr<const GridSource> source;
    std::shared_ptr<const std::vector<int>> order; // position -> source row; null: as is
    std::shared_ptr<const std::vector<int>> shown; // display index -> position; null: all
    std::string filter;
    std::uint64_t sortGeneration = 0;

    int rows() const { return source ? source->RowCount() : 0; }
    int size() const { return shown ? static_cast<int>(shown->size()) : rows(); }
    int Position(int displayIndex) const { return shown ? (*shown)[displayIndex] : displayIndex; }
    int Row(int position) const { return order ? (*order)[position] : position; }
};

/**
 * @brief Draws a GridSource and handles its input.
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
    };

    std::vector<GridColumn> columns;
    Hooks hooks;
    ImGuiTableFlags flags = ImGuiTableFlags_None;
    bool filterEnabled = false;
    bool selectionEnabled = false;
    int frozenColumns = 0;
    int frozenRows = 1;
    int scrollToRow = -1; // display index, on the next Render()
    ImGuiSelectionBasicStorage selection;

    // new rows, shown sorted and filtered as currently asked. any thread; the view is
    // built here, so call it off the UI thread for large data
    void SetSource(std::shared_ptr<const GridSource> source) {
        std::lock_guard<std::mutex> build(m_buildMutex);
        {
            std::lock_guard<std::mutex> lock(m_stateMutex);
            m_source = std::move(source);
        }
        Build();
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

    // true while the worker is building a view
    bool Busy() const { return m_worker.Busy(); }

    void Render(const char* tableId) {
        if (filterEnabled) {
            ImGui::PushID(tableId); // several grids can share a window
            ImGui::InputText("Filter", m_filterBuffer, sizeof(m_filterBuffer));
            ImGui::SameLine();
            if (ImGui::Button("Clear")) {
                m_filterBuffer[0] = '\0';
            }
            ImGui::PopID();
        }
        if (StoreFilter(filterEnabled ? std::string_view(m_filterBuffer) : std::string_view())) {
            RequestBuild();
        }

        const std::shared_ptr<const GridView> view = View();
        const int size = view->size();

        if (selectionEnabled && selection.Size > 0) {
            ImGui::Text("%d rows (%d selected)", size, selection.Size);
        } else {
            ImGui::Text("%d rows", size);
        }

        if (hooks.status) {
            hooks.status();
        }

        const int columnCount = std::min(static_cast<int>(columns.size()), kMaxColumns);
        if (columnCount < static_cast<int>(columns.size())) {
            ImGui::SameLine();
            ImGui::TextDisabled("(first %d of %d columns)", columnCount, static_cast<int>(columns.size()));
        }
        // the footer is drawn under the scrolling area, so it stays put
        const bool footer = hooks.footer && view->source;
        const float footerHeight =
            footer ? ImGui::GetTextLineHeight() + ImGui::GetStyle().CellPadding.y * 2 : 0.0f;
        if (columnCount == 0 ||
            !ImGui::BeginTable(tableId, columnCount, flags, ImVec2(0.0f, footer ? -footerHeight : 0.0f))) {
            return;
        }

        for (int col = 0; col < columnCount; ++col) {
            ImGui::TableSetupColumn(columns[col].header.c_str(), columns[col].flags, columns[col].width);
        }
        ImGui::TableSetupScrollFreeze(frozenColumns, frozenRows);
        ImGui::TableHeadersRow();
        ReadSortClicks();

        ImGuiMultiSelectIO* multiSelect = nullptr;
        if (selectionEnabled) {
            selection.UserData = const_cast<GridView*>(view.get());
            selection.AdapterIndexToStorageId = [](ImGuiSelectionBasicStorage* self, int idx) {
                const auto* v = static_cast<const GridView*>(self->UserData);
                return static_cast<ImGuiID>(v->source->RowId(v->Row(v->Position(idx))));
            };
            multiSelect = ImGui::BeginMultiSelect(ImGuiMultiSelectFlags_ClearOnEscape |
                                                      ImGuiMultiSelectFlags_ClearOnClickVoid |
                                                      ImGuiMultiSelectFlags_BoxSelect1d,
                                                  selection.Size, size);
            // sorting and filtering move rows, so the shift-click anchor index means nothing
            if (view->sortGeneration != m_drawnSortGeneration || view->filter != m_drawnFilter) {
                multiSelect->RangeSrcReset = true;
                m_drawnSortGeneration = view->sortGeneration;
                m_drawnFilter = view->filter;
            }
            selection.ApplyRequests(multiSelect);
        }

        ImGuiListClipper clipper;
        clipper.Begin(size);
        // the shift-click anchor has to stay submitted when scrolled out of view
        if (multiSelect && multiSelect->RangeSrcItem >= 0 && multiSelect->RangeSrcItem < size) {
            clipper.IncludeItemByIndex(static_cast<int>(multiSelect->RangeSrcItem));
        }
        if (scrollToRow >= 0 && scrollToRow < size) {
            clipper.IncludeItemsByIndex(scrollToRow, scrollToRow + 1);
            ImGui::SetScrollY(scrollToRow * ImGui::GetTextLineHeightWithSpacing());
            scrollToRow = -1;
        }
        while (clipper.Step()) {
            for (int idx = clipper.DisplayStart; idx < clipper.DisplayEnd; ++idx) {
                RenderRow(*view, idx, columnCount);
            }
        }

        if (multiSelect) {
            multiSelect = ImGui::EndMultiSelect();
            selection.ApplyRequests(multiSelect);
        }
        std::vector<FooterCell> cells;
        ImRect bounds;
        if (footer) {
            const ImGuiTable* table = ImGui::GetCurrentTable();
            bounds = table->OuterRect;
            for (int col = 0; col < columnCount; ++col) {
                const ImGuiTableColumn& column = table->Columns[col];
                if (column.IsEnabled) {
                    cells.push_back({col, column.WorkMinX, column.ClipRect.Min.x, column.ClipRect.Max.x});
                }
            }
        }
        ImGui::EndTable();
        if (footer) {
            DrawFooter(*view->source, cells, bounds, footerHeight);
        }
    }

private:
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
        draw->AddRectFilled(min, max, IM_COL32(40, 60, 90, 255));
        for (const FooterCell& cell : cells) {
            const std::string_view text = hooks.footer(source, cell.column);
            draw->PushClipRect({cell.clipMin, min.y}, {cell.clipMax, max.y}, true);
            draw->AddText({cell.textX, min.y + ImGui::GetStyle().CellPadding.y},
                          IM_COL32(255, 255, 153, 255), text.data(), text.data() + text.size());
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
        if (hooks.rowColor) {
            if (const ImU32 color = hooks.rowColor(source, row, position)) {
                ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg1, color);
            }
        }

        bool needSelectable = selectionEnabled;
        for (int col = 0; col < columnCount; ++col) {
            // columns scrolled out of view or hidden cost nothing
            if (!ImGui::TableSetColumnIndex(col)) {
                continue;
            }
            if (hooks.cellColor) {
                if (const ImU32 color = hooks.cellColor(source, row, position, col)) {
                    ImGui::TableSetBgColor(ImGuiTableBgTarget_CellBg, color);
                }
            }
            if (needSelectable) { // in the first cell on screen; it spans the row
                needSelectable = false;
                RowSelectable(view, idx, row, position);
                ImGui::SameLine(0.0f, 0.0f);
            }
            if (!hooks.drawCell || !hooks.drawCell(source, row, col)) {
                const std::string_view text = source.Text(row, col, m_scratch);
                ImGui::TextUnformatted(text.data(), text.data() + text.size());
            }
        }

        if (!selectionEnabled) {
            RowMenu(source, idx, row, position);
        }
    }

    void RowSelectable(const GridView& view, int idx, int row, int position) {
        ImGui::SetNextItemSelectionUserData(idx);
        const bool selected = selection.Contains(static_cast<ImGuiID>(view.source->RowId(row)));
        char label[32];
        std::snprintf(label, sizeof(label), "##row%d", idx);
        ImGui::Selectable(label, selected,
                          ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap);
        RowMenu(*view.source, idx, row, position);
    }

    void RowMenu(const GridSource& source, int idx, int row, int position) {
        if (!hooks.rowMenu) {
            return;
        }
        char id[32];
        std::snprintf(id, sizeof(id), "ctx##%d", idx);
        if (ImGui::BeginPopupContextItem(id)) {
            hooks.rowMenu(source, row, position);
            ImGui::EndPopup();
        }
    }

    void ReadSortClicks() {
        ImGuiTableSortSpecs* specs = ImGui::TableGetSortSpecs();
        if (!specs || !specs->SpecsDirty) {
            return;
        }
        GridSort sorts[kMaxSorts];
        const int count = std::min(specs->SpecsCount, kMaxSorts);
        for (int i = 0; i < count; ++i) {
            sorts[i] = {specs->Specs[i].ColumnIndex,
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
        return true;
    }

    // small tables at once; large ones, or a build already running, go to the worker
    void RequestBuild() {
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

    // call with m_buildMutex held, so an older view cannot land last
    void Build() {
        auto next = std::make_shared<GridView>();
        std::vector<GridSort> sorts;
        {
            std::lock_guard<std::mutex> lock(m_stateMutex);
            next->source = m_source;
            next->filter = m_filter;
            next->sortGeneration = m_sortGeneration;
            sorts = m_sorts;
        }
        const std::shared_ptr<const GridView> previous = View();
        const bool sameOrder =
            previous->source == next->source && previous->sortGeneration == next->sortGeneration;

        if (sameOrder) {
            next->order = previous->order;
        } else if (next->source && !sorts.empty()) {
            Guarded([&] {
                if (auto less = next->source->Less(sorts.data(), static_cast<int>(sorts.size()))) {
                    next->order = std::make_shared<const std::vector<int>>(
                        SortedOrder(next->rows(), less));
                }
            });
        }

        if (next->source && !next->filter.empty()) {
            if (sameOrder && previous->filter == next->filter) {
                next->shown = previous->shown;
            } else {
                Guarded([&] {
                    auto shown = std::make_shared<std::vector<int>>();
                    const int rows = next->rows();
                    for (int position = 0; position < rows; ++position) {
                        if (next->source->Matches(next->Row(position), next->filter)) {
                            shown->push_back(position);
                        }
                    }
                    next->shown = std::move(shown);
                });
            }
        }

        std::shared_ptr<const GridView> published = std::move(next);
        std::lock_guard<std::mutex> lock(m_viewMutex);
        m_view.swap(published);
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
    std::vector<GridSort> m_sorts;
    std::uint64_t m_sortGeneration = 0;

    std::mutex m_buildMutex; // one build at a time
    mutable std::mutex m_viewMutex;
    std::shared_ptr<const GridView> m_view = std::make_shared<const GridView>();

    // UI thread only
    char m_filterBuffer[256] = "";
    std::string m_scratch;
    std::uint64_t m_drawnSortGeneration = 0;
    std::string m_drawnFilter;
    bool m_headerHasSort = false;

    // last member: its thread is joined before anything it reads is destroyed
    Resorter m_worker;
};

} // namespace db
