#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>

namespace db {

struct GridSort {
    int column = -1;
    bool ascending = true;
    bool operator==(const GridSort&) const = default;
};

// one immutable set of rows. a new data set is a new source
class GridSource {
public:
    virtual ~GridSource() = default;

    virtual int RowCount() const = 0;
    // identifies a row across data sets
    virtual std::uint64_t RowId(int row) const { return static_cast<std::uint64_t>(row); }
    // text of a cell on screen; may format into scratch. UI thread
    virtual std::string_view Text(int row, int col, std::string& scratch) const = 0;
    // does the row pass the filter box. may run on the view worker
    virtual bool Matches(int row, std::string_view filter) const = 0;
    // "row a comes before row b", or empty when these columns cannot be sorted.
    // may run on the view worker and may throw
    virtual std::function<bool(int, int)> Less(const GridSort* sorts, int count) const = 0;
};

} // namespace db
