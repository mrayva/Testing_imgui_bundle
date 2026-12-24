#undef NDEBUG
#include <cassert>

#include "database/database_manager.h"
#include "database/foo_updates.h"

#include <cassert>
#include <stdexcept>
#include <string>
#include <utility>

namespace {

int CountNamed(sqlpp::sqlite3::connection& conn, const std::string& name) {
    int n = 0;
    for (const auto& row : conn(sqlpp::select(test_db::foo.Name).from(test_db::foo))) {
        if (std::string(row.Name) == name) ++n;
    }
    return n;
}

} // namespace

int main() {
    auto& manager = DatabaseManager::Get();
    const bool ready = manager.Initialize(DatabaseConfig::Memory());
    assert(ready);
    auto& conn = manager.GetConnection();
    conn("CREATE TABLE foo (id BIGINT, name TEXT, has_fun BOOLEAN)");
    db::EnsureFooIdIndex(conn);
    db::EnsureFooIdIndex(conn); // safe to repeat
    for (int i = 1; i <= 10; ++i) {
        conn(sqlpp::insert_into(test_db::foo)
                 .set(test_db::foo.Id = i, test_db::foo.Name = "old", test_db::foo.HasFun = false));
    }

    // positions 1, 4, 7
    const auto updated = db::UpdateEveryNthFooRow(conn, 1, 3, [] { return std::pair(std::string("new"), true); });
    assert(updated == 3);
    assert(CountNamed(conn, "new") == 3);

    // a failure part way leaves every row as it was
    int calls = 0;
    bool threw = false;
    try {
        db::UpdateEveryNthFooRow(conn, 0, 1, [&calls] {
            if (++calls == 5) throw std::runtime_error("stop");
            return std::pair(std::string("half"), true);
        });
    } catch (const std::runtime_error&) {
        threw = true;
    }
    assert(threw);
    assert(CountNamed(conn, "half") == 0);
    assert(CountNamed(conn, "new") == 3);

    assert(db::UpdateEveryNthFooRow(conn, 100, 1, [] { return std::pair(std::string("x"), true); }) == 0);
    return 0;
}
