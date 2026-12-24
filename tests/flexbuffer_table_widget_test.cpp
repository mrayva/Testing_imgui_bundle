#include "database/flexbuffer_table_widget.h"

#include <array>
#include <cstdint>

int main() {
    db::FlexbufferTableWidget<1024> widget;
    widget.AddColumn("id", "ID");
    widget.AddColumn("symbol", "Symbol");
    widget.AddColumn("price", "Price");

    flexbuffers::Builder builder;
    builder.Map([&]() {
        builder.Vector("rows", [&]() {
            builder.Map([&]() {
                builder.Int("id", 7);
                builder.String("symbol", "AAPL");
                builder.Double("price", 181.25);
            });
            builder.Map([&]() {
                builder.Int("id", 8);
                builder.String("symbol", "MSFT");
                builder.Double("price", 412.50);
            });
        });
    });
    builder.Finish();

    if (!widget.Publish(builder)) return 1;
    widget.Sync();
    if (widget.GetRowCount() != 2) return 2;
    if (widget.GetCell(0, 0) != "7" || widget.GetCell(0, 1) != "AAPL") return 3;

    std::array<std::uint8_t, 1025> oversized{};
    if (widget.Publish(oversized.data(), oversized.size())) return 4;
    widget.Sync();
    if (widget.MissedCount() == 0) return 5;

    const std::uint8_t junk[] = {0xff, 0xff, 0xff, 0xff, 0x24, 0x01};
    const std::size_t dropped = widget.MissedCount();
    if (!widget.Publish(junk, sizeof(junk))) return 6;
    widget.Sync();
    if (widget.GetRowCount() != 2 || widget.MissedCount() != dropped + 1) return 7;

    // random and damaged bytes must never reach the reader unverified
    std::uint32_t seed = 1;
    const auto next = [&seed] { return static_cast<std::uint8_t>((seed = seed * 1103515245u + 12345u) >> 16); };
    const auto& good = builder.GetBuffer();
    for (int i = 0; i < 20000; ++i) {
        std::vector<std::uint8_t> bytes = good;
        if (i % 2) {
            for (int k = 0; k < 4; ++k) bytes[(next() << 8 | next()) % bytes.size()] = next();
        } else {
            bytes.resize(1 + next() % 64);
            for (auto& b : bytes) b = next();
        }
        widget.Publish(bytes.data(), bytes.size());
        widget.Sync();
    }
    return 0;
}
