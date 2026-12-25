#pragma once

#include <chrono>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <system_error>
#include <thread>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "async_table_widget.h"

namespace db {

// orders link to customers. the customers table does what a database-backed one would:
// sorting and filtering happen where the data is, here a vector standing in for a server
class LinkedTablesDemo {
public:
    LinkedTablesDemo() {
        const char* cities[] = {"Lisbon", "Oslo", "Kyoto", "Quito"};
        const char* names[] = {"Ada", "Brook", "Chen", "Dara", "Emil", "Fay", "Gus", "Hana"};
        for (int i = 0; i < 240; ++i) m_customers.push_back({101 + i, names[i % 8], cities[(i * 3 + i / 8) % 4]});

        for (AsyncTableWidget* table : {&m_orders, &m_serverCustomers}) {
            table->EnableFilter(true);
            table->EnableCellSelection(true);
            table->ShowRowNumbers(true);
            table->EnableHorizontalScroll(); // and so columns can be pinned
        }
        m_orders.AddColumn("Order", 90.0f);
        m_orders.AddColumn("Customer", 110.0f);
        m_orders.Column(1).linkTo = "customers";
        m_orders.AddColumn("Placed", 170.0f);
        m_orders.Column(2).date = m_orders.Column(2).time = true;
        m_orders.Column(0).readOnly = true;
        m_orders.Column(0).total = Total::Count;
        m_orders.SetExportCallback([](const std::string& csv) { return Export("orders", csv); });
        KeepViews(m_orders, "orders");
        KeepViews(m_serverCustomers, "customers");
        for (int i = 0; i < 8; ++i) m_orders.Column(1).options.push_back(std::to_string(101 + i));
        m_orders.SetSaveCallback([this](const GridChangeSet& changes, const SaveDone& done) {
#ifdef __EMSCRIPTEN__
            done(SaveOrders(changes)); // the web build has no threads
#else
            // as a slow database would. the table is locked until done, so only
            // this thread has the orders meanwhile
            m_saver = std::jthread([this, changes, done] {
                std::this_thread::sleep_for(std::chrono::milliseconds(800));
                done(SaveOrders(changes));
            });
#endif
        });
        for (std::size_t column = 0; column < 2; ++column) {
            m_orders.SetColumnTypedExtractor(column, [column](const AsyncTableWidget::Row& row) -> std::any {
                return std::stoi(row.columns[column]);
            });
        }
        m_orders.SetColumnTypedExtractor(2, [](const AsyncTableWidget::Row& row) -> std::any {
            return row.columns[2];
        });
        for (int i = 0; i < 20; ++i) {
            char placed[40];
            std::snprintf(placed, sizeof(placed), "2026-%02d-%02d %02d:%02d", 1 + i % 12, 1 + (i * 7) % 28,
                          8 + i % 10, (i * 13) % 60);
            m_orderRows[m_nextOrder++] = {std::to_string(101 + (i * 5) % 8), placed};
        }
        ShowOrders();
        m_orders.SetLinkCallback([this](const CellLink& link) {
            m_serverCustomers.ClearValueFilters();
            m_serverCustomers.AddValueFilter({0, link.value, false, link.value});
        });

        ShowTeam();

        m_serverCustomers.AddColumn("ID", 70.0f);
        m_serverCustomers.AddColumn("Name", 120.0f);
        m_serverCustomers.AddColumn("City", 120.0f);
        m_serverCustomers.Column(1).group = m_serverCustomers.Column(2).group = "Details";
        m_orders.Column(1).group = m_orders.Column(2).group = "Details";
        m_orders.EnableGrouping();
        m_serverCustomers.SetQueryCallback([this](const GridQuery& query) { Answer(query); });
        m_serverCustomers.SetPageSize(25); // asks for the first page
    }

    void Render() {
        const float height = ImGui::GetTextLineHeightWithSpacing() * 12;
        ImGui::TextUnformatted("Orders: changes wait until Save (Ctrl+Z undoes; right click adds and deletes rows).");
        if (ImGui::BeginChild("orders", ImVec2(0, height))) m_orders.Render();
        ImGui::EndChild();
        ImGui::TextUnformatted("Customers: sorted, filtered and paged at the source (filter applies on Enter).");
        if (ImGui::BeginChild("customers", ImVec2(0, height))) m_serverCustomers.Render();
        ImGui::EndChild();
        ImGui::TextUnformatted("Team: a tree, by who each reports to (click an arrow to fold).");
        if (ImGui::BeginChild("team", ImVec2(0, height))) m_team.Render();
        ImGui::EndChild();
    }

private:
    struct Customer {
        int id;
        std::string name, city;
        std::string Field(int column) const {
            return column == 0 ? std::to_string(id) : column == 1 ? name : city;
        }
    };

    // a file not there yet, so nothing is overwritten
    static std::string Export(const std::string& name, const std::string& csv) {
#ifdef __EMSCRIPTEN__
        ImGui::SetClipboardText(csv.c_str()); // a browser has no folder to write to
        return name + " copied to the clipboard";
#else
        std::string path = name + ".csv";
        for (int n = 2; std::filesystem::exists(path); ++n) path = name + "-" + std::to_string(n) + ".csv";
        std::ofstream file(path, std::ios::binary);
        file << csv;
        file.close();
        return file ? "saved " + path : "could not write " + path;
#endif
    }

    // saved views last between runs, in a small file of their own. the web build
    // has nowhere to keep them past the page
    static void KeepViews(AsyncTableWidget& table, const std::string& name) {
#ifdef __EMSCRIPTEN__
        static_cast<void>(name);
        table.EnableSavedViews();
#else
        const std::string path = name + ".views";
        std::ifstream in(path, std::ios::binary);
        if (in) {
            std::ostringstream text;
            text << in.rdbuf();
            table.LoadViews(text.str());
        }
        table.EnableSavedViews([path](const std::string& text) {
            // written aside first, so a failure leaves the old file
            const std::string part = path + ".part";
            std::ofstream out(part, std::ios::binary | std::ios::trunc);
            out << text;
            out.close();
            std::error_code error;
            if (out) std::filesystem::rename(part, path, error);
            if (!out || error) std::fprintf(stderr, "could not write %s\n", path.c_str());
        });
#endif
    }

    struct Order {
        std::string customer, placed;
    };

    // all of it or none, as a transaction would
    std::string SaveOrders(const GridChangeSet& changes) {
        std::map<int, Order> next = m_orderRows;
        int number = m_nextOrder;
        for (const CellChange& edit : changes.edits) {
            const auto it = next.find(static_cast<int>(edit.rowId));
            if (it == next.end()) continue;
            if (edit.null || edit.value.empty()) return "Order " + std::to_string(it->first) + " needs a customer and a time";
            (edit.column == 1 ? it->second.customer : it->second.placed) = edit.value;
        }
        for (const auto& values : changes.added) {
            if (!values[1] || !values[2] || values[2]->empty()) return "A new order needs a customer and a time";
            next[number++] = {*values[1], *values[2]};
        }
        for (const std::uint64_t id : changes.removed) next.erase(static_cast<int>(id));
        m_orderRows = std::move(next);
        m_nextOrder = number;
        ShowOrders();
        return {};
    }

    void ShowOrders() {
        std::vector<AsyncTableWidget::Row> orders;
        for (const auto& [number, order] : m_orderRows) {
            orders.push_back({{std::to_string(number), order.customer, order.placed}});
            orders.back().selectionId = number;
        }
        m_orders.SetData(std::move(orders));
    }

    void ShowTeam() {
        m_team.EnableFilter(true);
        m_team.EnableCellSelection(true);
        m_team.ShowRowNumbers(true);
        m_team.AddColumn("ID", 50.0f);
        m_team.AddColumn("Name", 200.0f);
        m_team.AddColumn("Reports to", 100.0f);
        m_team.AddColumn("Budget", 90.0f);
        m_team.Column(3).total = Total::Sum;
        m_team.AddColumn("Role", 110.0f);
        m_team.SetColumnIcons(4, [this](const AsyncTableWidget::Row& row) { return RoleIcon(row.columns[4]); });
        for (std::size_t column = 0; column < 5; ++column) {
            const bool number = column != 1 && column != 4;
            m_team.SetColumnTypedExtractor(column, [column, number](const AsyncTableWidget::Row& row) -> std::any {
                if (!number) return row.columns[column];
                return row.columns[column].empty() ? 0 : std::stoi(row.columns[column]);
            });
        }
        const std::pair<const char*, int> people[] = {
            {"Ada", 0},   {"Brook", 1}, {"Chen", 1}, {"Dara", 2},  {"Emil", 2},
            {"Fay", 3},   {"Gus", 4},   {"Hana", 4}, {"Ivo", 0},   {"June", 9},
        };
        std::vector<AsyncTableWidget::Row> rows;
        for (int id = 1; const auto& [name, boss] : people) {
            const char* role = id == 1 || id == 9 ? "Lead" : id == 5 || id == 10 ? "Design" : "Engineer";
            rows.push_back({{std::to_string(id), name, boss ? std::to_string(boss) : "", std::to_string(10 * id), role}});
            rows.back().selectionId = static_cast<std::uint64_t>(id++);
        }
        m_team.SetData(std::move(rows));
        m_team.ShowTree(0, 2, 1);
    }

    // a diamond, a square or a circle, painted into the font atlas so that every
    // backend has them without loading an image file
    AsyncTableWidget::CellIcon RoleIcon(const std::string& role) {
        constexpr int size = 14;
        const int shape = role == "Lead" ? 0 : role == "Design" ? 1 : 2;
        ImFontAtlas* atlas = ImGui::GetIO().Fonts;
        ImFontAtlasRect rect;
        if (m_iconAtlas != atlas || !atlas->GetCustomRect(m_icons[shape], &rect)) {
            m_iconAtlas = atlas;
            m_icons[shape] = atlas->AddCustomRect(size, size, &rect);
            if (m_icons[shape] == ImFontAtlasRectId_Invalid) return {};
            const ImU32 colors[] = {IM_COL32(240, 180, 40, 255), IM_COL32(200, 100, 220, 255),
                                    IM_COL32(70, 160, 240, 255)};
            ImTextureData* texture = atlas->TexData;
            for (int y = 0; y < size; ++y) {
                for (int x = 0; x < size; ++x) {
                    const float dx = x - (size - 1) / 2.0f, dy = y - (size - 1) / 2.0f;
                    const bool inside = shape == 0   ? std::abs(dx) + std::abs(dy) <= size / 2.0f
                                        : shape == 1 ? std::max(std::abs(dx), std::abs(dy)) <= size * 0.36f
                                                     : dx * dx + dy * dy <= size * size / 4.6f;
                    const ImU32 color = inside ? colors[shape] : colors[shape] & ~IM_COL32_A_MASK;
                    void* pixel = texture->GetPixelsAt(rect.x + x, rect.y + y);
                    if (texture->BytesPerPixel == 4) {
                        *static_cast<ImU32*>(pixel) = color;
                    } else {
                        *static_cast<unsigned char*>(pixel) = inside ? 255 : 0;
                    }
                }
            }
        }
        return {atlas->TexRef, {size, size}, rect.uv0, rect.uv1};
    }

    // what would be a WHERE, an ORDER BY and a LIMIT
    void Answer(const GridQuery& query) {
        std::vector<const Customer*> found;
        for (const Customer& customer : m_customers) {
            const bool matches =
                query.filter.empty() || customer.name.find(query.filter) != std::string::npos ||
                customer.city.find(query.filter) != std::string::npos ||
                std::to_string(customer.id).find(query.filter) != std::string::npos;
            const bool values = std::all_of(query.values.begin(), query.values.end(), [&](const ValueFilter& f) {
                return f.Passes(customer.Field(f.column), false);
            });
            if (matches && values) found.push_back(&customer);
        }
        std::stable_sort(found.begin(), found.end(), [&](const Customer* a, const Customer* b) {
            for (const GridSort& sort : query.sorts) {
                const std::string x = a->Field(sort.column), y = b->Field(sort.column);
                if (x != y) return sort.ascending ? x < y : y < x; // ids are all three digits
            }
            return false;
        });
        const std::size_t first = std::min(found.size(), static_cast<std::size_t>(query.page) * query.pageSize);
        const std::size_t end = std::min(found.size(), first + query.pageSize);
        std::vector<AsyncTableWidget::Row> rows;
        for (std::size_t i = first; i < end; ++i) {
            const Customer* customer = found[i];
            rows.push_back({{std::to_string(customer->id), customer->name, customer->city}});
            rows.back().selectionId = static_cast<std::uint64_t>(customer->id);
        }
        m_serverCustomers.SetData(std::move(rows), query.revision, static_cast<std::int64_t>(found.size()));
    }

    std::vector<Customer> m_customers;
    std::map<int, Order> m_orderRows; // by order number
    int m_nextOrder = 5000;
    ImFontAtlas* m_iconAtlas = nullptr; // the one the icons below are in
    ImFontAtlasRectId m_icons[3] = {-1, -1, -1};
    AsyncTableWidget m_orders, m_serverCustomers, m_team; // destroyed first: they call back into us
#ifndef __EMSCRIPTEN__
    std::jthread m_saver; // last: joined before the tables it publishes to go
#endif
};

} // namespace db
