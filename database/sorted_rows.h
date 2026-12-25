#pragma once

#include <algorithm>
#include <condition_variable>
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
        m_job = std::move(job);
        m_busy = true;
        // one thread for the life of this: starting one a request meant joining the
        // last, which can take milliseconds to leave after its work is done
        if (!m_worker.joinable()) m_worker = std::jthread([this](std::stop_token stop) { Work(stop); });
        m_wake.notify_one();
#endif
    }

    bool Busy() const {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_busy;
    }

private:
#ifndef __EMSCRIPTEN__
    void Work(std::stop_token stop) {
        std::unique_lock<std::mutex> lock(m_mutex);
        // on the way out, what was asked for is still done
        while (m_wake.wait(lock, stop, [this] { return static_cast<bool>(m_job); })) {
            {
                const std::function<void()> job = std::exchange(m_job, {});
                lock.unlock();
                job();
            } // whatever the job holds goes without the lock
            lock.lock();
            m_busy = static_cast<bool>(m_job);
        }
    }
#endif

    mutable std::mutex m_mutex;
    bool m_busy = false;
    std::function<void()> m_job; // the next to run
#ifndef __EMSCRIPTEN__
    std::condition_variable_any m_wake;
    std::jthread m_worker; // last: joined before what it uses goes
#endif
};

} // namespace db
