#pragma once

#include "grid_source.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace db {

// a value the user changed, and what it was when they first did
struct CellChange {
    std::uint64_t rowId = 0;
    int column = -1;
    std::string value;
    bool null = false;
    std::string was; // if the data says otherwise by now, someone else changed it too
    bool wasNull = false;
};

// everything waiting to be saved
struct GridChangeSet {
    std::vector<CellChange> edits;                             // of rows that stay
    std::vector<std::vector<std::optional<std::string>>> added; // by column; unset: nothing given
    std::vector<std::uint64_t> removed;
};

/**
 * @brief Changes not yet saved, with undo and redo.
 *
 * Keyed by row id, so they stay with their rows through sorting, filtering, paging and
 * new data. What the user does at once (a paste, a delete) is one step. UI thread only.
 */
class ChangeLog {
public:
    using Values = std::vector<std::optional<std::string>>;
    static constexpr std::uint64_t kNewRow = std::uint64_t(1) << 63; // ids of added rows
    static constexpr std::size_t kSteps = 100;

    static bool IsNew(std::uint64_t id) { return (id & kNewRow) != 0; }

    bool Empty() const { return m_cells.empty() && m_added.empty() && m_removed.empty(); }
    // cells changed, rows added and rows removed
    std::size_t Count() const {
        std::size_t cells = 0;
        for (const auto& [key, cell] : m_cells) cells += m_removed.count(key.first) ? 0 : 1;
        return cells + m_added.size() + m_removed.size();
    }
    std::uint64_t Revision() const { return m_revision; } // moves on every change

    const CellChange* Find(std::uint64_t id, int column) const {
        const auto it = m_cells.find({id, column});
        return it == m_cells.end() ? nullptr : &it->second;
    }
    const Values* Added(std::uint64_t id) const {
        const auto it = m_added.find(id);
        return it == m_added.end() ? nullptr : &it->second;
    }
    // oldest first
    std::vector<std::uint64_t> AddedIds() const {
        std::vector<std::uint64_t> ids;
        for (const auto& [id, values] : m_added) ids.push_back(id);
        return ids;
    }
    bool IsRemoved(std::uint64_t id) const { return m_removed.count(id) != 0; }

    // one user action: what is called between these undoes together
    void Begin() { m_open.clear(); }
    void End() {
        if (m_open.empty()) return;
        m_undo.push_back(std::move(m_open));
        m_open.clear();
        if (m_undo.size() > kSteps) m_undo.erase(m_undo.begin());
        m_redo.clear();
    }

    // was: the value in the data, for a row not added here. writing it back drops the change
    void Set(std::uint64_t id, int column, std::string value, bool null, std::string was = {},
             bool wasNull = false) {
        if (m_removed.count(id)) return;
        if (null) value.clear();
        if (IsNew(id)) {
            const Values* row = Added(id);
            if (!row || column < 0 || column >= static_cast<int>(row->size())) return;
            Values next = *row;
            next[column] = null ? std::nullopt : std::optional<std::string>(std::move(value));
            if (next != *row) Do({id, -1, {}, {}, *row, std::move(next)});
            return;
        }
        const CellChange* now = Find(id, column);
        std::optional<CellChange> before;
        if (now) {
            before = *now;
            was = now->was;
            wasNull = now->wasNull;
        }
        std::optional<CellChange> after;
        if (null != wasNull || (!null && value != was)) {
            after = CellChange{id, column, std::move(value), null, std::move(was), wasNull};
        }
        if (!before && !after) return;
        if (before && after && before->value == after->value && before->null == after->null) return;
        Do({id, column, std::move(before), std::move(after), {}, {}});
    }

    std::uint64_t Add(Values values) {
        const std::uint64_t id = kNewRow | ++m_lastAdded;
        Do({id, -1, {}, {}, {}, std::move(values)});
        return id;
    }

    // an added row goes at once; any other is marked until saved
    void Remove(std::uint64_t id) {
        if (IsNew(id)) {
            if (const Values* row = Added(id)) Do({id, -1, {}, {}, *row, {}});
        } else if (!m_removed.count(id)) {
            Do({id, kRemoval, {}, {}, {}, Values{}});
        }
    }

    void Restore(std::uint64_t id) {
        if (m_removed.count(id)) Do({id, kRemoval, {}, {}, Values{}, {}});
    }

    void Revert(std::uint64_t id, int column) {
        if (const CellChange* cell = Find(id, column)) Do({id, column, *cell, {}, {}, {}});
    }

    // itself a step, so it can be undone
    void Discard() {
        Begin();
        while (!m_cells.empty()) Revert(m_cells.begin()->first.first, m_cells.begin()->first.second);
        while (!m_added.empty()) Remove(m_added.begin()->first);
        while (!m_removed.empty()) Restore(*m_removed.begin());
        End();
    }

    // saved: nothing left, and nothing to undo
    void Clear() {
        m_cells.clear();
        m_added.clear();
        m_removed.clear();
        m_undo.clear();
        m_redo.clear();
        ++m_revision;
    }

    bool CanUndo() const { return !m_undo.empty(); }
    bool CanRedo() const { return !m_redo.empty(); }

    void Undo() {
        if (m_undo.empty()) return;
        for (auto it = m_undo.back().rbegin(); it != m_undo.back().rend(); ++it) Put(*it, false);
        m_redo.push_back(std::move(m_undo.back()));
        m_undo.pop_back();
    }

    void Redo() {
        if (m_redo.empty()) return;
        for (const Op& op : m_redo.back()) Put(op, true);
        m_undo.push_back(std::move(m_redo.back()));
        m_redo.pop_back();
    }

    GridChangeSet Set() const {
        GridChangeSet set;
        for (const auto& [key, cell] : m_cells) {
            if (!m_removed.count(key.first)) set.edits.push_back(cell);
        }
        for (const auto& [id, values] : m_added) set.added.push_back(values);
        set.removed.assign(m_removed.begin(), m_removed.end());
        return set;
    }

private:
    static constexpr int kRemoval = -2;

    // column >= 0: a cell. -1: an added row. kRemoval: the mark on a row
    struct Op {
        std::uint64_t id;
        int column;
        std::optional<CellChange> cellBefore, cellAfter;
        std::optional<Values> rowBefore, rowAfter;
    };

    void Do(Op op) {
        Put(op, true);
        m_open.push_back(std::move(op));
    }

    void Put(const Op& op, bool forward) {
        if (op.column >= 0) {
            const std::optional<CellChange>& cell = forward ? op.cellAfter : op.cellBefore;
            if (cell) {
                m_cells[{op.id, op.column}] = *cell;
            } else {
                m_cells.erase({op.id, op.column});
            }
        } else {
            const std::optional<Values>& row = forward ? op.rowAfter : op.rowBefore;
            if (op.column == kRemoval) {
                if (row) {
                    m_removed.insert(op.id);
                } else {
                    m_removed.erase(op.id);
                }
            } else if (row) {
                m_added[op.id] = *row;
            } else {
                m_added.erase(op.id);
            }
        }
        ++m_revision;
    }

    std::map<std::pair<std::uint64_t, int>, CellChange> m_cells;
    std::map<std::uint64_t, Values> m_added;
    std::set<std::uint64_t> m_removed;
    std::vector<Op> m_open;
    std::vector<std::vector<Op>> m_undo, m_redo;
    std::uint64_t m_revision = 0;
    std::uint64_t m_lastAdded = 0;
};

// the data with the changes over it: what the grid shows and edits. rows added here come
// after the data's. reads the log as it is, so UI thread only
class ChangedSource final : public GridSource {
public:
    ChangedSource(std::shared_ptr<const GridSource> base, const ChangeLog& log)
        : m_base(std::move(base)), m_log(log), m_rows(m_base ? m_base->RowCount() : 0), m_added(log.AddedIds()) {}

    int RowCount() const override { return m_rows + static_cast<int>(m_added.size()); }
    std::uint64_t RowId(int row) const override { return row < m_rows ? m_base->RowId(row) : m_added[row - m_rows]; }

    bool IsNull(int row, int col) const override {
        if (row >= m_rows) return !New(row, col);
        const CellChange* change = m_log.Find(m_base->RowId(row), col);
        return change ? change->null : m_base->IsNull(row, col);
    }
    std::string_view Text(int row, int col, std::string& scratch) const override {
        if (row >= m_rows) return View(New(row, col));
        const CellChange* change = m_log.Find(m_base->RowId(row), col);
        return change ? std::string_view(change->value) : m_base->Text(row, col, scratch);
    }
    std::string_view Value(int row, int col, std::string& scratch) const override {
        if (row >= m_rows) return View(New(row, col));
        const CellChange* change = m_log.Find(m_base->RowId(row), col);
        return change ? std::string_view(change->value) : m_base->Value(row, col, scratch);
    }
    // the view is sorted and filtered on the data, before this goes over it
    bool Matches(int, std::string_view) const override { return true; }
    std::function<bool(int, int)> Less(const GridSort*, int) const override { return {}; }

private:
    const std::optional<std::string>* New(int row, int col) const {
        const ChangeLog::Values* values = m_log.Added(m_added[row - m_rows]);
        if (!values || col < 0 || col >= static_cast<int>(values->size()) || !(*values)[col]) return nullptr;
        return &(*values)[col];
    }
    static std::string_view View(const std::optional<std::string>* value) {
        return value ? std::string_view(**value) : std::string_view();
    }

    std::shared_ptr<const GridSource> m_base;
    const ChangeLog& m_log;
    int m_rows;
    std::vector<std::uint64_t> m_added;
};

} // namespace db
