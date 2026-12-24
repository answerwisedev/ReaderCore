#pragma once

#include "book/core/html_pages.h"
#include <span>

namespace bookcore::html::detail {

// A box made as wide as its text, such as a table column, is placed in
// single precision. A rounding step must not break its line or its word.
inline constexpr double line_rounding = .002;

// A discretionary break never changes the width of an unbroken word. Prefix
// and suffix are measured by shaping the two real fragments independently.
struct Discretionary {
    std::uint32_t byte = 0;
    float prefix = 0, suffix = 0, mark = 0;
    // Oversized words can span three or more lines. Entry i includes
    // the hyphen after the part from the i-th earlier cut to this one.
    std::vector<float> internal;
};

struct ParagraphItem {
    float width = 0;
    bool break_after = false, space = false, mandatory = false;
    std::vector<Discretionary> cuts;
    // Font-provided reduction only when this and the preceding whole
    // item share a line. Neither side is trimmed at a break between them.
    double join_before = 0;
    // What closing punctuation can give up when a line that would be too
    // long without it ends here. A forced end keeps the full width.
    double hang = 0;
    // What opening punctuation gives up at the start of a soft line.
    double lead = 0;
    // What a hyphen adds where a soft line ends after the whole item.
    double tail = 0;
};

struct LineEnd {
    // Number of complete items, plus an optional UTF-8 prefix of the next.
    std::size_t next = 0;
    std::uint32_t byte = 0;
    bool mark = false;
    bool operator==(const LineEnd&) const = default;
};

struct LinePlan {
    std::vector<LineEnd> lines;
    ParagraphStats stats;
};

struct LineOptions {
    float width = 0, indent = 0;
    bool justify = false;
    ParagraphStrategy strategy = ParagraphStrategy::Greedy;
    // Total inline extent left by floats on each line, before first-line
    // indentation. After this prefix, all lines use width.
    std::span<const float> measures{};
    // Confirmed breaks in the original item stream. With a nonempty prefix,
    // measures starts at the first unconfirmed line, without indentation.
    // The result includes both the confirmed breaks and the new suffix.
    std::span<const LineEnd> frozen{};
    // Text with no allowed break runs out of the line, up to this extent.
    // Only longer text is broken where it should not be.
    float limit = 0;
};

// Optimized justified lines may give up at most a fifth of the font's
// natural word-space width. The bound has no device-pixel dependency.
inline constexpr double max_space_shrink = .20;

// Widths in the original document's CSS units. The optimizer's objective
// uses ratios only, so it is invariant under uniform device scaling.
LinePlan plan_lines(std::span<const ParagraphItem> items, const LineOptions& options,
                    const std::function<void()>& check_cancelled);

} // namespace bookcore::html::detail
