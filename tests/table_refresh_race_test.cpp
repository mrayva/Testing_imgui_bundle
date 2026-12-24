// refreshes running under rendering and inserts; meant to be run under ThreadSanitizer
// (-DCMAKE_CXX_FLAGS=-fsanitize=thread), where a race fails the run
#include "database/async_table_widget.h"
#include "database/flexbuffer_table_widget.h"
#include "database/reactive_list_widget.h"
#include "database/reactive_two_field_collection.h"

#include <atomic>
#include <thread>

int main() {
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = {1280, 800};
    io.DeltaTime = 1.0f / 60;
    io.IniFilename = nullptr;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;

    db::AsyncTableWidget table;
    table.AddColumn("ID");
    table.SetColumnTypedExtractor(0, [](const auto& row) { return std::any(row.columns[0]); });
    table.SetRefreshCallback([](auto& rows) {
        for (int i = 0; i < 200; ++i)
            rows.push_back(db::AsyncTableWidget::Row{{"a long enough cell value " + std::to_string(i)}});
    });
    table.Refresh();

    using Collection = reactive::ReactiveTwoFieldCollection<double, long>;
    Collection collection;
    db::ReactiveListWidget<Collection> list;
    std::vector<Collection::id_type> ids;

    db::FlexbufferTableWidget<1024> flex;
    flex.AddColumn("id", "ID");
    flexbuffers::Builder frameBytes;
    frameBytes.Map([&] {
        frameBytes.Vector("rows", [&] { frameBytes.Map([&] { frameBytes.Int("id", 1); }); });
    });
    frameBytes.Finish();

    std::atomic<bool> stop{false};
    std::thread refresher([&] {
        while (!stop) {
            table.Refresh();
            list.Refresh(collection);
            flex.Publish(frameBytes);
        }
    });
    for (int i = 0; i < 300; ++i) {
        ids.push_back(collection.push_back(1.5, i));
        collection.elem2Var(ids[i / 2]).value(i);
        if (i % 7 == 6)
            collection.erase(collection.push_back(2.5, i));
        flex.Publish(frameBytes);
        flex.Sync();
        const auto direction = i % 2 ? ImGuiSortDirection_Ascending : ImGuiSortDirection_Descending;
        table.SetSort(0, direction);
        list.SetSort(1, direction);
        ImGui::NewFrame();
        ImGui::Begin("w");
        table.Render();
        list.Render();
        flex.Render();
        ImGui::End();
        ImGui::Render();
    }
    stop = true;
    refresher.join();
    ImGui::DestroyContext();
    return flex.GetRowCount() == 1 ? 0 : 1;
}
