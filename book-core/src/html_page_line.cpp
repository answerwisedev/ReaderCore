#include "html_page_line.h"

#include <algorithm>
#include <cmath>

namespace bookcore::html::typeset {

bool has_first_line(const Block& b) {
    return std::ranges::any_of(b.pieces, [](const auto& piece) { return !piece.first_line.empty(); });
}

// A hanging line starts at the page edge at most. An indent far beyond it
// is there to hide the text, which a reader still shows.
float first_indent(const Block& b, float width, const PageOptions& options) {
    if (b.indent >= 0 || options.fixed_canvas) return std::min(b.indent, width);
    return -b.indent > b.hang + width ? 0.f : std::max(b.indent, -b.hang);
}

// A long word in a narrow box runs out of it, as in CSS, but never off
// the page: a reader breaks it there even if the author did not ask.
float text_limit(const Block& b, float room, const PageOptions& options) {
    return b.breaks_words ? 0.f : options.fixed_canvas ? std::numeric_limits<float>::infinity() : room;
}

// Room for the left or right edge of a frame beside a cell.
void add_edge(Cell& cell, const InlineFrame& frame, std::uint32_t bit, bool left) {
    const float room = left ? frame.start_edge() : frame.end_edge();
    (left ? cell.opens : cell.closes) |= bit;
    (left ? cell.lead : cell.trail) += room;
    cell.advance += room;
}

// Whether the annotation is on the side where the line starts.
bool noted_before(const Axes& axes, const Atom& a) {
    const bool under = a.marks ? a.marks_under : a.ruby && a.ruby->ruby_under;
    return (axes.mode != WritingMode::VerticalLr) != under;
}

// The em boxes of an atom's base across the row it is painted in.
std::pair<float, float> base_extent(const Axes& axes, const Atom& a, float row, float baseline) {
    float top = row, bottom = 0;
    for (const auto& cell : a.base.cells) {
        const float ascent = axes.vertical() && !cell.image ? cell.size / 2 : cell.ascent;
        const float shift = cell.image ? 0.f :
            (axes.mode == WritingMode::VerticalLr ? cell.baseline_shift : -cell.baseline_shift);
        float at = (baseline ? baseline - ascent : (row - cell.size) / 2) + shift;
        // Annotations stand off the em boxes of the faces that draw it.
        if (!axes.vertical() && cell.command.shaped_text && cell.command.shaped_text->em_ascent > 0)
            at += ascent - cell.command.shaped_text->em_ascent;
        top = std::min(top, at);
        bottom = std::max(bottom, at + cell.size);
    }
    return {top, bottom};
}

} // namespace bookcore::html::typeset
