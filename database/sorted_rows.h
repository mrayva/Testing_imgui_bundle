#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <numeric>
#include <utility>
#include <vector>
#ifndef __EMSCRIPTEN__
#include <thread>
#endif

namespace db {

// rows as they arrived, read in display order. sorting replaces the order, never the rows,
// so a re-sort copies nothing and clearing the sort gets the original order back
template <typename Row>
struct RowView {
    std::shared_ptr<const std::vector<Row>> source = std::make_shared<const std::vector<Row>>();
    std::vector<int> order; // empty: source order
    std::uint64_t sortGeneration = 0; // the sort this order was made with

    std::size_t size() const { return source->size(); }
    int SourceIndex(std::size_t i) const { return order.empty() ? static_cast<int>(i) : order[i]; }
    const Row& operator[](std::size_t i) const { return (*source)[SourceIndex(i)]; }
};

template <typename Less>
std::vector<int> SortedOrder(std::size_t count, Less&& less) {
    std::vector<int> order(count);
    std::iota(order.begin(), order.end(), 0);
    std::stable_sort(order.begin(), order.end(), std::forward<Less>(less));
    return order;
}

// runs a re-sort off the calling thread. requests made while one runs collapse into one
// more run. declare it after everything the job reads, so it is joined first
class Resorter {
public:
    // above this many rows a sort is long enough to drop frames
    static constexpr std::size_t kInlineRows = 20000;

    void Request(std::function<void()> job) {
#ifdef __EMSCRIPTEN__
        job(); // the web build has no threads
#else
        std::lock_guard<std::mutex> lock(m_mutex);
        m_pending = true;
        if (m_busy) {
            return;
        }
        m_busy = true;
        m_worker = std::jthread([this, job = std::move(job)] {
            for (;;) {
                {
                    std::lock_guard<std::mutex> inner(m_mutex);
                    if (!m_pending) {
                        m_busy = false;
                        return;
                    }
                    m_pending = false;
                }
                job();
            }
        });
#endif
    }

    bool Busy() const {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_busy;
    }

private:
    mutable std::mutex m_mutex;
    bool m_pending = false;
    bool m_busy = false;
#ifndef __EMSCRIPTEN__
    std::jthread m_worker;
#endif
};

} // namespace db
