#pragma once
// A paragraph on its way from text to paint: atoms, the lines they are
// broken into, and where the painting of them has got to. ParagraphBuilder
// fills it, LinePainter paints from it, and the pager decides what goes where.

#include "html_page_bidi.h"
#include "html_page_deferred.h"
#include "html_page_float_box.h"
#include "html_page_math.h"
#include "html_page_model.h"
#include "html_page_vertical.h"
#include "html_paragraph.h"

#include <limits>
#include <memory>
#include <optional>
#include <unordered_map>
#include <utility>
#include <vector>

namespace bookcore::html::typeset {

struct LineMetrics {
    std::size_t begin, end;
    // The row of base text, the line, and where the row starts in it.
    float base, extent, lead = 0;
    float reach = 0;  // of its annotations into the line above
    float baseline = 0, above = -1e6f, below = -1e6f;
    bool has_image = false;
    bool has_math = false;
    bool has_shift = false;
};

// An atomic inline-block laid out by the local subtree layout (M3 A).
struct InlineBoxLayout {
    const InlineBlockBox* box = nullptr;
    std::vector<LocalLine> lines;
    float content_width = 0, content_height = 0;
    // Boxes positioned in it, from the corner of its padding box.
    struct Overlay {
        std::shared_ptr<const InlineBoxLayout> layout;
        std::shared_ptr<const InlineBlockBox> owned;
        float u = 0, v = 0;
        int level = 0;
    };
    std::vector<Overlay> overlays;
};

// One piece of a row: shaped text, a picture, a formula or a box.
struct Cell {
    Command command{};
    const detail::InlineImage* image = nullptr;
    float advance = 0, size = 0, leading = 0, ascent = 0;
    float baseline_shift = 0;
    float rise = 0, fall = 0;  // of the faces that draw it, for a normal line height
    float offset = 0, slide = 0; // position:relative, across and along the line, painted only
    // Start and end border and padding of the inline box this cell opens
    // or closes, included in `advance` (M3 A).
    float lead = 0, trail = 0;
    // The frames around this cell, a bit each from the innermost, whose left
    // or right edge it carries, and its content area's height.
    std::uint32_t opens = 0, closes = 0;
    float area = 0;
    bool hidden = false;
    std::uint32_t background = 0;
    TextDecorationsRef decorations;
    std::shared_ptr<const InlineFrame> frame;
    FadeRef fade;
    TextShadows shadows;
    std::uint32_t color = 0;
    std::shared_ptr<const InlineBoxLayout> inline_box;
    std::shared_ptr<const MathLayout> math;
};

struct MarkAdjustment {
    std::size_t boundary, index;
    Cell alternate;
};
struct PunctuationTrims {
    std::vector<MarkAdjustment> joins;               // beside other punctuation
    std::vector<std::pair<std::size_t, Cell>> ends;  // at the end of a full line
    std::vector<std::pair<std::size_t, Cell>> starts;  // at the start of a soft line
    // A long annotation over or under the neighbour of its base.
    struct Overhang { std::size_t boundary, index; float amount; };
    std::vector<Overhang> overhangs;
    bool empty() const { return joins.empty() && ends.empty() && starts.empty() && overhangs.empty(); }
};

struct Row {
    std::vector<Cell> cells;
    float advance = 0, size = 0, leading = 0;
    void add(Cell cell) {
        advance += cell.advance;
        size = std::max(size, cell.size);
        leading = std::max(leading, cell.leading);
        cells.push_back(std::move(cell));
    }
};

// What a line does not divide without a hyphen, with its annotation.
struct Atom {
    Row base, annotation;
    std::size_t end = 0;
    bool legal = false, newline = false, space = false, line_end = false;
    const Span* span = nullptr;
    const Source* ruby = nullptr;
    std::uint32_t offset = 0;
    Orientation orientation = Orientation::R;
    bool rtl = false;
    bool edge = false, opening = false;  // of an inline box without text there
    bool marks = false, marks_under = false;  // the annotation is emphasis marks
    // Where the word may break as it stands, such as after its hyphens.
    std::vector<std::uint32_t> inner;
    // How far the annotation reaches over the text before and after.
    float hang_start = 0, hang_end = 0;
    float measure() const { return marks ? base.advance : std::max(base.advance, annotation.advance); }
    float advance() const { return measure() - hang_start - hang_end; }
};

// Only while a float can change the next sheet's measure, retain the
// unbroken paragraph before justification, image fitting and discretionary
// cuts. Glyph data is shared. The selected boxes are independent copies.
struct ReflowInput {
    static constexpr std::size_t limit = 4096;
    const Block* source;
    std::size_t cost;
    bool capped;
    std::vector<Atom> original;
    std::vector<detail::ParagraphItem> items;
    PunctuationTrims trims;
};

using CaptionPart = FloatPart;

// The paragraph being laid out. A citation can require another paragraph
// while its own line is still being fitted. Swap only this workspace, never
// the document, font handles, confirmed commands or the source continuation.
struct ParagraphBuffer {
    std::vector<CaptionPart> caption_parts;
    std::vector<BlockStack> float_parts;
    float measure = 0;
    std::vector<float> measures;
    std::size_t confirmed_lines = 0;  // before the first of `measures`
    // How wide each inline box is on every line, once one needs the whole.
    struct FramePart {
        const InlineFrame* frame;
        std::size_t line;
        float width;
    };
    std::optional<std::vector<FramePart>> frame_parts;
    // First and last source bytes of each inline box with start or end
    // edges in the paragraph being prepared. Every cell is shaped from a
    // source range, so re-shaping at breaks keeps the edges.
    struct FrameEdges {
        std::uint32_t first_node = 0, first = 0, last_node = 0, last = 0;
        bool waits = false;  // it began with a space that collapsed
    };
    std::unordered_map<const InlineFrame*, FrameEdges> frame_edges;
    std::unique_ptr<ReflowInput> reflow;
    DeferredFloats::Ends chosen;
    DeferredFloats::Frozen frozen;
    std::vector<Atom> atoms;
    std::vector<LineMetrics> lines;
    std::optional<detail::ParagraphBidi> bidi;
    std::optional<Cell> outside_marker;
    std::optional<FirstLineEnd> first_line;
    std::size_t first_line_atoms = 0;
    std::vector<std::size_t> piece_atoms;  // of a paragraph with a first line of its own style
    bool first_line_mark = false;
    std::size_t reserved_cuts = 0, first = 0;
    std::size_t shaped = 0, paragraph_start = 0;
};

// Notes and delayed captions may be laid out while a body paragraph
// is interrupted. Their preparation must not overwrite its breakpoints.
struct ParagraphScope {
    ParagraphBuffer& body;
    ParagraphBuffer saved;
    explicit ParagraphScope(ParagraphBuffer& state) : body(state), saved(std::move(state)) {
        body = {};
    }
    ~ParagraphScope() { body = std::move(saved); }
};

// The block extent a page offers; a scrolling surface has no end.
inline float page_limit(const Axes& axes, const PageOptions& options) {
    return options.continuous ? std::numeric_limits<float>::infinity() : axes.block_size();
}
inline bool scrolls(const Axes& axes, const PageOptions& options) {
    return options.continuous && !options.fixed_canvas && !axes.vertical();
}

bool has_first_line(const Block& b);

// The indent of the first line of a block, on a track of this width.
float first_indent(const Block& b, float width, const PageOptions& options);

// How far a word may run, with this much room up to the page edge.
float text_limit(const Block& b, float room, const PageOptions& options);

// Room for the left or right edge of a frame beside a cell.
void add_edge(Cell& cell, const InlineFrame& frame, std::uint32_t bit, bool left);

// Whether the annotation is on the side where the line starts.
bool noted_before(const Axes& axes, const Atom& a);

// The em boxes of an atom's base across the row it is painted in.
std::pair<float, float> base_extent(const Axes& axes, const Atom& a, float row, float baseline);

// position:relative moves right and down, whatever the text direction.
void place_relative(const Axes& axes, Cell& cell, const auto& from) {
    cell.offset = axes.mode == WritingMode::HorizontalTb ? from.offset :
                  axes.mode == WritingMode::VerticalLr ? from.slide : -from.slide;
    cell.slide = axes.mode == WritingMode::HorizontalTb ? from.slide : from.offset;
}

} // namespace bookcore::html::typeset
