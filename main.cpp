#include <exception>
#include "immapp/immapp.h"
#include "imgui.h"
#include "imgui_internal.h"
#include "implot/implot.h"
#include "imgui-node-editor/imgui_node_editor.h"
#include <vector>
#include <string>
#include <iterator>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <faker-cxx/person.h>
#include <faker-cxx/number.h>
#include <sstream>
#include <iomanip>
#include <reaction/reaction.h>
#include <filesystem>
#include <thread>
#include <atomic>
#include <mutex>
#include <memory>
#include <condition_variable>
#include <future>
#include <sqlpp23/sqlpp23.h>
#include "database/database_manager.h"
#include "database/schemas/table_foo.h"
#include "database/foo_updates.h"
#include "database/async_table_widget.h"
#include "database/foo_multi_index_table_model.h"
#include "database/flexbuffer_table_widget.h"
#ifdef KITCHEN_SINK_WITH_NATS_ASIO
#include "database/nats_asio_flexbuffer_transport.h"
#endif
#include "nats_client.h"

#include "database/reactive_two_field_collection.h"
#include "database/reactive_list_widget.h"
#include "database/linked_tables_demo.h"

namespace ed = ax::NodeEditor;

static std::vector<std::string> g_FontNames = {"Default Font"};
static int g_GlobalFontIdx = 0;

// Database results (legacy, can be removed if not used elsewhere)
static std::vector<std::string> g_db_results;

// Async Table Widget (Zero-Lock Rendering)
static std::unique_ptr<db::AsyncTableWidget> g_asyncTable;
static std::thread g_refreshThread;
static std::atomic<bool> g_refreshRunning{false};
static std::mutex g_refreshMutex;
static std::condition_variable g_refreshCV;

// Shared next_id for inserting rows into foo table
static int g_nextFooId = 100;

// "Update Rows" in flight; yields the error text, empty on success
static std::future<std::string> g_rowUpdate;

// NATS State
static NatsClient g_natsClient;
static char g_natsUrl[256] = "wss://demo.nats.io:8443";
static char g_natsSubject[256] = "imgui.demo";
static char g_natsMessage[256] = "Hello from ImGui!";
static std::vector<std::string> g_natsLog;
static std::vector<std::string> g_errorLog;
static std::vector<std::string> g_dbStatusLog;
static std::vector<std::string> g_natsStatusLog;
static constexpr std::size_t kMaxErrorLogEntries = 100;

// Reactive List Widget (phmap-backed, all platforms)
using DemoCollection = reactive::ReactiveTwoFieldCollection<double, long>;
static std::unique_ptr<DemoCollection> g_reactiveCollection;
static std::unique_ptr<db::ReactiveListWidget<DemoCollection>> g_reactiveList;
static std::thread g_reactiveRefreshThread;
static std::atomic<bool> g_reactiveRefreshRunning{false};
static std::mutex g_reactiveRefreshMutex;
static std::condition_variable g_reactiveRefreshCV;

// Multi-index LRU model + AsyncTableWidget demo
static std::unique_ptr<db::FooMultiIndexTableModel> g_multiIndexModel;
static std::unique_ptr<db::AsyncTableWidget> g_multiIndexTable;
static std::unique_ptr<db::LinkedTablesDemo> g_linkedTables;
static db::FooMultiIndexTableModel::Query g_multiIndexQuery;
static char g_multiIndexPrefix[128] = "";
static char g_multiIndexContains[128] = "";
static int g_multiIndexHasFun = 0; // 0=Any, 1=Yes, 2=No
static int g_multiIndexOrder = 0;  // FooMultiIndexTableModel::Order
static std::unique_ptr<db::FlexbufferTableWidget<4096>> g_flexbufferTable;
#ifdef KITCHEN_SINK_WITH_NATS_ASIO
static std::unique_ptr<db::NatsAsioFlexbufferTransport> g_natsAsioFlexbuffer;
#endif

// ask a refresher to run now. the wasm build has no threads, so there the
// refreshes run from the GUI loop instead
#ifdef __EMSCRIPTEN__
static bool g_refreshDue = false;
static bool g_reactiveRefreshDue = false;
static void RequestRefresh() { g_refreshDue = true; }
static void RequestReactiveRefresh() { g_reactiveRefreshDue = true; }

static void RunDueRefreshes() {
    static double nextTable = 0.0;
    static double nextReactive = 0.0;
    const double now = ImGui::GetTime();
    if (g_asyncTable && (g_refreshDue || now >= nextTable)) {
        g_refreshDue = false;
        nextTable = now + 3.0;
        g_asyncTable->Refresh();
    }
    if (g_reactiveList && g_reactiveCollection && (g_reactiveRefreshDue || now >= nextReactive)) {
        g_reactiveRefreshDue = false;
        nextReactive = now + 1.0;
        g_reactiveList->Refresh(*g_reactiveCollection);
    }
}
#else
static void RequestRefresh() { g_refreshCV.notify_one(); }
static void RequestReactiveRefresh() { g_reactiveRefreshCV.notify_one(); }
#endif

static void PushUiError(const std::string& message) {
    if (g_errorLog.size() >= kMaxErrorLogEntries) {
        g_errorLog.erase(g_errorLog.begin());
    }
    g_errorLog.push_back(message);
}

static void PushUiError(const std::string& context, const std::exception& e) {
    PushUiError(context + ": " + e.what());
}

static void PushStatusLine(std::vector<std::string>& target, const std::string& message) {
    if (target.size() >= kMaxErrorLogEntries) {
        target.erase(target.begin());
    }
    target.push_back(message);
}

static void RenderStatusWidget(const char* title, const char* clearId, const std::string& latestError,
                               std::vector<std::string>& log) {
    ImGui::Separator();
    ImGui::TextUnformatted(title);
    if (!latestError.empty()) {
        ImGui::TextColored(ImVec4(1, 0.4f, 0.4f, 1), "Latest: %s", latestError.c_str());
    } else {
        ImGui::TextDisabled("Latest: none");
    }
    ImGui::SameLine();
    if (ImGui::SmallButton(clearId)) {
        log.clear();
    }
    if (!log.empty() && ImGui::TreeNode((std::string(title) + " History").c_str())) {
        for (const auto& entry : log) {
            ImGui::TextUnformatted(entry.c_str());
        }
        ImGui::TreePop();
    }
}

static void SyncMultiIndexQueryFromUi() {
    g_multiIndexQuery.namePrefix = g_multiIndexPrefix;
    g_multiIndexQuery.textContains = g_multiIndexContains;
    switch (g_multiIndexHasFun) {
        case 1:
            g_multiIndexQuery.hasFunFilter = true;
            break;
        case 2:
            g_multiIndexQuery.hasFunFilter = false;
            break;
        default:
            g_multiIndexQuery.hasFunFilter.reset();
            break;
    }
    if (g_multiIndexOrder < 0) g_multiIndexOrder = 0;
    if (g_multiIndexOrder > static_cast<int>(db::FooMultiIndexTableModel::Order::NameDesc)) {
        g_multiIndexOrder = 0;
    }
    g_multiIndexQuery.order = static_cast<db::FooMultiIndexTableModel::Order>(g_multiIndexOrder);
}

static void PublishFlexbufferDemoFrame() {
    static std::int64_t sequence = 1;
    static constexpr const char* symbols[] = {"AAPL", "MSFT", "NVDA", "AMZN", "META", "TSLA", "ORCL", "INTC"};
    static constexpr const char* venues[] = {"XNAS", "XNYS", "BATS", "IEXG"};
    flexbuffers::Builder builder;
    builder.Map([&]() {
        builder.Int("sequence", sequence);
        builder.Vector("rows", [&]() {
            for (std::int64_t id = 1; id <= 24; ++id) {
                const auto symbolIndex = faker::number::integer<std::size_t>(0, std::size(symbols) - 1);
                const auto venueIndex = faker::number::integer<std::size_t>(0, std::size(venues) - 1);
                builder.Map([&]() {
                    builder.Int("id", id);
                    builder.String("symbol", symbols[symbolIndex]);
                    if (faker::number::integer(0, 7) == 0) {
                        builder.Null("venue"); // shown as NULL
                    } else {
                        builder.String("venue", venues[venueIndex]);
                    }
                    builder.Double("price", faker::number::decimal(10.0, 500.0));
                    builder.Bool("healthy", faker::number::integer(0, 9) != 0);
                });
            }
        });
    });
    builder.Finish();
    if (g_flexbufferTable) {
        g_flexbufferTable->Publish(builder);
    }
    ++sequence;
}

static std::string UpdateFooRowsJob(std::size_t start, std::size_t step) {
    try {
        db::UpdateEveryNthFooRow(DatabaseManager::Get().GetConnection(), start, step, [] {
            std::string name(faker::person::fullName());
            const bool hasFun = faker::number::integer(0, 1) == 1;
            return std::pair(std::move(name), hasFun);
        });
        return {};
    } catch (const std::exception& e) {
        return e.what();
    }
}

static void PollRowUpdate() {
    if (!g_rowUpdate.valid() ||
        g_rowUpdate.wait_for(std::chrono::seconds(0)) == std::future_status::timeout) {
        return;
    }
    if (const std::string error = g_rowUpdate.get(); !error.empty()) {
        PushUiError("Update Rows failed: " + error);
        PushStatusLine(g_dbStatusLog, "Update Rows failed: " + error);
    }
    RequestRefresh();
}

void Gui() {
    auto& io = ImGui::GetIO();
#ifdef __EMSCRIPTEN__
    RunDueRefreshes();
#endif
    PollRowUpdate();
    if (g_flexbufferTable) {
        g_flexbufferTable->Sync();
    }
    if (g_GlobalFontIdx < io.Fonts->Fonts.Size) {
        ImGui::PushFont(io.Fonts->Fonts[g_GlobalFontIdx]);
    }

    ImGui::Text("Welcome to the ImGui Bundle Kitchen Sink!");
        if (!g_errorLog.empty()) {
            ImGui::TextColored(ImVec4(1, 0.4f, 0.4f, 1), "Latest Error: %s", g_errorLog.back().c_str());
            ImGui::SameLine();
            if (ImGui::SmallButton("Clear Errors")) {
                g_errorLog.clear();
            }
            if (ImGui::TreeNode("Error Log")) {
                for (const auto& entry : g_errorLog) {
                    ImGui::TextUnformatted(entry.c_str());
                }
                ImGui::TreePop();
            }
        }
        ImGui::Separator();

        static float f = 0.0f;
        ImGui::SliderFloat("Float Slider", &f, 0.0f, 1.0f);

        if (ImGui::Button("Click Me")) {
            // Do something
        }
        ImGui::SameLine();
        static bool lightTheme = false; // the tables take their colors from the style
        if (ImGui::Checkbox("Light theme", &lightTheme)) {
            if (lightTheme) ImGui::StyleColorsLight();
            else ImGui::StyleColorsDark();
        }

        ImGui::Separator();

        // ImPlot Demo
        if (ImGui::CollapsingHeader("ImPlot Example")) {
            static std::vector<float> x_data, y_data;
            if (x_data.empty()) {
                for (int i = 0; i < 100; ++i) {
                    x_data.push_back(i * 0.1f);
                    y_data.push_back(std::sin(i * 0.1f));
                }
            }
            if (ImPlot::BeginPlot("Sine Wave")) {
                ImPlot::PlotLine("sin(x)", x_data.data(), y_data.data(), x_data.size());
                ImPlot::EndPlot();
            }
        }

        // Node Editor Demo (Very basic placeholder)
        if (ImGui::CollapsingHeader("Node Editor Example")) {
            ed::SetCurrentEditor(ImmApp::DefaultNodeEditorContext());
            ed::Begin("My Node Editor");
            ed::BeginNode(1);
            ImGui::Text("Node A");
            ed::BeginPin(2, ed::PinKind::Input);
            ImGui::Text("-> In");
            ed::EndPin();
            ImGui::SameLine();
            ed::BeginPin(3, ed::PinKind::Output);
            ImGui::Text("Out ->");
            ed::EndPin();
            ed::EndNode();
            ed::End();
        }

        // Reaction Demo
        if (ImGui::CollapsingHeader("Reactive Programming (Reaction) Example")) {
            static auto a = reaction::var(10);
            static auto b = reaction::var(20);
            static auto sum = reaction::calc([]() { return a() + b(); });

            ImGui::Text("Reactive variables 'a' and 'b'");
            int val_a = a.get();
            if (ImGui::InputInt("Variable a", &val_a)) {
                a.value(val_a);
            }
            int val_b = b.get();
            if (ImGui::InputInt("Variable b", &val_b)) {
                b.value(val_b);
            }

            ImGui::Separator();
            ImGui::Text("Computed 'sum' (a + b): %d", sum.get());

            if (ImGui::Button("Reset Reaction Variables")) {
                a.value(10);
                b.value(20);
            }
        }

        // Async Table Demo (Zero-Lock + TYPE ERASURE)
        if (ImGui::CollapsingHeader("Async Table Widget (Zero-Lock + Type Erasure) ✓")) {
            if (g_asyncTable) {
                ImGui::TextColored(ImVec4(0, 1, 0, 1), "✓ Type Erasure: No FooRow struct needed!");
                ImGui::Text("- Query returns sqlpp23 result rows directly");
                ImGui::Text("- Typed data stored in Row.userData (std::any)");
                ImGui::Text("- Type-safe sorting on int64/bool/string");
                ImGui::Text("- String conversion only at render time");
                ImGui::Separator();
                ImGui::TextColored(ImVec4(0.2f, 0.8f, 1.0f, 1.0f), "Try sorting by ID - it sorts numerically (typed)!");
                ImGui::Text("Background thread updates every 3 seconds");
                ImGui::Separator();

                // Manual refresh button (wakes background thread)
                if (ImGui::Button("Manual Refresh")) {
                    RequestRefresh();
                }

                ImGui::Separator();

                // Bulk insert controls
                static int insertCount = 1;
                ImGui::SetNextItemWidth(120.0f);
                ImGui::InputInt("Rows to add", &insertCount);
                if (insertCount < 1) insertCount = 1;
                if (insertCount > 10000) insertCount = 10000;
                ImGui::SameLine();
                if (ImGui::Button("Add Rows")) {
                    try {
                        for (int i = 0; i < insertCount; i++) {
                            auto name = std::string(faker::person::fullName());
                            bool hasFun = faker::number::integer(0, 1) == 1;
                            DatabaseManager::Get().GetConnection()(sqlpp::insert_into(test_db::foo)
                                .set(test_db::foo.Id = g_nextFooId++,
                                     test_db::foo.Name = name,
                                     test_db::foo.HasFun = hasFun));
                        }
                    } catch (const std::exception& e) {
                        PushUiError("Add Rows failed", e);
                        PushStatusLine(g_dbStatusLog, std::string("Add Rows failed: ") + e.what());
                    }
                    RequestRefresh();
                }

                // Update every Nth row controls
                static int updateModN = 1;
                static int updateStartRow = 0;
                ImGui::SetNextItemWidth(120.0f);
                ImGui::InputInt("Update mod N", &updateModN);
                if (updateModN < 1) updateModN = 1;
                if (updateModN > 10000) updateModN = 10000;
                ImGui::SameLine();
                ImGui::SetNextItemWidth(120.0f);
                ImGui::InputInt("Start row", &updateStartRow);
                if (updateStartRow < 0) updateStartRow = 0;
                if (updateStartRow > 10000) updateStartRow = 10000;
                ImGui::SameLine();
                ImGui::BeginDisabled(g_rowUpdate.valid());
                if (ImGui::Button("Update Rows")) {
                    // the web build has no threads, so it runs on the next poll
#ifdef __EMSCRIPTEN__
                    constexpr auto policy = std::launch::deferred;
#else
                    constexpr auto policy = std::launch::async;
#endif
                    g_rowUpdate = std::async(policy, UpdateFooRowsJob,
                                             static_cast<std::size_t>(updateStartRow),
                                             static_cast<std::size_t>(updateModN));
                }
                ImGui::EndDisabled();

                ImGui::Separator();

                // Render the table (zero locks!)
                g_asyncTable->Render();

            } else {
                ImGui::TextColored(ImVec4(1, 0, 0, 1), "Async table not initialized");
            }
        }

        ImGui::Separator();

        // Multi-index LRU AsyncTable demo
        if (ImGui::CollapsingHeader("Multi-Index LRU Async Table")) {
        if (g_multiIndexModel && g_multiIndexTable) {
                ImGui::Text("Cache size: %zu", g_multiIndexModel->Size());

                ImGui::SetNextItemWidth(180.0f);
                ImGui::InputText("Name Prefix", g_multiIndexPrefix, sizeof(g_multiIndexPrefix));
                ImGui::SameLine();
                ImGui::SetNextItemWidth(180.0f);
                ImGui::InputText("Name Contains", g_multiIndexContains, sizeof(g_multiIndexContains));

                const char* hasFunOptions[] = {"Any HasFun", "HasFun = Yes", "HasFun = No"};
                ImGui::SetNextItemWidth(180.0f);
                ImGui::Combo("HasFun Filter", &g_multiIndexHasFun, hasFunOptions, IM_ARRAYSIZE(hasFunOptions));

                const char* orderOptions[] = {"LRU (Most Recent First)", "ID Asc", "ID Desc", "Name Asc", "Name Desc"};
                ImGui::SetNextItemWidth(220.0f);
                ImGui::Combo("Row Order", &g_multiIndexOrder, orderOptions, IM_ARRAYSIZE(orderOptions));

                if (ImGui::Button("Apply Query")) {
                    SyncMultiIndexQueryFromUi();
                    g_multiIndexTable->Refresh();
                }
                ImGui::SameLine();
                if (ImGui::Button("Refresh Cache Table")) {
                    g_multiIndexTable->Refresh();
                }

                static int miInsertCount = 1;
                ImGui::SetNextItemWidth(120.0f);
                ImGui::InputInt("Rows##mi_insert", &miInsertCount);
                if (miInsertCount < 1) miInsertCount = 1;
                if (miInsertCount > 10000) miInsertCount = 10000;
                ImGui::SameLine();
                if (ImGui::Button("Add Cache Rows")) {
                    for (int i = 0; i < miInsertCount; ++i) {
                        auto name = std::string(faker::person::fullName());
                        bool hasFun = faker::number::integer(0, 1) == 1;
                        g_multiIndexModel->Upsert(db::FooCacheEntry{static_cast<std::int64_t>(g_nextFooId++), name, hasFun});
                    }
                    g_multiIndexTable->Refresh();
                }

                static int miUpdateId = 1;
                ImGui::SetNextItemWidth(120.0f);
                ImGui::InputInt("ID##mi_update", &miUpdateId);
                ImGui::SameLine();
                if (ImGui::Button("Upsert ID")) {
                    auto name = std::string(faker::person::fullName());
                    bool hasFun = faker::number::integer(0, 1) == 1;
                    g_multiIndexModel->Upsert(db::FooCacheEntry{static_cast<std::int64_t>(miUpdateId), name, hasFun});
                    g_multiIndexTable->Refresh();
                }
                ImGui::SameLine();
                if (ImGui::Button("Erase ID")) {
                    g_multiIndexModel->EraseById(static_cast<std::int64_t>(miUpdateId));
                    g_multiIndexTable->Refresh();
                }

                ImGui::Separator();
                // the table, and beside it the selected value in full
                if (ImGui::BeginChild("multiindex_table", ImVec2(-320.0f, 400.0f))) g_multiIndexTable->Render();
                ImGui::EndChild();
                ImGui::SameLine();
                if (ImGui::BeginChild("multiindex_value", ImVec2(0.0f, 400.0f), ImGuiChildFlags_Borders)) {
                    g_multiIndexTable->RenderInspector();
                }
                ImGui::EndChild();
            } else {
                ImGui::TextColored(ImVec4(1, 0, 0, 1), "Multi-index table not initialized");
            }
        }

        ImGui::Separator();

        if (ImGui::CollapsingHeader("FlexBuffer Dynamic Table")) {
            ImGui::TextUnformatted("Binary payload shape: { rows: [ dynamic maps ] }");
            if (ImGui::Button("Generate Faker Binary Frame")) {
                PublishFlexbufferDemoFrame();
            }
            ImGui::SameLine();
            if (g_flexbufferTable) {
                ImGui::Text("Dropped frames: %zu", g_flexbufferTable->MissedCount());
                g_flexbufferTable->Render();
            }
#ifdef KITCHEN_SINK_WITH_NATS_ASIO
            ImGui::SeparatorText("Optional native nats_asio transport");
            static char natsAsioAddress[128] = "127.0.0.1";
            static char natsAsioSubject[128] = "imgui.flexbuffer";
            static int natsAsioPort = 4222;
            ImGui::InputText("Address", natsAsioAddress, sizeof(natsAsioAddress));
            ImGui::InputInt("Port", &natsAsioPort);
            ImGui::InputText("Binary subject", natsAsioSubject, sizeof(natsAsioSubject));
            if (ImGui::Button("Connect nats_asio")) {
                if (g_natsAsioFlexbuffer) {
                    g_natsAsioFlexbuffer->Connect(natsAsioAddress,
                                                  static_cast<std::uint16_t>(std::clamp(natsAsioPort, 1, 65535)),
                                                  natsAsioSubject);
                }
            }
            ImGui::SameLine();
            if (ImGui::Button("Disconnect nats_asio") && g_natsAsioFlexbuffer) {
                g_natsAsioFlexbuffer->Disconnect();
            }
            if (g_natsAsioFlexbuffer) {
                ImGui::Text("Transport: %s", g_natsAsioFlexbuffer->GetStatus().c_str());
                const auto error = g_natsAsioFlexbuffer->GetLastError();
                if (!error.empty()) {
                    ImGui::TextWrapped("Error: %s", error.c_str());
                }
            }
#endif
        }

        ImGui::Separator();

        // sqlpp23 Demo (Direct queries, no repository!)
        if (ImGui::CollapsingHeader("Type-safe SQL (sqlpp23) Example")) {
            if (DatabaseManager::Get().IsInitialized()) {
                static std::string lastError;

                if (ImGui::Button("Insert Random Row")) {
                    auto name = std::string(faker::person::fullName());
                    bool hasFun = faker::number::integer(0, 1) == 1;
                    try {
                        DatabaseManager::Get().GetConnection()(sqlpp::insert_into(test_db::foo)
                                                                   .set(test_db::foo.Id = g_nextFooId++,
                                                                        test_db::foo.Name = name,
                                                                        test_db::foo.HasFun = hasFun));
                        lastError.clear();
                    } catch (const std::exception& e) {
                        lastError = e.what();
                        PushStatusLine(g_dbStatusLog, "Insert Random Row failed: " + lastError);
                    }
                }

                ImGui::SameLine();
                if (ImGui::Button("Select All Rows")) {
                    try {
                        g_db_results.clear();
                        for (const auto& row : DatabaseManager::Get().GetConnection()(
                                 sqlpp::select(test_db::foo.Id, test_db::foo.Name).from(test_db::foo))) {
                            g_db_results.push_back("ID: " + std::to_string(row.Id) +
                                                   ", Name: " + std::string(row.Name));
                        }
                        lastError.clear();
                    } catch (const std::exception& e) {
                        lastError = e.what();
                        PushStatusLine(g_dbStatusLog, "Select All Rows failed: " + lastError);
                    }
                }
                RenderStatusWidget("Database Status", "Clear DB Status", lastError, g_dbStatusLog);

                ImGui::Separator();
                ImGui::Text("Results:");
                for (const auto& res : g_db_results) {
                    ImGui::Text("- %s", res.c_str());
                }
            } else {
                ImGui::TextColored(ImVec4(1, 0, 0, 1), "Database not initialized");
                if (ImGui::Button("Retry Init")) {
                    DatabaseManager& db = DatabaseManager::Get();
                    if (db.Initialize()) {
                        try {
                            db.GetConnection()(
                                "CREATE TABLE IF NOT EXISTS foo (id BIGINT, name TEXT, has_fun BOOLEAN)");
                            db::EnsureFooIdIndex(db.GetConnection());
                            db.GetConnection()(sqlpp::insert_into(test_db::foo)
                                                   .set(test_db::foo.Id = 1, test_db::foo.Name = "Initial User",
                                                        test_db::foo.HasFun = true));
                        } catch (const std::exception& e) {
                            PushUiError("Retry Init failed", e);
                            PushStatusLine(g_dbStatusLog, std::string("Retry Init failed: ") + e.what());
                        }
                    }
                }
            }
        }

        if (ImGui::CollapsingHeader("Linked Tables (links, server-side sort and filter)")) {
            if (g_linkedTables) g_linkedTables->Render();
        }

        // FreeType Demo
        if (ImGui::CollapsingHeader("Font Rendering (FreeType) Info")) {
            ImGui::Text("FreeType: ACTIVE");
            if (ImGui::GetIO().Fonts->TexData) {
                ImGui::Text("Font Atlas: %d x %d", ImGui::GetIO().Fonts->TexData->Width,
                            ImGui::GetIO().Fonts->TexData->Height);
            }

            ImGui::Separator();
            ImGui::BulletText("Smoothing logic provided by FreeType engine.");
            ImGui::BulletText("Supports complex glyphs and SVG fonts (via plutosvg).");

#ifdef IMGUI_ENABLE_FREETYPE
            ImGui::TextColored(ImVec4(0, 1, 0, 1), "vcpkg-linked FreeType is strictly enabled.");
#else
            ImGui::TextColored(ImVec4(1, 1, 0, 1), "FreeType might be active via default bundle fallback.");
#endif

            if (ImGui::TreeNode("System Font Browser")) {
                static int selected_font = 0;
                ImGui::Text("Detected Fonts: %zu", g_FontNames.size());

                if (ImGui::BeginListBox("##Fonts", ImVec2(-FLT_MIN, 10 * ImGui::GetTextLineHeightWithSpacing()))) {
                    for (int n = 0; n < (int)g_FontNames.size(); n++) {
                        const bool is_selected = (selected_font == n);
                        if (ImGui::Selectable(g_FontNames[n].c_str(), is_selected)) selected_font = n;

                        // Set the initial focus when opening the combo (scrolling + keyboard navigation focus)
                        if (is_selected) ImGui::SetItemDefaultFocus();
                    }
                    ImGui::EndListBox();
                }

                ImGui::Separator();
                if (selected_font < ImGui::GetIO().Fonts->Fonts.Size) {
                    ImGui::PushFont(ImGui::GetIO().Fonts->Fonts[selected_font]);
                    ImGui::Text("%s", "THE QUICK BROWN FOX JUMPS OVER THE LAZY DOG.");
                    ImGui::Text("%s", "0123456789 !@#$%^&*()");

                    ImGui::Text("Current Font: %s", g_FontNames[selected_font].c_str());
                    ImGui::PopFont();

                    if (ImGui::Button("Use this as Global UI Font")) {
                        g_GlobalFontIdx = selected_font;
                    }
                }
                ImGui::TreePop();
            }


            if (ImGui::TreeNode("Advanced FreeType Settings")) {

                static int hinting_mode = 2; // Default to Light
                const char* modes[] = {"None", "No Hinting", "Light", "Normal", "Mono"};
                if (ImGui::Combo("Hinting Mode", &hinting_mode, modes, IM_ARRAYSIZE(modes))) {
                    // Note: Changing these typically requires rebuilding the font atlas
                    ImGui::GetIO().Fonts->FontLoaderFlags = (1 << hinting_mode);
                    ImGui::TextColored(ImVec4(1, 0.5f, 0, 1), "Settings changed. Atlas needs re-build.");
                }
                ImGui::TreePop();
            }
        }


        // Reactive List Widget Demo
        if (ImGui::CollapsingHeader("Reactive List Widget (Typed Columns)")) {
            if (g_reactiveList && g_reactiveCollection) {
                ImGui::TextColored(ImVec4(0, 1, 0, 1), "Compile-time typed columns (no std::any)");
                ImGui::Text("Collection size: %zu", g_reactiveCollection->size());
                ImGui::Text("Total1 (sum of elem2): %ld", g_reactiveCollection->total1());
                ImGui::Text("Total2 (sum of elem1*elem2): %.2f", g_reactiveCollection->total2());
                ImGui::Separator();

                if (ImGui::Button("Add Random Element")) {
                    double price = faker::number::decimal(1.0, 500.0);
                    long qty = faker::number::integer(1L, 1000L);
                    g_reactiveCollection->push_back(price, qty);
                    RequestReactiveRefresh();
                }
                ImGui::SameLine();
                if (ImGui::Button("Refresh Now")) {
                    RequestReactiveRefresh();
                }

                ImGui::Separator();

                // Bulk insert controls
                static int rlInsertCount = 1;
                ImGui::SetNextItemWidth(120.0f);
                ImGui::InputInt("Elements to add", &rlInsertCount);
                if (rlInsertCount < 1) rlInsertCount = 1;
                if (rlInsertCount > 10000) rlInsertCount = 10000;
                ImGui::SameLine();
                if (ImGui::Button("Add Elements")) {
                    for (int i = 0; i < rlInsertCount; i++) {
                        double price = faker::number::decimal(1.0, 500.0);
                        long qty = faker::number::integer(1L, 1000L);
                        g_reactiveCollection->push_back(price, qty);
                    }
                    RequestReactiveRefresh();
                }

                // Update every Nth element controls
                static int rlUpdateModN = 1;
                static int rlUpdateStartRow = 0;
                ImGui::SetNextItemWidth(120.0f);
                ImGui::InputInt("Update mod N##rl", &rlUpdateModN);
                if (rlUpdateModN < 1) rlUpdateModN = 1;
                if (rlUpdateModN > 10000) rlUpdateModN = 10000;
                ImGui::SameLine();
                ImGui::SetNextItemWidth(120.0f);
                ImGui::InputInt("Start row##rl", &rlUpdateStartRow);
                if (rlUpdateStartRow < 0) rlUpdateStartRow = 0;
                if (rlUpdateStartRow > 10000) rlUpdateStartRow = 10000;
                ImGui::SameLine();
                if (ImGui::Button("Update Elements")) {
                    // Collect all IDs
                    std::vector<std::size_t> ids;
                    for (auto it = g_reactiveCollection->begin(); it != g_reactiveCollection->end(); ++it) {
                        ids.push_back(it->first);
                    }
                    // Update every Nth element starting from startRow index
                    for (int i = rlUpdateStartRow; i < static_cast<int>(ids.size()); i += rlUpdateModN) {
                        double price = faker::number::decimal(1.0, 500.0);
                        long qty = faker::number::integer(1L, 1000L);
                        g_reactiveCollection->elem1Var(ids[i]).value(price);
                        g_reactiveCollection->elem2Var(ids[i]).value(qty);
                    }
                    RequestReactiveRefresh();
                }

                ImGui::Separator();

                g_reactiveList->Render();
            } else {
                ImGui::TextColored(ImVec4(1, 0, 0, 1), "Reactive list not initialized");
            }
        }

        // NATS Demo
        if (ImGui::CollapsingHeader("NATS Messaging Example")) {
            ImGui::InputText("NATS URL", g_natsUrl, sizeof(g_natsUrl));
            if (ImGui::Button("Connect")) {
                g_natsClient.Connect(g_natsUrl);
            }
            ImGui::SameLine();
            if (ImGui::Button("Disconnect")) {
                g_natsClient.Disconnect();
            }

            ImGui::Text("Status: %s", g_natsClient.GetConnectionStatus().c_str());
            std::string lastErr = g_natsClient.GetLastError();
            static std::string s_prevNatsError;
            if (!lastErr.empty() && lastErr != s_prevNatsError) {
                PushStatusLine(g_natsStatusLog, lastErr);
            }
            s_prevNatsError = lastErr;
            RenderStatusWidget("NATS Status", "Clear NATS Status", lastErr, g_natsStatusLog);

            ImGui::Separator();
            ImGui::InputText("Subject", g_natsSubject, sizeof(g_natsSubject));
            if (ImGui::Button("Subscribe")) {
                g_natsClient.Subscribe(g_natsSubject);
                g_natsLog.push_back("Subscribed to " + std::string(g_natsSubject));
            }

            ImGui::Separator();
            ImGui::InputText("Message", g_natsMessage, sizeof(g_natsMessage));
            if (ImGui::Button("Publish")) {
                g_natsClient.Publish(g_natsSubject, g_natsMessage);
                g_natsLog.push_back("Published to " + std::string(g_natsSubject));
            }

            ImGui::Separator();
            ImGui::Text("NATS Log / Messages:");

            // Poll for new messages
            auto newMsgs = g_natsClient.PollMessages();
            for (const auto& m : newMsgs) {
                g_natsLog.push_back("[" + m.subject + "] " + m.data);
            }

            if (ImGui::BeginChild("NatsLog", ImVec2(0, 200), true)) {
                for (const auto& entry : g_natsLog) {
                    ImGui::TextUnformatted(entry.c_str());
                }
                if (ImGui::GetScrollY() >= ImGui::GetScrollMaxY()) ImGui::SetScrollHereY(1.0f);
            }
            ImGui::EndChild();

            if (ImGui::Button("Clear Log")) g_natsLog.clear();
        }
    if (g_GlobalFontIdx < ImGui::GetIO().Fonts->Fonts.Size) {
        ImGui::PopFont();
    }
}


int main(int, char**) {
    // Initialize database (default: memory mode)
    DatabaseManager& g_dbManager = DatabaseManager::Get();
    g_dbManager.Initialize(DatabaseConfig::Memory());

    // Create table and seed data directly (no repository needed!)
    try {
        g_dbManager.GetConnection()("CREATE TABLE IF NOT EXISTS foo (id BIGINT, name TEXT, has_fun BOOLEAN)");
        db::EnsureFooIdIndex(g_dbManager.GetConnection());

        // Seed initial data using sqlpp23 + faker
        for (int i = 1; i <= 5; i++) {
            auto name = std::string(faker::person::fullName());
            bool hasFun = faker::number::integer(0, 1) == 1;
            g_dbManager.GetConnection()(sqlpp::insert_into(test_db::foo)
                .set(test_db::foo.Id = i, test_db::foo.Name = name, test_db::foo.HasFun = hasFun));
        }
    } catch (const std::exception& e) {
        PushUiError("Database seed failed", e);
        PushStatusLine(g_dbStatusLog, std::string("Database seed failed: ") + e.what());
    }

    // Setup Async Table Widget
    g_asyncTable = std::make_unique<db::AsyncTableWidget>();
    g_asyncTable->AddColumn("ID", 80.0f);
    g_asyncTable->AddColumn("Name", 200.0f);
    g_asyncTable->AddColumn("Has Fun", 100.0f);
    g_asyncTable->EnableFilter(true);
    g_asyncTable->EnableCellSelection(true);
    g_asyncTable->FlashChanges();
    g_asyncTable->ShowRowNumbers(true);

    // Set refresh callback (Uses sqlpp23 directly with type erasure!)
    // Define a simple struct to hold typed data
    struct FooTypedData {
        int64_t id;
        std::string name;
        bool hasFun;
    };

    g_asyncTable->SetRefreshCallback([](auto& rows) {
        DatabaseManager& db = DatabaseManager::Get();

        // Execute query - get sqlpp23 result
        auto results = db.GetConnection()(sqlpp::select(sqlpp::all_of(test_db::foo)).from(test_db::foo));

        // Convert sqlpp23 rows with TYPE ERASURE (no FooRepository!)
        for (const auto& sqlppRow : results) {
            // Extract typed values from sqlpp23 row
            int64_t id = sqlppRow.Id;
            std::string name{sqlppRow.Name}; // string_view -> string
            bool hasFun = sqlppRow.HasFun;

            // Create typed data holder
            FooTypedData typedData{id, name, hasFun};

            // Create row with BOTH strings (for display) and typed data (for sorting)
            db::AsyncTableWidget::Row row{
                {std::to_string(id), name, hasFun ? "Yes" : "No"}, // columns
                typedData                                          // userData - MANDATORY!
            };
            row.selectionId = static_cast<std::uint64_t>(id);
            rows.push_back(std::move(row));
        }
    });

    // NEW: Set typed extractors for type-safe sorting!
    // Extract int64 ID for accurate numeric sorting
    g_asyncTable->SetColumnTypedExtractor(0, [](const db::AsyncTableWidget::Row& row) -> std::any {
        if (!row.userData.has_value()) return {};
        try {
            auto& data = std::any_cast<const FooTypedData&>(row.userData);
            return std::any(data.id);
        } catch (const std::bad_any_cast&) {
            return {};
        }
    });

    // Extract string for Name column (enables multi-column sort)
    g_asyncTable->SetColumnTypedExtractor(1, [](const db::AsyncTableWidget::Row& row) -> std::any {
        if (!row.userData.has_value()) return {};
        try {
            auto& data = std::any_cast<const FooTypedData&>(row.userData);
            return std::any(data.name);
        } catch (const std::bad_any_cast&) {
            return {};
        }
    });

    // Extract bool for HasFun column
    g_asyncTable->SetColumnTypedExtractor(2, [](const db::AsyncTableWidget::Row& row) -> std::any {
        if (!row.userData.has_value()) return {};
        try {
            auto& data = std::any_cast<const FooTypedData&>(row.userData);
            return std::any(data.hasFun);
        } catch (const std::bad_any_cast&) {
            return {};
        }
    });

    // Initial load
    g_asyncTable->Refresh();

    // Setup Multi-index LRU AsyncTable model/widget
    g_multiIndexModel = std::make_unique<db::FooMultiIndexTableModel>(5000);
    for (int i = 0; i < 5; ++i) {
        auto name = std::string(faker::person::fullName());
        bool hasFun = faker::number::integer(0, 1) == 1;
        g_multiIndexModel->Upsert(db::FooCacheEntry{static_cast<std::int64_t>(i + 1), name, hasFun});
    }
    g_multiIndexTable = std::make_unique<db::AsyncTableWidget>();
    db::FooMultiIndexTableModel::ConfigureAsyncTableColumns(*g_multiIndexTable);
    g_multiIndexTable->FlashChanges();
    SyncMultiIndexQueryFromUi();
    g_multiIndexTable->SetRefreshCallback([](auto& rows) {
        if (g_multiIndexModel) {
            g_multiIndexModel->BuildAsyncRows(rows, g_multiIndexQuery);
        }
    });
    g_multiIndexTable->Refresh();

    // FlexBuffer table demo. In production, Publish() is called by the
    // external-process transport callback instead of this sample generator.
    g_flexbufferTable = std::make_unique<db::FlexbufferTableWidget<4096>>();
    g_flexbufferTable->AddColumn("id", "ID", 70.0f);
    g_flexbufferTable->AddColumn("symbol", "Symbol", 100.0f);
    g_flexbufferTable->AddColumn("venue", "Venue", 100.0f);
    g_flexbufferTable->AddColumn("price", "Price", 100.0f);
    g_flexbufferTable->EnableFilter(true);
    g_flexbufferTable->EnableCellSelection(true);
    g_flexbufferTable->FlashChanges();
    g_flexbufferTable->ShowRowNumbers(true);
#ifdef KITCHEN_SINK_WITH_NATS_ASIO
    g_natsAsioFlexbuffer = std::make_unique<db::NatsAsioFlexbufferTransport>(*g_flexbufferTable);
#endif
    PublishFlexbufferDemoFrame();

#ifndef __EMSCRIPTEN__
    // Start background refresh thread (every 3 seconds, or on manual trigger)
    g_refreshRunning = true;
    g_refreshThread = std::thread([]() {
        while (g_refreshRunning) {
            {
                std::unique_lock<std::mutex> lock(g_refreshMutex);
                g_refreshCV.wait_for(lock, std::chrono::seconds(3));
            }
            if (!g_refreshRunning) break;
            if (g_asyncTable) {
                g_asyncTable->Refresh();
            }
        }
    });

#endif

    // edit names and flags in place, or delete rows: the model is in memory
    g_multiIndexTable->EnableCellSelection(true);
    g_multiIndexTable->ShowRowNumbers(true);
    g_multiIndexTable->Column(0).readOnly = true;
    g_multiIndexTable->Column(2).boolean = true;
    g_multiIndexTable->Column(2).options = {"Yes", "No"};
    g_multiIndexTable->SetEditCallback([](const std::vector<db::CellEdit>& edits) -> std::string {
        std::string error;
        for (const db::CellEdit& edit : edits) {
            const auto id = static_cast<std::int64_t>(edit.rowId);
            auto entry = g_multiIndexModel->FindByIdNoUpdate(id);
            if (!entry) {
                error = "Row " + std::to_string(id) + " no longer exists";
            } else if (edit.column == 1 && !edit.value.empty()) {
                entry->name = edit.value;
            } else if (edit.column == 2 && (edit.value == "Yes" || edit.value == "No")) {
                entry->hasFun = edit.value == "Yes";
            } else {
                error = edit.column == 1 ? "A name cannot be empty" : "Has Fun is Yes or No";
                continue;
            }
            if (entry) g_multiIndexModel->Upsert(*entry);
        }
        g_multiIndexTable->Refresh();
        return error;
    });
    g_multiIndexTable->SetRemoveRowsCallback([](const std::vector<std::uint64_t>& ids) -> std::string {
        for (const std::uint64_t id : ids) g_multiIndexModel->EraseById(static_cast<std::int64_t>(id));
        g_multiIndexTable->Refresh();
        return {};
    });

    g_linkedTables = std::make_unique<db::LinkedTablesDemo>();

    // Setup Reactive List Widget (phmap-backed collection)
    g_reactiveCollection = std::make_unique<DemoCollection>();
    for (int i = 0; i < 5; i++) {
        double price = faker::number::decimal(1.0, 500.0);
        long qty = faker::number::integer(1L, 1000L);
        g_reactiveCollection->push_back(price, qty);
    }

    g_reactiveList = std::make_unique<db::ReactiveListWidget<DemoCollection>>();
    g_reactiveList->SetColumnHeaders("ID", "Price", "Quantity");
    g_reactiveList->SetColumnWidths(60.0f, 120.0f, 120.0f);
    g_reactiveList->EnableFilter(true);
    g_reactiveList->EnableCellSelection(true);
    g_reactiveList->ShowRowNumbers(true);
    g_reactiveList->SetElem1Formatter([](double v) {
        std::ostringstream oss;
        oss << std::fixed << std::setprecision(2) << v;
        return oss.str();
    });

    // Initial snapshot
    g_reactiveList->Refresh(*g_reactiveCollection);

#ifndef __EMSCRIPTEN__
    // Background refresh thread (1-second interval)
    g_reactiveRefreshRunning = true;
    g_reactiveRefreshThread = std::thread([]() {
        while (g_reactiveRefreshRunning) {
            {
                std::unique_lock<std::mutex> lock(g_reactiveRefreshMutex);
                g_reactiveRefreshCV.wait_for(lock, std::chrono::seconds(1));
            }
            if (!g_reactiveRefreshRunning) break;
            if (g_reactiveList && g_reactiveCollection) {
                g_reactiveList->Refresh(*g_reactiveCollection);
            }
        }
    });

#endif

    // ImmApp handles the setup of HelloImGui, ImGui, Implot, etc.
    HelloImGui::RunnerParams runnerParams;
    runnerParams.callbacks.ShowGui = Gui;
    runnerParams.appWindowParams.windowTitle = "ImGui Bundle Kitchen Sink";
    runnerParams.appWindowParams.windowGeometry.windowSizeState =
        HelloImGui::WindowSizeState::Maximized;
    runnerParams.imGuiWindowParams.defaultImGuiWindowType =
        HelloImGui::DefaultImGuiWindowType::ProvideFullScreenWindow;

    // Load professional system fonts
    runnerParams.callbacks.LoadAdditionalFonts = []() {
        auto& io = ImGui::GetIO();
        io.Fonts->AddFontDefault();

        std::vector<std::string> fontRoots;
#ifdef _WIN32
        fontRoots.push_back("C:\\Windows\\Fonts");
#elif defined(__APPLE__)
        fontRoots.push_back("/Library/Fonts");
        fontRoots.push_back("/System/Library/Fonts");
        fontRoots.push_back("~/Library/Fonts");
#elif defined(__EMSCRIPTEN__)
        fontRoots.push_back("fonts");
#else
        fontRoots.push_back("/usr/share/fonts/truetype");
        fontRoots.push_back("/usr/share/fonts/opentype");
        fontRoots.push_back("~/.local/share/fonts");
#endif

        int count = 0;
        for (const auto& root : fontRoots) {
            if (std::filesystem::exists(root)) {
                for (const auto& entry : std::filesystem::recursive_directory_iterator(
                         root, std::filesystem::directory_options::skip_permission_denied)) {
                    if (count >= 100) break; // Safety cap
                    auto ext = entry.path().extension().string();
                    if (ext == ".ttf" || ext == ".otf" || ext == ".TTF" || ext == ".OTF") {
                        if (io.Fonts->AddFontFromFileTTF(entry.path().string().c_str(), 18.0f)) {
                            g_FontNames.push_back(entry.path().filename().string());
                            count++;
                        }
                    }
                }
            }
            if (count >= 100) break;
        }
#ifdef __EMSCRIPTEN__
        // Assets fonts will be loaded via AssetExists/LoadFont if we want to be explicit,
        // but scan-based loading is already handled by the logic above if the path is correct.
        // In Emscripten, the assets are preloaded into "/assets"
        std::string assetRoot = "/assets/fonts";
        if (std::filesystem::exists(assetRoot)) {
            for (const auto& entry : std::filesystem::recursive_directory_iterator(assetRoot)) {
                if (count >= 100) break;
                auto ext = entry.path().extension().string();
                if (ext == ".ttf" || ext == ".otf" || ext == ".TTF" || ext == ".OTF") {
                    if (io.Fonts->AddFontFromFileTTF(entry.path().string().c_str(), 18.0f)) {
                        g_FontNames.push_back(entry.path().filename().string() + " (WASM Asset)");
                        count++;
                    }
                }
            }
        }
#endif
    };


    // Enable Implot and other components if needed

    ImmApp::AddOnsParams addOnsParams;
    addOnsParams.withImplot = true;
    addOnsParams.withNodeEditor = true;

    ImmApp::Run(runnerParams, addOnsParams);

    // Shutdown: stop background threads and clean up
    if (g_rowUpdate.valid()) {
        g_rowUpdate.wait();
    }
    g_refreshRunning = false;
    g_refreshCV.notify_one();
    if (g_refreshThread.joinable()) {
        g_refreshThread.join();
    }
    g_asyncTable.reset();

    g_reactiveRefreshRunning = false;
    g_reactiveRefreshCV.notify_one();
    if (g_reactiveRefreshThread.joinable()) {
        g_reactiveRefreshThread.join();
    }
    g_reactiveList.reset();
    g_reactiveCollection.reset();
    g_multiIndexTable.reset();
    g_linkedTables.reset();
    g_multiIndexModel.reset();
#ifdef KITCHEN_SINK_WITH_NATS_ASIO
    g_natsAsioFlexbuffer.reset();
#endif
    g_flexbufferTable.reset();

    return 0;
}
