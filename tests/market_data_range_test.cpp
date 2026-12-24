// an inverted time range is an empty result, not a walk off the index
#include "database/market_data_multi_index_table_model.h"

int main() {
    db::MarketDataMultiIndexTableModel model(100);
    for (int i = 1; i <= 10; ++i)
        model.Upsert({i, "A", "V", i * 10, 1.0});
    db::MarketDataMultiIndexTableModel::Query q;
    q.symbolEq = "A";
    q.venueEq = "V";
    std::vector<db::AsyncTableWidget::Row> out;
    for (auto order : {db::MarketDataMultiIndexTableModel::Order::TsAsc,
                       db::MarketDataMultiIndexTableModel::Order::TsDesc}) {
        q.order = order;
        q.minTs = 80;
        q.maxTs = 30;
        model.BuildAsyncRows(out, q);
        if (!out.empty())
            return 1;
        q.minTs = 30;
        q.maxTs = 80;
        model.BuildAsyncRows(out, q);
        if (out.size() != 6)
            return 2;
    }
    return 0;
}
