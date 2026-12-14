#pragma once

#include <algorithm>
#include <cstdint>
#include <span>

namespace bookcore {
struct UnicodeRange {
    std::uint32_t first = 0, last = 0x10ffff;
    bool operator==(const UnicodeRange&) const = default;
};
inline bool unicode_contains(std::span<const UnicodeRange> ranges, char32_t scalar) {
    const auto at = std::lower_bound(ranges.begin(), ranges.end(), scalar,
        [](const auto& range, char32_t value) { return range.last < value; });
    return at != ranges.end() && scalar >= at->first;
}
inline bool valid_unicode_ranges(std::span<const UnicodeRange> ranges) {
    if (ranges.empty() || ranges.size() > 256) return false;
    for (std::size_t i = 0; i < ranges.size(); ++i) {
        if (ranges[i].first > ranges[i].last || ranges[i].last > 0x10ffff ||
            (i && ranges[i].first <= ranges[i - 1].last + 1)) return false;
    }
    return true;
}
}
