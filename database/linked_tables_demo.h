#pragma once

#include <algorithm>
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
        }
        m_orders.AddColumn("Order", 90.0f);
        m_orders.AddColumn("Customer", 110.0f);
        m_orders.Column(1).linkTo = "customers";
        for (std::size_t column = 0; column < 2; ++column) {
            m_orders.SetColumnTypedExtractor(column, [column](const AsyncTableWidget::Row& row) -> std::any {
                return std::stoi(row.columns[column]);
            });
        }
        std::vector<AsyncTableWidget::Row> orders;
        for (int i = 0; i < 20; ++i) {
            orders.push_back({{std::to_string(5000 + i), std::to_string(101 + (i * 5) % 8)}});
            orders.back().selectionId = 5000 + i;
        }
        m_orders.SetData(std::move(orders));
        m_orders.SetLinkCallback([this](const CellLink& link) {
            m_serverCustomers.ClearValueFilters();
            m_serverCustomers.AddValueFilter({0, link.value, false, link.value});
        });

        m_serverCustomers.AddColumn("ID", 70.0f);
        m_serverCustomers.AddColumn("Name", 120.0f);
        m_serverCustomers.AddColumn("City", 120.0f);
        m_serverCustomers.SetQueryCallback([this](const GridQuery& query) { Answer(query); });
        m_serverCustomers.SetPageSize(25); // asks for the first page
    }

    void Render() {
        const float height = ImGui::GetTextLineHeightWithSpacing() * 12;
        ImGui::TextUnformatted("Orders: the arrow on a customer number goes to that customer.");
        if (ImGui::BeginChild("orders", ImVec2(0, height))) m_orders.Render();
        ImGui::EndChild();
        ImGui::TextUnformatted("Customers: sorted, filtered and paged at the source (filter applies on Enter).");
        if (ImGui::BeginChild("customers", ImVec2(0, height))) m_serverCustomers.Render();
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

    // what would be a WHERE, an ORDER BY and a LIMIT
    void Answer(const GridQuery& query) {
        std::vector<const Customer*> found;
        for (const Customer& customer : m_customers) {
            const bool matches =
                query.filter.empty() || customer.name.find(query.filter) != std::string::npos ||
                customer.city.find(query.filter) != std::string::npos ||
                std::to_string(customer.id).find(query.filter) != std::string::npos;
            const bool values = std::all_of(query.values.begin(), query.values.end(), [&](const ValueFilter& f) {
                return !f.null && customer.Field(f.column) == f.value;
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
    AsyncTableWidget m_orders, m_serverCustomers; // destroyed first: they call back into us
};

} // namespace db
