#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include <sqlpp23/sqlite3/sqlite3.h>
#include <sqlpp23/sqlpp23.h>

#include "schemas/table_foo.h"

namespace db {

// without it every update by id scans the whole table
inline void EnsureFooIdIndex(sqlpp::sqlite3::connection& conn) {
    conn("CREATE INDEX IF NOT EXISTS foo_id ON foo(id)");
}

/**
 * @brief Give every step-th row, from position start, the values makeRow() returns.
 *
 * One transaction, so it is all or nothing. Takes as long as the table is big:
 * call it off the UI thread.
 *
 * @return number of rows updated
 */
template <typename MakeRow>
std::size_t UpdateEveryNthFooRow(sqlpp::sqlite3::connection& conn, std::size_t start,
                                 std::size_t step, MakeRow&& makeRow) {
    std::vector<std::int64_t> ids;
    for (const auto& row : conn(sqlpp::select(test_db::foo.Id).from(test_db::foo))) {
        ids.push_back(row.Id);
    }

    auto transaction = sqlpp::start_transaction(conn);
    std::size_t updated = 0;
    for (std::size_t i = start; i < ids.size(); i += (step ? step : 1)) {
        const std::pair<std::string, bool> values = makeRow();
        conn(sqlpp::update(test_db::foo)
                 .set(test_db::foo.Name = values.first, test_db::foo.HasFun = values.second)
                 .where(test_db::foo.Id == ids[i]));
        ++updated;
    }
    transaction.commit();
    return updated;
}

} // namespace db
