#pragma once

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <utility>
#include <vector>

namespace db {

// the selected row ids, kept sorted so that selecting everything is one pass and not
// a million insertions
class GridSelection {
public:
    int Size = 0;

    bool Contains(std::uint64_t id) const { return std::binary_search(m_ids.begin(), m_ids.end(), id); }

    void SetItemSelected(std::uint64_t id, bool selected) {
        const auto it = std::lower_bound(m_ids.begin(), m_ids.end(), id);
        const bool present = it != m_ids.end() && *it == id;
        if (selected == present) return;
        if (selected) {
            m_ids.insert(it, id);
        } else {
            m_ids.erase(it);
        }
        Changed();
    }

    void Clear() {
        if (m_ids.empty()) return;
        m_ids.clear();
        Changed();
    }

    // replace the selection
    void Assign(std::vector<std::uint64_t> ids) {
        m_ids = Sorted(std::move(ids));
        Changed();
    }

    // select or deselect many at once
    void SetItemsSelected(std::vector<std::uint64_t> ids, bool selected) {
        ids = Sorted(std::move(ids));
        std::vector<std::uint64_t> result;
        result.reserve(selected ? m_ids.size() + ids.size() : m_ids.size());
        if (selected) {
            std::set_union(m_ids.begin(), m_ids.end(), ids.begin(), ids.end(), std::back_inserter(result));
        } else {
            std::set_difference(m_ids.begin(), m_ids.end(), ids.begin(), ids.end(), std::back_inserter(result));
        }
        m_ids = std::move(result);
        Changed();
    }

    // moves on every change
    std::uint64_t Revision() const { return m_revision; }

private:
    static std::vector<std::uint64_t> Sorted(std::vector<std::uint64_t> ids) {
        if (!std::is_sorted(ids.begin(), ids.end())) std::sort(ids.begin(), ids.end());
        ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
        return ids;
    }

    void Changed() {
        Size = static_cast<int>(m_ids.size());
        ++m_revision;
    }

    std::vector<std::uint64_t> m_ids;
    std::uint64_t m_revision = 0;
};

} // namespace db
