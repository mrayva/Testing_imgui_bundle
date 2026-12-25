#pragma once

#include <algorithm>
#include <charconv>
#include <cmath>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace db {

inline bool ReadNumber(std::string_view text, double& number) {
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), number);
    return error == std::errc() && end == text.data() + text.size() && std::isfinite(number);
}

// which rows one column lets through. a source that answers queries applies these itself
struct ValueFilter {
    enum class Kind {
        Equals,   // value, or NULL with null
        Contains, // value somewhere in it, ignoring the case of ASCII letters
        Range,    // value to upTo, both included; an empty end is open
        OneOf,    // any of values, and NULL with null
    };

    int column = -1;
    std::string value;
    bool null = false;
    std::string label; // of an Equals value, as it was shown
    Kind kind = Kind::Equals;
    std::string upTo;
    std::vector<std::string> values; // sorted
    bool operator==(const ValueFilter&) const = default;

    static ValueFilter Contains(int column, std::string text) {
        ValueFilter filter{column, std::move(text)};
        filter.kind = Kind::Contains;
        return filter;
    }
    // compared as numbers when the end given is one, else as text, so ISO dates work
    static ValueFilter Range(int column, std::string from, std::string upTo) {
        ValueFilter filter{column, std::move(from)};
        filter.kind = Kind::Range;
        filter.upTo = std::move(upTo);
        return filter;
    }
    static ValueFilter OneOf(int column, std::vector<std::string> values, bool null = false) {
        ValueFilter filter{column, {}, null};
        filter.kind = Kind::OneOf;
        std::sort(values.begin(), values.end());
        filter.values = std::move(values);
        return filter;
    }

    bool Passes(std::string_view cell, bool isNull) const {
        switch (kind) {
        case Kind::Equals: return isNull == null && (null || cell == value);
        case Kind::Contains: {
            const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; };
            return !isNull && std::search(cell.begin(), cell.end(), value.begin(), value.end(),
                                          [&](char a, char b) { return lower(a) == lower(b); }) != cell.end();
        }
        case Kind::Range:
            return !isNull && (value.empty() || Compare(cell, value, false) >= 0) &&
                   (upTo.empty() || Compare(cell, upTo, true) <= 0);
        case Kind::OneOf:
            return isNull ? null : std::binary_search(values.begin(), values.end(), cell, std::less<>());
        }
        return true;
    }

    // for the chip: what follows the column's name
    std::string Describe() const {
        switch (kind) {
        case Kind::Equals: return null ? " is " + label : " = " + label;
        case Kind::Contains: return " contains " + value;
        case Kind::Range:
            if (value.empty()) return " <= " + upTo;
            return upTo.empty() ? " >= " + value : " " + value + " to " + upTo;
        case Kind::OneOf: {
            std::string out = " in ";
            const std::size_t shown = std::min<std::size_t>(values.size(), 3);
            for (std::size_t i = 0; i < shown; ++i) out += (i ? ", " : "") + values[i];
            if (null) out += shown ? ", NULL" : "NULL";
            if (values.size() > shown) out += " (+" + std::to_string(values.size() - shown) + ")";
            return shown || null ? out : " in nothing";
        }
        }
        return {};
    }

private:
    // the cell against an end of a range. a number end lets no other text through
    static int Compare(std::string_view cell, std::string_view end, bool upper) {
        double bound = 0, number = 0;
        if (ReadNumber(end, bound)) {
            if (!ReadNumber(cell, number)) return upper ? 1 : -1;
            return number < bound ? -1 : number > bound ? 1 : 0;
        }
        // "up to 2026-03-10" takes in that day's times
        return upper ? cell.substr(0, end.size()).compare(end) : cell.compare(end);
    }
};

} // namespace db
