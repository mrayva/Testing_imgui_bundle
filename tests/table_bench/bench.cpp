// Headless CPU benchmark: DearSQL's TableRenderer against this repo's table widgets.
// Same binary, same ImGui, same data, same window; no GPU work is measured.
// Input (wheel, clicks, typing) goes through ImGui's event queue, as from a user.
#include "database/async_table_widget.h"
#include "database/flexbuffer_table_widget.h"
#include "database/reactive_list_widget.h"
#include "imgui.h"
#include "imgui_internal.h"
#include "ui/table_renderer.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <map>
#include <memory>
#include <new>
#include <string>
#include <thread>
#include <vector>

static size_t g_allocs = 0, g_bytes = 0;
void* operator new(size_t n) {
    ++g_allocs;
    g_bytes += n;
    if (void* p = std::malloc(n ? n : 1))
        return p;
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, size_t) noexcept { std::free(p); }

using Clock = std::chrono::steady_clock;
static double ms(Clock::time_point a) {
    return std::chrono::duration<double, std::milli>(Clock::now() - a).count();
}

static std::string cell(int r, int c) {
    return c == 0 ? std::to_string(r) : "value " + std::to_string((r * 31 + c * 7) % 100003);
}

using Matrix = std::vector<std::vector<std::string>>;
static Matrix makeData(int rows, int cols) {
    Matrix data(rows, std::vector<std::string>(cols));
    for (int r = 0; r < rows; ++r)
        for (int c = 0; c < cols; ++c)
            data[r][c] = cell(r, c);
    return data;
}

// one widget under test
struct Subject {
    std::function<void()> draw;
    std::function<void()> produce; // new data, work a background thread could do
    std::function<void()> apply;   // new data, work that has to be on the UI thread
    std::function<bool()> busy;    // a worker is still building what will be shown
    bool hasFilter = false;        // DearSQL filters on the server
    std::shared_ptr<void> keep;
};

static void frame(const std::function<void()>& body) {
    ImGui::NewFrame();
    ImGui::SetNextWindowPos({0, 0});
    ImGui::SetNextWindowSize({1600, 900});
    ImGui::Begin("bench", nullptr, ImGuiWindowFlags_NoDecoration);
    body();
    ImGui::End();
    ImGui::Render();
}

static double timed(const std::function<void()>& body) {
    const auto s = Clock::now();
    frame(body);
    return ms(s);
}

struct Stats {
    double p50 = 0, p95 = 0;
};
static Stats stats(std::vector<double> t) {
    std::sort(t.begin(), t.end());
    return {t[t.size() / 2], t[t.size() * 95 / 100]};
}

// furthest scroll position and range of any window, to check that input did something
static ImVec2 scrollPos() {
    ImVec2 v{0, 0};
    for (ImGuiWindow* w : ImGui::GetCurrentContext()->Windows) {
        v.x = std::max(v.x, w->Scroll.x);
        v.y = std::max(v.y, w->Scroll.y);
    }
    return v;
}
static float scrollRange() {
    float v = 0;
    for (ImGuiWindow* w : ImGui::GetCurrentContext()->Windows)
        if (w->WasActive)
            v = std::max(v, w->ScrollMax.y);
    return v;
}

static void check(bool ok, const char* widget, const char* what) {
    if (!ok) {
        std::printf("INVALID %s: %s\n", widget, what);
        std::exit(1);
    }
}

static void run(const char* name, int rows, int cols, const std::function<Subject()>& make) {
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = {1600, 900};
    io.DeltaTime = 1.0f / 60;
    io.IniFilename = nullptr;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    io.ConfigInputTrickleEventQueue = false;
    {
        const auto loadStart = Clock::now();
        Subject s = make();
        const double load = ms(loadStart);
        auto wait = [&] {
            while (s.busy && s.busy())
                std::this_thread::sleep_for(std::chrono::microseconds(100));
        };
        wait();
        for (int i = 0; i < 5; ++i) // warm up: column widths settle, glyphs load
            frame(s.draw);

        constexpr int kFrames = 120;
        std::vector<double> t;
        t.reserve(kFrames);
        auto sample = [&](const std::function<void(int)>& input) {
            t.clear();
            for (int i = 0; i < kFrames; ++i) {
                input(i);
                t.push_back(timed(s.draw));
            }
            return stats(t);
        };

        size_t a0 = g_allocs, b0 = g_bytes;
        const Stats idle = sample([](int) {});
        const double allocs = double(g_allocs - a0) / kFrames;
        const double kib = double(g_bytes - b0) / kFrames / 1024;
        const int vtx = ImGui::GetDrawData()->TotalVtxCount;

        io.AddMousePosEvent(600, 450);
        float reached = 0;
        const Stats vscroll = sample([&](int i) {
            io.AddMouseWheelEvent(0, (i / 40) % 2 ? 3.0f : -3.0f);
            reached = std::max(reached, scrollPos().y);
        });
        check(reached > 0, name, "no vertical scroll");

        Stats hscroll{};
        if (cols > 13) { // wider than the window
            float reachedX = 0;
            hscroll = sample([&](int i) {
                io.AddMouseWheelEvent((i / 40) % 2 ? 3.0f : -3.0f, 0);
                reachedX = std::max(reachedX, scrollPos().x);
            });
            if (reachedX <= 0)
                hscroll = {-1, -1}; // the widget has no horizontal scrolling
        }

        // a new data set arrives while the table is on screen
        std::vector<double> produce, apply;
        for (int i = 0; i < 5; ++i) {
            auto start = Clock::now();
            if (s.produce)
                s.produce();
            produce.push_back(ms(start));
            start = Clock::now();
            if (s.apply)
                s.apply();
            frame(s.draw);
            apply.push_back(ms(start));
            wait();
        }

        // typing in the filter box: each keystroke, then frames with the text left in
        double settle = 0; // keystroke until the filtered rows are ready
        double key = 0;
        Stats filtered{};
        if (s.hasFilter) {
            for (int i = 0; i < 200; ++i) { // back to the top
                io.AddMouseWheelEvent(0, 50.0f);
                frame(s.draw);
            }
            const float before = scrollRange();
            io.AddMousePosEvent(60, 17);
            io.AddMouseButtonEvent(0, true);
            frame(s.draw);
            io.AddMouseButtonEvent(0, false);
            frame(s.draw);
            check(ImGui::GetActiveID() != 0, name, "filter box not focused");
            std::vector<double> keys;
            std::vector<double> settles;
            auto drain = [&](Clock::time_point since) {
                while (s.busy && s.busy())
                    std::this_thread::sleep_for(std::chrono::microseconds(100));
                settles.push_back(ms(since));
                frame(s.draw);
            };
            auto type = [&](char c) {
                io.AddInputCharacter(c);
                const auto since = Clock::now();
                keys.push_back(timed(s.draw));
                drain(since);
            };
            auto erase = [&] {
                io.AddKeyEvent(ImGuiKey_Backspace, true);
                const auto since = Clock::now();
                keys.push_back(timed(s.draw));
                drain(since);
                io.AddKeyEvent(ImGuiKey_Backspace, false);
                frame(s.draw);
            };
            for (int i = 0; i < 3; ++i) {
                type('9');
                type('9');
                erase();
                erase();
            }
            type('9');
            type('9');
            frame(s.draw);
            check(scrollRange() < before, name, "filter did not narrow the rows");
            filtered = sample([](int) {});
            key = stats(keys).p50;
            settle = stats(settles).p50;
        }

        std::printf("%-12s %8d %3d %8.1f | %6.3f %6.3f %6.3f %6.3f %6.3f | %8.1f %8.2f | %8.2f %7.3f %7.2f | %6.0f %6.1f %6d\n",
                    name, rows, cols, load, idle.p50, vscroll.p50, vscroll.p95, hscroll.p50, hscroll.p95,
                    stats(produce).p50, stats(apply).p50, key, filtered.p50, settle, allocs, kib, vtx);
        std::fflush(stdout);
    }
    ImGui::DestroyContext();
}

static Subject makeDearsql(const Matrix& data, int cols) {
    std::vector<std::string> names;
    for (int c = 0; c < cols; ++c)
        names.push_back("col" + std::to_string(c));
    TableRenderer::Config cfg;
    cfg.showRowNumbers = false;
    cfg.tableFlags = ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollX |
                     ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable;
    auto t = std::make_shared<TableRenderer>(cfg);
    t->setColumns(names);
    t->setData(data); // copies, as the tabs do when a page arrives
    Subject s;
    s.draw = [t] { t->render("##d"); };
    s.apply = [t, &data] { t->setData(data); };
    s.keep = t;
    return s;
}

static Subject async(const Matrix& data, int cols) {
    auto w = std::make_shared<db::AsyncTableWidget>();
    for (int c = 0; c < cols; ++c)
        w->AddColumn("col" + std::to_string(c), 120.0f);
    w->EnableSelection(true);
    w->EnableFilter(true);
    w->EnableHorizontalScroll(true);
    w->SetRefreshCallback([&data](auto& out) {
        out.reserve(data.size());
        for (size_t r = 0; r < data.size(); ++r) {
            db::AsyncTableWidget::Row row;
            row.columns = data[r];
            row.selectionId = static_cast<ImGuiID>(r + 1);
            out.push_back(std::move(row));
        }
    });
    w->Refresh();
    Subject s;
    s.draw = [w] { w->Render(); };
    s.produce = [w] { w->Refresh(); };
    s.busy = [w] { return w->IsSorting(); };
    s.hasFilter = true;
    s.keep = w;
    return s;
}

struct FakeCollection {
    using elem1_type = double;
    using elem2_type = long;
    using total1_type = long;
    using total2_type = double;
    using id_type = size_t;
    struct Rec {
        double lastElem1;
        long lastElem2;
    };
    std::map<size_t, Rec> data;
    size_t size() const { return data.size(); }
    long total1() const { return 0; }
    double total2() const { return 0; }
    auto begin() const { return data.begin(); }
    auto end() const { return data.end(); }
};

static Subject reactive(const std::shared_ptr<FakeCollection>& c) {
    auto w = std::make_shared<db::ReactiveListWidget<FakeCollection>>();
    w->EnableSelection(true);
    w->EnableFilter(true);
    w->Refresh(*c);
    Subject s;
    s.draw = [w] { w->Render(); };
    s.produce = [w, c] { w->Refresh(*c); };
    s.busy = [w] { return w->IsSorting(); };
    s.hasFilter = true;
    s.keep = w;
    return s;
}

constexpr size_t kFlexMax = 32u << 20;

static std::shared_ptr<flexbuffers::Builder> flexPayload(int rows, int cols) {
    auto b = std::make_shared<flexbuffers::Builder>();
    b->Map([&] {
        b->Vector("rows", [&] {
            for (int r = 0; r < rows; ++r)
                b->Map([&] {
                    b->Int("id", r + 1);
                    for (int c = 1; c < cols; ++c)
                        b->String(("col" + std::to_string(c)).c_str(), cell(r, c));
                });
        });
    });
    b->Finish();
    return b;
}

static Subject flex(const std::shared_ptr<flexbuffers::Builder>& payload, int cols) {
    auto w = std::make_shared<db::FlexbufferTableWidget<kFlexMax>>();
    for (int c = 0; c < cols; ++c)
        w->AddColumn(c == 0 ? "id" : "col" + std::to_string(c), "col" + std::to_string(c), 120.0f);
    w->EnableSelection(true);
    w->EnableFilter(true);
    w->Publish(*payload);
    w->Sync();
    Subject s;
    s.draw = [w] { w->Render(); };
    s.produce = [w, payload] { w->Publish(*payload); };
    s.apply = [w] { w->Sync(); };
    s.busy = [w] { return w->IsBusy(); };
    s.hasFilter = true;
    s.keep = w;
    return s;
}

int main() {
    std::printf("times in ms. refresh: produce = hand-over that can run off the UI thread, "
                "ui = stall of the UI thread until the new rows are drawn\n");
    std::printf("%-12s %8s %3s %8s | %6s %6s %6s %6s %6s | %8s %8s | %8s %7s %7s | %6s %6s %6s\n", "widget",
                "rows", "col", "load", "idle", "vs50", "vs95", "hs50", "hs95", "produce", "ui", "keystrk",
                "filtrd", "settle", "alloc", "KiB/f", "vtx");
    for (int cols : {3, 20, 60}) {
        for (int rows : {1000, 100000, 1000000}) {
            if (cols > 3 && rows > 100000)
                continue;
            const Matrix data = makeData(rows, cols);
            run("dearsql", rows, cols, [&] { return makeDearsql(data, cols); });
            run("async", rows, cols, [&] { return async(data, cols); });
            if (cols == 3) {
                auto c = std::make_shared<FakeCollection>();
                for (int r = 0; r < rows; ++r)
                    c->data[r + 1] = {r * 1.5, r};
                run("reactive", rows, cols, [&] { return reactive(c); });
            }
            if (static_cast<size_t>(rows) * cols <= 2000000) {
                auto payload = flexPayload(rows, cols);
                if (payload->GetSize() <= kFlexMax)
                    run("flexbuffer", rows, cols, [&] { return flex(payload, cols); });
            }
        }
    }
}
