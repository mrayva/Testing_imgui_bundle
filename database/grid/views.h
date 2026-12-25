#pragma once

#include <charconv>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "filter.h"
#include "totals.h"

namespace db {

// how a grid was arranged, under a name. columns are told by their header, so a view
// still fits when columns have been added, removed or moved since
struct SavedView {
    struct Column {
        std::string name;
        float width = 0.0f; // 0: left as it is
        bool hidden = false;
        Total total = Total::None;
        bool pinned = false; // stays put when the rest scroll sideways
        bool operator==(const Column&) const = default;
    };
    struct Filter {
        std::string column;
        ValueFilter filter; // its column number is not meaningful here
        bool operator==(const Filter&) const = default;
    };
    struct Sort {
        std::string column;
        bool ascending = true;
        bool operator==(const Sort&) const = default;
    };

    std::string name;
    std::string text; // of the filter field
    std::string groupBy; // the column rows are grouped by, if any
    std::vector<Column> columns; // left to right
    std::vector<Filter> filters;
    std::vector<Sort> sorts; // first one first
    bool operator==(const SavedView&) const = default;
};

namespace views_detail {

// a line per item and a tab between fields, so those are escaped in the fields
inline void Field(std::string& out, std::string_view value) {
    out += '\t';
    for (const char c : value) {
        if (c == '\t') out += "\\t";
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (c == '\\') out += "\\\\";
        else out += c;
    }
}

inline std::vector<std::string> Split(std::string_view line) {
    std::vector<std::string> fields(1);
    for (std::size_t i = 0; i < line.size(); ++i) {
        const char c = line[i];
        if (c == '\t') {
            fields.emplace_back();
        } else if (c == '\\' && i + 1 < line.size()) {
            const char next = line[++i];
            fields.back() += next == 't' ? '\t' : next == 'n' ? '\n' : next == 'r' ? '\r' : next;
        } else {
            fields.back() += c;
        }
    }
    return fields;
}

template <typename T>
bool Parse(const std::string& text, T& value) {
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    return error == std::errc() && end == text.data() + text.size();
}

} // namespace views_detail

inline std::string WriteViews(const std::vector<SavedView>& views) {
    using views_detail::Field;
    std::string out = "gridviews\t1\n";
    for (const SavedView& view : views) {
        out += "view";
        Field(out, view.name);
        out += "\ntext";
        Field(out, view.text);
        out += '\n';
        if (!view.groupBy.empty()) {
            out += "groupby";
            Field(out, view.groupBy);
            out += '\n';
        }
        for (const SavedView::Column& column : view.columns) {
            out += "column";
            Field(out, column.name);
            char width[32];
            const auto [end, error] = std::to_chars(width, width + sizeof(width), column.width);
            Field(out, std::string_view(width, error == std::errc() ? end - width : 0));
            Field(out, column.hidden ? "1" : "0");
            Field(out, std::to_string(static_cast<int>(column.total)));
            Field(out, column.pinned ? "1" : "0");
            out += '\n';
        }
        for (const auto& [name, filter] : view.filters) {
            out += "where";
            Field(out, name);
            Field(out, std::to_string(static_cast<int>(filter.kind)));
            Field(out, filter.null ? "1" : "0");
            Field(out, filter.value);
            Field(out, filter.upTo);
            Field(out, filter.label);
            for (const std::string& value : filter.values) Field(out, value);
            out += '\n';
        }
        for (const SavedView::Sort& sort : view.sorts) {
            out += "sort";
            Field(out, sort.column);
            Field(out, sort.ascending ? "1" : "0");
            out += '\n';
        }
    }
    return out;
}

// what WriteViews() wrote. lines that make no sense are passed over, and text of
// another format gives no views
inline std::vector<SavedView> ReadViews(std::string_view text) {
    using views_detail::Parse;
    std::vector<SavedView> views;
    bool known = false;
    while (!text.empty()) {
        const std::size_t end = text.find('\n');
        std::string_view line = text.substr(0, end);
        text.remove_prefix(end == std::string_view::npos ? text.size() : end + 1);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1); // a file edited on Windows
        const std::vector<std::string> f = views_detail::Split(line);
        if (!known) {
            if (f.size() != 2 || f[0] != "gridviews" || f[1] != "1") return {};
            known = true;
        } else if (f[0] == "view" && f.size() == 2) {
            views.push_back({f[1]});
        } else if (views.empty()) {
            continue;
        } else if (f[0] == "text" && f.size() == 2) {
            views.back().text = f[1];
        } else if (f[0] == "groupby" && f.size() == 2) {
            views.back().groupBy = f[1];
        } else if (f[0] == "column" && (f.size() == 5 || f.size() == 6)) { // views from before pinning have 5
            SavedView::Column column{f[1]};
            int total = 0;
            if (!Parse(f[2], column.width) || !Parse(f[4], total)) continue;
            // the negation also turns away a NaN
            if (!(column.width >= 0.0f && column.width <= 100000.0f)) column.width = 0.0f;
            column.hidden = f[3] == "1";
            column.pinned = f.size() == 6 && f[5] == "1";
            if (total >= 0 && total <= static_cast<int>(Total::Max)) column.total = static_cast<Total>(total);
            views.back().columns.push_back(std::move(column));
        } else if (f[0] == "where" && f.size() >= 7) {
            SavedView::Filter where{f[1]};
            int kind = 0;
            if (!Parse(f[2], kind) || kind < 0 || kind > static_cast<int>(ValueFilter::Kind::OneOf)) continue;
            where.filter.kind = static_cast<ValueFilter::Kind>(kind);
            where.filter.null = f[3] == "1";
            where.filter.value = f[4];
            where.filter.upTo = f[5];
            where.filter.label = f[6];
            where.filter.values.assign(f.begin() + 7, f.end());
            std::sort(where.filter.values.begin(), where.filter.values.end()); // Passes() searches it
            views.back().filters.push_back(std::move(where));
        } else if (f[0] == "sort" && f.size() == 3) {
            views.back().sorts.push_back({f[1], f[2] == "1"});
        }
    }
    return views;
}

} // namespace db
