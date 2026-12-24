#pragma once

#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace db {

// which rows of a snapshot a table shows, in display order. Rescans only when the
// snapshot or the filter text changes, and keeps no list when there is no filter.
class VisibleRows {
public:
    // snapshot: any shared_ptr that is replaced, never mutated, when the rows change
    template <typename Matches>
    void Update(const std::shared_ptr<const void>& snapshot, int rowCount, std::string_view filter,
                Matches&& matches) {
        if (filter.empty()) {
            m_source.reset();
            m_filter.clear();
            m_indices = {};
            m_size = rowCount;
            return;
        }
        // holding the snapshot keeps its address from being reused by a newer one
        if (snapshot == m_source && filter == m_filter) {
            return;
        }
        m_source = snapshot;
        m_filter = filter;
        m_indices.clear();
        for (int i = 0; i < rowCount; ++i) {
            if (matches(i)) {
                m_indices.push_back(i);
            }
        }
        m_size = static_cast<int>(m_indices.size());
    }

    int size() const { return m_size; }
    int operator[](int displayIndex) const {
        return m_filter.empty() ? displayIndex : m_indices[displayIndex];
    }

private:
    std::shared_ptr<const void> m_source;
    std::string m_filter;
    std::vector<int> m_indices;
    int m_size = 0;
};

} // namespace db
