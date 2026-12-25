#pragma once

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <string>
#include <string_view>

namespace db {

enum class Total { None, Count, Sum, Average, Min, Max };

inline constexpr const char* kTotalNames[] = {"None", "Count", "Sum", "Average", "Min", "Max"};

// running figures over some values. NULLs are not given to it
struct Tally {
    std::size_t values = 0;  // every one
    std::size_t numbers = 0; // those that read as a finite number
    double sum = 0, low = 0, high = 0;

    void Add(std::string_view value) {
        ++values;
        double number = 0;
        const auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), number);
        if (error != std::errc() || end != value.data() + value.size() || !std::isfinite(number)) return;
        low = numbers ? std::min(low, number) : number;
        high = numbers ? std::max(high, number) : number;
        sum += number;
        ++numbers;
    }

    static std::string Number(double value) {
        char text[32];
        std::snprintf(text, sizeof(text), "%.15g", value);
        return text;
    }

    // "Sum 12", or nothing when there is no such figure
    std::string Text(Total total) const {
        if (total == Total::None || (total != Total::Count && numbers == 0)) return {};
        const double value = total == Total::Count     ? static_cast<double>(values)
                             : total == Total::Sum     ? sum
                             : total == Total::Average ? sum / static_cast<double>(numbers)
                             : total == Total::Min     ? low
                                                       : high;
        return std::string(kTotalNames[static_cast<int>(total)]) + " " + Number(value);
    }
};

} // namespace db
