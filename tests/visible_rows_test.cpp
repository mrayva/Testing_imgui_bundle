// the row cache follows new data and filter text, and copy takes exactly the selected rows
#include "database/async_table_widget.h"
#include "database/visible_rows.h"

#include <string>

int main() {
    db::VisibleRows visible;
    int scans = 0;
    auto first = std::make_shared<const int>(0);
    auto odd = [&](int i) { ++scans; return i % 2 == 1; };

    visible.Update(first, 10, "", odd);
    if (visible.size() != 10 || visible[7] != 7 || scans != 0) return 1;
    visible.Update(first, 10, "x", odd);
    visible.Update(first, 10, "x", odd);
    if (visible.size() != 5 || visible[1] != 3 || scans != 10) return 2;
    visible.Update(first, 10, "xy", odd);
    if (scans != 20) return 3;
    auto second = std::make_shared<const int>(0);
    visible.Update(second, 4, "xy", odd);
    if (visible.size() != 2 || scans != 24) return 4;
    visible.Update(second, 4, "", odd);
    if (visible.size() != 4 || visible[2] != 2) return 5;

    ImGui::CreateContext();
    db::AsyncTableWidget table;
    table.AddColumn("name");
    table.EnableSelection(true);
    std::vector<db::AsyncTableWidget::Row> rows;
    for (int i = 0; i < 5; ++i) {
        db::AsyncTableWidget::Row r{{"row" + std::to_string(i)}};
        r.selectionId = 50 - i;
        rows.push_back(r);
    }
    table.SetData(std::move(rows));
    table.GetSelection().SetItemSelected(49, true);
    table.GetSelection().SetItemSelected(47, true);
    table.CopySelectionToClipboard();
    const std::string copied = ImGui::GetClipboardText();
    const auto indices = table.GetSelectedIndices();
    ImGui::DestroyContext();
    if (copied != "name\nrow1\nrow3\n") return 6;
    return indices == std::vector<int>{1, 3} ? 0 : 7;
}
