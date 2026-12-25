#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <flatbuffers/flexbuffers.h>

#include "imgui.h"
#include "grid/grid.h"

namespace db {

/**
 * Multi-producer, single-consumer mailbox for one immutable FlexBuffer frame.
 * A producer publishes bytes; the UI owns and reads the active slot until the
 * next Sync() call. Frames are dropped when all fixed slots are occupied.
 */
template <std::size_t MaxBinarySize>
class LockFreeFlexbufferMailbox {
private:
    enum class SlotState : std::uint8_t { Empty, Writing, Ready, Reading };

    struct Slot {
        std::array<std::uint8_t, MaxBinarySize> data{};
        std::size_t size = 0;
        std::uint64_t sequence = 0;
        std::atomic<SlotState> state{SlotState::Empty};
    };

public:
    static_assert(MaxBinarySize > 0, "FlexBuffer mailbox capacity must be positive");

    bool Publish(const std::uint8_t* data, std::size_t size) {
        if (data == nullptr || size == 0 || size > MaxBinarySize) {
            m_missedCount.fetch_add(1, std::memory_order_relaxed);
            return false;
        }

        std::lock_guard<std::mutex> producer(m_producerMutex); // the consumer never takes it

        Slot* target = nullptr;
        for (auto& slot : m_slots) {
            SlotState expected = SlotState::Empty;
            if (slot.state.compare_exchange_strong(expected, SlotState::Writing,
                                                   std::memory_order_acquire,
                                                   std::memory_order_relaxed)) {
                target = &slot;
                break;
            }
        }

        if (target == nullptr) {
            m_missedCount.fetch_add(1, std::memory_order_relaxed);
            return false;
        }

        std::memcpy(target->data.data(), data, size);
        target->size = size;
        target->sequence = ++m_nextSequence;
        target->state.store(SlotState::Ready, std::memory_order_release);
        return true;
    }

    bool Publish(const flexbuffers::Builder& builder) {
        const auto& buffer = builder.GetBuffer();
        return Publish(buffer.data(), buffer.size());
    }

    /** Size of the largest frame waiting for Sync(), 0 if none. Consumer only. */
    std::size_t PendingSize() const {
        std::size_t size = 0;
        for (const auto& slot : m_slots) {
            if (slot.state.load(std::memory_order_acquire) == SlotState::Ready) {
                size = std::max(size, slot.size);
            }
        }
        return size;
    }

    /** Takes the newest waiting frame. One consumer at a time. */
    bool Sync() {
        bool changed = false;
        int newest = -1;
        std::uint64_t newestSequence = 0;
        for (int i = 0; i < static_cast<int>(m_slots.size()); ++i) {
            if (m_slots[i].state.load(std::memory_order_acquire) == SlotState::Ready &&
                (newest < 0 || m_slots[i].sequence > newestSequence)) {
                newest = i;
                newestSequence = m_slots[i].sequence;
            }
        }

        if (newest >= 0) {
            changed = true;
            m_slots[newest].state.store(SlotState::Reading, std::memory_order_relaxed);
            if (m_activeIndex >= 0) {
                m_slots[m_activeIndex].state.store(SlotState::Empty, std::memory_order_release);
            }
            m_activeIndex = newest;

            for (int i = 0; i < static_cast<int>(m_slots.size()); ++i) {
                // a frame published since the scan above is newer: keep it
                if (i != newest && m_slots[i].state.load(std::memory_order_acquire) == SlotState::Ready &&
                    m_slots[i].sequence < newestSequence) {
                    m_slots[i].state.store(SlotState::Empty, std::memory_order_release);
                    m_missedCount.fetch_add(1, std::memory_order_relaxed);
                }
            }
        }

        return changed;
    }

    std::pair<const std::uint8_t*, std::size_t> ActiveFrame() const {
        if (m_activeIndex < 0) return {nullptr, 0};
        return {m_slots[m_activeIndex].data.data(), m_slots[m_activeIndex].size};
    }

    flexbuffers::Reference Root() const {
        if (m_activeIndex < 0 || m_slots[m_activeIndex].size == 0) {
            return flexbuffers::Reference();
        }
        const auto& active = m_slots[m_activeIndex];
        return flexbuffers::GetRoot(active.data.data(), active.size);
    }

    std::size_t MissedCount() const { return m_missedCount.load(std::memory_order_relaxed); }

private:
    std::array<Slot, 3> m_slots{};
    int m_activeIndex = -1;
    std::mutex m_producerMutex;
    std::uint64_t m_nextSequence = 0;
    std::atomic<std::size_t> m_missedCount{0};
};

/**
 * Dynamic FlexBuffer table widget.
 *
 * Expected payload shape:
 * {
 *   "rows": [
 *     {"id": 1, "symbol": "AAPL", "price": 180.25}
 *   ]
 * }
 *
 * Columns are configured by map key, so the producer can add fields without
 * changing the C++ row type. A frame is decoded once, when Sync() picks it up: small
 * ones before Sync() returns, large ones on a worker, so the rows appear a little later.
 */
template <std::size_t MaxBinarySize>
class FlexbufferTableWidget {
public:
    struct Column {
        std::string key;
        std::string header;
        float width = 0.0f;
    };

    struct Row {
        std::vector<std::string> columns;
        std::vector<std::optional<long double>> numbers; // set for numeric and bool cells
        std::uint64_t selectionId = 0;
        std::vector<bool> nulls; // missing from the row, or null
    };

    using Mailbox = LockFreeFlexbufferMailbox<MaxBinarySize>;

    // larger frames are decoded off the UI thread (about 2 ms of work at this size)
    static constexpr std::size_t kInlineDecodeBytes = 256 * 1024;

    FlexbufferTableWidget() {
        static int counter = 0;
        m_tableId = "FlexbufferTable##" + std::to_string(counter++);
        m_grid.flags = ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollX |
                       ImGuiTableFlags_ScrollY | ImGuiTableFlags_Sortable | ImGuiTableFlags_SortTristate |
                       ImGuiTableFlags_Resizable | ImGuiTableFlags_SizingFixedFit;
        m_grid.hooks.status = [this] {
            if (MissedCount() > 0) {
                ImGui::SameLine();
                ImGui::TextDisabled("(%zu binary frames dropped)", MissedCount());
            }
        };
    }

    Mailbox& MailboxRef
() { return m_mailbox; }

    // set the columns up before frames arrive
    void AddColumn(std::string key, std::string header, float width = 0.0f) {
        m_grid.columns.push_back({header, width, ImGuiTableColumnFlags_None});
        m_columns.push_back(Column{std::move(key), std::move(header), width});
    }

    bool Publish(const std::uint8_t* data, std::size_t size) { return m_mailbox.Publish(data, size); }
    bool Publish(const flexbuffers::Builder& builder) { return m_mailbox.Publish(builder); }

    void EnableFilter(bool enable = true) { m_grid.filterEnabled = enable; }
    void EnableSelection(bool enable = true) { m_grid.selectionEnabled = enable; }
    // a frozen column of row numbers; click one to select its row
    void ShowRowNumbers(bool show = true) { m_grid.rowNumbers = show; }
    // cells and ranges with spreadsheet keys and copy, instead of whole rows
    void EnableCellSelection(bool enable = true) { m_grid.selectionEnabled = m_grid.cellSelection = enable; }
    // light up cells that new data changes. rows need an id that stays with them
    void FlashChanges(bool on = true) { m_grid.flashChanges = on; }
    const GridSelection& GetSelection() const { return m_grid.selection; }
    GridSelection& GetSelection() { return m_grid.selection; }

    /** Call once per UI frame. */
    void Sync() {
        {
            std::unique_lock<std::mutex> consumer(m_consumerMutex, std::try_to_lock);
            if (!consumer.owns_lock()) {
                return; // the worker is decoding; a newer frame is picked up after it
            }
            const std::size_t pending = m_mailbox.PendingSize();
            if (pending == 0) {
                return;
            }
            if (pending <= kInlineDecodeBytes) {
                Decode();
                return;
            }
        }
        m_decoder.Request([this] {
            std::lock_guard<std::mutex> consumer(m_consumerMutex);
            Decode();
        });
    }

    // true while a large frame, sort or filter is still being worked on
    bool IsBusy() const { return m_decoder.Busy() || m_grid.Busy(); }

private:
    // call with m_consumerMutex held
    void Decode() {
        if (!m_mailbox.Sync()) {
            return;
        }
        // payloads come off the network: nothing is read before it verifies (the
        // reuse tracker keeps shared offsets from making that exponential)
        const auto [data, size] = m_mailbox.ActiveFrame();
        std::vector<std::uint8_t> reuse;
        if (!flexbuffers::VerifyBuffer(data, size, &reuse)) {
            m_invalidCount.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        const auto root = m_mailbox.Root();
        if (!root.IsMap()) {
            return;
        }

        const auto rowsRef = root.AsMap()["rows"];
        if (!rowsRef.IsVector()) {
            m_grid.SetSource(std::make_shared<const RowsSource>(std::vector<Row>{}));
            return;
        }

        std::vector<Row> decoded;
        const auto rows = rowsRef.AsVector();
        decoded.reserve(rows.size());
        for (std::size_t rowIndex = 0; rowIndex < rows.size(); ++rowIndex) {
            const auto rowRef = rows[rowIndex];
            if (!rowRef.IsMap()) {
                continue;
            }

            const auto map = rowRef.AsMap();
            Row row;
            row.columns.reserve(m_columns.size());
            for (const auto& column : m_columns) {
                const auto value = map[column.key.c_str()];
                row.columns.push_back(ScalarToString(value));
                row.nulls.push_back(value.IsNull());
                row.numbers.push_back(ScalarToNumber(value));
            }
            row.selectionId = SelectionId(map["id"], rowIndex);
            decoded.push_back(std::move(row));
        }

        m_grid.SetSource(std::make_shared<const RowsSource>(std::move(decoded)));
    }

public:
    std::size_t GetRowCount() const { return static_cast<std::size_t>(m_grid.View()->rows()); }
    std::size_t MissedCount() const {
        return m_mailbox.MissedCount() + m_invalidCount.load(std::memory_order_relaxed);
    }
    // row is a display position: sorting changes which row that is
    std::string GetCell(std::size_t row, std::size_t column) const {
        const auto view = m_grid.View();
        if (row >= static_cast<std::size_t>(view->rows())) {
            throw std::out_of_range("FlexbufferTableWidget::GetCell");
        }
        const auto& source = static_cast<const RowsSource&>(*view->source);
        return source.rows[view->Row(static_cast<int>(row))].columns.at(column);
    }

    void Render() { m_grid.Render(m_tableId.c_str()); }

private:
    // one decoded frame, in arrival order
    class RowsSource final : public GridSource {
    public:
        explicit RowsSource(std::vector<Row>&& data) : rows(std::move(data)) {}

        const std::vector<Row> rows;

        int RowCount() const override { return static_cast<int>(rows.size()); }
        std::uint64_t RowId(int row) const override { return rows[row].selectionId; }

        std::string_view Text(int row, int col, std::string&) const override {
            const auto& cells = rows[row].columns;
            return col < static_cast<int>(cells.size()) ? std::string_view(cells[col]) : std::string_view();
        }

        bool IsNull(int row, int col) const override {
            const auto& nulls = rows[row].nulls;
            return col < static_cast<int>(nulls.size()) && nulls[col];
        }

        bool Matches(int row, std::string_view filter) const override {

            for (const auto& cell : rows[row].columns) {
                if (cell.find(filter) != std::string::npos) return true;
            }
            return false;
        }

        // numbers first and by value, then text, then NULL; descending reverses the whole order
        std::function<bool(int, int)> Less(const GridSort* sorts, int count) const override {
            if (count <= 0 || rows.empty()) return {};
            std::vector<GridSort> specs(sorts, sorts + count);
            for (const auto& spec : specs) {
                if (spec.column < 0 || spec.column >= static_cast<int>(rows.front().columns.size())) return {};
            }
            return [this, specs](int left, int right) {
                for (const auto& spec : specs) {
                    const Row& lhs = rows[spec.ascending ? left : right];
                    const Row& rhs = rows[spec.ascending ? right : left];
                    const auto column = static_cast<std::size_t>(spec.column);
                    const bool an = lhs.nulls[column], bn = rhs.nulls[column];
                    if (an || bn) {
                        if (an != bn) return bn;
                        continue;
                    }
                    const auto& a = lhs.numbers[column];
                    const auto& b = rhs.numbers[column];
                    if (a && b) {
                        if (*a != *b) return *a < *b;
                    } else if (a || b) {
                        return a.has_value();
                    } else if (const int order = lhs.columns[column].compare(rhs.columns[column])) {
                        return order < 0;
                    }
                }
                return false;
            };
        }
    };

    static std::string ScalarToString
(const flexbuffers::Reference& value) {
        if (value.IsString()) return value.AsString().str();
        if (value.IsBool()) return value.AsBool() ? "Yes" : "No";
        if (value.IsInt()) return std::to_string(value.AsInt64());
        if (value.IsUInt()) return std::to_string(value.AsUInt64());
        if (value.IsFloat()) return std::to_string(value.AsDouble());
        return {};
    }

    static std::uint64_t SelectionId(const flexbuffers::Reference& value, std::size_t fallback) {
        if (value.IsInt()) return static_cast<std::uint64_t>(value.AsInt64());
        if (value.IsUInt()) return static_cast<std::uint64_t>(value.AsUInt64());
        if (value.IsString()) return HashSelectionString(value.AsString());
        return static_cast<std::uint64_t>(fallback + 1);
    }

    static std::uint64_t HashSelectionString(const flexbuffers::String& value) {
        std::uint64_t hash = 14695981039346656037ull;
        for (const char* p = value.c_str(); *p != '\0'; ++p) {
            hash ^= static_cast<std::uint8_t>(*p);
            hash *= 1099511628211ull;
        }
        return hash == 0 ? 1u : hash;
    }

    static std::optional<long double> ScalarToNumber(const flexbuffers::Reference& value) {
        if (value.IsBool()) return value.AsBool() ? 1.0L : 0.0L;
        if (value.IsInt()) return static_cast<long double>(value.AsInt64());
        if (value.IsUInt()) return static_cast<long double>(value.AsUInt64());
        if (value.IsFloat()) {
            const double number = value.AsDouble();
            if (number == number) return number; // NaN would break the ordering
        }
        return std::nullopt;
    }

    Mailbox m_mailbox;
    std::mutex m_consumerMutex; // one reader of the mailbox at a time
    std::atomic<std::size_t> m_invalidCount{0}; // frames that failed verification
    std::vector<Column> m_columns;
    std::string m_tableId;
    Grid m_grid;
    // last member: its worker is joined before the grid and mailbox it uses
    Resorter m_decoder;
};

} // namespace db

