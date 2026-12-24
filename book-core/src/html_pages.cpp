#include "book/core/html_pages.h"
#include "book/core/bounded_lru.h"
#include "book/core/text_itemizer.h"
#include "html_page_boxes.h"
#include "html_page_bidi.h"
#include "html_page_checkpoint.h"
#include "html_page_columns.h"
#include "html_page_deferred.h"
#include "html_page_float_box.h"
#include "html_page_keep.h"
#include "html_page_list.h"
#include "html_page_math.h"
#include "html_page_model.h"
#include "html_paint.h"
#include "html_page_notes.h"
#include "html_page_orthogonal.h"
#include "html_page_scroll.h"
#include "html_page_stops.h"
#include "html_page_table.h"
#include "html_page_typography.h"
#include "html_page_vertical.h"
#include "html_scene_limits.h"
#include "html_page_input.h"
#include "html_reading_input.h"
#include "html_checkpoint.h"
#include "book/core/html_scene_cache.h"
#include "html_text.h"
#include "html_paragraph.h"
#include "hyphenation.h"

#include <deque>
#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <limits>
#include <map>
#include <optional>
#include <numeric>
#include <tuple>
#include <unordered_map>
#include <unordered_set>

namespace bookcore::html {
namespace {

using detail::FloatSide;
using detail::FloatBands;
using detail::FloatLine;
using typeset::Alignment;
using typeset::Axes;
using typeset::Block;
using typeset::DeferredFloats;
using typeset::Hyphens;
using typeset::Span;
using typeset::whitespace;

using typeset::Orientation;
using typeset::orientation;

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
    const typeset::InlineBlockBox* box = nullptr;
    std::vector<typeset::LocalLine> lines;
    float content_width = 0, content_height = 0;
    // Boxes positioned in it, from the corner of its padding box.
    struct Overlay {
        std::shared_ptr<const InlineBoxLayout> layout;
        std::shared_ptr<const typeset::InlineBlockBox> owned;
        float u = 0, v = 0;
        int level = 0;
    };
    std::vector<Overlay> overlays;
};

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
    typeset::TextDecorationsRef decorations;
    std::shared_ptr<const typeset::InlineFrame> frame;
    typeset::FadeRef fade;
    typeset::TextShadows shadows;
    std::uint32_t color = 0;
    std::shared_ptr<const InlineBoxLayout> inline_box;
    std::shared_ptr<const typeset::MathLayout> math;
};
constexpr std::uint32_t vhal = 0x7668616c;
constexpr std::uint32_t halt = 0x68616c74;
constexpr std::uint32_t pwid = 0x70776964;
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
struct Atom {
    Row base, annotation;
    std::size_t end = 0;
    bool legal = false, newline = false, space = false, line_end = false;
    const Span* span = nullptr;
    const typeset::Source* ruby = nullptr;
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

using CaptionPart = typeset::FloatPart;

// A citation can require another paragraph while its own line is still
// being fitted. Swap only the paragraph workspace, never the document,
// font handles, confirmed commands or the source continuation.
using typeset::FirstLineEnd;

bool has_first_line(const Block& b) {
    return std::ranges::any_of(b.pieces, [](const auto& piece) { return !piece.first_line.empty(); });
}

struct ParagraphBuffer {
    std::vector<CaptionPart> caption_parts;
    std::vector<typeset::MeasuredFloatBox> float_parts;
    float measure = 0;
    std::vector<float> measures;
    std::size_t confirmed_lines = 0;  // before the first of `measures`
    // How wide each inline box is on every line, once one needs the whole.
    struct FramePart {
        const typeset::InlineFrame* frame;
        std::size_t line;
        float width;
    };
    std::optional<std::vector<FramePart>> frame_parts;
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

// A change to column height leaves a full-width paragraph's line plan
// intact. Cache only during retries of this page. Keep an unpainted copy
// since final justification adjusts spaces and painting moves commands.
// Glyph buffers remain shared and source spans belong to the fixed model.
struct ColumnParagraphs {
    struct Plan {
        std::size_t cost;
        std::vector<Atom> atoms;
        std::vector<LineMetrics> lines;
        DeferredFloats::Ends chosen;
        std::optional<Cell> outside_marker;
    };
    std::unordered_map<const Block*, Plan> plans;
    std::size_t remaining = ReflowInput::limit;

    bool recall(const Block& b, float width, ParagraphBuffer& p) const {
        const auto it = plans.find(&b);
        if (it == plans.end()) return false;
        const auto& plan = it->second;
        p.measure = width;
        p.paragraph_start = p.shaped;
        p.shaped += plan.cost;
        if (p.shaped > 500000) throw std::length_error("Shaping limit reached");
        p.bidi.reset();
        p.reflow.reset();
        p.reserved_cuts = 0;
        p.atoms = plan.atoms;
        p.lines = plan.lines;
        p.frame_parts.reset();
        p.chosen = plan.chosen;
        p.outside_marker = plan.outside_marker;
        return true;
    }

    void remember(const Block& b, const ParagraphBuffer& p) {
        if (p.bidi || p.atoms.empty() || p.atoms.size() > remaining) return;
        auto units = p.atoms.size();
        for (const auto& a : p.atoms) {
            units += a.base.cells.size() + a.annotation.cells.size();
            if (units > remaining) return;
        }
        plans.emplace(&b, Plan{p.shaped - p.paragraph_start, p.atoms, p.lines, p.chosen, p.outside_marker});
        remaining -= units;
    }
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

} // namespace

struct PageCursor::Impl : ParagraphBuffer {
    Axes axes;
    Platform& platform;
    FontResolver resolve;
    PageOptions options;
    Scene scene;
    std::string language, body_id;
    std::string host_language;  // the one the host measures in
    std::vector<float> preview_heights;
    std::function<void(const Scene&)> preview;
    float preview_end = std::numeric_limits<float>::infinity();
    std::uint32_t background = 0;
    std::unordered_set<std::string> image_sources;
    std::unordered_map<std::uint32_t, const TextNode*> nodes;
    // Generated content (::before/::after): synthetic nodes and the
    // distinct texts a restored prefix may paint without a node.
    std::deque<TextNode> generated;
    std::unordered_set<std::string> generated_texts;
    std::string generated_corpus;
    // Line fragments of inline boxes with a border-image, gathered while a
    // line is painted and drawn once per fragment beneath its text.
    struct FrameRun {
        const typeset::InlineFrame* frame;
        std::vector<Command>* out;
        std::size_t at;
        float u0, u1, y;  // the frame's em box
        bool opens, closes;
    };
    std::vector<FrameRun> frame_runs;
    std::vector<typeset::DecorationRun> decoration_runs;
    std::size_t line_begin = 0;  // the line's first command
    bool line_marks = false;
    typeset::FadeRef line_fade;  // the inline box being painted as a group
    bool line_fades = false;
    bool annotating = false;  // painting a ruby annotation row
    // First and last source bytes of each inline box with start or end
    // edges in the paragraph being prepared. Every cell is shaped from a
    // source range, so re-shaping at breaks keeps the edges.
    struct FrameEdges {
        std::uint32_t first_node = 0, first = 0, last_node = 0, last = 0;
    };
    std::unordered_map<const typeset::InlineFrame*, FrameEdges> frame_edges;
    // The boxes around the blocks of the current column, painted at its end.
    std::vector<typeset::BoxFragment> fragments;
    // The box beside floats last placed in this column, and where.
    const typeset::BesideFloats* beside = nullptr;
    detail::InlineInsets beside_shift;

    void shift_beside(Block& b, detail::InlineInsets shift) {
        const float start = shift.start - b.beside_shift.start, end = shift.end - b.beside_shift.end;
        const auto move = [&](detail::InlineInsets& inset) { inset.start += start, inset.end += end; };
        move(b.margins);
        move(b.content);
        move(b.beside_box);
        for (std::size_t i = 0; i < b.beside_level; ++i) move(b.enclosures[i].margins);
        b.beside_shift = shift;
    }

    float place_beside(Block& b, const FloatBands& bands, float top, float limit) {
        const auto& box = *b.beside;
        if (beside != &box || !block || blocks[block - 1].beside != b.beside) {
            beside = &box;
            beside_shift = {};
            const auto after = bands.clear(top, FloatSide::Both);
            const detail::InlineInsets place{b.beside_box.start - b.beside_shift.start, b.beside_box.end - b.beside_shift.end};
            const detail::InlineInsets parent{place.start - box.margins.start, place.end - box.margins.end};
            const float track = axes.inline_size(), room = parent.width(track);
            const float needed = std::min(box.sized ? box.width : box.least, room);
            const auto slot = after > top && room > 0
                ? bands.line(top, std::max(1.f, box.height), needed, limit, parent) : std::nullopt;
            if (slot) {
                top = slot->y;
                if (slot->x > parent.start || slot->x + slot->width < track - parent.end) {
                    const float low = std::max(slot->x, parent.start + (box.auto_start ? 0.f : box.start));
                    const float high = std::min(slot->x + slot->width, track - parent.end - (box.auto_end ? 0.f : box.end));
                    const float width = box.sized ? box.width : std::clamp(high - low, box.least, std::max(box.least, box.most));
                    const float spare = std::max(0.f, high - low - width);
                    const float x = low + (!box.auto_start ? 0.f : box.auto_end ? spare / 2 : spare);
                    beside_shift = {x - place.start, track - x - width - place.end};
                }
            } else if (after > top) {
                top = after;
            }
        }
        shift_beside(b, beside_shift);
        return top;
    }
    // A table is one box, and stands beside floats where it fits. Returns
    // its top; without room it goes below them.
    float table_beside(Block& b, const FloatBands& bands, float top, float limit, float slot) {
        const float below = bands.clear(top, FloatSide::Both);
        const auto& source = *b.table;
        const auto shifted = [&](float shift) {
            if (shift == b.table->beside) return;
            auto moved = std::make_shared<typeset::Table>(*b.table);
            moved->x += shift - moved->beside;
            moved->beside = shift;
            b.table = std::move(moved);
        };
        if (!(below > top) && source.beside) shifted(0);
        if (!(below > top) || axes.vertical() ||
            (block + 1 < blocks.size() && blocks[block + 1].caption_of == b.table) ||
            (block && blocks[block - 1].caption_of == b.table)) return below;
        const float track = axes.inline_size();
        const float width = table_for(source).width(), at = table_for(source).x() - source.beside;
        const auto part = table_for(source).page({}, limit, true, false, axes, top, slot);
        if (part.next.row < source.rows.size()) return shifted(0), below;
        // The box around it is as wide as its automatic margins say.
        const float middle = at + width / 2, half = std::min(middle, track - middle);
        const detail::InlineInsets parent = source.align == .5f ? detail::InlineInsets{middle - half, track - middle - half}
                                          : source.align > 0 ? detail::InlineInsets{0, track - at - width}
                                                             : detail::InlineInsets{at, 0};
        const auto room = bands.line(top, part.height + b.pad_top + b.pad_bottom, width, limit, parent);
        if (!room || !(room->y < below - .01f)) return shifted(0), below;
        shifted(room->x + std::max(0.f, room->width - width) * source.align - at);
        return room->y;
    }

    void close_fragments() {
        for (auto i = fragments.size(); i-- > 0 && fragments[i].end == open_range;) fragments[i].end = scene.commands.size();
    }
    // Command ranges painted by relatively positioned blocks in the current
    // column, translated at its end (M3 B). An open range has no end yet.
    // Positioned boxes of the column (M3 D), painted above its content at
    // its end. A static or container-relative top waits for the start of
    // the next in-flow block, or of the container's first block. Both are
    // dropped by block index when a cut or retry goes back before them.
    struct PositionedPaint {
        std::shared_ptr<const InlineBoxLayout> layout;
        std::shared_ptr<const typeset::InlineBlockBox> owned;
        const typeset::PositionedBox* box = nullptr;
        float u = 0, v = 0, dy = 0, size = 0, lead = 0;
        std::size_t block = 0;
        bool pending = false, container = false, bottom = false;
    };
    struct AnchorStart {
        float slot = 0, v = 0;
        std::size_t column = 0, block = 0, commands = 0;
    };
    std::vector<PositionedPaint> positioned_paints;
    float positioned_end = 0;  // continuous: the lowest positioned edge
    // Containing block id: the blocks it starts and ends with. A cursor
    // resumed inside one has not seen its start.
    std::unordered_map<std::uint32_t, std::pair<std::size_t, std::size_t>> anchor_blocks;
    std::optional<AnchorStart> seen_edge(std::uint32_t id, bool end) const {
        const auto& edges = end ? anchor_ends : anchor_starts;
        if (const auto it = edges.find(id); it != edges.end()) return it->second;
        const auto at = anchor_blocks.find(id);
        if (at == anchor_blocks.end()) return std::nullopt;
        const auto n = end ? at->second.second : at->second.first;
        // Earlier than this block: on a page laid out before the resumption.
        return n < block ? std::optional<AnchorStart>({-1, 0, 0, n}) : std::nullopt;
    }
    std::unordered_map<std::uint32_t, AnchorStart> anchor_starts, anchor_ends;

    static float offset_px(const typeset::PositionedOffset& o, float basis) {
        return o.percent ? o.value * basis / 100 : o.value;
    }

    // Both offsets of an axis: an automatic size fills the space between them.
    static std::shared_ptr<const typeset::InlineBlockBox> stretched_box(const typeset::PositionedBox& p, float cb_w, float cb_h) {
        const bool wide = p.left.set && p.right.set && p.box.width < 0;
        const bool tall = p.page && p.top.set && p.bottom.set && p.box.height < 0;
        if ((!wide && !tall) || p.box.image) return {};
        auto stretched = std::make_shared<typeset::InlineBlockBox>(p.box);
        if (wide)
            stretched->width = std::max(0.f, std::max(0.f, cb_w - offset_px(p.left, cb_w) - offset_px(p.right, cb_w)) -
                p.box.margin.horizontal() - p.box.padding.horizontal() - p.box.left.size - p.box.right.size);
        if (tall)
            stretched->height = std::max(0.f, cb_h - offset_px(p.top, cb_h) - offset_px(p.bottom, cb_h) -
                p.box.margin.vertical() - p.box.padding.vertical() - p.box.top.size - p.box.bottom.size);
        return stretched;
    }

    void place_overlays(const typeset::InlineBlockBox& box, InlineBoxLayout& layout) {
        const float cb_w = layout.content_width + box.padding.horizontal();
        const float cb_h = layout.content_height + box.padding.vertical();
        for (const auto& item : box.overlays) {
            auto p = *item;
            p.page = true;  // the height of this box is known, too
            InlineBoxLayout::Overlay overlay;
            overlay.owned = stretched_box(p, cb_w, cb_h);
            const auto& content = overlay.owned ? *overlay.owned : item->box;
            const float left = p.left.set ? offset_px(p.left, cb_w) : 0, right = p.right.set ? offset_px(p.right, cb_w) : 0;
            const auto cell = inline_block_cell(content, std::max(0.f, cb_w - left - right));
            overlay.layout = cell.inline_box;
            overlay.level = p.level;
            overlay.u = p.left.set ? left : p.right.set ? cb_w - right - cell.advance : box.padding.left;
            overlay.v = p.top.set ? offset_px(p.top, cb_h)
                      : p.bottom.set ? cb_h - offset_px(p.bottom, cb_h) - cell.size : box.padding.top;
            layout.overlays.push_back(std::move(overlay));
        }
        std::ranges::stable_sort(layout.overlays, {}, &InlineBoxLayout::Overlay::level);
    }

    void place_positioned(const Block& b, float slot) {
        const auto& p = *b.positioned;
        float cb_x, cb_w;
        if (p.page) {
            cb_x = -(axes.left + axes.offset());
            cb_w = axes.width;
        } else {
            cb_x = b.margins.start - p.pad_left;
            cb_w = axes.inline_size() - b.margins.start - b.margins.end + p.pad_left + p.pad_right;
        }
        const float left = offset_px(p.left, cb_w), right = offset_px(p.right, cb_w);
        const float available = std::max(0.f, cb_w - (p.left.set ? left : 0.f) - (p.right.set ? right : 0.f));
        PositionedPaint paint;
        paint.box = &p;
        paint.block = block;
        paint.dy = b.shift_y;
        paint.lead = b.static_lead;
        paint.owned = stretched_box(p, cb_w, axes.height);
        const auto* box = paint.owned ? paint.owned.get() : &p.box;
        auto cell = inline_block_cell(*box, available);
        paint.layout = cell.inline_box;
        paint.size = cell.size;
        paint.u = (p.left.set ? cb_x + left : p.right.set ? cb_x + cb_w - right - cell.advance : b.margins.start) +
                  b.shift_x;
        if (p.page && (p.top.set || p.bottom.set)) {
            const float page_y = p.top.set ? offset_px(p.top, axes.height)
                                           : axes.height - offset_px(p.bottom, axes.height) - cell.size;
            paint.v = page_y - axes.top + b.shift_y;
            if ((pages > 0 || axes.column > 0) && !options.continuous) {
                static const std::string note =
                    "Approximated layout: a box positioned on the first page is painted on a later one";
                if (std::ranges::find(scene.warnings, note) == scene.warnings.end()) scene.warnings.push_back(note);
            }
        } else if (!p.page && (p.top.percent || (p.bottom.set && !p.top.set))) {
            // Against the parent's padding-box bottom or height: wait for its
            // last in-flow block's end, earlier or later than this box.
            paint.pending = paint.container = paint.bottom = true;
            if (const auto end = seen_edge(p.container, true)) resolve_at_end(paint, *end, slot);
        } else if (!p.page && p.top.set) {
            const auto it = seen_edge(p.container, false);
            if (!it) {
                paint.pending = paint.container = true;
            } else {
                const bool here = it->slot == slot && it->column == axes.column;
                paint.v = (here ? it->v : 0.f) + p.border_top + offset_px(p.top, 0) + b.shift_y;
                if (!here) {
                    static const std::string note =
                        "Approximated layout: a box positioned in a box from an earlier page is painted at the top";
                    if (std::ranges::find(scene.warnings, note) == scene.warnings.end()) scene.warnings.push_back(note);
                }
            }
        } else {
            paint.pending = true;  // the static position: the next in-flow block's top
        }
        positioned_paints.push_back(std::move(paint));
    }

    // The top of the in-flow block that starts at v.
    void block_started(const Block& b, float v, float slot) {
        for (const auto& edge : b.anchor_ids) anchor_starts[edge.id] = {slot, v + edge.lead, axes.column, block, scene.commands.size()};
        for (auto& paint : positioned_paints) {
            if (!paint.pending) continue;
            if (!paint.container) {
                paint.v = v + paint.lead + paint.dy;
                paint.pending = false;
            } else if (!paint.bottom &&
                       std::ranges::any_of(b.anchor_ids, [&](const auto& e) { return e.id == paint.box->container; })) {
                paint.v = anchor_starts.at(paint.box->container).v + paint.box->border_top + offset_px(paint.box->top, 0) + paint.dy;
                paint.pending = false;
            }
        }
    }

    // A box placed against its parent's end (and height): the parent's
    // padding box runs from its first block's top to its last block's end.
    void resolve_at_end(PositionedPaint& paint, const AnchorStart& end, float slot) {
        const auto& p = *paint.box;
        paint.pending = false;
        const auto start = anchor_starts.find(p.container);
        const bool here = end.slot == slot && end.column == axes.column;
        const bool whole = here && start != anchor_starts.end() && start->second.slot == slot &&
                           start->second.column == axes.column;
        if (!here || (p.top.set && !whole)) {
            paint.v = paint.dy;
            static const std::string note =
                "Approximated layout: a box positioned in a box from an earlier page is painted at the top";
            if (std::ranges::find(scene.warnings, note) == scene.warnings.end()) scene.warnings.push_back(note);
            return;
        }
        const float bottom = end.v - p.border_bottom;
        const float top = whole ? start->second.v + p.border_top : bottom;
        const float height = std::max(0.f, bottom - top);
        paint.v = (p.top.set ? top + offset_px(p.top, height) : bottom - offset_px(p.bottom, height) - paint.size) +
                  paint.dy;
    }

    // The parent's last in-flow block ended at v: its border-box bottom.
    void block_closed(const Block& b, float v, float slot) {
        for (const auto& edge : b.closing_ids) anchor_ends[edge.id] = {slot, v - edge.lead, axes.column, block};
        for (auto& paint : positioned_paints)
            if (paint.pending && paint.bottom &&
                std::ranges::any_of(b.closing_ids, [&](const auto& e) { return e.id == paint.box->container; }))
                resolve_at_end(paint, anchor_ends[paint.box->container], slot);
    }

    void forget_positioned(std::size_t from) {
        std::erase_if(positioned_paints, [&](const auto& p) { return p.block >= from; });
        std::erase_if(anchor_starts, [&](const auto& a) { return a.second.block >= from; });
        std::erase_if(anchor_ends, [&](const auto& a) { return a.second.block >= from; });
    }

    // Stacked by z-index, then source order; negative levels go below the
    // column's content, whose commands start at begin.
    void warn(const std::string& note) {
        if (std::ranges::find(scene.warnings, note) == scene.warnings.end()) scene.warnings.emplace_back(note);
    }

    void missing(const detail::InlineImage& image) {
        if (scene.warnings.size() < 64) warn("Missing image: " + image.path);
    }

    void paint_positioned(float slot, float bottom, std::size_t begin) {
        std::ranges::stable_sort(positioned_paints, {}, [](const auto& p) { return p.box->level; });
        for (auto& paint : positioned_paints) {
            if (paint.pending)
                paint.v = paint.bottom ? bottom - offset_px(paint.box->bottom, 0) - paint.size + paint.dy
                        : bottom + paint.dy + (paint.container ? paint.box->border_top + offset_px(paint.box->top, 0) : 0.f);
            // A box continues that leaves the page's end on the next
            // page. Scrolling grows with it; a page has to hold all of it.
            const float page_end = axes.height - axes.top;
            const bool in_view = options.continuous && paint.box->fixed;
            if (options.continuous) {
                if (!in_view) positioned_end = std::max(positioned_end, paint.v + paint.size);
            } else if (paint.v + paint.size > page_end + .01f) {
                if (paint.size > axes.height) {
                    paint.v = 0;
                    warn("Approximated layout: a positioned box taller than the page is cut");
                } else {
                    paint.v = page_end - paint.size;
                    warn("Approximated layout: a positioned box beyond the page's end is moved up to fit");
                }
            }
            const auto from = scene.commands.size();
            paint_inline_box(*paint.layout, paint.u, paint.v, slot, nullptr);
            if (in_view)
                for (auto i = from; i < scene.commands.size(); ++i) scene.commands[i].viewport_fixed = true;
            if (paint.box->level < 0) {
                const auto count = scene.commands.size() - from;
                std::rotate(scene.commands.begin() + begin, scene.commands.begin() + from, scene.commands.end());
                begin += count;
            }
        }
        positioned_paints.clear();
    }

    // Links and anchors recorded while painting (images, cells) move too.
    struct ShiftRange {
        std::size_t begin, end, links, links_end, anchors, anchors_end, media, media_end;
        float dx, dy;
    };
    static constexpr auto open_range = std::numeric_limits<std::size_t>::max();
    std::vector<ShiftRange> shift_ranges;
    void open_shift(float dx, float dy) {
        shift_ranges.push_back({scene.commands.size(), open_range, scene.links.size(), open_range,
                                scene.anchors.size(), open_range, scene.media_regions.size(), open_range, dx, dy});
    }
    void close_shift() {
        if (shift_ranges.empty() || shift_ranges.back().end != open_range) return;
        auto& r = shift_ranges.back();
        r.end = scene.commands.size();
        r.links_end = scene.links.size();
        r.anchors_end = scene.anchors.size();
        r.media_end = scene.media_regions.size();
    }
    void apply_shifts() {
        close_shift();
        for (const auto& r : shift_ranges) {
            for (auto i = r.begin; i < std::min(r.end, scene.commands.size()); ++i)
                typeset::translate_command(scene.commands[i], r.dx, r.dy);
            for (auto i = r.links; i < std::min(r.links_end, scene.links.size()); ++i)
                scene.links[i].bounds.x += r.dx, scene.links[i].bounds.y += r.dy;
            for (auto i = r.anchors; i < std::min(r.anchors_end, scene.anchors.size()); ++i)
                scene.anchors[i].bounds.x += r.dx, scene.anchors[i].bounds.y += r.dy;
            for (auto i = r.media; i < std::min(r.media_end, scene.media_regions.size()); ++i)
                scene.media_regions[i].bounds.x += r.dx, scene.media_regions[i].bounds.y += r.dy;
        }
        shift_ranges.clear();
    }
    std::unordered_set<std::uint32_t> hidden_nodes, partly_hidden;
    std::unordered_map<std::uint32_t, const FontDefinition*> definitions;
    std::unordered_map<std::uint32_t, FontCascade> fonts;
    std::unordered_set<std::string> anchors;
    std::vector<Block> blocks;
    std::unique_ptr<typeset::TablePager> table;
    typeset::TablePosition table_position;
    std::size_t table_work = 0;
    // Widths only. Keys own their text: a nested table is laid out from a
    // copy. Never reuse a shaped command with another cell's node.
    using WidthKey = std::tuple<std::uint32_t, float, std::string, std::string,
                                std::string, bool, int, std::string>;
    std::map<WidthKey, float> grapheme_widths;
    float text_room = 0;  // from the start of the current text to the page edge
    static constexpr std::size_t width_cache_limit = 4096;
    std::unordered_set<std::uint32_t> header_nodes;
    std::unordered_set<std::string_view> marker_texts;
    static constexpr std::size_t cut_limit = 2048;
    std::size_t block = 0, pages = 0;
    typeset::BackgroundRef background_image;
    std::unordered_map<std::string, std::string> in_place_notes;
    bool streaming = false;
    std::size_t retired_commands = 0, retired_links = 0, retired_media = 0, media_sources = 0;
    std::size_t slot_index() const { return streaming ? 0 : pages; }
    bool ended = false;
    std::optional<ColumnParagraphs> column_paragraphs;
    float column_limit = 0;
    bool shortened() const { return column_limit < axes.block_size(); }
    typeset::NotePager notes;
    typeset::KeepEdges keep_edges;
    typeset::ScrollStops scroll_stops;

    bool scrolls() const { return options.continuous && !options.fixed_canvas && !axes.vertical(); }

    // Name the edge before a block, unless it hangs beside the text.
    void stop_before(const Block& b, float top) {
        if (!scrolls() || !block || (b.figure && b.figure->side != FloatSide::None)) return;
        const auto rule = typeset::page_request(blocks, block, 0, {}) ? FragmentationRule::Force
                        : keep_edges.after(block - 1) ? FragmentationRule::Avoid : FragmentationRule::Allow;
        scroll_stops.add(axes.map(0, top, 0, 0, 0).y, rule);
    }
    DeferredFloats deferred;
    bool has_floats = false;
    std::unordered_map<std::uint32_t, typeset::LinkInfo> links;
    detail::PrintPageMarkers<std::string> page_markers, inline_ids;
    std::unordered_map<std::string, std::uint32_t> inline_ends;
    // Border boxes of the line fragments of inline boxes with an id.
    std::vector<std::pair<std::string, Box>> frame_boxes;
    static constexpr std::size_t max_link_bytes = 8 * 1024 * 1024;
    std::size_t link_bytes = 0;
    detail::Fingerprint input;
    static constexpr std::uint32_t magic = 0x07464c42; // BLF version 7
    // Page choices also depend on UA defaults and fragmentation policy.
    // Invalidate older choices without changing the binary field layout.
    static constexpr std::uint32_t layout_revision = 22;

    std::uint64_t identity(std::string_view revision) const {
        if (revision.empty()) throw std::invalid_argument("Layout needs an external resource revision");
        auto hash = input;
        hash.integer(layout_revision);
        if (!page_markers.runs.empty()) hash.text("print-page-anchors-v1");
        if (!hidden_nodes.empty()) hash.text("visibility-hidden-v1");
        hash.number(axes.width);
        hash.number(axes.height);
        hash.integer(axes.columns);
        hash.number(axes.column_gap);
        hash.integer(axes.reverse_columns);
        hash.integer(static_cast<std::uint64_t>(axes.column_fill));
        hash.number(axes.column_rule.size);
        hash.integer(axes.column_rule.color);
        hash.integer(static_cast<std::uint64_t>(axes.mode));
        hash.integer(static_cast<std::uint64_t>(options.paragraph));
        hash.text(language);
        hash.text(revision);
        return hash.value;
    }

    Impl(float w, float h, Platform& host, FontResolver fn, PageOptions opts)
        : axes{w, h}, platform(host), resolve(std::move(fn)), options(opts) {}

    std::string_view content(const Span& s) const {
        const auto& text = nodes.at(s.node)->text;
        if (s.begin > s.end || s.end > text.size()) throw std::runtime_error("Invalid text range");
        return std::string_view(text).substr(s.begin, s.end - s.begin);
    }

    void initialize(typeset::Model&& model, Scene&& input, const std::string& lang) {
        scene = std::move(input);
        language = lang;
        scene.width = axes.width;
        for (const auto& n : scene.text_nodes) nodes.emplace(n.id, &n);
        generated.assign(std::make_move_iterator(model.generated.begin()),
                         std::make_move_iterator(model.generated.end()));
        for (const auto& n : generated) {
            nodes.emplace(n.id, &n);
            if (generated_texts.insert(n.text).second) {
                generated_corpus += n.text;
                generated_corpus += '\0';
            }
        }
        for (const auto& f : scene.fonts) definitions.emplace(f.id, &f);
        axes = model.axes;
        body_id = std::move(model.body_id);
        background = model.background;
        background_image = std::move(model.background_image);
        if (background_image) typeset::background_sources(*background_image, image_sources);
        blocks = std::move(model.blocks);
        keep_edges.resolve(blocks);
        links = std::move(model.links);
        page_markers = std::move(model.page_markers);
        inline_ids = std::move(model.inline_ids);
        inline_ends = std::move(model.inline_ends);
        in_place_notes = std::move(model.in_place_notes);
        hidden_nodes = std::move(model.hidden_nodes);
        partly_hidden = std::move(model.partly_hidden);
        notes.initialize(axes.block_size(), std::move(model.notes), links, [this](const Block& note) {
            ParagraphScope scratch(*this);
            const auto width = note.content.width(axes.inline_size());
            prepare(note, width);
            return local_lines(note, width);
        }, [this] { platform.check_cancelled(); });
        // Pages already hold every local note, at the foot or, inside a framed list,
        // in place. A composer that promoted them again would repeat them.
        scene.footnotes_in_flow = !options.continuous;
        for (auto& b : blocks) {
            // A local multi-column cell fills at most a fresh page less its
            // frame and the openings and closings of the boxes around it.
            if (b.table && b.table->rows.size() == 1 && b.table->rows[0].cells.size() == 1)
                if (auto& content = b.table->rows[0].cells[0].content; content.columns >= 1) {
                    content.column_reserve = content.column_frame;
                    for (const auto& frame : b.enclosures) content.column_reserve += frame.opening + frame.closing;
                }
            if (b.figure && b.figure->side != FloatSide::None) has_floats = true;
            const auto index = static_cast<std::size_t>(&b - blocks.data());
            for (const auto& edge : b.anchor_ids) anchor_blocks[edge.id].first = index;
            for (const auto& edge : b.closing_ids) anchor_blocks[edge.id].second = index;
            paint_sources(b, false);
        }
    }

    void frame_sources(const typeset::InlineFrame* frame) {
        for (; frame; frame = frame->outer.get())
            if (frame->image) typeset::background_sources(*frame->image, image_sources);
    }

    // Borders of a span, and generated text as its words are painted.
    void text_sources(const Span& span) {
        frame_sources(span.style.frame.get());
        if (span.style.emphasis) marker_texts.insert(span.style.emphasis->mark);
        if (!span.generated || (span.style.transform == typeset::TextTransform::None && !span.style.small_font)) return;
        for (const int form : {0, 1, 2}) {
            if (form == 2 && !span.style.small_font) break;
            std::string text(content(span));
            typeset::apply_text_transform(text, form == 2 ? typeset::TextTransform::Uppercase : span.style.transform,
                                          form == 0);
            if (!generated_texts.insert(text).second) continue;
            generated_corpus += text;
            generated_corpus += '\0';
        }
    }

    // Every picture that can be painted, wherever it is nested, and the text
    // of table headers, which repeats.
    void paint_sources(const Block& b, bool header) {
        const auto background = [&](const typeset::BoxDecoration& box) {
            if (box.bg_image) typeset::background_sources(*box.bg_image, image_sources);
        };
        const std::function<void(const typeset::InlineBlockBox&)> box = [&](const typeset::InlineBlockBox& at) {
            background(at);
            if (at.image) image_sources.insert(at.image->path);
            if (!at.poster.empty()) image_sources.insert(at.poster);
            paint_sources(at.content, header);
            for (const auto& over : at.overlays) box(over->box);
        };
        background(b);
        for (const auto& frame : b.enclosures) background(frame);
        if (b.marker && b.marker->image) image_sources.insert(b.marker->image->path);
        if (b.marker && !b.marker->text.empty()) marker_texts.insert(b.marker->text);
        if (b.figure) for (const auto& image : b.figure->images) image_sources.insert(image.path);
        for (const auto& piece : b.pieces) {
            if (piece.image) image_sources.insert(piece.image->path);
            if (piece.inline_block) box(*piece.inline_block);
            for (const auto* spans : {&piece.base, &piece.annotation, &piece.first_line})
                for (const auto& span : *spans) text_sources(span);
            if (piece.edge) frame_sources(piece.edge->style.frame.get());
            if (!header) continue;
            for (const auto& span : piece.base) header_nodes.insert(span.node);
            for (const auto& span : piece.annotation) header_nodes.insert(span.node);
        }
        for (const auto& child : b.child_blocks) paint_sources(child, header);
        if (b.positioned) box(b.positioned->box);
        if (!b.table) return;
        background(*b.table);
        for (std::size_t i = 0; i < b.table->rows.size(); ++i)
            for (const auto& cell : b.table->rows[i].cells) {
                background(cell);
                paint_sources(cell.content, header || i < b.table->headers);
            }
    }

    const FontCascade& cascade_for(const typeset::Style& style) {
        if (!fonts.contains(style.font)) {
            auto resolved = resolve ? resolve(style.font) : FontCascade{};
            if (resolved.faces.size() != resolved.descriptors.size())
                throw std::invalid_argument("Missing font cascade");
            fonts.emplace(style.font, std::move(resolved));
        }
        return fonts.at(style.font);
    }

    // Vertical text and formulae place single glyphs and cannot do without faces.
    const FontCascade& faces_for(const typeset::Style& style) {
        const auto& cascade = cascade_for(style);
        if (cascade.faces.empty()) throw detail::FacesNeeded();
        return cascade;
    }

    // Horizontal text without faces is measured, shaped where it can, and
    // painted by the host. Lines, justification and pages stay the same.
    bool host_text(const typeset::Style& style) {
        return !axes.vertical() && (platform.measures_horizontal_text() || cascade_for(style).faces.empty());
    }

    bool starts_word(const Span& span, std::uint32_t at) const {
        const auto node = span.node ? nodes.find(span.node) : nodes.end();
        return at == 0 || node == nodes.end() || at > node->second->text.size() ||
               std::isspace(static_cast<unsigned char>(node->second->text[at - 1]));
    }

    // Whether the letter at this place of the source is painted as a reduced
    // capital: it has that form, and its face has no small capitals.
    bool small_capital(const Span& span, std::uint32_t offset) {
        if (!span.style.small_font || !span.node) return false;
        const auto text = content(span);
        if (offset >= text.size()) return false;
        std::size_t size = 1;
        if (!typeset::short_scalar(text, offset, size)) return false;
        std::string letter(text.substr(offset, size));
        typeset::apply_text_transform(letter, span.style.transform, starts_word(span, span.begin + offset));
        const auto painted = typeset::short_scalar(letter, 0, size);
        const bool lower = typeset::other_case(painted, true) != painted;
        if (!lower && !(span.style.small_capitals && typeset::other_case(painted, false) != painted)) return false;
        if (host_text(span.style)) return true;
        const auto& faces = cascade_for(span.style).faces;
        if (faces.empty()) return true;
        const auto face = text::font_for_cluster(faces, letter);
        const auto [known, fresh] = own_small_capitals.try_emplace({span.style.font, face, lower});
        if (fresh) known->second = faces.at(face).has_substitution(
            lower ? text::small_caps_feature : text::capitals_to_small_caps_feature);
        return !known->second;
    }
    std::map<std::tuple<std::uint32_t, std::uint32_t, bool>, bool> own_small_capitals;

    struct Token {
        std::shared_ptr<const ShapedText> text;
        std::uint32_t origin = 0;
        bool upright = false;
        bool host = false;   // measured by the host, letter spacing included
        float offset_x = 0;  // of the ink, for trimmed opening punctuation

        std::shared_ptr<const ShapedText> at(std::uint32_t start) const {
            if (start == origin) return text;
            auto copy = std::make_shared<ShapedText>(*text);
            const auto shift = [&](auto& range) {
                range.source_begin = range.source_begin - origin + start;
                range.source_end = range.source_end - origin + start;
            };
            for (auto& run : copy->runs) {
                shift(run);
                for (auto& g : run.glyphs) shift(g);
            }
            return copy;
        }

        std::size_t cost() const {
            auto bytes = sizeof(Token) + sizeof(ShapedText) + text->runs.capacity() * sizeof(PositionedGlyphRun);
            for (const auto& run : text->runs)
                bytes += run.font.source.capacity() + run.font.axes.capacity() * sizeof(GlyphAxis)
                         + run.glyphs.capacity() * sizeof(PositionedGlyph);
            return bytes;
        }
    };
    BoundedLru<Token> tokens{options.shape_cache_bytes, 4096};

    Token shape_token(const typeset::Style& style, std::string_view utf8, std::uint32_t start,
                      Orientation vo, bool rtl, std::uint32_t script, std::string_view context,
                      std::uint32_t context_begin, std::uint32_t width_feature, float size) {
        // The cursor fixes writing mode, features and font cascades. Shaping
        // with paragraph context (e.g. Arabic joining) bypasses reuse.
        std::string key;
        if (options.shape_cache_bytes && context.empty() && !context_begin &&
            utf8.size() <= 128 && style.language.size() <= 128) {
            const auto append = [&](auto value) {
                key.append(reinterpret_cast<const char*>(&value), sizeof(value));
            };
            append(style.font);
            append(style.size);
            append(size);
            append(script);
            append(static_cast<unsigned char>(vo));
            append(static_cast<unsigned char>(rtl));
            append(width_feature);
            append(static_cast<unsigned char>(axes.vertical()));
            append(static_cast<unsigned char>(style.language.size()));
            key += style.language;
            key += utf8;
            if (auto hit = tokens.find(key); hit.text) return hit;
        }
        const auto keep = [&](Token token) {
            if (!key.empty()) {
                const auto cost = token.cost() + 2 * key.capacity();
                tokens.insert(std::move(key), token, cost);
            }
            return token;
        };
        if (host_text(style)) return keep(host_token(style, utf8, start, rtl, context, context_begin, width_feature, size));
        const auto& cascade = faces_for(style);
        const auto& definition = *definitions.at(style.font);
        bool upright = axes.vertical() && !rtl && vo != Orientation::R;
        text::ShapeRequest request;
        // Shape one ordinary space, preserving the original decoded range
        // for copy, selection and portable quotes. Tabs expand to four spaces.
        const bool tab = utf8 == "\t";
        const bool collapsed = whitespace(utf8);
        request.utf8 = collapsed ? std::string_view(" ") : utf8;
        request.context_utf8 = context;
        request.context_begin = context_begin;
        request.font_size = size;
        request.language = style.language;
        request.script_tag = script;
        request.direction = upright ? text::Direction::TopToBottom :
                            rtl ? text::Direction::RightToLeft : text::Direction::LeftToRight;
        for (const auto& f : definition.features) request.features.push_back({f.tag, f.value});
        if (width_feature) request.features.push_back({width_feature, 1});
        // The quotes of Latin words are as wide as an ideograph in many
        // Chinese and Japanese fonts, which have a proportional form too.
        else if (vo == Orientation::R)
            for (const auto quote : {"\u2018", "\u2019", "\u201c", "\u201d"})
                if (utf8.find(quote) != std::string_view::npos) {
                    request.features.push_back({pwid, 1});
                    break;
                }
        auto glyphs = text::shape_with_fallback(cascade.faces, request);
        if (upright && vo == Orientation::Tr) {
            // A transformed-rotated character needs a real vertical alternate.
            // In its absence rotate the horizontal glyph and its advances.
            request.direction = text::Direction::LeftToRight;
            auto horizontal = text::shape_with_fallback(cascade.faces, request);
            if (std::ranges::equal(glyphs.runs, horizontal.runs, [](const auto& a, const auto& b) {
                return a.font_index == b.font_index &&
                    std::ranges::equal(a.glyphs.glyphs, b.glyphs.glyphs, {},
                                       &text::Glyph::id, &text::Glyph::id);
            })) {
                upright = false;
                glyphs = std::move(horizontal);
            }
        }
        if (rtl) std::reverse(glyphs.runs.begin(), glyphs.runs.end());
        auto result = std::make_shared<ShapedText>();
        result->font_size = size;
        for (const auto& item : glyphs.runs) {
            auto& run = result->runs.emplace_back();
            run.font = cascade.descriptors.at(item.font_index);
            run.right_to_left = rtl;
            run.script_tag = script;
            run.source_begin = start + item.source_begin;
            run.source_end = start + (collapsed ? static_cast<std::uint32_t>(utf8.size()) :
                                                  item.source_end);
            // Reduced capitals stand on the line as the letters around them do.
            const auto metrics = cascade.faces.at(item.font_index).metrics(style.size);
            result->em_ascent = std::max(result->em_ascent, metrics.em_ascent);
            result->ascent = std::max(result->ascent, metrics.ascent);
            result->descent = std::max(result->descent, metrics.descent);
            run.glyphs.reserve(item.glyphs.glyphs.size());
            for (const auto& g : item.glyphs.glyphs) {
                const float dx = tab ? g.x_advance * 4.f : g.x_advance;
                const float dy = tab ? g.y_advance * 4.f : g.y_advance;
                run.glyphs.push_back({g.id, run.source_begin + g.source_begin,
                    collapsed ? run.source_end : run.source_begin + g.source_end,
                    result->x_advance + g.x_offset, result->y_advance + g.y_offset, dx, dy});
                result->x_advance += dx;
                result->y_advance += dy;
            }
        }
        return keep({std::move(result), start, upright});
    }

    Token host_token(const typeset::Style& style, std::string_view utf8, std::uint32_t start, bool rtl,
                     std::string_view context, std::uint32_t context_begin, std::uint32_t width_feature,
                     float size) {
        const auto font = style.font;
        if (host_language != style.language) platform.set_language(host_language = style.language);
        const bool tab = utf8 == "\t", collapsed = whitespace(utf8);
        const std::string text(collapsed ? std::string_view(" ") : utf8);
        // Joining needs only the neighbouring characters.
        std::string around;
        std::uint32_t begin = 0;
        if (!collapsed && !context.empty() && context.substr(context_begin, utf8.size()) == utf8) {
            constexpr std::size_t reach = 64;
            const auto inside = [&](std::size_t at) {
                return at < context.size() && (static_cast<unsigned char>(context[at]) & 0xc0) == 0x80;
            };
            std::size_t from = context_begin > reach ? context_begin - reach : 0;
            std::size_t to = std::min(context.size(), context_begin + utf8.size() + reach);
            while (inside(from)) ++from;
            while (inside(to)) --to;
            // Text never joins across a line break.
            if (const auto at = context.substr(from, context_begin - from).rfind('\n'); at != context.npos) from += at + 1;
            if (const auto at = context.substr(0, to).find('\n', context_begin + utf8.size()); at != context.npos) to = at;
            around = context.substr(from, to - from);
            begin = static_cast<std::uint32_t>(context_begin - from);
        }
        const auto end = begin + static_cast<std::uint32_t>(utf8.size());
        float width = around.empty() ? platform.measure_directional(text, font, rtl)
                                     : platform.measure_contextual_range_directional(around, begin, end, font, rtl);
        if (!std::isfinite(width)) throw std::invalid_argument("Invalid host text width");
        Token token{nullptr, start, false, true};
        if (tab) width *= 4;
        const bool cjk = style.language.starts_with("zh") || style.language.starts_with("ja") ||
                         style.language.starts_with("ko");
        const bool quote = text == "‘" || text == "’" || text == "“" || text == "”" || text == "·";
        if ((cjk && quote) || width_feature == halt) {
            const float em = platform.measure_directional("水", font, rtl);
            if (cjk && quote) width = em;
            if (width_feature == halt && width >= em * .75f && width > em / 2) {
                // The blank half of opening punctuation is on its left.
                if (cjk_opening_spacing_boundary("\u3000", text)) token.offset_x = em / 2 - width;
                width = em / 2;
            }
        }
        const auto shaped = around.empty()
            ? platform.shape_directional(text, font, style.language, rtl)
            : platform.shape_contextual_range_directional(around, begin, end, font, style.language, rtl);
        auto result = shaped ? std::make_shared<ShapedText>(*shaped) : std::make_shared<ShapedText>();
        const auto length = static_cast<std::uint32_t>(utf8.size());
        const auto place = [&](auto& range) {
            range.source_begin = collapsed ? start : start + std::min(range.source_begin, length);
            range.source_end = collapsed ? start + length : start + std::min(range.source_end, length);
        };
        for (auto& run : result->runs) {
            place(run);
            for (auto& glyph : run.glyphs) place(glyph);
        }
        result->font_size = size;
        result->x_advance = width;
        if (style.ascent > 0) result->em_ascent = style.size * style.ascent;
        else if (const auto em = platform.text_em(text, font); em[0] + em[1] > 0) result->em_ascent = em[0];
        else result->em_ascent = style.size * .88f;
        token.text = std::move(result);
        return token;
    }

    // Room for the left or right edge of a frame beside a cell.
    static void add_edge(Cell& cell, const typeset::InlineFrame& frame, std::uint32_t bit, bool left) {
        const float room = left ? frame.start_edge() : frame.end_edge();
        (left ? cell.opens : cell.closes) |= bit;
        (left ? cell.lead : cell.trail) += room;
        cell.advance += room;
    }

    // Reordered text does not end where its boxes do: their edges go to the
    // outermost cells of the line that are inside them.
    void move_edges(std::size_t begin, std::size_t end) {
        struct Edge { const typeset::InlineFrame* frame; bool left; };
        std::vector<Edge> edges;
        const auto carried = [&](Atom& a, const auto& visit) {
            for (auto& cell : a.base.cells) {
                if (cell.image || cell.math || cell.inline_box) continue;
                std::uint32_t bit = 1;
                for (const auto* f = cell.frame.get(); f && bit; f = f->outer.get(), bit <<= 1)
                    if (visit(a, cell, *f, bit)) return true;
            }
            return false;
        };
        for (auto i = begin; i < end; ++i) {
            if (atoms[i].edge) continue;
            carried(atoms[i], [&](Atom& a, Cell& cell, const auto& f, std::uint32_t bit) {
                for (const bool left : {true, false}) {
                    auto& mask = left ? cell.opens : cell.closes;
                    if (!(mask & bit)) continue;
                    const float room = left ? f.start_edge() : f.end_edge();
                    mask &= ~bit;
                    (left ? cell.lead : cell.trail) -= room;
                    cell.advance -= room;
                    a.base.advance -= room;
                    edges.push_back({&f, left});
                }
                return false;
            });
        }
        if (edges.empty()) return;
        const auto order = visual_order(begin, end);
        const auto count = end - begin;
        for (const auto& edge : edges)
            for (std::size_t k = 0; k < count; ++k) {
                const auto at = edge.left ? k : count - 1 - k;
                auto& atom = atoms[order.empty() ? begin + at : order[at]];
                if (!atom.edge && carried(atom, [&](Atom& a, Cell& cell, const auto& f, std::uint32_t bit) {
                        if (&f != edge.frame) return false;
                        const float before = cell.advance;
                        add_edge(cell, f, bit, edge.left);
                        a.base.advance += cell.advance - before;
                        return true;
                    })) break;
            }
    }

    Cell shape(const Span& span, std::string_view utf8, std::uint32_t offset, Orientation vo,
               bool rtl = false, std::uint32_t script = 0,
               std::string_view context = {}, std::uint32_t context_begin = 0,
               std::uint32_t width_feature = 0) {
        if ((shaped++ % 128) == 0) platform.check_cancelled();
        if (shaped > 500000) throw std::length_error("Shaping limit reached");
        const bool small = small_capital(span, offset);
        std::optional<typeset::Style> reduced;
        if (small) {
            reduced = span.style;
            reduced->font = reduced->small_font;
            reduced->transform = typeset::TextTransform::Uppercase;
        }
        const auto& style = small ? *reduced : span.style;
        const auto& definition = *definitions.at(style.font);
        const auto start = span.begin + offset;
        const auto source_size = static_cast<std::uint32_t>(utf8.size());
        std::string transformed, around;
        if (style.transform != typeset::TextTransform::None) {
            // Generated hyphens and list labels are shaped from a nodeless
            // span: they start a word and have no source context.
            transformed.assign(utf8);
            typeset::apply_text_transform(transformed, style.transform, starts_word(span, start));
            // Its letters join in the context they are painted in.
            if (utf8 != transformed && context_begin <= context.size() && utf8.size() == transformed.size() &&
                context.substr(context_begin, utf8.size()) == utf8) {
                around.assign(context);
                around.replace(context_begin, transformed.size(), transformed);
                context = around;
            }
            utf8 = transformed;
        }
        auto token = shape_token(style, utf8, start, vo, rtl, script, context, context_begin, width_feature,
                                 small ? style.size * text::small_caps_scale : style.size);
        const bool upright = token.upright;
        auto result = token.at(start);
        Cell cell;
        cell.size = style.size;
        cell.hidden = style.hidden;
        cell.background = style.background;
        cell.decorations = style.decorations;
        cell.frame = style.frame;
        cell.fade = style.fade;
        cell.shadows = style.shadows;
        cell.color = style.color;
        cell.ascent = !axes.vertical() && style.ascent > 0 ? style.size * style.ascent : result->em_ascent;
        cell.baseline_shift = style.baseline_shift;
        place_relative(cell, style);
        cell.leading = style.leading;
        if (style.fits_faces && !axes.vertical() && result->ascent + result->descent > style.leading + .01f) {
            cell.rise = result->ascent;
            cell.fall = result->descent;
        }
        const float natural = upright ? result->y_advance : result->x_advance;
        // An invisible format character is not a letter to space.
        cell.advance = std::max(0.f, natural + (token.host || natural == 0 ? 0.f : definition.letter_spacing));
        if (style.word_spacing && !upright && (utf8 == "\u00a0" || (!utf8.empty() && whitespace(utf8))))
            cell.advance = std::max(0.f, cell.advance + style.word_spacing *
                (utf8 == "\u00a0" || (style.white_space != typeset::WhiteSpace::Pre &&
                                        style.white_space != typeset::WhiteSpace::PreWrap) ? 1 : utf8.size()));
        if (style.frame && span.node && !axes.vertical()) {
            std::uint32_t bit = 1;
            for (const auto* f = style.frame.get(); f; f = f->outer.get(), bit <<= 1) {
                const auto it = frame_edges.find(f);
                if (it == frame_edges.end()) break;
                const auto& e = it->second;
                const bool starts = span.node == e.first_node && start == e.first && !f->opened;
                const bool ends = span.node == e.last_node && start + source_size == e.last && !f->closed;
                if (f->rtl ? ends : starts) add_edge(cell, *f, bit, true);
                if (f->rtl ? starts : ends) add_edge(cell, *f, bit, false);
            }
        }
        cell.advance = std::max(0.f, cell.advance);  // a negative margin
        cell.area = !axes.vertical() ? style.size * style.area : style.size;
        auto& c = cell.command;
        c.kind = CommandKind::Text;
        c.text = token.host && whitespace(utf8) ? std::string_view(" ") : utf8;
        c.text_offset_x = token.offset_x;
        c.font = style.font;
        c.color = style.color;
        c.text_node = span.generated ? 0 : span.node;
        c.link = span.link;
        c.source_begin = span.generated ? 0 : start;
        c.source_end = span.generated ? 0 : start + static_cast<std::uint32_t>(utf8.size());
        c.text_axis = !axes.vertical() ? TextAxis::Horizontal :
                        upright ? TextAxis::VerticalUpright : TextAxis::VerticalSideways;
        c.shaped_text = std::move(result);
        return cell;
    }

    std::optional<std::string> encoded_text(const typeset::Style& style, std::string_view source) {
        if (host_text(style)) return std::nullopt;
        const auto& faces = cascade_for(style).faces;
        if (std::ranges::none_of(faces, &text::FontFace::has_substituted_cjk)) return std::nullopt;
        return text::encoded_text(source, faces, {}, style.language);
    }
    // The text as the reader sees it, where a font shows other characters
    // than those written. Null when there is no such font.
    std::optional<std::string> encoded_text(const std::string& plain) {
        std::optional<std::string> meant;
        std::size_t start = 0;
        for (const auto& atom : atoms) {
            const auto from = std::exchange(start, atom.end);
            if (!atom.span || atom.space || atom.newline || atom.span->combine) continue;
            const auto part = encoded_text(atom.span->style, std::string_view(plain).substr(from, atom.end - from));
            if (!part) continue;
            if (!meant) meant = plain;
            meant->replace(from, part->size(), *part);
        }
        return meant;
    }

    // Resolve levels in the complete paragraph. The physical order is queried
    // again for the actual line once its two boundaries have been chosen.
    // `meant` has the characters that the fonts show, `plain` those written.
    void prepare_bidi(const Block& b, const std::string& plain, const std::string& meant,
                      const std::vector<detail::ParagraphBidi::Control>& controls) {
        bidi.reset();
        if (plain.empty()) return;
        detail::ParagraphBidi analysis(meant, controls, b.rtl);
        const auto levels = analysis.logical_runs();
        const bool mixed = b.rtl || std::ranges::any_of(levels, &text::BidiRun::right_to_left);
        if (!mixed && controls.empty()) return;
        std::vector<Atom> resolved;
        resolved.reserve(atoms.size());
        std::size_t start = 0, run = 0, script = 0;
        const auto& scripts = analysis.scripts();
        // Letters do not join into or out of an isolate or embedding.
        std::size_t control = 0, scope = 0;
        const std::string_view whole = plain;
        for (auto& atom : atoms) {
            const auto end = atom.end;
            // Combined cells already resolved their own direction. The
            // paragraph contains placeholders, never shaping context for
            // the original digits (even inside a surrounding isolate).
            if (atom.newline || !atom.span || atom.space || atom.span->combine) {
                if (atom.space) {
                    while (run < levels.size() && levels[run].source_end <= start) ++run;
                    if (run < levels.size() && levels[run].right_to_left()) {
                        const auto& old = atom.base.cells.front();
                        auto space = shape(*atom.span, old.command.text, atom.offset, atom.orientation, true);
                        atom.base = {};
                        atom.base.add(std::move(space));
                    }
                }
                resolved.push_back(std::move(atom));
            } else {
                const auto token = content(*atom.span).substr(atom.offset, end - start);
                for (auto at = start; at < end;) {
                    while (run < levels.size() && levels[run].source_end <= at) ++run;
                    while (script < scripts.size() && scripts[script].source_end <= at) ++script;
                    if (run == levels.size() || levels[run].source_begin > at)
                        throw std::invalid_argument("Missing directional run");
                    auto next = std::min<std::size_t>(end, levels[run].source_end);
                    while (control < controls.size() && controls[control].offset <= at) scope = controls[control++].offset;
                    const auto until = control < controls.size() ? controls[control].offset : plain.size();
                    const auto tag = script < scripts.size() ? scripts[script].script_tag : 0;
                    if (script < scripts.size()) next = std::min<std::size_t>(next, scripts[script].source_end);
                    auto& segment = resolved.emplace_back();
                    segment.span = atom.span;
                    segment.offset = atom.offset + (at - start);
                    segment.end = next;
                    segment.orientation = atom.orientation;
                    segment.rtl = levels[run].right_to_left();
                    // CSS Writing Modes 3 §5.1: RTL scripts in vertical lines shape
                    // horizontally with contextual joining and rotate sideways +90°.
                    segment.orientation = (axes.vertical() && segment.rtl) ? Orientation::R : atom.orientation;
                    segment.base.add(shape(*atom.span, token.substr(at - start, next - at),
                        segment.offset, segment.orientation, segment.rtl, tag,
                        whole.substr(scope, until - scope), static_cast<std::uint32_t>(at - scope)));
                    at = next;
                }
            }
            start = end;
        }
        atoms = std::move(resolved);
        bidi = std::move(analysis);
    }

    Cell mark(const Span& span) {
        const bool has_hyphen = host_text(span.style) ||
            std::ranges::any_of(cascade_for(span.style).faces, [](const auto& f) { return f.has_glyph(0x2010); });
        auto cell = shape({0, 0, 0, span.style}, has_hyphen ? "‐" : "-", 0, Orientation::R);
        // It has blank sides in many Chinese and Japanese fonts.
        if (has_hyphen && !host_text(span.style))
            if (auto common = shape({0, 0, 0, span.style}, "-", 0, Orientation::R);
                common.advance > 0 && cell.advance > common.advance * 1.2f) cell = std::move(common);
        cell.command.source_end = 0;
        return cell;
    }

    struct WordBreakAt {
        std::uint32_t byte;
        bool marked;  // a hyphen is added here
    };

    // The places inside a word where a line may end, in order: those it has
    // anyway (inner), and those that hyphenation adds.
    std::vector<WordBreakAt> breaks(const Span& span, std::uint32_t offset, const std::string& word,
                                    std::span<const std::uint32_t> inner) {
        std::vector<WordBreakAt> positions;
        const auto soft = word.find("\xc2\xad");
        if (span.style.hyphens == Hyphens::None) {
        } else if (soft != std::string::npos) {
            for (auto i = soft; i != std::string::npos; i = word.find("\xc2\xad", i + 2))
                if (i && i + 2 < word.size()) positions.push_back({static_cast<std::uint32_t>(i + 2), true});
        } else if (span.style.hyphens == Hyphens::Auto && !(small_capital(span, offset) && offset &&
                       static_cast<unsigned char>(content(span)[offset - 1]) > 0x40)) {
            // The patterns need a whole word, not the reduced rest of one.
            const auto hyphens = automatic_hyphen_breaks(word, span.style.language);
            for (std::size_t i = 0; i + 1 < hyphens.size(); ++i)
                if (hyphens[i]) positions.push_back({static_cast<std::uint32_t>(i + 1), true});
        }
        for (const auto at : inner) {
            if (span.style.hyphens == Hyphens::None && at >= 2 && word.compare(at - 2, 2, "\xc2\xad") == 0) continue;
            const auto it = std::ranges::lower_bound(positions, at, {}, &WordBreakAt::byte);
            if (it == positions.end() || it->byte != at) positions.insert(it, {at, false});
            else if (soft == std::string::npos) it->marked = false;
        }
        return positions;
    }

    // Quotes belong to the Latin word they touch, for its kerning. Beside
    // ideographs they are punctuation of their own.
    static bool latin_quote(std::span<const std::string> clusters, std::size_t at) {
        const auto quote = [&](std::size_t i) {
            const auto c = first_codepoint(clusters[i]);
            return c == 0x2018 || c == 0x2019 || c == 0x201c || c == 0x201d;
        };
        if (!quote(at)) return false;
        bool letter = false;
        const auto side = [&](int step) {
            auto i = static_cast<std::ptrdiff_t>(at) + step;
            const auto count = static_cast<std::ptrdiff_t>(clusters.size());
            // ASCII punctuation may end a Chinese sentence as well.
            for (int left = 16; left && i >= 0 && i < count; --left, i += step) {
                if (quote(static_cast<std::size_t>(i))) continue;
                const auto c = first_codepoint(clusters[static_cast<std::size_t>(i)]);
                if (c >= 128 || !std::ispunct(static_cast<int>(c))) break;
                letter = true;
            }
            if (i < 0 || i >= count) return true;
            const auto& next = clusters[static_cast<std::size_t>(i)];
            if (whitespace(next)) return true;
            if (has_cjk_typographic_context(next) || typeset::orientation(next) != Orientation::R) return false;
            const auto c = first_codepoint(next);
            letter |= c < 0x2000;
            return true;
        };
        const bool before = side(-1), after = side(1);
        return before && after && letter;
    }

    // Only a word of a left-to-right run has breaks of its own (inner).
    static bool written_right_to_left(std::string_view cluster) {
        const auto c = first_codepoint(cluster);
        return (c >= 0x590 && c < 0x900) || (c >= 0xfb1d && c < 0xfe00) || (c >= 0xfe70 && c < 0xff00) ||
               (c >= 0x10800 && c < 0x11000) || (c >= 0x1e800 && c < 0x1f000);
    }

    // Only fall back to emergency grapheme wrapping if there is no path
    // through the language's legal breakpoints. Reserve the work up front
    // so later words cannot consume the budget needed to fit this word.
    bool fits_in_parts(const Block& b, const Cell& cell, const Span& span, std::uint32_t offset, Orientation vo) {
        if (vo != Orientation::R) return false;
        const auto& word = cell.command.text;
        std::vector<std::uint32_t> inner;
        if (span.style.white_space != typeset::WhiteSpace::Nowrap) {
            const auto legal = typeset::compute_break_opportunities(word, b.language, b.line_break, b.word_break);
            for (std::uint32_t i = 0; i + 1 < word.size(); ++i) if (legal[i]) inner.push_back(i + 1);
        }
        const auto positions = breaks(span, offset, word, inner);
        if (positions.empty() || positions.size() > 32) return false;
        const auto cost = positions.size() * (positions.size() + 1) / 2;
        if (reserved_cuts + cost > cut_limit) return false;
        const auto mark_width = mark(span).advance;
        const auto source = std::string_view(word);
        std::size_t start = 0;
        for (const auto& [pos, marked] : positions) {
            if (shape(span, source.substr(start, pos - start), offset + start, vo).advance +
                    (marked ? mark_width : 0) > measure + detail::line_rounding) return false;
            start = pos;
        }
        if (shape(span, source.substr(start), offset + start, vo).advance > measure + detail::line_rounding) return false;
        reserved_cuts += cost;
        return true;
    }

    // The part of an object above the baseline. `own` is that of its content.
    static float object_ascent(const Block& b, const detail::InlineAlign& at, float size, float own) {
        const bool known = at.text_ascent > 0;
        switch (at.align) {
        case detail::ImageAlign::Middle: return (size + (known ? at.x_height : b.x_height)) / 2 + at.baseline_shift;
        case detail::ImageAlign::TextBottom: return size - (known ? at.text_descent : b.descent) + at.baseline_shift;
        case detail::ImageAlign::TextTop: return (known ? at.text_ascent : b.ascent) + at.baseline_shift;
        default: return own + at.baseline_shift;  // raised or lowered with its text
        }
    }

    static float image_ascent(const Block& b, const detail::InlineImage& image, float size) {
        if (image.vertical) {
            switch (image.align) {
            case detail::ImageAlign::Baseline:
            case detail::ImageAlign::Middle: return size / 2;
            case detail::ImageAlign::TextTop:
            case detail::ImageAlign::Top: return (b.ascent + b.descent) / 2;
            case detail::ImageAlign::TextBottom:
            case detail::ImageAlign::Bottom: return size - (b.ascent + b.descent) / 2;
            case detail::ImageAlign::Super: return size / 2 + b.ascent * 0.25f;
            case detail::ImageAlign::Sub: return std::max(0.f, size / 2 - b.ascent * 0.25f);
            default: return size / 2;
            }
        }
        return object_ascent(b, image, size, size);
    }

    // What stands at the top or bottom of its line, not on the baseline.
    const detail::InlineAlign* line_object(const Cell& cell) const {
        if (axes.vertical()) return nullptr;
        const detail::InlineAlign* at = cell.image ? cell.image : cell.inline_box ? &cell.inline_box->box->line : nullptr;
        return at && at->on_line() ? at : nullptr;
    }

    // A baseline-aligned image needs room below it for the text descent.
    // A middle-aligned image may instead be limited by a taller neighbor
    // above the baseline. Fit all image ascents and descents together,
    // keeping typographic measures and margins fixed.
    void fit_inline_images(const Block& b, LineMetrics& line) {
        const auto half = (b.leading - b.ascent - b.descent) / 2;
        const auto above = std::max(line.above, axes.vertical() ? b.leading / 2 : b.ascent + half);
        const auto below = std::max(line.below, axes.vertical() ? b.leading / 2 : b.descent + half);
        float annotated = 0;
        for (auto n = line.begin; n < line.end; ++n) annotated = std::max(annotated, atoms[n].annotation.size);
        const auto extent = [&](float scale) {
            float up = above, down = below;
            for (auto n = line.begin; n < line.end; ++n) {
                const auto& cells = atoms[n].base.cells;
                if (cells.empty() || !cells.front().image || line_object(cells.front())) continue;
                const auto& cell = cells.front();
                const auto height = cell.command.box.height * scale + cell.image->margin.vertical();
                const auto ascent = image_ascent(b, *cell.image, height);
                up = std::max(up, ascent);
                down = std::max(down, height - ascent);
            }
            // They make a line taller only where it is less high than they are.
            for (auto n = line.begin; n < line.end; ++n) for (const auto& cell : atoms[n].base.cells)
                if (const auto* at = line_object(cell)) {
                    const auto height = cell.image ? cell.command.box.height * scale + cell.image->margin.vertical() : cell.size;
                    if (at->align == detail::ImageAlign::Top) down = std::max(down, height - up);
                    else up = std::max(up, height - down);
                }
            line.baseline = up;
            line.base = up + down;
            return line.base + annotated;
        };
        const auto settle = [&] {
            for (auto n = line.begin; n < line.end; ++n) for (auto& cell : atoms[n].base.cells)
                if (const auto* at = line_object(cell))
                    cell.ascent = at->align == detail::ImageAlign::Top ? line.baseline : cell.size - (line.base - line.baseline);
        };
        const auto most = std::min(page_limit(), line_room);
        if (extent(1) <= most) return settle();
        float lo = 0, hi = 1;
        while (true) {
            const auto mid = std::midpoint(lo, hi);
            if (mid == lo || mid == hi) break;
            if (extent(mid) <= most) lo = mid;
            else hi = mid;
        }
        if (lo == 0) throw typeset::Unplaceable("Inline image and text exceed page");
        extent(lo);
        for (auto n = line.begin; n < line.end; ++n) {
            auto& row = atoms[n].base;
            if (row.cells.empty() || !row.cells.front().image) continue;
            auto& cell = row.cells.front();
            cell.command.box.width *= lo;
            cell.command.box.height *= lo;
            row.size = cell.size = cell.command.box.height + cell.image->margin.vertical();
            row.advance = cell.advance = cell.command.box.width + cell.image->margin.horizontal();
            cell.ascent = image_ascent(b, *cell.image, cell.size);
        }
        settle();
    }

    // Offer the font's actual OpenType half-width punctuation metrics (vhal in
    // vertical, halt in horizontal) to both line breakers. Never crop, translate
    // or scale a glyph to imitate a missing feature.
    PunctuationTrims punctuation(std::span<detail::ParagraphItem> items) {
        PunctuationTrims result;
        for (std::size_t i = 1; i < atoms.size(); ++i) {
            const auto over = [&](const Atom& ruby, const Atom& text) {
                if (!ruby.ruby || !ruby.ruby->ruby_overhang || text.ruby || !text.span || text.space || text.newline ||
                    ruby.base.cells.empty() || text.base.cells.size() != 1 ||
                    text.base.cells.front().size > ruby.base.size ||
                    !has_cjk_typographic_context(text.base.cells.front().command.text)) return 0.f;
                return std::max(0.f, std::min((ruby.annotation.advance - ruby.base.advance) / 2, ruby.annotation.size / 2));
            };
            const float before = over(atoms[i], atoms[i - 1]), after = over(atoms[i - 1], atoms[i]);
            // Not farther than over the whole character.
            const float join = std::min({before + after, float(items[i - 1].width), float(items[i].width)});
            if (!(join > 0)) continue;
            items[i].join_before = join;
            result.overhangs.push_back({i, before > 0 ? i : i - 1, join});
        }
        const bool vert = axes.vertical();
        const auto expected_axis = vert ? TextAxis::VerticalUpright : TextAxis::Horizontal;
        const std::uint32_t feature = vert ? vhal : halt;
        const std::uint32_t prop_feature = vert ? 0x7670616c : 0x70616c74; // vpal / palt
        const auto eligible = [expected_axis](const Atom& a) {
            return a.span && !a.span->style.space_all && !a.space && !a.ruby && !a.rtl &&
                a.base.cells.size() == 1 &&
                a.base.cells.front().command.text_axis == expected_axis;
        };
        // The same glyphs in half the width, if the font has them.
        const auto half = [&](std::size_t index) -> std::optional<Cell> {
            const auto& a = atoms[index];
            const auto& font = *definitions.at(a.span->style.font);
            if (font.letter_spacing || std::ranges::any_of(font.features, [feature, prop_feature](const auto& f) {
                return f.tag == feature || f.tag == prop_feature;
            })) return std::nullopt;
            const auto& original = a.base.cells.front().command;
            auto alt = shape(*a.span, original.text, a.offset, a.orientation, false, 0, {}, 0, feature);
            const auto reduction = double(a.advance()) - alt.advance;
            if (!(alt.advance > 0 && reduction > 0) || alt.command.text_axis != original.text_axis ||
                !std::ranges::equal(original.shaped_text->runs, alt.command.shaped_text->runs,
                    [](const auto& x, const auto& y) {
                        return std::ranges::equal(x.glyphs, y.glyphs, {},
                            &PositionedGlyph::id, &PositionedGlyph::id);
                    })) return std::nullopt;
            return alt;
        };
        for (std::size_t i = 1; i < atoms.size(); ++i) {
            if (!vert && eligible(atoms[i]) && !atoms[i - 1].newline &&
                cjk_opening_spacing_boundary("\u3000", atoms[i].base.cells.front().command.text)) {
                if (auto alt = half(i)) {
                    items[i].lead = double(atoms[i].advance()) - alt->advance;
                    result.starts.emplace_back(i, std::move(*alt));
                }
            }
            if (!eligible(atoms[i - 1])) continue;
            const auto& before = atoms[i - 1].base.cells.front().command.text;
            if (!atoms[i].newline && cjk_line_end_spacing_boundary(before)) {
                if (auto alt = half(i - 1)) {
                    items[i - 1].hang = double(atoms[i - 1].advance()) - alt->advance;
                    result.ends.emplace_back(i - 1, std::move(*alt));
                }
            }
            if (!eligible(atoms[i])) continue;
            if (!items[i].cuts.empty() || !items[i - 1].cuts.empty()) continue;
            const auto& after = atoms[i].base.cells.front().command.text;
            std::size_t index;
            if (cjk_opening_spacing_boundary(before, after)) index = i;
            else if (cjk_closing_spacing_boundary(before, after, false)) index = i - 1;
            else continue;
            if (!result.joins.empty() && result.joins.back().index == index) continue;
            auto alt = half(index);
            if (!alt) continue;
            const auto reduction = double(atoms[index].advance()) - alt->advance;
            if (!(reduction <= items[i - 1].width && reduction <= items[i].width)) continue;
            items[i].join_before = reduction;
            result.joins.push_back({i, index, std::move(*alt)});
        }
        return result;
    }

    void plan(const Block& b, bool retain) {
        std::vector<detail::ParagraphItem> items;
        items.reserve(atoms.size());
        std::size_t cuts = reserved_cuts;
        bool capped = false;
        for (const auto& a : atoms) {
            auto& item = items.emplace_back();
            item.width = a.advance();
            item.break_after = a.legal;
            item.space = a.space;
            item.mandatory = a.newline;
            if (!a.span || a.space || a.rtl || a.orientation != Orientation::R ||
                a.span->style.white_space == typeset::WhiteSpace::Nowrap) continue;
            const auto& word = a.base.cells.front().command.text;
            if (word.size() < 2) continue;
            const auto positions = breaks(*a.span, a.offset, word, a.inner);
            // A soft hyphen can end an element, and its word go on in the
            // next. That at the end of a styled first line has its mark.
            const bool styled_end = first_line && first_line->piece != FirstLineEnd::none && items.size() == first_line_atoms;
            if (a.legal && !styled_end && a.span->style.hyphens != Hyphens::None && word.ends_with("\xc2\xad"))
                item.tail = mark(*a.span).advance;
            if (positions.empty()) continue;
            const bool oversized = a.advance() > measure + detail::line_rounding;
            if (!oversized) {
                if (cuts + positions.size() > cut_limit) { capped = true; continue; }
                cuts += positions.size();
            }
            const auto hyphen = std::ranges::any_of(positions, &WordBreakAt::marked) ? mark(*a.span).advance : 0.f;
            const std::string_view source(word);
            for (const auto& [pos, marked] : positions) {
                const auto mark_width = marked ? hyphen : 0.f;
                const auto left = shape(*a.span, source.substr(0, pos), a.offset, a.orientation);
                const auto right = shape(*a.span, source.substr(pos), a.offset + pos, a.orientation);
                if (!oversized && (left.advance + mark_width > measure + detail::line_rounding ||
                                   right.advance > measure + detail::line_rounding)) continue;
                detail::Discretionary cut{pos, left.advance, right.advance, mark_width, {}};
                if (oversized) {
                    for (const auto& earlier : item.cuts) {
                        const auto part = source.substr(earlier.byte, pos - earlier.byte);
                        cut.internal.push_back(shape(*a.span, part, a.offset + earlier.byte,
                                                     a.orientation).advance + mark_width);
                    }
                }
                item.cuts.push_back(std::move(cut));
            }
        }
        auto trims = punctuation(items);
        if (axes.vertical()) return select_lines(b, items, capped, trims);
        if (retain && !items.empty() && items.size() <= ReflowInput::limit) {
            // Count actual cells as a ruby group may own many more than
            // one. Larger inputs simply use the normal preparation path.
            std::size_t cells = 0;
            for (const auto& a : atoms) cells += a.base.cells.size() + a.annotation.cells.size();
            if (cells <= ReflowInput::limit) {
                reflow = std::make_unique<ReflowInput>(ReflowInput{
                    &b, shaped - paragraph_start, capped, atoms, std::move(items), std::move(trims)});
                return select_lines(b, reflow->items, capped, reflow->trims);
            }
        }
        select_lines(b, items, capped, trims);
    }

    // One mark over or under each character, in half its size (CSS Text
    // Decoration). Marks take room across the line, never along it.
    void add_emphasis() {
        for (auto& a : atoms) {
            if (!a.span || a.space || a.newline || a.ruby || a.base.cells.empty() || !a.span->style.emphasis ||
                a.span->style.hidden)
                continue;
            const auto& emphasis = *a.span->style.emphasis;
            auto style = a.span->style;
            style.font = emphasis.font;
            style.color = emphasis.color;
            style.size /= 2;
            style.leading = 0;
            style.background = 0;
            style.baseline_shift = 0;
            style.decorations = nullptr;
            style.emphasis = nullptr;
            style.frame = nullptr;
            style.transform = typeset::TextTransform::None;
            a.annotation = {};
            for (const auto& cluster : grapheme_clusters(a.base.cells.front().command.text, style.language)) {
                if (whitespace(cluster)) continue;
                auto cell = shape({0, 0, 0, style}, emphasis.mark, 0, axes.vertical() ? Orientation::U : Orientation::R);
                cell.command.source_end = 0;
                cell.command.text_paint_order = TextPaintOrder::Emphasis;
                a.annotation.add(std::move(cell));
            }
            a.marks = !a.annotation.cells.empty();
            a.marks_under = a.marks && emphasis.under;
        }
    }

    // A hanging line starts at the page edge at most. An indent far beyond it
    // is there to hide the text, which a reader still shows.
    float first_indent(const Block& b, float width) const {
        if (b.indent >= 0 || options.fixed_canvas) return std::min(b.indent, width);
        return -b.indent > b.hang + width ? 0.f : std::max(b.indent, -b.hang);
    }

    void select_lines(const Block& b, std::span<const detail::ParagraphItem> items, bool capped,
                      const PunctuationTrims& trims) {
        // A first line of its own style has been broken already.
        const detail::LineEnd styled_end{first_line_atoms, 0, false};
        const bool styled = first_line && first_line->piece != FirstLineEnd::none;
        if (styled && frozen && frozen->front() != styled_end)
            throw std::invalid_argument("Invalid end of the first line");
        const auto confirmed_ends = frozen ? std::span<const detail::LineEnd>(*frozen)
            : styled ? std::span(&styled_end, 1) : std::span<const detail::LineEnd>{};
        auto measures = std::span<const float>(this->measures);
        if (styled && !frozen && !measures.empty()) measures = measures.subspan(1);
        auto planned = detail::plan_lines(items,
            {measure, first_indent(b, measure), b.justify,
             capped ? ParagraphStrategy::Greedy : options.paragraph, measures,
             confirmed_ends,
             text_limit(b)},
            [&] { platform.check_cancelled(); });
        // Lines of about equal length: the narrowest that need no more lines.
        if (b.balance && !capped && !frozen && !styled && measures.empty() &&
            planned.lines.size() > 1 && planned.lines.size() <= 6) {
            const auto divided = [](const detail::LinePlan& plan) {
                return std::ranges::count_if(plan.lines, [](const auto& line) { return line.byte != 0; });
            };
            const auto whole = divided(planned);
            const auto count = planned.lines.size();
            float narrow = measure / 2, wide = measure;
            for (int i = 0; i < 10 && wide - narrow > 1; ++i) {
                const float middle = (narrow + wide) / 2;
                auto trial = detail::plan_lines(items, {middle, first_indent(b, measure), b.justify, options.paragraph, {}, {},
                                                        std::max(measure, text_limit(b))},
                                                [&] { platform.check_cancelled(); });
                if (trial.lines.size() == count && divided(trial) <= whole) {
                    planned = std::move(trial);
                    wide = middle;
                } else narrow = middle;
            }
        }
        if (capped) planned.stats.fallback = ParagraphFallback::BreakpointLimit;
        first_line_mark = !planned.lines.empty() && planned.lines.front().mark;
        auto end = planned.lines.begin();
        for (const auto& adjustment : trims.joins) {
            while (end != planned.lines.end() && end->next < adjustment.boundary) ++end;
            if (end != planned.lines.end() && end->next == adjustment.boundary && !end->byte) continue;
            auto& row = atoms[adjustment.index].base;
            row.advance = adjustment.alternate.advance;
            row.cells.front() = adjustment.alternate;
        }
        end = planned.lines.begin();
        for (const auto& [boundary, index, amount] : trims.overhangs) {
            while (end != planned.lines.end() && end->next < boundary) ++end;
            if (end != planned.lines.end() && end->next == boundary && !end->byte) continue;
            (index == boundary ? atoms[index].hang_start : atoms[index].hang_end) = amount;
        }
        end = planned.lines.begin();
        for (const auto& [index, narrow] : trims.starts) {
            while (end != planned.lines.end() && end->next < index) ++end;
            if (end == planned.lines.end()) break;
            if (end->next != index || end->byte) continue;
            atoms[index].base.advance = narrow.advance;
            atoms[index].base.cells.front() = narrow;
        }
        end = planned.lines.begin();
        for (const auto& [index, narrow] : trims.ends) {
            // The mark ends its line, except for a space nobody sees.
            const auto after = index + 1 < atoms.size() && atoms[index + 1].space ? index + 2 : index + 1;
            while (end != planned.lines.end() && end->next < index + 1) ++end;
            if (end == planned.lines.end() || end->byte || end->next > after || end->next == atoms.size()) continue;
            const auto line = static_cast<std::size_t>(end - planned.lines.begin());
            const auto confirmed = confirmed_ends.size();
            float width = line >= confirmed && line - confirmed < measures.size() ? measures[line - confirmed] : measure;
            if (!line) width -= first_indent(b, measure);
            const auto first = line ? planned.lines[line - 1].next : 0;
            double used = 0;
            for (auto i = first; i <= index; ++i) used += atoms[i].advance();
            if (line && planned.lines[line - 1].byte)
                used -= shape(*atoms[first].span, std::string_view(atoms[first].base.cells.front().command.text)
                    .substr(0, planned.lines[line - 1].byte), atoms[first].offset, atoms[first].orientation).advance;
            if (used <= width) continue;
            auto& row = atoms[index].base;
            row.advance = narrow.advance;
            row.cells.front() = narrow;
        }
        // Discard all unchosen alternatives. Shape the selected fragments once
        // more with exactly their final boundaries. Unbroken words keep their
        // original full-word kerning and ligatures.
        std::vector<Atom> selected;
        selected.reserve(atoms.size() + planned.stats.hyphens);
        std::size_t previous = 0;
        std::uint32_t consumed = 0;
        for (const auto& line : planned.lines) {
            if (previous < line.next) consumed = 0;
            while (previous < line.next) selected.push_back(std::move(atoms[previous++]));
            if (line.mark && !line.byte) selected.back().base.add(mark(*selected.back().span));
            if (line.byte) {
                const auto length = line.byte - consumed;
                consumed = line.byte;
                auto& a = atoms.at(line.next);
                const auto token = std::string_view(a.base.cells.front().command.text);
                auto& prefix = selected.emplace_back();
                prefix.span = a.span;
                prefix.offset = a.offset;
                prefix.end = a.end - token.size() + length;
                prefix.base.add(shape(*a.span, token.substr(0, length), a.offset, a.orientation));
                if (line.mark) prefix.base.add(mark(*a.span));
                a.offset += length;
                auto suffix = shape(*a.span, token.substr(length), a.offset, a.orientation);
                a.base = {};
                a.base.add(std::move(suffix));
            }
            selected.back().line_end = true;
        }
        if (previous != atoms.size()) throw std::logic_error("Incomplete paragraph plan");
        atoms = std::move(selected);
        add_emphasis();
        frame_parts.reset();
        confirmed_lines = frozen ? frozen->size() : 0;
        lines.clear();
        lines.reserve(planned.lines.size());
        LineMetrics metrics{0, 0, 0, b.leading};
        for (auto i = std::size_t{0}; i < atoms.size(); ++i) {
            const auto& a = atoms[i];
            metrics.base = std::max(metrics.base, a.base.size);
            metrics.extent = std::max(metrics.extent, a.base.leading);
            for (const auto& cell : a.base.cells) {
                if (cell.image || line_object(cell)) { metrics.has_image = true; continue; }
                if (cell.math || cell.inline_box) metrics.has_math = true;
                // Text of another size or font than the paragraph's strut
                // needs the shared baseline, not a box centred in the line.
                if (cell.baseline_shift != 0.f || cell.rise > 0 || a.edge ||
                    (!axes.vertical() && cell.command.shaped_text &&
                     (std::abs(cell.size - b.ascent - b.descent) > .01f || std::abs(cell.ascent - b.ascent) > .01f)))
                    metrics.has_shift = true;
                // Negative for sup { line-height: 0 }, which must not grow the line.
                const auto half_leading = !axes.vertical() && cell.command.shaped_text ?
                    (cell.leading - cell.size) / 2 : std::max(0.f, (cell.leading - cell.size) / 2);
                const auto ascent = axes.vertical() ? cell.size / 2 : cell.ascent;
                const float above = ascent + half_leading, below = cell.size - ascent + half_leading;
                metrics.above = std::max(metrics.above, (cell.rise > 0 ? std::max(above, cell.rise) : above) + cell.baseline_shift);
                metrics.below = std::max(metrics.below, (cell.rise > 0 ? std::max(below, cell.fall) : below) - cell.baseline_shift);
            }
            if (a.line_end) {
                metrics.end = i + 1;
                if (metrics.has_image) fit_inline_images(b, metrics);
                else if (metrics.has_math || metrics.has_shift) {
                    if (axes.vertical()) {
                        metrics.baseline = std::max(metrics.above, b.leading / 2);
                        metrics.base = metrics.baseline + std::max(metrics.below, b.leading / 2);
                    } else {
                        // Give inline formulae, superscripts/subscripts and ordinary words
                        // one baseline. Preserve the paragraph strut on every line.
                        const auto half = (b.leading - b.ascent - b.descent) / 2;
                        metrics.baseline = std::max(metrics.above, b.ascent + half);
                        metrics.base = metrics.baseline + std::max(metrics.below, b.descent + half);
                    }
                }
                // Plain text overlaps where its line height is smaller.
                if (metrics.baseline || axes.vertical()) metrics.extent = std::max(metrics.extent, metrics.base);
                metrics.lead = (metrics.extent - metrics.base) / 2;
                // Annotations use the empty space of the line first.
                float before = 0, after = 0;
                for (auto n = metrics.begin; n < metrics.end; ++n) {
                    if (atoms[n].annotation.cells.empty()) continue;
                    const auto [top, bottom] = base_extent(atoms[n], metrics.base, metrics.baseline);
                    if (noted_before(atoms[n])) {
                        before = std::max(before, atoms[n].annotation.size - metrics.lead - top);
                        continue;
                    }
                    // Below, with the space its face has under the em box.
                    float below = 0;
                    if (!axes.vertical()) for (const auto& cell : atoms[n].annotation.cells)
                        if (const auto& text = cell.command.shaped_text; text && text->em_ascent > 0)
                            below = std::max(below, text->descent + text->em_ascent - cell.size);
                    after = std::max(after, atoms[n].annotation.size + below - metrics.extent + metrics.lead + bottom);
                }
                // The first line's annotation may stand in the padding above it.
                if (!metrics.begin && !axes.vertical()) before = std::max(0.f, before - std::max(0.f, b.pad_top - b.top_rule.size));
                else if (before > 0 && options.continuous && !axes.vertical() && !lines.empty()) {
                    // Any other's in the empty space under the line above.
                    const auto& last = lines.back();
                    float bottom = 0, under = 0;
                    for (auto n = last.begin; n < last.end; ++n) {
                        const float low = base_extent(atoms[n], last.base, last.baseline).second;
                        bottom = std::max(bottom, low);
                        if (!atoms[n].annotation.cells.empty() && !noted_before(atoms[n]))
                            under = std::max(under, low + atoms[n].annotation.size);
                    }
                    metrics.reach = std::clamp(last.extent - last.lead - std::max(bottom, under), 0.f, before);
                    before -= metrics.reach;
                }
                metrics.lead += before;
                metrics.extent += before + after;
                lines.push_back(metrics);
                metrics = {i + 1, 0, 0, b.leading};
            }
        }
        if (has_floats) chosen = std::move(planned.lines);
        if (options.paragraph_ready) options.paragraph_ready(b.ordinal, planned.stats);
    }

    // Whether the annotation is on the side where the line starts.
    bool noted_before(const Atom& a) const {
        const bool under = a.marks ? a.marks_under : a.ruby && a.ruby->ruby_under;
        return (axes.mode != WritingMode::VerticalLr) != under;
    }

    // The em boxes of an atom's base across the row it is painted in.
    std::pair<float, float> base_extent(const Atom& a, float row, float baseline) const {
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

    std::vector<std::size_t> visual_order(std::size_t begin, std::size_t end) const {
        std::vector<std::size_t> order;
        if (!bidi || begin == end) return order;
        const auto left = begin ? atoms[begin - 1].end : 0;
        const auto right = atoms[end - 1].end;
        const auto at = [&](auto byte) {
            return std::upper_bound(atoms.begin() + begin, atoms.begin() + end, byte,
                [](auto value, const auto& atom) { return value < atom.end; }) - atoms.begin();
        };
        for (const auto& run : bidi->visual_runs(left, right)) {
            const auto a = at(run.source_begin), z = at(run.source_end);
            if (run.right_to_left()) {
                for (auto k = z; k > a;) order.push_back(--k);
            } else {
                for (auto k = a; k < z; ++k) order.push_back(k);
            }
        }
        if (order.size() != end - begin) throw std::logic_error("Incomplete directional line");
        return order;
    }

    static void expand_space(Atom& a, float extra) {
        auto& cell = a.base.cells.front();
        auto shaped = std::make_shared<ShapedText>(*cell.command.shaped_text);
        if (!shaped->runs.empty() && !shaped->runs.front().glyphs.empty()) {
            auto& g = shaped->runs.front().glyphs.front();
            if (cell.command.text_axis == TextAxis::VerticalUpright) {
                g.y_advance += extra;
                shaped->y_advance += extra;
            } else {
                g.x_advance += extra;
                shaped->x_advance += extra;
            }
        }
        cell.command.shaped_text = std::move(shaped);
        cell.advance += extra;
        a.base.advance += extra;
    }

    // position:relative moves right and down, whatever the text direction.
    void place_relative(Cell& cell, const auto& from) const {
        cell.offset = axes.mode == WritingMode::HorizontalTb ? from.offset :
                      axes.mode == WritingMode::VerticalLr ? from.slide : -from.slide;
        cell.slide = axes.mode == WritingMode::HorizontalTb ? from.slide : from.offset;
    }

    // Extend every frame around a cell over it, outermost first. An inner
    // frame starts after the edges of the outer ones the cell opens.
    void gather_frames(const Cell& cell, float u, float span, float y, std::vector<Command>& out) {
        std::array<const typeset::InlineFrame*, 64> chain;
        std::size_t n = 0;
        for (const auto* f = cell.frame.get(); f && n < chain.size(); f = f->outer.get()) chain[n++] = f;
        const float line = y + cell.ascent + cell.baseline_shift - cell.offset;
        float u0 = u, u1 = u + span;
        while (n--) {
            const auto& f = *chain[n];
            const float ascent = f.ascent > 0 ? f.ascent * f.size : f.size * cell.ascent / std::max(cell.size, 1.f);
            const float top = line - ascent - f.baseline_shift + f.offset;
            const bool opens = cell.opens >> n & 1, closes = cell.closes >> n & 1;
            if (opens) u0 += f.margin_left;
            if (closes) u1 -= f.margin_right;
            // Without reordering, a box is one run per line, whatever it holds.
            const auto run = std::find_if(frame_runs.rbegin(), frame_runs.rend(), [&](const auto& r) {
                return r.frame == &f && r.out == &out &&
                       (!bidi || std::abs(r.u1 - u0) < .5f || std::abs(r.u0 - u1) < .5f);
            });
            if (run != frame_runs.rend()) {
                if (bidi && std::abs(run->u1 - u0) >= .5f) run->u0 = u0;
                else run->u1 = u1;
                run->opens |= opens;
                run->closes |= closes;
            } else {
                frame_runs.push_back({&f, &out, out.size(), u0, u1, top, opens, closes});
            }
            if (opens) u0 += f.left.size + f.padding.left;
            if (closes) u1 -= f.right.size + f.padding.right;
        }
    }

    // Extend the lines of every decorating box over a cell. A run stays one
    // path, so that dashes and waves keep their phase between words. The
    // edges of a box are crossed by the lines around it, not by its own.
    void gather_decorations(const Cell& cell, float u, float span, float y) {
        const float start = u + cell.lead, stop = u + span - cell.trail;
        const float baseline = axes.vertical() ? y : y + cell.ascent + cell.baseline_shift - cell.offset;
        std::vector<typeset::DecorationShadow> shadows;
        if (cell.shadows) for (const auto& s : *cell.shadows)
            shadows.push_back({s.x, s.y, s.blur, s.current ? cell.color : s.color});
        const float area = cell.area > 0 ? cell.area : cell.size;
        const float ascent = area / 2 + cell.ascent - cell.size / 2, descent = area - ascent;
        const auto decorate = [&](const typeset::Decoration& box, float from, float to) -> typeset::DecorationRun* {
            if (to <= from) return nullptr;
            const float line = axes.vertical() ? y : baseline - box.shift + cell.offset;
            auto run = std::find_if(decoration_runs.rbegin(), decoration_runs.rend(), [&](const auto& r) {
                return *r.box == box && std::abs(r.line - line) < .01f && r.shadows == shadows &&
                       (std::abs(r.end - from) < .5f || std::abs(r.begin - to) < .5f);
            });
            if (run == decoration_runs.rend()) {
                auto& fresh = decoration_runs.emplace_back();
                fresh.box = &box;
                fresh.begin = from;
                fresh.end = to;
                fresh.line = line;
                fresh.ascent = box.ascent;
                fresh.descent = box.descent;
                fresh.shadows = shadows;
                run = decoration_runs.rbegin();
            }
            run->begin = std::min(run->begin, from);
            run->end = std::max(run->end, to);
            run->size = std::max(run->size, cell.size);
            // A line through text follows the size of what it crosses;
            // raised and lowered text is crossed with the text around it.
            if (!axes.vertical() && box.lines & litehtml::text_decoration_line_line_through) {
                const float size = cell.baseline_shift == box.shift ? cell.size
                                 : run->strikes.empty() ? box.size : run->strikes.back().size;
                if (!run->strikes.empty() && run->strikes.back().size == size && std::abs(run->strikes.back().end - from) < .5f)
                    run->strikes.back().end = to;
                else run->strikes.push_back({from, to, size});
            }
            return &*run;
        };
        // The innermost frames that open and close with this text.
        struct Edge { const typeset::TextDecorations* around; float from, to; };
        std::vector<Edge> edges, after;
        if (!cell.command.text.empty()) {
            std::size_t n = 0;
            float a = start, z = stop;
            for (const auto* f = cell.frame.get(); f && n < 32 && (cell.opens | cell.closes) >> n; f = f->outer.get(), ++n) {
                if (cell.opens >> n & 1) {
                    edges.push_back({f->around.get(), a - f->start_edge(), a});
                    a -= f->start_edge();
                }
                if (cell.closes >> n & 1) {
                    after.push_back({f->around.get(), z, z + f->end_edge()});
                    z += f->end_edge();
                }
            }
        }
        for (auto e = edges.rbegin(); e != edges.rend(); ++e)
            if (e->around) for (const auto& box : e->around->boxes) decorate(box, e->from, e->to);
        if (cell.decorations) for (const auto& box : cell.decorations->boxes) {
            auto* run = decorate(box, start, stop);
            if (!run) continue;
            if (cell.baseline_shift == box.shift) {
                run->ascent = std::max(run->ascent, ascent);
                run->descent = std::max(run->descent, descent);
            }
            const auto& c = cell.command;
            if (!axes.vertical() && !whitespace(c.text) && typeset::avoids_ink(*cell.decorations, c.text))
                run->texts.push_back({c.text, c.font, start + c.text_offset_x, start, stop, y + cell.ascent,
                                      c.shaped_text && !c.shaped_text->runs.empty() &&
                                          c.shaped_text->runs.front().right_to_left,
                                      cell.decorations.get()});
        }
        for (const auto& e : after)
            if (e.around) for (const auto& box : e.around->boxes) decorate(box, e.from, e.to);
    }

    // Open and close the groups of the inline boxes that let their
    // background through, as the line goes from one to another. Lines drawn
    // so far belong to the group they were gathered in.
    void enter_fade(const typeset::FadeRef& next, std::vector<Command>* local, float slot) {
        if (next == line_fade) return;
        paint_decoration_runs(local, slot);
        line_fades = line_marks = true;
        auto& out = local ? *local : scene.commands;
        std::vector<const typeset::Fade*> now, then;
        for (const auto* f = line_fade.get(); f; f = f->outer.get()) now.push_back(f);
        for (const auto* f = next.get(); f; f = f->outer.get()) then.push_back(f);
        while (!now.empty() && !then.empty() && now.back() == then.back()) {
            now.pop_back();
            then.pop_back();
        }
        for (std::size_t i = 0; i < now.size(); ++i) {
            Command end{};
            end.kind = CommandKind::OpacityEnd;
            out.push_back(std::move(end));
        }
        for (auto it = then.rbegin(); it != then.rend(); ++it) out.push_back(typeset::open_opacity((*it)->opacity));
        line_fade = next;
    }

    void paint_decoration_runs(std::vector<Command>* local, float slot) {
        auto& out = local ? *local : scene.commands;
        const auto place = [&](float along, float across) {
            const auto at = local ? axes.relative(along, across, 0, 0) : axes.map(along, across, 0, 0, slot);
            return std::pair{at.x, at.y};
        };
        const auto runs = std::exchange(decoration_runs, {});
        for (const auto& run : runs)
            typeset::paint_decoration(run, axes.vertical(), place, platform, out, scene.warnings);
        line_marks |= !runs.empty();
    }

    void flush_decorations(std::vector<Command>* local, float slot) {
        auto& out = local ? *local : scene.commands;
        paint_decoration_runs(local, slot);
        if (line_marks) typeset::order_text_paint(out, line_begin, local ? std::span<MathExpression>{} : scene.math);
        if (std::exchange(line_fades, false)) typeset::bound_opacity(out, line_begin);
    }

    // Each run's border box spans its content area, padding and borders.
    // The left edge is drawn on the first fragment, the right on the last.
    // Returns their outlines, which belong over the text.
    std::vector<Command> flush_frame_runs(std::vector<Command>* local, float slot) {
        std::vector<Command> outlines;
        // Text painted later may have joined two fragments.
        for (std::size_t i = 0; bidi && i < frame_runs.size(); ++i)
            for (auto j = i + 1; j < frame_runs.size();) {
                auto& a = frame_runs[i];
                const auto& b = frame_runs[j];
                if (a.frame != b.frame || a.out != b.out ||
                    (std::abs(a.u1 - b.u0) >= .5f && std::abs(b.u1 - a.u0) >= .5f)) { ++j; continue; }
                a.u0 = std::min(a.u0, b.u0);
                a.u1 = std::max(a.u1, b.u1);
                a.opens |= b.opens;
                a.closes |= b.closes;
                frame_runs.erase(frame_runs.begin() + static_cast<std::ptrdiff_t>(j));
                j = i + 1;
            }
        for (auto it = frame_runs.rbegin(); it != frame_runs.rend(); ++it) {
            const auto& f = *it->frame;
            it->u0 += f.slide;
            it->u1 += f.slide;
            const float grow = (f.area - 1) * f.size / 2;
            const float inner_top = it->y - grow - f.padding.top, inner_bottom = it->y + f.size + grow + f.padding.bottom;
            const float top = inner_top - f.top.size, bottom = inner_bottom + f.bottom.size;
            const float extend = 4 * (f.left.size + f.right.size) + 64;
            const auto map = [&](float u, float v, float w, float h) {
                return local ? axes.relative(u, v, w, h) : axes.map(u, v, w, h, slot);
            };
            std::vector<Command> pieces;
            const auto sink = [&](Command c) { pieces.push_back(std::move(c)); };
            const auto border_box = map(it->u0, top, it->u1 - it->u0, bottom - top);
            const bool drawn = border_box.width > 0 && border_box.height > 0;
            if (!local && drawn && !f.id.empty()) frame_boxes.emplace_back(f.id, border_box);
            const bool border_image = f.image && typeset::has_border_image(*f.image);
            const bool layers = f.image && typeset::has_layers(*f.image);
            const typeset::SplitSides sides{it->opens, it->closes};
            // With only a part of a known whole, the whole is painted and cut.
            const auto [joined_u, joined_width] = joined_frame(*it);
            const auto whole = map(joined_u, top, joined_width, bottom - top);
            const bool split = !(it->opens && it->closes);
            const bool joined = split && joined_width > it->u1 - it->u0;
            const auto around = joined ? typeset::SplitSides{} : sides;
            const auto restore = [&] {
                Command command{};
                command.kind = CommandKind::Restore;
                pieces.push_back(std::move(command));
            };
            const auto cut = [&](bool wanted, float reach, const auto& draw) {
                if (!wanted) return draw();
                const float left = it->opens ? reach : 0.f, right = it->closes ? reach : 0.f;
                pieces.push_back(paint::clip(map(it->u0 - left, top - reach, it->u1 - it->u0 + left + right,
                                                 bottom - top + 2 * reach), {}));
                const auto from = pieces.size();
                draw();
                if (pieces.size() == from) pieces.pop_back();
                else restore();
            };
            if (f.shadows && drawn)
                cut(split, typeset::shadow_reach(*f.shadows), [&] { typeset::paint_shadows(*f.shadows, whole, pieces); });
            if (drawn && ((f.background >> 24) || layers)) cut(joined && f.rounded, 0, [&] {
                if (f.rounded) pieces.push_back(typeset::rounded_clip(*f.rounded, whole, false, around));
                if (f.background >> 24) {
                    Command fill{};
                    fill.kind = CommandKind::Fill;
                    fill.box = border_box;
                    fill.color = f.background;
                    pieces.push_back(std::move(fill));
                }
                const auto view = background_view();
                if (layers)
                    typeset::paint_background(*f.image, border_box, whole, pieces, local ? nullptr : &view, around,
                                               [this](const std::string& note) { warn(note); });
                if (f.rounded) restore();
            });
            if (f.inner_shadows && drawn)
                cut(split, 0, [&] { typeset::paint_shadows(*f.inner_shadows, whole, pieces); });
            if (f.link && drawn) pieces.push_back(typeset::link_mark(f.link, border_box));
            if (f.look && drawn)
                typeset::paint_outline(*f.look, map, {it->u0, top, it->u1 - it->u0, bottom - top}, {}, outlines);
            if (border_image && joined)
                typeset::paint_background_border(*f.image, border_box, whole, pieces);
            else if (border_image)
                typeset::paint_background_border(*f.image, border_box,
                    map(it->opens ? it->u0 : it->u0 - extend, top,
                        it->u1 - it->u0 + extend * (2 - it->opens - it->closes), bottom - top), pieces);
            else if (f.rounded && drawn)
                cut(joined, 0, [&] { typeset::paint_rounded_borders(*f.rounded, whole, pieces, around); });
            else if (drawn) {
                const auto edge = [&](float u, float v, float w, float h, const detail::BorderRule& rule) {
                    if (rule.size > 0) detail::rule_commands(map(u, v, w, h), rule, sink);
                };
                edge(it->u0, top, it->u1 - it->u0, f.top.size, f.top);
                edge(it->u0, inner_bottom, it->u1 - it->u0, f.bottom.size, f.bottom);
                if (it->opens) edge(it->u0, top, f.left.size, bottom - top, f.left);
                if (it->closes) edge(it->u1 - f.right.size, top, f.right.size, bottom - top, f.right);
            }
            // Formula nodes record command indices.
            if (!local)
                for (auto m = scene.math.rbegin(); m != scene.math.rend() && m->nodes.front().command_begin >= it->at; ++m)
                    for (auto& node : m->nodes) {
                        node.command_begin += static_cast<std::uint32_t>(pieces.size());
                        node.command_end += static_cast<std::uint32_t>(pieces.size());
                    }
            const auto at = it->out->begin() + static_cast<std::ptrdiff_t>(it->at);
            it->out->insert(at, std::make_move_iterator(pieces.begin()), std::make_move_iterator(pieces.end()));
        }
        frame_runs.clear();
        if (scene.commands.size() > detail::scene_command_limit)
            throw std::length_error("Scene command limit reached");
        return outlines;
    }

    template <typename At> std::vector<double> justification(const Block& b, std::size_t count, At at, double slack) const {
        std::vector<typeset::JustifyAtomInfo> info;
        info.reserve(count);
        for (std::size_t k = 0; k < count; ++k) {
            const auto& a = atoms[at(k)];
            const bool has_text = !a.space && !a.newline && !a.edge && !a.base.cells.empty() &&
                                  !a.base.cells.front().image && !a.base.cells.front().math &&
                                  !a.base.cells.front().inline_box;
            const bool is_cjk = has_text && has_cjk_typographic_context(a.base.cells.front().command.text);
            info.push_back({a.space, is_cjk, has_text, a.advance()});
        }
        return typeset::compute_justification_deltas(info, b.text_justify, slack);
    }

    // An inline box broken across lines is painted as if it were on one, and
    // then cut (box-decoration-break: slice). Its parts are measured before
    // the first line that needs them is painted, so that a page which begins
    // with a later line finds the same.
    void measure_frames(const Block& b, std::size_t stop) {
        if (frame_parts || axes.vertical() || lines.size() < 2) return;
        const auto needs = [](const typeset::InlineFrame* f) {
            for (std::size_t n = 0; f && n < 64; f = f->outer.get(), ++n) if (f->spans_lines()) return true;
            return false;
        };
        bool any = false;
        for (auto i = first; i < stop && !any; ++i)
            for (const auto& cell : atoms[i].base.cells) any |= needs(cell.frame.get());
        if (!any) return;
        auto& parts = frame_parts.emplace();
        for (std::size_t n = 0; n < lines.size(); ++n) {
            platform.check_cancelled();
            const auto& line = lines[n];
            auto end = line.end;
            if (end > line.begin && (atoms[end - 1].newline || atoms[end - 1].space)) --end;
            std::vector<double> gaps;
            if (line.end != atoms.size() && !atoms[line.end - 1].newline ? b.justify : b.justify_last) {
                const float width = n >= confirmed_lines && n - confirmed_lines < measures.size() ?
                                    measures[n - confirmed_lines] : measure;
                double slack = width - (n ? 0.f : first_indent(b, width));
                for (auto i = line.begin; i < end; ++i) slack -= atoms[i].advance();
                gaps = justification(b, end - line.begin, [&](std::size_t k) { return line.begin + k; }, slack);
            }
            const auto from = parts.size();
            double u = 0;
            struct Extent { double begin, end; };
            std::vector<Extent> extents;
            for (auto i = line.begin; i < end; ++i) {
                const auto& a = atoms[i];
                const double gap = gaps.empty() ? 0. : gaps[i - line.begin];
                double at = u - a.hang_start + (a.measure() - a.base.advance) / 2;
                for (const auto& cell : a.base.cells) {
                    std::array<const typeset::InlineFrame*, 64> chain;
                    std::size_t depth = 0;
                    for (const auto* f = cell.frame.get(); f && depth < chain.size(); f = f->outer.get()) chain[depth++] = f;
                    double u0 = at, u1 = at + cell.advance + (a.space ? gap : 0.);
                    at = u1;
                    while (depth--) {
                        const auto& f = *chain[depth];
                        const bool opens = cell.opens >> depth & 1, closes = cell.closes >> depth & 1;
                        if (opens) u0 += f.margin_left;
                        if (closes) u1 -= f.margin_right;
                        if (f.spans_lines()) {
                            const auto part = std::find_if(parts.begin() + static_cast<std::ptrdiff_t>(from), parts.end(),
                                                           [&](const auto& p) { return p.frame == &f; });
                            const auto k = static_cast<std::size_t>(part - parts.begin()) - from;
                            if (part == parts.end()) {
                                parts.push_back({&f, n, 0});
                                extents.push_back({u0, u1});
                            } else extents[k] = {std::min(extents[k].begin, u0), std::max(extents[k].end, u1)};
                        }
                        if (opens) u0 += f.left.size + f.padding.left;
                        if (closes) u1 -= f.right.size + f.padding.right;
                    }
                }
                u += a.advance() + gap;
            }
            for (std::size_t k = 0; k < extents.size(); ++k)
                parts[from + k].width = std::max(0.f, static_cast<float>(extents[k].end - extents[k].begin));
        }
    }

    // The extent of the whole box around its part on this line.
    std::pair<float, float> joined_frame(const FrameRun& run) const {
        const auto alone = std::pair{run.u0, run.u1 - run.u0};
        if (!frame_parts || !run.frame->spans_lines() || (run.opens && run.closes)) return alone;
        if (std::ranges::count_if(frame_runs, [&](const auto& r) { return r.frame == run.frame; }) != 1) return alone;
        const auto line = std::ranges::upper_bound(lines, first, {}, &LineMetrics::begin) - lines.begin() - 1;
        float before = 0, after = 0;
        for (const auto& part : *frame_parts)
            if (part.frame == run.frame && std::ptrdiff_t(part.line) != line)
                (std::ptrdiff_t(part.line) < line ? before : after) += part.width;
        return {run.u0 - (run.frame->rtl ? after : before), run.u1 - run.u0 + before + after};
    }

    void put_line(const Block& b, std::size_t end, float indent, float main_v, float base,
                  float slot,
                  float left, float width, float baseline, std::vector<Command>* local) {
        auto stop = end;
        if (stop > first && (atoms[stop - 1].newline || atoms[stop - 1].space)) --stop;
        if (first == stop) return;
        double used = 0, spaces = 0;
        for (auto i = first; i < stop; ++i) {
            used += atoms[i].advance();
            if (atoms[i].space) spaces += atoms[i].advance();
        }
        const bool last = end == atoms.size() || atoms[end - 1].newline;
        const bool adjust = last ? b.justify_last : b.justify;
        const auto align = last ? b.last_align.value_or(b.align) : b.align;
        const auto shrink = adjust && spaces > 0 && options.paragraph == ParagraphStrategy::Optimized ?
                            detail::max_space_shrink * spaces : 0.;
        // Intrinsic widths are stored in float; a box sized to them may be
        // narrower than the double sum of its atoms by a rounding error.
        const RoomAfter room{*this, local ? 0.f : b.rtl ? left + width : axes.inline_size() - left};
        // What a box of its own cannot hold sticks out of it.
        const float limit = local ? std::numeric_limits<float>::infinity() : std::max(width, text_limit(b));
        if (used - shrink + std::min(indent, 0.f) > limit + 0.01)
            throw typeset::Unplaceable("Indivisible object exceeds inline extent");
        if (used - shrink + indent > (local ? std::max(width, text_limit(b)) : limit)) indent = 0;
        auto slack = width - used - indent;
        if (bidi) move_edges(first, stop);
        const auto order = visual_order(first, stop);
        const auto visual_index = [&](std::size_t k) {
            return order.empty() ? first + k : order[k];
        };
        measure_frames(b, stop);  // before the spaces grow
        std::vector<double> extra_gaps(stop - first, 0.0);
        if (adjust && slack != 0) {
            const auto deltas = justification(b, stop - first, visual_index, slack);
            double applied = 0.0;
            for (std::size_t k = 0; k < deltas.size(); ++k) {
                if (deltas[k] == 0.0) continue;
                applied += deltas[k];
                const auto idx = visual_index(k);
                if (atoms[idx].space) expand_space(atoms[idx], deltas[k]);
                else extra_gaps[k] = deltas[k];
            }
            slack -= applied;
        }
        // Text wider than its line starts at the line's start, however aligned.
        const auto offset = slack < 0 ? (b.rtl ? slack : 0) :
                            align == Alignment::Right ? slack : align == Alignment::Center ? slack / 2 : 0;
        double u = left + (b.rtl ? 0 : indent) + offset;
        std::vector<float> starts(stop - first);
        for (std::size_t k = 0; k < starts.size(); ++k) {
            const auto index = visual_index(k);
            starts[index - first] = static_cast<float>(u);
            u += atoms[index].advance() + extra_gaps[k];
        }
        frame_runs.clear();
        decoration_runs.clear();
        line_begin = (local ? *local : scene.commands).size();
        line_marks = line_fades = false;
        line_fade = nullptr;
        struct FlushRuns {
            Impl& self;
            std::vector<Command>* local;
            float slot;
            ~FlushRuns() noexcept(false) {
                if (std::uncaught_exceptions() != 0) return;
                self.enter_fade(nullptr, local, slot);
                auto outlines = self.flush_frame_runs(local, slot);
                self.flush_decorations(local, slot);
                auto& out = local ? *local : self.scene.commands;
                out.insert(out.end(), std::make_move_iterator(outlines.begin()), std::make_move_iterator(outlines.end()));
            }
        } flush{*this, local, slot};
        // Retain DOM order in scene storage even for a visually reordered line.
        for (auto i = first; i < stop; ++i) {
            auto& a = atoms[i];
            const auto origin = starts[i - first] - (a.rtl ? a.hang_end : a.hang_start);
            const auto align = a.ruby ? a.ruby->ruby_align : typeset::RubyAlign::Center;
            const auto [top, bottom] = base_extent(a, base, baseline);  // painting moves the glyphs away
            paint_row(a.base, origin, main_v, base, slot, baseline, local, a.measure(), align);
            if (a.marks || (a.ruby && !a.annotation.cells.empty())) {
                const auto note_v = main_v + (noted_before(a) ? top - a.annotation.size : bottom);
                annotating = true;
                struct Done { bool& flag; ~Done() { flag = false; } } done{annotating};
                paint_row(a.annotation, origin, note_v, a.annotation.size, slot, 0, local,
                          a.measure(), a.marks ? typeset::RubyAlign::SpaceAround : a.ruby->annotation_align,
                          a.marks ? 0.f : 2 * a.annotation.size);
                line_marks |= a.marks;
            }
        }
    }

    // A line may break where it could without the edges of inline boxes: an
    // opening edge stays with what follows it, a closing one with what precedes.
    void edge_breaks(const Block& b, const std::string& plain) {
        if (std::ranges::none_of(atoms, &Atom::edge)) return;
        std::string text;
        std::vector<std::size_t> ends;
        std::size_t from = 0;
        for (const auto& a : atoms) {
            if (!a.edge) text.append(plain, from, a.end - from);
            from = a.end;
            ends.push_back(text.size());
        }
        const auto allowed = typeset::compute_break_opportunities(text, b.language, b.line_break, b.word_break);
        for (std::size_t i = 0; i < atoms.size();) {
            // The atoms at one place in the text: one of its own, then edges.
            auto stop = i + 1;
            while (stop < atoms.size() && atoms[stop].edge) ++stop;
            auto last = stop - 1;  // the line may end after this one
            while (last > i && atoms[last].opening) --last;
            if (!(atoms[last].edge && atoms[last].opening))
                for (auto k = i; k < stop; ++k)
                    if (!atoms[k].newline)
                        atoms[k].legal = k == last && (atoms[i].space || (ends[k] && allowed.at(ends[k] - 1)));
            i = stop;
        }
    }

    // The words on a first line of another style depend on their width in
    // that style: the paragraph is broken in it first, and its first line
    // then stays as found.
    void prepare(const Block& b, float width, typeset::CellWidths* intrinsic = nullptr,
                 bool retain = false) {
        if (intrinsic || !has_first_line(b)) {
            first_line.reset();
            return prepare_text(b, width, intrinsic, retain);
        }
        const auto start = shaped;
        if (!frozen) {
            first_line = FirstLineEnd{};
            prepare_text(b, width);
            if (lines.size() > 1) first_line = first_line_end(b, lines[1].begin);
        } else {
            first_line = frozen->first_line;
            if (first_line->piece == FirstLineEnd::none) throw std::invalid_argument("Missing end of the first line");
        }
        if (first_line->piece != FirstLineEnd::none) prepare_text(b, width);
        paragraph_start = start;
    }

    FirstLineEnd first_line_end(const Block& b, std::size_t at) const {
        FirstLineEnd end;
        const auto& atom = atoms.at(at);
        for (std::uint32_t n = 0; atom.span && n < b.pieces.size(); ++n) {
            for (const auto* spans : {&b.pieces[n].first_line, &b.pieces[n].base})
                if (!spans->empty() && atom.span >= &spans->front() && atom.span <= &spans->back())
                    return {n, static_cast<std::uint32_t>(atom.span - &spans->front()), atom.offset, first_line_mark};
        }
        const auto next = std::ranges::upper_bound(piece_atoms, at);
        end.piece = next == piece_atoms.begin() ? 0 : static_cast<std::uint32_t>(next - piece_atoms.begin() - 1);
        return end;
    }

    void prepare_text(const Block& b, float width, typeset::CellWidths* intrinsic = nullptr,
                      bool retain = false) {
        platform.check_cancelled();
        paragraph_start = shaped;
        frame_edges.clear();
        if (!axes.vertical()) {
            const auto note = [&](const Span& s) {
                if (!s.style.frame || !s.node || s.end <= s.begin) return;
                unsigned depth = 0;
                for (const auto* f = s.style.frame.get(); f && depth < 64; f = f->outer.get(), ++depth) {
                    auto [it, fresh] = frame_edges.try_emplace(f);
                    if (fresh) it->second.first_node = s.node, it->second.first = s.begin;
                    it->second.last_node = s.node;
                    it->second.last = s.end;
                }
            };
            for (const auto& piece : b.pieces) {
                for (const auto& s : piece.base) note(s);
                for (const auto& s : piece.annotation) note(s);
            }
        }
        if (reflow && reflow->source == &b && measure == width && !intrinsic) {
            // Keep the same work budget and checkpoint bytes as cold layout.
            // A caption or note runs in a separate workspace, so the bidi
            // analysis still belongs to this exact unbroken item stream.
            shaped += reflow->cost;
            if (shaped > 500000) throw std::length_error("Shaping limit reached");
            atoms = reflow->original;
            return select_lines(b, reflow->items, reflow->capped, reflow->trims);
        }
        reflow.reset();
        outside_marker.reset();
        measure = width;
        atoms.clear();
        reserved_cuts = 0;
        std::string plain;
        std::vector<detail::ParagraphBidi::Control> controls;
        std::vector<std::pair<std::size_t, std::size_t>> isolated;
        std::size_t bytes = 0;
        bool inside_marker = false;
        if (!intrinsic && b.marker && !b.pieces.empty()) {
            using Shape = typeset::ListMarker::Shape;
            const auto& m = *b.marker;
            const float near = std::max(2.f, m.style.size * 0.4f);
            const float ascent = m.style.size * m.style.ascent, arm = ascent * 2 / 3;
            Cell cell;
            if (m.image) {
                // Natural size, bottom edge on the first baseline.
                cell.image = m.image.get();
                cell.command.kind = CommandKind::Image;
                cell.command.text = m.image->path;
                cell.command.box = {0, 0, m.image->width, m.image->height};
                cell.advance = m.image->width;
                cell.size = m.image->height;
                cell.ascent = axes.vertical() ? cell.size / 2 : cell.size;
            } else if (m.shape != Shape::None) {
                // The size and place which browsers give to bullets.
                cell.command.kind = m.shape == Shape::Square ? CommandKind::Fill : CommandKind::Ellipse;
                cell.command.font = m.shape == Shape::Circle ? 1 : 0;
                cell.command.color = m.style.color;
                cell.advance = cell.size = (arm + 1) / 2;
                cell.ascent = ascent - (ascent - arm) * 1.5f;
            } else {
                const auto& label = m.text;
                const auto vo = m.style.orientation == "upright" ? Orientation::U :
                                m.style.orientation == "sideways" ? Orientation::R : orientation(label);
                cell = shape({0, 0, 0, m.style}, label, 0, vo, m.rtl);
                cell.command.source_end = 0;
            }
            // One space after an image (CSS Lists 3 §3.1).
            const float gap = m.image && !axes.vertical() ?
                shape({0, 0, 0, m.style}, " ", 0, Orientation::R).advance : near;
            // A bullet stands farther off where there is room.
            const float room = (b.rtl ? b.content.end : b.content.start) - m.inset - cell.advance;
            if (m.outside && room >= gap) {
                cell.trail = m.inset + (m.shape == Shape::None ? gap : std::clamp(arm + 2 - cell.advance, gap, room));
                outside_marker = std::move(cell);
            } else {
                plain += "\uFFFC";
                auto& atom = atoms.emplace_back();
                const float apart = m.shape == Shape::None ? gap : std::max(gap, ascent + 1 - cell.advance);
                if (!b.rtl) atom.base.add(std::move(cell));
                Cell spacer{};
                spacer.hidden = true;
                spacer.advance = apart;
                spacer.size = m.style.size;
                spacer.leading = m.style.leading;
                spacer.ascent = m.style.size * m.style.ascent;
                atom.base.add(std::move(spacer));
                if (b.rtl) atom.base.add(std::move(cell));  // The row is in visual order.
                atom.end = plain.size();
                inside_marker = true;
            }
        }
        // Words that may break anywhere are shaped whole too, up to this many
        // places in a paragraph. Beyond them each letter stands by itself.
        std::size_t may_break = 0;
        const auto consume = [&](const Span& s, Row* row, bool annotation, std::uint32_t from = 0,
                                 std::uint32_t to = FirstLineEnd::none) {
            const auto value = content(s).substr(0, to);
            if (from > value.size()) throw std::invalid_argument("Invalid end of the first line");
            bytes += value.size() - from;
            if (bytes > 256 * 1024) throw std::length_error("Paragraph exceeds 256 KiB");
            if (s.combine && axes.vertical()) {
                platform.check_cancelled();
                if (++shaped > 500000) throw std::length_error("Shaping limit reached");
                Cell cell;
                cell.command = typeset::combine_upright(s, value, faces_for(s.style), *definitions.at(s.style.font));
                cell.hidden = s.style.hidden;
                cell.size = s.style.size;
                cell.advance = cell.command.text_axis == TextAxis::VerticalCombined ? cell.size : 0;
                cell.ascent = cell.command.shaped_text->em_ascent;
                cell.leading = s.style.leading;
                if (!annotation) {
                    isolated.emplace_back(plain.size(), value.size());
                    plain += value;
                }
                if (row) row->add(std::move(cell));
                else {
                    auto& atom = atoms.emplace_back();
                    atom.span = &s;
                    atom.orientation = Orientation::U;
                    atom.base.add(std::move(cell));
                    atom.end = plain.size();
                }
                return;
            }
            const auto clusters = grapheme_clusters(std::string(value.substr(from)), s.style.language);
            // The same clusters as the font shows them.
            std::vector<std::string> shown;
            if (const auto seen = encoded_text(s.style, value.substr(from))) {
                std::size_t at = 0;
                for (const auto& c : clusters) {
                    shown.push_back(seen->substr(at, c.size()));
                    at += c.size();
                }
            }
            const auto axis = [&](std::size_t i) {
                if (s.style.orientation == "upright") return Orientation::U;
                if (s.style.orientation == "sideways") return Orientation::R;
                if (!axes.vertical() && latin_quote(clusters, i)) return Orientation::R;
                return orientation(shown.empty() ? clusters[i] : shown[i]);
            };
            const bool preserve_newlines = s.style.white_space == typeset::WhiteSpace::Pre ||
                                           s.style.white_space == typeset::WhiteSpace::PreWrap ||
                                           s.style.white_space == typeset::WhiteSpace::PreLine;
            const bool preserve_spaces = s.style.white_space == typeset::WhiteSpace::Pre ||
                                         s.style.white_space == typeset::WhiteSpace::PreWrap;
            const auto is_line_break = [](std::string_view cluster) {
                return cluster == "\n" || cluster == "\r" || cluster == "\r\n";
            };
            std::uint32_t offset = from;
            for (std::size_t i = 0; i < clusters.size();) {
                if (preserve_newlines && !row && is_line_break(clusters[i])) {
                    const auto len = clusters[i++].size();
                    if (!preserve_spaces && !atoms.empty() && atoms.back().space) {
                        atoms.pop_back();
                        plain.pop_back();
                    }
                    if (!annotation) plain += '\n';
                    auto& br = atoms.emplace_back();
                    br.newline = true;
                    br.end = plain.size();
                    offset += len;
                    continue;
                }
                const auto vo = axis(i);
                const bool space = whitespace(clusters[i]);
                const bool collapsible_space = space && !preserve_spaces;
                auto length = clusters[i++].size();
                if (collapsible_space) {
                    while (i < clusters.size() && whitespace(clusters[i]) &&
                           !(preserve_newlines && !row && is_line_break(clusters[i])))
                        length += clusters[i++].size();
                    if (!row && (atoms.empty() || atoms.back().space || atoms.back().newline)) {
                        offset += length;
                        continue;
                    }
                }
                // Keep Latin words together for kerning and ligatures. Bound
                // shaping work for unbroken identifiers, then split at EGCs.
                // Word spacing widens a no-break space, which is then a word.
                const auto spaced = [&](std::size_t at) { return s.style.word_spacing && clusters[at] == "\u00a0"; };
                const bool split = b.word_break == typeset::WordBreak::BreakAll &&
                                   (may_break >= cut_limit / 2 || written_right_to_left(clusters[i - 1]));
                if (!space && !spaced(i - 1) && vo == Orientation::R && !split &&
                    !(b.justify && b.text_justify == typeset::TextJustify::InterCharacter) &&
                    !definitions.at(s.style.font)->letter_spacing)
                    while (i < clusters.size() && length < 128 && !whitespace(clusters[i]) && !spaced(i) &&
                           axis(i) == Orientation::R &&
                           (!s.style.small_font || clusters[i] == "\u00ad" ||
                            small_capital(s, offset + static_cast<std::uint32_t>(length)) == small_capital(s, offset))) {
                        if (b.word_break == typeset::WordBreak::BreakAll &&
                            (written_right_to_left(clusters[i]) || ++may_break >= cut_limit / 2)) break;
                        length += clusters[i++].size();
                    }
                const auto emit = [&](std::uint32_t start, std::size_t len, Cell cell) {
                    if (!annotation) {
                        if (collapsible_space) plain += ' ';
                        else plain.append(value.substr(start, len));
                    }
                    if (row) row->add(std::move(cell));
                    else {
                        auto& atom = atoms.emplace_back();
                        atom.span = &s;
                        atom.offset = start;
                        atom.orientation = vo;
                        atom.base.add(std::move(cell));
                        atom.end = plain.size();
                        atom.space = collapsible_space;
                    }
                };
                auto cell = shape(s, value.substr(offset, length), offset, vo);
                if (!space && !row && cell.advance > std::max(measure, text_limit(b)) + detail::line_rounding && length > 1 &&
                    !fits_in_parts(b, cell, s, offset, vo)) {
                    auto cursor = offset;
                    for (const auto& part : grapheme_clusters(cell.command.text, s.style.language)) {
                        emit(cursor, part.size(), shape(s, part, cursor, vo));
                        cursor += part.size();
                    }
                } else emit(offset, length, std::move(cell));
                offset += length;
            }
        };
        first_line_atoms = 0;
        piece_atoms.clear();
        for (const auto& piece : b.pieces) {
            const auto n = static_cast<std::uint32_t>(&piece - b.pieces.data());
            if (first_line) {
                piece_atoms.push_back(atoms.size());
                if (n == first_line->piece) first_line_atoms = atoms.size();
            }
            if (piece.math) {
                piece.math->each_span([&](const Span& s) { bytes += s.end - s.begin; });
                if (bytes > 256 * 1024) throw std::length_error("Paragraph exceeds 256 KiB");
                Cell cell;
                cell.fade = piece.fade;
                cell.frame = piece.frame;
                const bool vert = axes.vertical();
                const auto half = (b.leading - b.ascent - b.descent) / 2;
                const float phys_w = vert ? page_limit() : measure;
                const float phys_h = vert ? measure : page_limit();
                const float min_above = vert ? 0.f : b.ascent + half;
                const float min_below = vert ? 0.f : b.descent + half;
                cell.math = std::make_shared<typeset::MathLayout>(typeset::layout_math(*piece.math, {
                    phys_w, phys_h, min_above, min_below,
                    [this](const typeset::Style& style) -> const FontCascade& { return faces_for(style); },
                    [this](auto id) -> const FontDefinition& { return *definitions.at(id); },
                    [this](const Span& s) { return content(s); },
                    [this] {
                        if ((shaped++ % 128) == 0) platform.check_cancelled();
                        if (shaped > 500000) throw std::length_error("Shaping limit reached");
                    }}));
                if (vert) {
                    cell.advance = cell.math->ascent + cell.math->descent;
                    cell.size = cell.math->advance;
                    cell.ascent = cell.size * 0.5f;
                } else {
                    cell.advance = cell.math->advance;
                    cell.ascent = cell.math->ascent;
                    cell.size = cell.ascent + cell.math->descent;
                }
                plain += "\uFFFC";
                auto& atom = atoms.emplace_back();
                atom.base.add(std::move(cell));
                atom.end = plain.size();
            } else if (piece.edge) {
                const auto& style = piece.edge->style;
                Cell cell;
                cell.size = style.size;
                cell.ascent = style.size * (style.ascent > 0 ? style.ascent : .88f);
                cell.area = axes.vertical() ? style.size : style.size * style.area;
                cell.baseline_shift = style.baseline_shift;
                place_relative(cell, style);
                cell.leading = style.leading;
                cell.color = style.color;
                cell.hidden = style.hidden;
                cell.decorations = style.decorations;
                cell.shadows = style.shadows;
                cell.frame = style.frame;
                cell.fade = style.fade;
                const bool rtl = style.frame && style.frame->rtl;
                cell.opens = rtl ? piece.edge->closes : piece.edge->opens;
                cell.closes = rtl ? piece.edge->opens : piece.edge->closes;
                cell.advance = std::max(0.f, (cell.opens ? style.frame->start_edge() : 0) +
                                             (cell.closes ? style.frame->end_edge() : 0));
                cell.command.kind = CommandKind::Text;
                cell.command.font = style.font;
                cell.command.shaped_text = std::make_shared<ShapedText>();
                plain += "\u2060";
                auto& atom = atoms.emplace_back();
                atom.edge = true;
                atom.opening = piece.edge->opens && !piece.edge->closes;
                atom.base.add(std::move(cell));
                atom.end = plain.size();
            } else if (piece.inline_block) {
                auto cell = inline_block_cell(*piece.inline_block, measure, b.leading);
                cell.ascent = object_ascent(b, piece.inline_block->line, cell.size, cell.ascent);
                cell.fade = piece.fade;
                cell.frame = piece.frame;
                plain += "\uFFFC";
                auto& atom = atoms.emplace_back();
                atom.base.add(std::move(cell));
                atom.end = plain.size();
            } else if (piece.image && !piece.image->readable(platform)) {
                missing(*piece.image);
            } else if (piece.image) {
                const auto& image = *piece.image;
                const auto box = image.size(platform, options.fixed_canvas ? std::numeric_limits<float>::infinity() : measure,
                    options.continuous ? std::numeric_limits<float>::infinity() : axes.block_size());
                if (!detail::InlineImage::visible(box)) continue;
                Cell cell;
                cell.image = &image;
                cell.fade = piece.fade;
                cell.frame = piece.frame;
                cell.command.kind = image.is_svg ? CommandKind::Svg : CommandKind::Image;
                cell.command.text = image.path;
                cell.command.box = box;
                cell.advance = box.width + image.margin.horizontal();
                cell.size = box.height + image.margin.vertical();
                cell.ascent = image_ascent(b, image, cell.size);
                // U+FFFC belongs only to line-break and bidi analysis.
                // The image has its own anchor and no selectable text bytes.
                plain += "\uFFFC";
                auto& atom = atoms.emplace_back();
                atom.base.add(std::move(cell));
                atom.end = plain.size();
            } else if (!piece.control.empty()) {
                controls.push_back({plain.size(), piece.control});
            } else if (piece.newline) {
                if (!atoms.empty() && atoms.back().space) { atoms.pop_back(); plain.pop_back(); }
                plain += '\n';
                auto& br = atoms.emplace_back();
                br.newline = true;
                br.end = plain.size();
            } else if (piece.ruby) {
                Atom ruby;
                ruby.ruby = &piece;
                for (const auto& s : piece.base) consume(s, &ruby.base, false);
                for (const auto& s : piece.annotation) consume(s, &ruby.annotation, true);
                // An annotation row is exactly its em boxes, without a strut.
                for (auto& cell : ruby.annotation.cells)
                    if (cell.command.shaped_text && !axes.vertical()) cell.ascent = cell.command.shaped_text->em_ascent;
                if (ruby.base.cells.empty()) throw std::invalid_argument("Missing ruby base");
                ruby.end = plain.size();
                atoms.push_back(std::move(ruby));
            } else {
                for (std::uint32_t i = 0; i < piece.base.size(); ++i) {
                    const auto& s = piece.base[i];
                    const auto at = first_line && !piece.first_line.empty() ?
                        std::pair(n, i) <=> std::pair(first_line->piece, first_line->span) : std::strong_ordering::greater;
                    if (at > 0) {
                        consume(s, nullptr, false);
                    } else if (at < 0) {
                        consume(piece.first_line[i], nullptr, false);
                    } else {
                        if (first_line->offset) {
                            consume(piece.first_line[i], nullptr, false, 0, first_line->offset);
                            if (first_line->mark && !atoms.empty() && atoms.back().span == &piece.first_line[i])
                                atoms.back().base.add(mark(piece.first_line[i]));
                        }
                        first_line_atoms = atoms.size();
                        consume(s, nullptr, false, first_line->offset);
                    }
                }
            }
        }
        if (!atoms.empty() && atoms.back().space) { atoms.pop_back(); plain.pop_back(); }
        // Actual contents govern break opportunities on either side. The
        // internal direction of a combined run cannot reorder its neighbors.
        const auto encoded = encoded_text(plain);
        const auto opportunities = typeset::compute_break_opportunities(encoded ? *encoded : plain, b.language, b.line_break, b.word_break);
        for (const auto& [at, length] : isolated) std::fill_n(plain.begin() + at, length, 'A');
        prepare_bidi(b, plain, encoded ? *encoded : plain, controls);
        std::size_t before = 0;
        for (auto& atom : atoms) {
            atom.legal = atom.newline || atom.space || (atom.end && opportunities.at(atom.end - 1));
            if (atom.span && !atom.space && !atom.rtl && !atom.span->combine && atom.orientation == Orientation::R &&
                atom.span->style.white_space != typeset::WhiteSpace::Nowrap)
                for (auto i = before; i + 1 < atom.end; ++i)
                    if (opportunities[i]) atom.inner.push_back(static_cast<std::uint32_t>(i + 1 - before));
            before = atom.end;
        }
        edge_breaks(b, plain);
        // Do not break between leading indentation spaces of a preformatted line
        // and the first non-space token; emergency wrapping still handles overlong indents.
        bool at_line_start = true;
        for (auto& atom : atoms) {
            if (atom.newline) { at_line_start = true; continue; }
            if (at_line_start && atom.span && !atom.space &&
                (atom.span->style.white_space == typeset::WhiteSpace::Pre ||
                 atom.span->style.white_space == typeset::WhiteSpace::PreWrap) &&
                !atom.base.cells.empty() && whitespace(atom.base.cells.front().command.text)) {
                atom.legal = false;
            } else {
                at_line_start = false;
            }
        }
        // Suppress break opportunities inside white-space: nowrap runs;
        // emergency wrapping in the paragraph breaker still guarantees progress.
        // A picture or box between such runs does not end them.
        std::vector<char> together(atoms.size());
        for (std::size_t i = 0; i < atoms.size(); ++i)
            together[i] = !atoms[i].newline && (atoms[i].span ? atoms[i].span->style.white_space == typeset::WhiteSpace::Nowrap
                                                              : i && together[i - 1]);
        for (auto i = atoms.size(); i-- > 0;)
            if (!atoms[i].newline && !atoms[i].span && !together[i]) together[i] = i + 1 < atoms.size() && together[i + 1];
        for (std::size_t i = 0; i < atoms.size(); ++i) {
            if (!together[i]) continue;
            if (atoms[i].space || (i + 1 < atoms.size() && together[i + 1])) atoms[i].legal = false;
        }
        if (inside_marker && !atoms.empty()) atoms.front().legal = false;
        if (first_line && first_line->piece != FirstLineEnd::none) {
            // The line keeps the spaces and the break at its end.
            while (first_line_atoms && first_line_atoms < atoms.size() && atoms[first_line_atoms].space) ++first_line_atoms;
            if (first_line_atoms && first_line_atoms < atoms.size() && atoms[first_line_atoms].newline &&
                !atoms[first_line_atoms - 1].newline) ++first_line_atoms;
            if (!first_line_atoms || first_line_atoms >= atoms.size())
                throw std::invalid_argument("Invalid end of the first line");
            atoms[first_line_atoms - 1].legal = true;
        }
        // Keep the call with its preceding word or CJK character where
        // possible. A forced break still wins, and an overlong pair retains
        // the paragraph breaker's emergency opportunity on a narrow line.
        if (!links.empty()) {
            for (std::size_t i = 1; i < atoms.size(); ++i) {
                const auto& a = atoms[i];
                auto& previous = atoms[i - 1];
                if (!a.span || a.space || previous.newline || !previous.legal ||
                    (previous.span && previous.span->node == a.span->node)) continue;
                // Words of the text that lead to a note are no mark of one.
                if (!a.base.cells.empty() && a.span->style.baseline_shift == 0 &&
                    has_cjk_typographic_context(a.base.cells.front().command.text) &&
                    !cjk_opening_spacing_boundary("\u3000", a.base.cells.front().command.text)) continue;
                auto link = links.find(a.span->node);
                if (link != links.end() && link->second.footnote) previous.legal = false;
            }
        }
        if (intrinsic) {
            // Measure runs between allowed breaks and between explicit line
            // breaks. Intrinsic widths never build the paragraph candidate graph.
            double run = 0, line = 0, gap = 0;  // gap: spaces that only count before more text
            // Emergency wrapping can break words but cannot split a grapheme
            // or a ruby group. Measure the same isolated graphemes the
            // emergency path will shape, without pair kerning or ligatures.
            for (const auto& a : atoms) {
                // Images are compressible (CSS Sizing 3 §5.2.2), as in body
                // text: they scale to the line, so only margins are rigid.
                const auto* image = a.base.cells.empty() ? nullptr : a.base.cells.front().image;
                const float rigid = image ? image->margin.horizontal() : a.advance();
                if (!a.space && !a.newline && rigid > intrinsic->indivisible) {
                    if (image || !a.span || a.base.cells.size() != 1 || a.rtl || a.span->combine) {
                        intrinsic->indivisible = rigid;
                    } else {
                        const auto& token = a.base.cells.front().command.text;
                        const auto clusters = grapheme_clusters(token, a.span->style.language);
                        if (clusters.size() == 1) intrinsic->indivisible = a.advance();
                        else {
                            auto offset = a.offset;
                            for (const auto& part : clusters) {
                                const auto& style = a.span->style;
                                const int flags = static_cast<int>(a.orientation) | (static_cast<int>(style.transform) << 8);
                                const WidthKey key{style.font, style.size, style.language, style.orientation,
                                                   b.language, b.rtl, flags, content(*a.span).substr(offset, part.size())};
                                auto hit = grapheme_widths.find(key);
                                float advance;
                                if (hit == grapheme_widths.end()) {
                                    advance = shape(*a.span, part, offset, a.orientation).advance;
                                    if (grapheme_widths.size() < width_cache_limit)
                                        grapheme_widths.emplace(key, advance);
                                } else advance = hit->second;
                                intrinsic->indivisible = std::max(intrinsic->indivisible, advance);
                                offset += part.size();
                            }
                        }
                    }
                }
                if (a.space) gap += a.advance();
                else run += std::exchange(gap, 0);
                if (!a.inner.empty()) {
                    const std::string_view token = a.base.cells.front().command.text;
                    std::uint32_t start = 0;
                    for (const auto at : a.inner) {
                        run += shape(*a.span, token.substr(start, at - start), a.offset + start, a.orientation).advance;
                        intrinsic->minimum = std::max(intrinsic->minimum, static_cast<float>(run));
                        run = 0;
                        start = at;
                    }
                    run += shape(*a.span, token.substr(start), a.offset + start, a.orientation).advance;
                } else if (!a.space) run += rigid;
                line += a.advance();
                intrinsic->minimum = std::max(intrinsic->minimum, static_cast<float>(run));
                intrinsic->preferred = std::max(intrinsic->preferred, static_cast<float>(line));
                if (a.legal) run = gap = 0;
                if (a.newline) line = 0;
            }
            return;
        }
        plan(b, retain);
    }

    void validate_tables(std::size_t next_block, typeset::TablePosition at,
                         const std::unordered_map<std::uint32_t, std::uint32_t>& consumed) {
        // A chapter may contain several consecutive tables. Match every
        // table, including an ostensibly unstarted one, against the extent
        // of each cell in the confirmed prefix.
        for (std::size_t n = 0; n < blocks.size(); ++n) {
            const auto& b = blocks[n];
            if (!b.table) continue;
            typeset::TableProgress state;
            if (n < next_block) state.completed = b.table->rows.size();
            if (n == next_block && at.started()) state = table_for(*b.table).progress(at);
            for (std::size_t i = 0; i < b.table->rows.size(); ++i) {
                platform.check_cancelled();
                for (const auto& cell : b.table->rows[i].cells)
                typeset::for_each_cell_block(cell.content, [&](const Block& part) {
                for (const auto& piece : part.pieces) {
                    const auto validate = [&](const Span& span) {
                        if (span.style.hidden || span.generated) return;
                        const auto last = content(span).find_last_not_of(" \n\r\t\f");
                        if (last == std::string_view::npos) return;
                        const auto expected = i < state.completed ? (piece.ruby ? span.end : span.begin + last + 1)
                            : state.offsets.contains(span.node) ? state.offsets.at(span.node) : 0;
                        const auto actual = consumed.contains(span.node) ? consumed.at(span.node) : 0;
                        // One node can be several spans, such as a first letter.
                        if (i < state.completed ? actual < expected : actual != expected)
                            throw std::invalid_argument("Table checkpoint does not match cell content");
                    };
                    for (const auto& span : piece.base) validate(span);
                    for (const auto& span : piece.annotation) validate(span);
                }
                });
            }
        }
    }

    // Confirm that the last painted source range agrees with the next
    // logical position. A valid checksum alone cannot establish continuity.
    // Whether the paint of the pages before can be checked against the
    // source: boxes painted in an order of their own cannot.
    bool comparable(std::size_t end) const {
        const std::function<bool(const Block&, bool)> plain = [&](const Block& b, bool inside) {
            if (b.positioned || (inside && (b.table || b.figure))) return false;
            for (const auto& piece : b.pieces) if (piece.inline_block) return false;
            return std::ranges::all_of(b.child_blocks, [&](const Block& c) { return plain(c, b.figure || inside); });
        };
        for (std::size_t n = 0; n < blocks.size() && n <= end; ++n) if (!plain(blocks[n], false)) return false;
        return true;
    }

    bool follows(const Scene& prefix, std::size_t b, std::size_t at) const {
        if (!comparable(b)) return true;
        auto tail = prefix.commands.rbegin();
        const auto media_cmd = [](CommandKind k) { return k == CommandKind::Image || k == CommandKind::Svg; };
        while (tail != prefix.commands.rend() && !media_cmd(tail->kind) &&
               (!tail->text_node || notes.owns(tail->text_node) || whitespace(tail->text)))
            ++tail;
        const auto matches = [&](std::uint32_t node, std::uint32_t end) {
            return tail != prefix.commands.rend() && tail->text_node == node && tail->source_end == end;
        };
        const auto image = [&](const std::string& path) {
            return tail != prefix.commands.rend() && media_cmd(tail->kind) && tail->text == path;
        };
        // Hidden pictures and those without a size leave no paint. Only a
        // picture that is not the last paint has to be opened to tell.
        const auto painted = [&](const detail::InlineImage& picture) {
            return !picture.hidden && (image(picture.path) || picture.paints(platform));
        };
        while (at > 0) {
            const auto& atom = atoms[--at];
            if (atom.newline || atom.space) continue;
            // An invisible suffix, even an entire ruby annotation or
            // paragraph, advances layout without adding to the paint tail.
            for (const auto* row : {&atom.annotation, &atom.base}) {
                for (auto it = row->cells.rbegin(); it != row->cells.rend(); ++it) {
                    if (it->hidden) continue;
                    if (it->math) {
                        const auto& last = it->math->commands.back();
                        return matches(last.text_node, last.source_end);
                    }
                    const auto& last = it->command;
                    if (media_cmd(last.kind)) return image(last.text);
                    if (last.text_node && !whitespace(last.text))
                        return matches(last.text_node, last.source_end);
                }
            }
        }
        while (b > 0) {
            const auto kids = blocks[--b].paragraphs();
            // The separate table check accounts for parallel cells.
            if (blocks[b].table) return true;
            for (auto kid = kids.rbegin(); kid != kids.rend(); ++kid) {
                // Check the actual paint tail. A leading caption is
                // followed by the last picture, not by its own text.
                const auto* figure = kid->figure.get();
                const detail::InlineImage* picture = nullptr;
                if (figure && !figure->text_only)
                    for (auto each = figure->images.rbegin(); each != figure->images.rend() && !picture; ++each)
                        if (painted(*each)) picture = &*each;
                if (picture && figure->caption_before) return image(picture->path);
                const auto& pieces = kid->pieces;
                for (auto it = pieces.rbegin(); it != pieces.rend(); ++it) {
                    if (it->image) {
                        if (painted(*it->image)) return image(it->image->path);
                        continue;
                    }
                    if (it->math) {
                        const Span* last = nullptr;
                        it->math->each_span([&](const Span& s) { last = &s; });
                        return last && matches(last->node, last->end);
                    }
                    for (const auto* spans : {&it->annotation, &it->base}) {
                        for (auto span = spans->rbegin(); span != spans->rend(); ++span) {
                            if (span->style.hidden || span->generated) continue;
                            const auto pos = content(*span).find_last_not_of(" \n\r\t\f");
                            if (pos != std::string_view::npos)
                                return matches(span->node, span->begin + pos + 1);
                        }
                    }
                }
                if (picture) return image(picture->path);
            }
        }
        return tail == prefix.commands.rend();
    }

    void paint_math(const typeset::MathLayout& math, const Box& box) {
        if (scene.commands.size() + math.commands.size() > detail::scene_command_limit)
            throw std::length_error("Too many formula commands");
        const auto first = static_cast<std::uint32_t>(scene.commands.size());
        auto& formula = scene.math.emplace_back(math.expression);
        for (auto& node : formula.nodes) {
            node.bounds.x += box.x;
            node.bounds.y += box.y;
            node.baseline += box.y;
            node.command_begin += first;
            node.command_end += first;
            if (!node.id.empty()) anchor(node.id, node.bounds);
        }
        for (const auto& item : math.commands) {
            auto& command = scene.commands.emplace_back(item);
            typeset::translate_math_ink(command, box.x, box.y);
        }
    }

    // A rollback always lands between whole inline objects, including
    // the earlier cut chosen by a heading or a page-local note.
    void truncate_commands(std::size_t end) {
        scene.commands.resize(end);
        while (!shift_ranges.empty() && shift_ranges.back().begin >= end) shift_ranges.pop_back();
        for (auto& r : shift_ranges) r.end = std::min(r.end, end);
        while (!scene.math.empty() && scene.math.back().nodes.front().command_begin >= end)
            scene.math.pop_back();
    }

    void paint_row(Row& row, float u, float v, float thickness, float slot, float baseline,
                   std::vector<Command>* local, float measure, typeset::RubyAlign align, float inset_limit = 0) {
        const auto extra = measure - row.advance;
        float gap = 0;
        if (extra > 0 && align != typeset::RubyAlign::Start) {
            std::size_t spaces = 0;
            if (align != typeset::RubyAlign::Center) {
                for (std::size_t i = 1; i < row.cells.size(); ++i)
                    spaces += typeset::ruby_spacing(row.cells[i - 1].command, row.cells[i].command);
            }
            if (!spaces) u += extra / 2;
            else {
                float inset = align == typeset::RubyAlign::SpaceAround ? extra / (spaces + 1) : 0.f;
                if (inset_limit > 0) inset = std::min(inset, inset_limit);
                gap = (extra - inset) / spaces;
                u += inset / 2;
            }
        }
        for (std::size_t i = 0; i < row.cells.size(); ++i) {
            auto& cell = row.cells[i];
            auto& c = cell.command;
            const float place = u;
            if (cell.image) place_relative(cell, *cell.image);
            if (!cell.hidden) enter_fade(cell.fade, local, slot);
            u += cell.slide;
            const auto ascent = axes.vertical() && !cell.image ? cell.size / 2 : cell.ascent;
            const float shift = cell.image ? 0.f
                : (axes.mode == WritingMode::VerticalLr ? cell.baseline_shift : -cell.baseline_shift);
            const auto y = v + (baseline ? baseline - ascent : (thickness - cell.size) / 2) + shift +
                           cell.offset;
            if ((cell.inline_box || cell.math || cell.image) && cell.frame && !axes.vertical() && !annotating && cell.advance > 0)
                gather_frames(cell, place, cell.advance, y, local ? *local : scene.commands);
            if (cell.inline_box) {
                paint_inline_box(*cell.inline_box, u, y, slot, local);
                u = place + cell.advance;
                continue;
            }
            if (cell.math) {
                if (local) {
                    // Drawn with its line. Only body formulae also publish
                    // their structure in Scene::math.
                    const auto at = axes.relative(u, y, cell.advance, cell.size);
                    for (const auto& node : cell.math->expression.nodes)
                        if (!node.id.empty() && local_target)
                            local_target->anchors.emplace_back(node.id, Box{node.bounds.x + at.x, node.bounds.y + at.y,
                                                                            node.bounds.width, node.bounds.height});
                    for (const auto& item : cell.math->commands) {
                        local->push_back(item);
                        typeset::translate_math_ink(local->back(), at.x, at.y);
                    }
                } else {
                    paint_math(*cell.math, axes.map(u, y, cell.advance, cell.size, slot));
                }
                u = place + cell.advance;
                continue;
            }
            if (cell.image) {
                const auto& m = cell.image->margin;
                c.box = local ? axes.relative(u + m.left, y + m.top, c.box.width, c.box.height)
                              : axes.map(u + m.left, y + m.top, c.box.width, c.box.height, slot);
                if (!local) image_targets(*cell.image, c.box);
                else if (local_target) image_targets(*cell.image, c.box, *local_target);
                if (cell.image->shadows) typeset::paint_shadows(*cell.image->shadows, c.box, local ? *local : scene.commands);
                if (!cell.image->hidden) typeset::paint_picture(cell.image->fitted(std::move(c)), cell.image->shape, local ? *local : scene.commands);
                u = place + cell.advance;
                continue;
            }
            const bool expand = gap && i + 1 < row.cells.size() && typeset::ruby_spacing(c, row.cells[i + 1].command);
            if (cell.hidden) {
                // Keep the exact advance, including discretionary hyphens
                // and ruby spacing, but emit no selectable or clickable ink.
                u = place + cell.advance + (expand ? gap : 0.f);
                continue;
            }
            auto& out_cmds = local ? *local : scene.commands;
            const auto emit_fill = [&](Box box, std::uint32_t color) {
                if (!(color >> 24) || box.width <= 0 || box.height <= 0) return;
                Command bg{};
                bg.kind = CommandKind::Fill;
                bg.box = box;
                bg.color = color;
                out_cmds.push_back(std::move(bg));
            };
            c.box = local ? axes.relative(u, y, cell.advance, cell.size)
                          : axes.map(u, y, cell.advance, cell.size, slot);
            const bool gathers = cell.frame && !axes.vertical() && !annotating;
            bool framed_fill = false;  // a frame paints this colour beneath
            if (gathers) for (const auto* f = cell.frame.get(); f; f = f->outer.get())
                framed_fill |= f->background == cell.background;
            const float grow = axes.vertical() ? 0.f : (cell.area - cell.size) / 2;
            if ((cell.background >> 24) && !framed_fill)
                emit_fill(local ? axes.relative(u, y - grow, cell.advance, cell.size + 2 * grow)
                                : axes.map(u, y - grow, cell.advance, cell.size + 2 * grow, slot), cell.background);
            if (gathers && cell.advance > 0)
                gather_frames(cell, place, cell.advance + (expand ? gap : 0.f), y, out_cmds);
            if (cell.frame && !gathers && cell.advance > 0 &&
                !(cell.frame->image && typeset::has_border_image(*cell.frame->image))) {
                // The block-start and block-end edges of the inline box,
                // outside its content area and padding.
                const auto& f = *cell.frame;
                const bool rl = axes.mode == WritingMode::VerticalRl, lr = axes.mode == WritingMode::VerticalLr;
                const auto& start = rl ? f.right : lr ? f.left : f.top;
                const auto& end = rl ? f.left : lr ? f.right : f.bottom;
                const float start_pad = rl ? f.padding.right : lr ? f.padding.left : f.padding.top;
                const float end_pad = rl ? f.padding.left : lr ? f.padding.right : f.padding.bottom;
                const float span = cell.advance + (expand ? gap : 0.f);
                const auto edge = [&](float at, const detail::BorderRule& rule) {
                    if (!(rule.size > 0)) return;
                    detail::rule_commands(local ? axes.relative(u, at, span, rule.size)
                                                : axes.map(u, at, span, rule.size, slot),
                                          rule, [&](Command c) { out_cmds.push_back(std::move(c)); });
                };
                edge(y - start_pad - start.size, start);
                edge(y + cell.size + end_pad, end);
                // The inline-start and inline-end edges, on the cells that
                // open and close the box (box-decoration-break: slice).
                const float top = y - start_pad - start.size;
                const float height = start.size + start_pad + cell.size + end_pad + end.size;
                const auto side = [&](float at, const detail::BorderRule& rule) {
                    if (!(rule.size > 0)) return;
                    detail::rule_commands(local ? axes.relative(at, top, rule.size, height)
                                                : axes.map(at, top, rule.size, height, slot),
                                          rule, [&](Command c) { out_cmds.push_back(std::move(c)); });
                };
                if (cell.opens) side(u, f.left);
                if (cell.closes) side(u + cell.advance - f.right.size, f.right);
            }
            if (cell.lead != 0 || cell.trail != 0) {
                const float glyphs = std::max(0.f, cell.advance - cell.lead - cell.trail);
                c.box = local ? axes.relative(u + cell.lead, y, glyphs, cell.size)
                              : axes.map(u + cell.lead, y, glyphs, cell.size, slot);
            }
            c.text_x = c.box.x;
            c.text_baseline = c.box.y;
            if (c.text_axis == TextAxis::Horizontal) c.text_baseline += cell.ascent;
            if (c.text_axis == TextAxis::VerticalUpright) c.text_x += cell.size / 2;
            if (c.text_axis == TextAxis::VerticalSideways) c.text_x += cell.size - cell.ascent;
            if (c.text_axis == TextAxis::VerticalCombined) {
                c.text_x += (cell.size - c.shaped_text->x_advance * c.text_scale_x) / 2;
                c.text_baseline += cell.ascent;
            }
            // The host shapes this text itself.
            if (c.kind == CommandKind::Text && c.shaped_text && c.shaped_text->runs.empty()) c.shaped_text.reset();
            if (cell.shadows && c.kind == CommandKind::Text && !c.text.empty()) {
                // Back to front, nodeless copies culled to the
                // glyph ink plus three Gaussian sigmas. The foreground text
                // follows them and owns the source range.
                const auto& layers = *cell.shadows;
                const auto ink = c.shaped_text ? platform.text_ink_bounds(*c.shaped_text, c.font) : std::nullopt;
                for (auto it = layers.rbegin(); it != layers.rend(); ++it) {
                    const auto ink_color = it->current ? cell.color : it->color;
                    if (!(ink_color >> 24)) continue;
                    auto shadow = c;
                    shadow.kind = CommandKind::TextShadow;
                    shadow.color = ink_color;
                    shadow.text_node = 0;
                    shadow.source_begin = shadow.source_end = 0;
                    shadow.text_x += it->x;
                    shadow.text_baseline += it->y;
                    shadow.box.x += it->x;
                    shadow.box.y += it->y;
                    if (ink)
                        shadow.box = {shadow.text_x + shadow.text_offset_x + ink->x, shadow.text_baseline + ink->y,
                                      ink->width, ink->height};
                    const float pad = std::ceil(it->blur * 1.5f + 1.f / platform.device_scale());
                    shadow.box.x -= pad;
                    shadow.box.y -= pad;
                    shadow.box.width += 2 * pad;
                    shadow.box.height += 2 * pad;
                    shadow.blur_radius = it->blur;
                    shadow.shadow_layer = static_cast<std::uint16_t>(it - layers.rbegin());
                    out_cmds.push_back(std::move(shadow));
                    line_marks = true;  // beneath all text of the line
                }
            }
            if ((cell.decorations || cell.opens || cell.closes) && cell.advance > 0 && cell.size > 0)
                gather_decorations(cell, u, cell.advance + (expand ? gap : 0.f), y);
            if (c.kind != CommandKind::Text || !c.text.empty()) out_cmds.push_back(std::move(c));
            u = place + cell.advance + (expand ? gap : 0.f);
        }
    }

    void rule_fill(Box box, const detail::BorderRule& rule) {
        detail::rule_commands(box, rule, [&](Command c) { scene.commands.push_back(std::move(c)); });
    }

    void fill(Box box, std::uint32_t color) {
        if (!(color >> 24) || box.width <= 0 || box.height <= 0) return;
        Command command{};
        command.kind = CommandKind::Fill;
        command.box = box;
        command.color = color;
        scene.commands.push_back(std::move(command));
    }

    typeset::BackgroundView background_view() const {
        return {{0, options.continuous ? 0.f : axes.height * slot_index(), axes.width, axes.height}, scrolls()};
    }

    // Image and gradient layers of a box fragment, painted over its color.
    // Returns the Clip command indices so a rolled-back cut can shrink them.
    std::vector<std::size_t> paint_image_layers(const typeset::BackgroundRef& bg, Box box, bool fragment,
                                                std::optional<Box> area = {}) {
        if (!bg || box.width <= 0 || box.height <= 0) return {};
        const auto view = background_view();
        auto clips = typeset::paint_background(*bg, box, area.value_or(box), scene.commands, &view);
        if (scene.commands.size() > detail::scene_command_limit)
            throw std::length_error("Scene command limit reached");
        if (fragment && !clips.empty()) {
            static const std::string note = "Approximated style: background image restarts on each box fragment";
            if (std::ranges::find(scene.warnings, note) == scene.warnings.end()) scene.warnings.push_back(note);
        }
        return clips;
    }

    void anchor(const std::string& id, Box bounds, const std::string* note = nullptr) {
        if (id.empty() || anchors.contains(id)) return;
        if (!note && !in_place_notes.empty())
            if (const auto found = in_place_notes.find(id); found != in_place_notes.end()) note = &found->second;
        // An empty box may begin in the margin after the last line of a page.
        if (!(bounds.width >= 0)) bounds.x += bounds.width, bounds.width = 0;
        if (!(bounds.height >= 0)) bounds.y += bounds.height, bounds.height = 0;
        scene.anchors.push_back({id, bounds, note != nullptr, note ? *note : std::string{}});
        anchors.insert(id);
    }

    // The next line of a block already named, on the same page.
    void extend_anchor(const std::string& id, const Box& next) {
        if (axes.vertical()) return;
        const auto page = [&](float y) { return options.continuous ? 0.f : std::floor(y / axes.height); };
        const auto recent = std::min<std::size_t>(scene.anchors.size(), 32);
        for (std::size_t i = 1; i <= recent; ++i) {
            auto& a = scene.anchors[scene.anchors.size() - i];
            if (a.id != id) continue;
            auto& b = a.bounds;
            if (b.x == next.x && b.width == next.width && std::abs(b.y + b.height - next.y) < .5f &&
                page(b.y) == page(next.y))
                b.height = std::max(b.height, next.y + next.height - b.y);
            return;
        }
    }

    static constexpr std::size_t max_media = 4096, max_media_sources = 16384;

    void publish(LinkRegion link) {
        link_bytes += link.href.size();
        if (retired_links + scene.links.size() >= 131072 || link_bytes > max_link_bytes)
            throw std::length_error("Too many link regions");
        scene.links.push_back(std::move(link));
    }
    void publish(MediaRegion region) {
        media_sources += 1 + region.alternative_sources.size();
        if (retired_media + scene.media_regions.size() >= max_media || media_sources > max_media_sources)
            throw std::length_error("Too many media regions");
        scene.media_regions.push_back(std::move(region));
    }
    // Targets of one local line or row, once its page is known.
    void publish(const typeset::LocalTargets& targets, float dx, float dy, const Box* window = nullptr) {
        const auto place = [&](Box b) {
            b.x += dx;
            b.y += dy;
            return window ? intersect(b, *window) : b;  // no hits where nothing is painted
        };
        if (scrolls()) for (const auto& b : targets.wholes) scroll_stops.whole(b.y + dy, b.y + dy + b.height);
        for (const auto& [id, b] : targets.anchors) {
            const Box box{b.x + dx, b.y + dy, b.width, b.height};
            if (anchors.contains(id)) extend_anchor(id, box);
            else anchor(id, box);
        }
        for (auto link : targets.links) {
            link.bounds = place(link.bounds);
            if (link.bounds.width > 0 && link.bounds.height > 0) publish(std::move(link));
        }
        for (auto region : targets.media) {
            region.bounds = place(region.bounds);
            if (region.bounds.width > 0 && region.bounds.height > 0) publish(std::move(region));
        }
    }
    static void image_targets(const detail::InlineImage& image, const Box& box, typeset::LocalTargets& out) {
        if (!image.id.empty()) out.anchors.emplace_back(image.id, box);
        if (image.link_href.empty() || !(box.width > 0 && box.height > 0)) return;
        out.links.push_back({image.link_href, box, image.link_footnote});
        if (!image.link_id.empty()) out.anchors.emplace_back(image.link_id, box);
    }
    void image_targets(const detail::InlineImage& image, const Box& box) {
        typeset::LocalTargets targets;
        image_targets(image, box, targets);
        publish(targets, 0, 0);
    }

    void opening_targets(const Block& b, Box start) {
        if (axes.mode == WritingMode::VerticalRl) start.x += start.width;
        if (axes.vertical()) start.width = 0;
        else start.height = 0;
        for (const auto& id : b.opening_ids) anchor(id, start);
    }

    // Build regions from final physical glyph boxes, after float placement,
    // justification, bidi reordering and the translation of note fragments.
    // An inline id names the source position of the text that follows it.
    // Anchor it on the first painted command of that node reaching past the
    // position (leading whitespace may be collapsed away). The anchor covers
    // what the element has on that page.
    void place_inline_ids(std::size_t begin) {
        const auto frames = std::exchange(frame_boxes, {});
        if (inline_ids.runs.empty()) return;
        struct Open { std::size_t anchor; std::uint32_t last; };
        std::vector<Open> open;
        std::unordered_map<std::string_view, std::size_t> placed;
        const auto cover = [&](std::size_t index, const Box& more) {
            auto& b = scene.anchors[index].bounds;
            const float right = std::max(b.x + b.width, more.x + more.width);
            const float low = std::max(b.y + b.height, more.y + more.height);
            b.x = std::min(b.x, more.x);
            b.y = std::min(b.y, more.y);
            b.width = right - b.x;
            b.height = low - b.y;
        };
        for (auto i = begin; i < scene.commands.size(); ++i) {
            if (i % 256 == 0) platform.check_cancelled();
            const auto& c = scene.commands[i];
            if (c.kind != CommandKind::Text || !c.text_node || c.box.width <= 0 || c.box.height <= 0) continue;
            if (!open.empty()) {
                std::erase_if(open, [&](const Open& at) { return at.last < c.text_node; });
                for (const auto& at : open) cover(at.anchor, c.box);
            }
            const auto run = inline_ids.runs.find(c.text_node);
            if (run == inline_ids.runs.end() || run->second.offset >= c.source_end) continue;
            for (const auto& id : run->second.keys) {
                const auto index = scene.anchors.size();
                anchor(id, typeset::text_from(c, run->second.offset, true));
                const auto end = inline_ends.find(id);
                if (scene.anchors.size() == index || end == inline_ends.end()) continue;
                // An empty element ends before this text.
                if (end->second >= c.text_node) cover(index, typeset::text_from(c, run->second.offset, false));
                placed.emplace(end->first, index);
                if (open.size() < 64) open.push_back({index, end->second});
            }
        }
        for (const auto& [id, box] : frames) {
            const auto at = placed.find(id);
            if (at == placed.end()) continue;
            const auto& b = scene.anchors[at->second].bounds;
            // A line given back to the next page is not part of this one.
            if (box.x <= b.x + b.width + 1 && b.x <= box.x + box.width + 1 &&
                box.y <= b.y + b.height + 1 && b.y <= box.y + box.height + 1)
                cover(at->second, box);
        }
    }

    static Box intersect(const Box& a, const Box& b) {
        const float x = std::max(a.x, b.x), y = std::max(a.y, b.y);
        return {x, y, std::max(0.f, std::min(a.x + a.width, b.x + b.width) - x),
                std::max(0.f, std::min(a.y + a.height, b.y + b.height) - y)};
    }

    void link_regions(std::size_t begin) {
        if (links.empty()) return;
        std::uint32_t previous = 0;
        const auto flush = [&] {
            if (previous) anchor(links.at(previous).id, scene.links.back().bounds);
        };
        auto formula = std::lower_bound(scene.math.begin(), scene.math.end(), begin,
            [](const auto& f, auto index) { return f.nodes.front().command_begin < index; });
        std::vector<Box> clips;  // boxes that cut their overflow
        for (auto i = begin; i < scene.commands.size(); ++i) {
            if (i % 256 == 0) platform.check_cancelled();
            if (typeset::opens_scroll_region(scene.commands[i]))  // all of it can be reached
                clips.push_back({-1e9f, scene.commands[i].box.y, 2e9f, scene.commands[i].box.height});
            else if (const auto kind = scene.commands[i].kind; kind == CommandKind::Clip || kind == CommandKind::ClipPath)
                clips.push_back(clips.empty() ? scene.commands[i].box : intersect(clips.back(), scene.commands[i].box));
            else if (kind == CommandKind::Restore && !clips.empty()) clips.pop_back();
            if (auto& mark = scene.commands[i]; mark.link) {
                const auto& info = links.at(std::exchange(mark.link, 0));
                const auto box = clips.empty() ? mark.box : intersect(mark.box, clips.back());
                flush();
                previous = 0;
                if (box.width > 0 && box.height > 0) {
                    publish(LinkRegion{info.href, box, info.footnote, mark.scroll_region});
                    if (!info.id.empty()) anchor(info.id, box);
                }
                continue;
            }
            // Only the outer link can wrap a formula. Its last command is
            // a source token. Include generated signs, rules and gaps too.
            const Box* math_box = nullptr;
            if (formula != scene.math.end() && formula->nodes.front().command_begin == i) {
                const auto& root = formula++->nodes.front();
                math_box = &root.bounds;
                i = root.command_end - 1;
            }
            const auto& c = scene.commands[i];
            if (!math_box && (c.kind == CommandKind::Fill || c.kind == CommandKind::TextDecoration) &&
                !c.text_node) continue;
            auto box = math_box ? *math_box : c.box;
            if (!clips.empty()) box = intersect(box, clips.back());
            const auto found = links.find(c.text_node);
            if (found == links.end() || !(box.width > 0 && box.height > 0)) {
                flush();
                previous = 0;
                continue;
            }
            if (previous == c.text_node) {
                auto& region = scene.links.back().bounds;
                // Only join touching runs. Bidi islands on the same line
                // must never turn the intervening unlinked text into a hit.
                const auto far = [](float x) { return std::nextafter(x, INFINITY); };
                const auto merge = [&](float& start, float& length, float pos, float size) {
                    if (pos > far(start + length) || start > far(pos + size)) return false;
                    const auto end = std::max(start + length, pos + size);
                    start = std::min(start, pos);
                    length = end - start;
                    return true;
                };
                const bool vertical_cmd = c.text_axis != TextAxis::Horizontal;
                if (vertical_cmd
                        ? region.x == box.x && region.width == box.width &&
                            merge(region.y, region.height, box.y, box.height)
                        : region.y == box.y && region.height == box.height &&
                            merge(region.x, region.width, box.x, box.width)) {
                    continue;
                }
            }
            flush();
            previous = c.text_node;
            const auto& info = found->second;
            publish(LinkRegion{info.href, box, info.footnote, c.scroll_region});
        }
        flush();
    }

    // Page trials keep a source continuation and vector sizes. Never copy
    // the completed pages. A column retry happens before staging its notes.
    struct Frontier {
        std::size_t commands, anchors, links, bytes, media, sources, regions, fragments;
        std::size_t block, first, cost;
        std::vector<float> measures;
        DeferredFloats::Frozen frozen;
        DeferredFloats deferred;
        typeset::TablePosition row;
    };

    Frontier frontier() const {
        return {scene.commands.size(), scene.anchors.size(), scene.links.size(), link_bytes,
                scene.media_regions.size(), media_sources, scene.horizontal_scroll_regions.size(), fragments.size(),
                block, first, first || !atoms.empty() ? paragraph_start : shaped, measures, frozen,
                deferred, table_position};
    }

    void rollback(const Frontier& at) {
        truncate_anchors(at.anchors);
        scene.links.resize(at.links);
        link_bytes = at.bytes;
        scene.media_regions.resize(at.media);
        media_sources = at.sources;
        scene.horizontal_scroll_regions.resize(at.regions);
        fragments.resize(at.fragments);
        truncate_commands(at.commands);
        scroll_stops.clear();  // a scrolling surface restarts as a whole
        ended = false;
        forget_positioned(at.block);
        block = at.block;
        reset_table_rows();
        table_position = at.row;
        static_cast<ParagraphBuffer&>(*this) = {};
        first = at.first;
        shaped = paragraph_start = at.cost;
        measures = at.measures;
        frozen = at.frozen;
        deferred = at.deferred;
    }

    // Compare source progress independently of the paint order. A different
    // column limit must never trade a line of prose for a pending note or
    // strand a figure merely to make the page appear more even.
    auto source_position() const {
        detail::CheckpointWriter carry;
        notes.save(carry);
        if (has_floats) deferred.save(carry, {});
        return std::tuple{block, first, table_position.row, table_position.part,
                          table_position.opening, std::move(carry.data)};
    }

    bool next() {
        if (ended) return false;
        platform.check_cancelled();
        // Another cursor may have used the host since the last page.
        struct HostLanguage {
            Impl& self;
            void reset() { self.platform.set_language(self.host_language = self.language); }
            explicit HostLanguage(Impl& s) : self(s) { reset(); }
            ~HostLanguage() { if (std::uncaught_exceptions() == 0) reset(); }
        } speaking{*this};
        if (pages >= 65535) throw std::length_error("Too many pages");
        const auto start = frontier();
        const auto break_count = scene.fragmentation_breaks.size();
        const auto fragment_count = scene.column_fragments.size();
        const auto width = scene.width, height = scene.height;
        const auto previous_pages = pages;
        notes.begin_page();
        const auto rewind = [&] {
            notes.rewind();
            rollback(start);
            scene.fragmentation_breaks.resize(break_count);
            scene.column_fragments.resize(fragment_count);
            scene.width = width;
            scene.height = height;
            pages = previous_pages;
            axes.column = 0;
        };
        const auto abandon = [&] {
            column_paragraphs.reset();
            rewind();
            mixed.reset();
            table.reset();
        };
        try {
            // Compose the first screens alone, publish them and start again:
            // their text is measured and shaped only once.
            if (!pages && options.continuous && preview)
                for (const auto height : preview_heights) {
                    const auto warnings = scene.warnings.size();
                    preview_end = height;
                    layout_page(typeset::ColumnLimits(axes.columns, page_limit()));
                    preview_end = std::numeric_limits<float>::infinity();
                    const bool whole = ended;
                    // A box placed on the page may still cover what is above.
                    if (!whole && std::any_of(blocks.begin() + static_cast<std::ptrdiff_t>(std::min(block, blocks.size())), blocks.end(),
                                              [](const Block& b) { return b.positioned && b.positioned->page; })) {
                        scene.warnings.resize(warnings);
                        positioned_end = 0;
                        rewind();
                        notes.begin_page();
                        break;
                    }
                    if (!whole) {
                        if (options.stage_ready) options.stage_ready(LayoutStage::PreviewLayoutFrontier);
                        // Its lower end is not a boundary yet: no page map.
                        struct Provisional {
                            Scene& scene;
                            std::vector<FragmentationBoundary> breaks;
                            explicit Provisional(Scene& s) : scene(s), breaks(std::exchange(s.fragmentation_breaks, {})) {}
                            ~Provisional() { scene.fragmentation_breaks = std::move(breaks); }
                        } provisional{scene};
                        preview(scene);
                        platform.check_cancelled();
                    }
                    scene.warnings.resize(warnings);
                    positioned_end = 0;
                    rewind();
                    notes.begin_page();
                    if (whole) break;
                }
            auto confirmed = layout_page(typeset::ColumnLimits(axes.columns, page_limit()));
            if (balancing() && (confirmed.terminal || axes.column_fill == ColumnFill::BalanceAll)) {
                const auto target = source_position();
                typeset::balance_columns(axes, confirmed, [&](const typeset::ColumnLimits& limits)
                                      -> std::optional<typeset::ColumnPage> {
                    rewind();
                    if (!column_paragraphs) column_paragraphs.emplace();
                    try {
                        auto candidate = layout_page(limits);
                        if (source_position() == target) return candidate;
                    } catch (const typeset::ShortColumn&) {
                        // Rejected trial. Real layout errors and cancellation
                        // must propagate through the outer page transaction.
                    }
                    return {};
                });
            }
            column_paragraphs.reset();
            if (!pages && !preview && options.stage_ready) options.stage_ready(LayoutStage::PreviewLayoutFrontier);
            ++pages;
            if (!options.continuous) scene.height = (streaming ? 1 : pages) * axes.height;
            const auto next_side = deferred.empty() && !notes.pending()
                ? requested_side(block, first, table_position) : FragmentationPageSide::Any;
            if (scrolls())
                for (const auto& stop : scroll_stops.resolve(scene, axes.height)) scene.fragmentation_breaks.push_back(stop);
            scene.fragmentation_breaks.push_back({scene.height,
                ended ? FragmentationRule::Allow : FragmentationRule::Force, next_side});
            if (ended && options.stage_ready) {
                options.stage_ready(LayoutStage::LayoutComplete);
                options.stage_ready(LayoutStage::FullPaintComplete);
            }
            platform.check_cancelled();
            notes.commit();
            if (mixed) {
                if (block >= blocks.size() || mixed->owner != &blocks[block]) {
                    mixed.reset();
                } else {
                    // Only committed strips can be released. Balance trials
                    // and cancelled pages still need the original commands.
                    auto& strips = mixed->plan.strips;
                    while (mixed->retired < strips.size() && strips[mixed->retired].line_end <= first) {
                        auto& strip = strips[mixed->retired++];
                        decltype(strip.commands){}.swap(strip.commands);
                        static_cast<typeset::LocalTargets&>(strip) = {};
                    }
                }
            }
            if (table) {
                if (block < blocks.size() && blocks[block].table && table->owns(*blocks[block].table))
                    table->end_trials();
                else table.reset();
            }
            return true;
        } catch (typeset::Unplaceable& error) {
            if (!error.source && block < blocks.size()) error.source = blocks[block].source;
            abandon();
            throw;
        } catch (...) {
            abandon();
            throw;
        }
    }

    void truncate_anchors(std::size_t count) {
        for (auto i = count; i < scene.anchors.size(); ++i) anchors.erase(scene.anchors[i].id);
        scene.anchors.resize(count);
    }

    float page_limit() const {
        return options.continuous ? std::numeric_limits<float>::infinity() : axes.block_size();
    }

    // A float has less room than the page around it. Its pictures shrink to
    // what its own margins, frame and padding leave them.
    float line_room = std::numeric_limits<float>::infinity();
    void prepare_within(const Block& b, float width, float room) {
        struct Restore {
            float& target;
            float saved;
            ~Restore() { target = saved; }
        } restore{line_room, line_room};
        line_room = room;
        prepare(b, width);
    }

    // The measured width includes a visible discretionary mark and excludes
    // collapsible line-end whitespace. Only non-final justified lines can
    // give up part of their natural space.
    double line_width(const LineMetrics& line, bool shrink) const {
        auto stop = line.end;
        if (stop > line.begin && (atoms[stop - 1].newline || atoms[stop - 1].space)) --stop;
        double advance = 0, spaces = 0;
        for (auto i = line.begin; i < stop; ++i) {
            advance += atoms[i].advance();
            if (atoms[i].space) spaces += atoms[i].advance();
        }
        if (shrink && line.end != atoms.size() && !atoms[line.end - 1].newline &&
            options.paragraph == ParagraphStrategy::Optimized)
            advance -= detail::max_space_shrink * spaces;
        return advance;
    }

    void paint_line(const Block& b, const LineMetrics& line, FloatLine area, float slot,
                    std::vector<Command>* local = nullptr) {
        const bool first_line = !first;
        const auto indent = first ? 0.f : first_indent(b, area.width);
        const auto main_v = area.y + line.lead;
        if (first_line && outside_marker) {
            const auto& cell = *outside_marker;
            const float gap = cell.trail;
            const float u = b.rtl ? area.x + area.width + gap : area.x - gap - cell.advance;
            if (local || (u >= -0.01f && u + cell.advance <= axes.inline_size() + 0.01f)) {
                const float ascent = axes.vertical() ? cell.size / 2 : cell.ascent;
                // A line without a shared baseline holds only strut-sized text.
                const float baseline = line.baseline || axes.vertical() ? line.baseline :
                    line.base / 2 + (b.ascent - b.descent) / 2;
                float y = main_v + (baseline ? baseline - ascent : (line.base - cell.size) / 2);
                if (cell.image && !axes.vertical()) y = std::max(y, area.y);
                auto c = cell.command;
                c.box = local ? axes.relative(u, y, cell.advance, cell.size)
                              : axes.map(std::max(0.f, u), y, cell.advance, cell.size, slot);
                c.text_x = c.box.x;
                c.text_baseline = c.box.y;
                if (c.text_axis == TextAxis::Horizontal) c.text_baseline += cell.ascent;
                if (c.text_axis == TextAxis::VerticalUpright) c.text_x += cell.size / 2;
                if (c.text_axis == TextAxis::VerticalSideways) c.text_x += cell.size - cell.ascent;
                (local ? *local : scene.commands).push_back(std::move(c));
            }
        }
        auto& out = local ? *local : scene.commands;
        const auto ink = out.size(), formulas = scene.math.size();
        put_line(b, line.end, indent, main_v, line.base, slot, area.x, area.width, line.baseline, local);
        // The parts of a formula are known by the position of their commands.
        if (scene.math.size() == formulas) typeset::join_text_runs(out, ink);
        first = line.end;
    }

    struct FigureMetrics {
        std::vector<Box> boxes;
        float width = 0, margins = 0;
        double height = 0;
    };

    FigureMetrics measure_images(const Block& b, float max_width, float limit) {
        const auto& f = *b.figure;
        FigureMetrics metrics;
        auto& [boxes, max_img_w, total_margin_v, total_img_h] = metrics;
        if (!f.text_only) {
            // Apply the page-height constraint to the group once, after
            // CSS sizing. Capping each member first distorts relative sizes.
            const auto image_limit = f.images.size() > 1 ? std::numeric_limits<float>::infinity() : limit;
            boxes.reserve(f.images.size());
            for (const auto& img : f.images) {
                if (!img.readable(platform)) missing(img);
                boxes.push_back(options.fixed_canvas
                    ? img.size(platform, std::numeric_limits<float>::infinity(), std::numeric_limits<float>::infinity())
                    : img.size(platform, max_width, image_limit));
                max_img_w = std::max(max_img_w, boxes.back().width + img.margin.horizontal());
                total_img_h += boxes.back().height;
                total_margin_v += img.margin.vertical();
            }
        }
        return metrics;
    }

    // Use a fresh track to size the pictures, independent of preceding content.
    void plan_caption(const Block& b, float caption_width, float limit,
                      float image_margins, double image_height) {
        const auto& f = *b.figure;
        caption_parts.clear();
        const auto room = detail::inner_extent(limit, f.caption_gap + f.caption_after);
        if (f.text_only && !options.continuous) prepare_within(b, caption_width, room);
        else prepare(b, caption_width);
        if (lines.empty()) return;
        std::vector<typeset::FloatLine> rows;
        rows.reserve(lines.size());
        for (const auto& line : lines) rows.push_back({line.begin, line.extent});
        caption_parts = typeset::split_float_lines(rows, room, b.orphans, b.widows,
            !f.text_only, !f.text_only && f.caption_before, image_margins, image_height,
            options.continuous, platform);
    }

    const CaptionPart& caption_at(std::size_t atom) const {
        const auto it = std::ranges::lower_bound(caption_parts, atom, {}, &CaptionPart::atom);
        if (it == caption_parts.end() || it->atom != atom)
            throw std::invalid_argument("Invalid caption continuation");
        return *it;
    }

    struct FigureGeometry {
        float available, fresh, limit, width;
        FigureMetrics metrics;
    };

    FigureGeometry figure_geometry(const Block& b, float fresh_inset) {
        const auto& f = *b.figure;
        using detail::inner_extent;
        const auto available = inner_extent(inner_extent(b.content.width(axes.inline_size()), f.margin.horizontal()),
                                            f.padding.horizontal());
        const auto fresh = inner_extent(page_limit(), fresh_inset);
        const auto limit = inner_extent(inner_extent(fresh, f.margin.vertical()), f.padding.vertical());
        const auto max_width = f.width > 0 ? f.width : available;
        auto metrics = measure_images(b, max_width, limit);
        // Without a picture its caption takes the whole line.
        float width = f.width > 0 ? f.width : f.text_only || !(metrics.width > 0) ? available : metrics.width;
        if (!(width > 0 && (width <= available || options.fixed_canvas) && limit > 0))
            throw typeset::Unplaceable("Invalid figure dimensions");
        return {available, fresh, limit, width, std::move(metrics)};
    }

    void prepare_float(const Block& b, float width, float limit) {
        if (!first || float_parts.empty()) {
            const auto& f = *b.figure;
            const auto start = shaped;
            const auto index = first;
            float_parts = typeset::measure_float_children(
                b, width, limit, f.width < 0, platform,
                [&](const Block& kid, float avail) -> typeset::FloatChildLayout {
                    if (kid.table) return float_table(kid, avail, f.width >= 0);
                    if (kid.figure || options.continuous) prepare(kid, avail);
                    else prepare_within(kid, avail, detail::inner_extent(limit, kid.pad_top + kid.pad_bottom +
                             std::max(0.f, float(kid.before)) + std::max(0.f, float(kid.after))));
                    double widest = 0;
                    for (const auto& line : lines) widest = std::max(widest, line_width(line, kid.justify));
                    return {local_lines(kid, avail), static_cast<float>(widest)};
                });
            paragraph_start = start;
            first = index;
        }
        if (first >= float_parts.size()) throw std::invalid_argument("Invalid float fragment");
    }

    // Deferred placement and cold resume must use the same shrink-to-fit
    // measure as ordinary placement, including auto-sized SVG figures.
    void prepare_figure_caption(const Block& b) {
        const auto& f = *b.figure;
        const auto geometry = figure_geometry(b, b.pad_top + b.pad_bottom);
        if (!b.child_blocks.empty()) {
            prepare_float(b, geometry.width, geometry.limit);
            return;
        }
        const auto width = detail::inner_extent(geometry.width, f.caption_start + f.caption_end);
        if (!(width > 0)) throw typeset::Unplaceable("No inline space for caption");
        plan_caption(b, width, geometry.limit, geometry.metrics.margins, geometry.metrics.height);
    }

    bool place_figure(const Block& b, FloatBands& bands, float& v, float slot, float available_height,
                      float fresh_inset, bool* more = nullptr) {
        const auto& f = *b.figure;
        using detail::inner_extent;
        auto [available, fresh, limit, width, metrics] = figure_geometry(b, fresh_inset);
        auto& boxes = metrics.boxes;
        const auto total_margin_v = metrics.margins;
        auto total_img_h = metrics.height;
        measures.clear();
        const typeset::MeasuredFloatBox* multi_box = nullptr;
        float caption = 0;
        const CaptionPart* part = nullptr;
        const auto caption_width = inner_extent(width, f.caption_start + f.caption_end);
        if (!b.child_blocks.empty()) {
            prepare_float(b, width, limit);
            multi_box = &float_parts[first];
            width = multi_box->width;
        } else if (!b.pieces.empty()) {
            if (!(caption_width > 0)) throw typeset::Unplaceable("No inline space for caption");
            if (!first || atoms.empty()) plan_caption(b, caption_width, limit, total_margin_v, total_img_h);
            if (!caption_parts.empty()) {
                part = &caption_at(first);
                caption = part->height;
            }
            if (f.text_only && f.width < 0 && lines.size() == 1)
                width = std::min(width, static_cast<float>(line_width(lines.front(), b.justify)));
        } else {
            lines.clear();
            atoms.clear();
            if (f.text_only && f.width < 0) width = 0;
        }
        const auto label = multi_box ? 0.f : caption + f.caption_gap + f.caption_after;
        const bool with_image = !f.text_only && (!part || part->picture);
        if (with_image && (label > 0 || boxes.size() > 1 || total_margin_v > 0)) {
            const auto remaining = inner_extent(inner_extent(limit, label), total_margin_v);
            if (remaining <= 0) throw typeset::Unplaceable("No space for captioned image");
            if (total_img_h > remaining) {
                total_img_h = detail::scale_images(boxes, double(remaining) / total_img_h);
            }
        }
        auto picture = !with_image ? 0.f : static_cast<float>(total_img_h) + total_margin_v;
        // Rounding must not push a picture scaled to the page off it.
        if (const auto most = inner_extent(limit, label); picture > most && picture < most + .01f) picture = most;
        const bool opening = multi_box ? !first : !part || !part->begin;
        const bool closing = multi_box ? first + 1 == float_parts.size() : !part || part->end == lines.size();
        auto content = multi_box ? multi_box->height : picture + label;
        if (opening && closing && f.height > 0)
            content = options.fixed_canvas ? f.height : std::max(content, std::min(f.height, limit));
        const auto h = content + f.padding.vertical();
        const auto w = width + f.padding.horizontal();
        const auto outer_width = w + f.margin.horizontal();
        const auto outer_height = h + f.margin.vertical();
        // Lines without height are painted all the same.
        const bool written = multi_box ? std::ranges::any_of(multi_box->children, [](const auto& child) {
                return std::ranges::any_of(child.lines, [](const auto& line) { return !line.commands.empty(); });
            }) : !atoms.empty();
        if (!(outer_width > 0 && outer_height > 0) && opening && closing && !(content > 0) && !(written && outer_width > 0)) {
            if (more) *more = false;  // an empty float takes no room
            anchor(b.id, axes.map(b.content.start, v, 0, 0, slot));
            return true;
        }
        if (!(outer_width > 0 && (outer_height > 0 || (written && outer_height == 0)) && outer_height <= fresh))
            throw typeset::Unplaceable("Figure and caption do not fit on a full page");
        if (more) *more = !closing;
        else if (!closing) throw std::invalid_argument("Deferred float cannot contain a partial caption");
        const float top = bands.clear(v, b.clear);
        Box box;
        if (f.side == FloatSide::None) {
            const auto y = bands.clear(top, FloatSide::Both);
            if (y + outer_height > available_height) return false;
            box = {b.content.start, y, outer_width, outer_height};
            v = y + outer_height;
        } else {
            // Wider than its container, it starts at its side and runs out.
            const auto room = options.fixed_canvas ? std::min(outer_width, b.content.width(axes.inline_size())) : outer_width;
            auto placed = bands.place(f.side, top, room, outer_height, available_height, b.content);
            if (!placed) return false;
            box = *placed;
            if (f.side == FloatSide::Right) box.x -= outer_width - room;
        }
        float x = box.x + f.margin.left, y = box.y + f.margin.top;
        if (f.side == FloatSide::None && f.auto_start)
            x += std::max(0.f, available - width) / (f.auto_end ? 2 : 1);
        const auto bounds = axes.map(x, y, w, h, slot);
        if (scrolls() && f.side != FloatSide::None) scroll_stops.whole(bounds.y, bounds.y + bounds.height);
        if (opening) {
            opening_targets(b, bounds);
            anchor(b.id, bounds);
        }
        const auto ink = scene.commands.size();
        if (b.opacity < 1) scene.commands.push_back(typeset::open_opacity(b.opacity));
        const auto painted = [&] {
            if (b.clips) typeset::close_clip(scene.commands);
            if (b.opacity < 1) typeset::close_opacity(scene.commands, ink);
            return true;
        };
        typeset::paint_box(b, {b.top_rule, b.inline_end_rule, b.bottom_rule, b.inline_start_rule},
                        [&](float u, float v, float a, float t) { return axes.map(u, v, a, t, slot); }, {x, y, w, h},
                        {true, true, opening, closing}, axes.block_size(), scene.commands,
                        [this](const std::string& note) { warn(note); });
        if (b.clips)
            scene.commands.push_back(typeset::box_window(b, {b.top_rule, b.inline_end_rule, b.bottom_rule, b.inline_start_rule},
                [&](float u, float v, float a, float t) { return axes.map(u, v, a, t, slot); }, {x, y, w, h},
                {true, true, opening, closing}));
        x += f.padding.left;
        y += f.padding.top;
        if (multi_box) {
            typeset::paint_float_children(
                *multi_box, axes, x, y, slot, scene,
                [&](const std::string& id, const Box& rect) { anchor(id, rect); },
                [&](const Block& child, const Box& rect) { opening_targets(child, rect); },
                [&](const typeset::LocalTargets& targets, float dx, float dy) { publish(targets, dx, dy); },
                [&](const detail::InlineImage& image, const Box& rect) { image_targets(image, rect); },
                [this](const std::string& note) { warn(note); });
            if (!closing) ++first;
            else float_parts.clear();
            return painted();
        }
        const auto paint_caption = [&, width = width](float cap_y) {
            const float cap_x = x + f.caption_start;
            const auto label_width = f.text_only ? width : caption_width;
            if (opening && caption > 0) anchor(f.caption_id, axes.map(cap_x, cap_y, label_width, caption, slot));
            const auto end = part ? part->end : lines.size();
            for (std::size_t i = part ? part->begin : 0; i < end; ++i) {
                const auto& line = lines[i];
                paint_line(b, line, {cap_x, cap_y, label_width}, slot);
                cap_y += line.extent;
            }
        };
        if (f.caption_before) {
            paint_caption(y + f.caption_gap);
            y += label;
        }
        if (with_image) {
            float img_y = y;
            for (std::size_t i = 0; i < f.images.size(); ++i) {
                const auto& img = f.images[i];
                const auto& img_box = boxes[i];
                Command command{};
                command.kind = img.is_svg ? CommandKind::Svg : CommandKind::Image;
                command.text = img.path;
                const auto& m = img.margin;
                if (!detail::InlineImage::visible(img_box)) {
                    image_targets(img, axes.map(x + m.left, img_y + m.top, 0, 0, slot));
                    img_y += m.vertical();
                    continue;
                }
                const auto spare = std::max(0.f, width - m.horizontal() - img_box.width);
                const auto inset = !img.auto_left ? 0.f : img.auto_right ? spare / 2 : spare;
                command.box = axes.map(x + m.left + inset, img_y + m.top, img_box.width, img_box.height, slot);
                image_targets(img, command.box);
                if (img.shadows) typeset::paint_shadows(*img.shadows, command.box, scene.commands);
                if (!img.hidden) typeset::paint_picture(img.fitted(std::move(command)), img.shape, scene.commands);
                img_y += img_box.height + m.vertical();
            }
        }
        if (!f.caption_before) paint_caption(y + picture + f.caption_gap);
        return painted();
    }

    // An empty page can relax widows and orphans. A page with a float
    // already on it is not empty even when the body has yet to advance.
    std::size_t line_limit(const Block& b, std::size_t begin, std::size_t fit, bool fresh) const {
        if (fit == lines.size()) return fit;
        if (fit == begin && fresh)
            throw typeset::Unplaceable("Line exceeds page extent");
        if (!fresh && b.avoid_inside) return begin;
        const auto latest = lines.size() > b.widows ? lines.size() - b.widows : 0;
        const auto stop = std::min(fit, latest);
        if (stop >= begin + b.orphans) return stop;
        return fresh ? fit : begin;
    }

    static constexpr std::size_t max_measures = 4096;

    bool place_waiting(const Block& b, FloatBands& bands, float inset, float slot, float limit) {
        float top = bands.clear(0, b.figure->parent_clear) + inset;
        std::size_t cost;
        {
            ParagraphScope scratch(*this);
            if (!place_figure(b, bands, top, slot, limit, inset)) return false;
            cost = shaped;
        }
        shaped += cost;
        if (first) paragraph_start += cost;
        if (shaped > 500000) throw std::length_error("Shaping limit reached");
        return true;
    }

    // A long word in a narrow box runs out of it, as in CSS, but never off
    // the page: a reader breaks it there even if the author did not ask.
    float text_limit(const Block& b) const {
        return b.breaks_words ? 0.f : options.fixed_canvas ? std::numeric_limits<float>::infinity() : text_room;
    }

    struct RoomAfter {
        Impl& self;
        RoomAfter(Impl& s, float room) : self(s) { self.text_room = room; }
        RoomAfter(const RoomAfter&) = delete;
        ~RoomAfter() { self.text_room = 0; }
    };

    // A deferred float changes the available width for an interrupted
    // paragraph. Freeze the published line ends (including discretionary
    // hyphens), then solve the suffix against this sheet's exclusions.
    void freeze_prefix(const Block& b, float full) {
        if (atoms.empty()) {
            shaped = paragraph_start;
            prepare(b, full, nullptr, true);
        }
        const auto it = std::lower_bound(lines.begin(), lines.end(), first,
            [](const auto& line, std::size_t n) { return line.begin < n; });
        if (it == lines.end() || it->begin != first || chosen.size() != lines.size())
            throw std::logic_error("Lost paragraph break at deferred float");
        const auto count = static_cast<std::size_t>(it - lines.begin());
        if (count > DeferredFloats::frozen_limit) throw std::length_error("Too many frozen lines");
        auto lines_before = std::make_shared<DeferredFloats::FrozenLines>();
        lines_before->assign(chosen.begin(), chosen.begin() + count);
        if (first_line) lines_before->first_line = *first_line;
        frozen = std::move(lines_before);
        atoms.clear();
    }

    float body_limit(const typeset::NotePage& page) const {
        return page.deferred ? 0.f : static_cast<float>(column_limit - page.height);
    }

    std::size_t fit_lines(const Block& b, const FloatBands& bands, float top, bool fresh,
                          std::vector<FloatLine>& slots, typeset::NotePage& page, bool waiting,
                          typeset::NotePage* suffix, bool opening) {
        const auto full = b.content.width(axes.inline_size());
        const RoomAfter room{*this, full + (b.rtl ? b.content.start : b.content.end)};
        const auto edge = bands.clear(0, FloatSide::Both);
        const auto start_work = first ? paragraph_start : shaped;
        const bool wrap = top < edge;
        if (first && wrap) freeze_prefix(b, full);
        if (!first || wrap) {
            measures.clear();
            if (wrap) {
                auto initial = bands.lines(top, std::max(b.leading, 1.f), body_limit(page), max_measures, b.content);
                for (const auto& row : initial) measures.push_back(row.width);
            }
        }
        const auto before = page;
        std::vector<std::size_t> targets;
        const auto reserve = [&](std::size_t n, float bottom, bool first_line) {
            if (notes.empty()) return true;
            targets.clear();
            for (auto i = lines[n].begin; i < lines[n].end; ++i) {
                const auto& atom = atoms[i];
                if (atom.span && !atom.space && !atom.newline) notes.collect(atom.span->node, targets);
            }
            return notes.reserve(page, targets, column_limit - std::max(edge, bottom), fresh && first_line);
        };
        // Reconcile the shape of each line with its actual height (ruby,
        // inline images and font changes) and any rows moved by widows.
        // Every pass checks full line boxes. Even on the last pass an
        // indivisible word must move below an exclusion before painting.
        for (int attempt = 0;; ++attempt) {
            if (attempt) page = before;
            if (atoms.empty() || attempt) {
                shaped = start_work;
                // A float, a frozen prefix or a pending figure can change
                // the shape of the suffix even at the same column width.
                const bool uniform = column_paragraphs && !has_first_line(b) && !wrap && !waiting && !frozen && measures.empty();
                if (!uniform || !column_paragraphs->recall(b, full, *this)) {
                    prepare(b, full, nullptr, waiting);
                    if (uniform) column_paragraphs->remember(b, *this);
                }
            }
            if (atoms.empty()) return 0;
            const auto it = std::lower_bound(lines.begin(), lines.end(), first,
                [](const auto& line, std::size_t n) { return line.begin < n; });
            if (it == lines.end() || it->begin != first) throw std::logic_error("Lost line boundary");
            const auto begin = static_cast<std::size_t>(it - lines.begin());
            slots.clear();
            float y = top;
            for (auto n = begin; n < lines.size(); ++n) {
                const auto& line = lines[n];
                const auto height = line.extent + (n + 1 == lines.size() ? b.pad_bottom : 0.f);
                if (y + height > body_limit(page)) {
                    // A line taller than an empty page, such as a page-sized
                    // inline picture with its strut, overflows that page
                    // like a monolithic box in CSS Fragmentation, instead
                    // of failing the chapter.
                    if (!(fresh && n == begin && slots.empty() && y >= edge && !options.continuous &&
                          reserve(n, y + height, true)))
                        break;
                    static const std::string note = "Approximated layout: line taller than the page overflows it";
                    if (std::ranges::find(scene.warnings, note) == scene.warnings.end()) scene.warnings.push_back(note);
                    slots.push_back(FloatLine{b.content.start, y, full});
                    y += line.extent;
                    break;
                }
                FloatLine area{b.content.start, y, full};
                if (y < edge) {
                    double minimum = line_width(line, b.justify);
                    // Preserve a first-line indent that fits the column. A
                    // narrow interval may have to wait for the float to end.
                    if (!n && b.indent > 0 && minimum + b.indent <= full) minimum += b.indent;
                    float required = std::min(static_cast<float>(minimum), full);
                    if (required < minimum) required = std::nextafter(required, full);
                    auto row = bands.line(y, height, required, body_limit(page), b.content);
                    if (!row) break;
                    area = *row;
                }
                // If the following block asks to stay with this one, a
                // legal break inside this paragraph may be the last option.
                if (suffix && lines.size() - n == b.widows) *suffix = page;
                if (!reserve(n, area.y + height, n == begin)) break;
                slots.push_back(area);
                y = area.y + line.extent;
            }
            auto stop = line_limit(b, begin, begin + slots.size(), fresh);
            // On a fresh sheet even a heading and the minimum fragment
            // might not fit. Relax avoidance and widow/orphan minima only
            // when the run has no earlier legal break on this sheet.
            if (stop == begin && opening && !slots.empty()) stop = begin + slots.size();
            if (stop - begin != slots.size() && page.parts.size() != before.parts.size()) {
                // A widow or an orphan may take its call to the next page.
                // Rebuild reservations only for the surviving prefix.
                page = before;
                for (auto n = begin; n < stop; ++n)
                    if (!reserve(n, slots[n - begin].y + lines[n].extent, n == begin))
                        throw std::logic_error("Lost footnote reservation");
            }
            slots.resize(stop - begin);
            if (!wrap || !stop || attempt == 2) return begin;
            std::vector<float> widths;
            for (const auto& row : slots) {
                if (row.y >= edge || widths.size() == max_measures) break;
                widths.push_back(row.width);
            }
            if (widths == measures) return begin;
            measures = std::move(widths);
        }
    }

    // An atomic inline-block (M3 A). Its content is laid out with the cell
    // subtree layout while the enclosing paragraph's state is set aside.
    Cell inline_block_cell(const typeset::InlineBlockBox& box, float available, float line_room = 0) {
        ParagraphBuffer saved = std::move(static_cast<ParagraphBuffer&>(*this));
        static_cast<ParagraphBuffer&>(*this) = ParagraphBuffer{};
        struct Restore {
            Impl& self;
            ParagraphBuffer& saved;
            ~Restore() { static_cast<ParagraphBuffer&>(self) = std::move(saved); }
        } restore{*this, saved};
        auto layout = std::make_shared<InlineBoxLayout>();
        layout->box = &box;
        const float frame_h = box.padding.horizontal() + box.left.size + box.right.size;
        const float frame_v = box.padding.vertical() + box.top.size + box.bottom.size;
        const bool empty = box.content.pieces.empty() && box.content.child_blocks.empty();
        float width = box.width;
        if (width < 0) {
            // Shrink-to-fit: min(max(min-content, available), max-content).
            typeset::CellWidths widths;
            if (!box.content.child_blocks.empty()) {
                widths = cell_intrinsic(box.content);
            } else if (!empty) {
                prepare_cell(box.content, std::numeric_limits<float>::max(), &widths);
                atoms.clear();
            }
            const float room = std::max(0.f, available - frame_h - box.margin.horizontal());
            width = std::min(std::max(widths.minimum, room), widths.preferred);
            width = std::max(box.min_width, std::min(box.max_width, width));
        }
        width = std::max(0.f, width);
        float media_height = box.height, image_height = -1;
        if (box.image) {
            // Out of flow: CSS keeps its size even where it leaves the page.
            constexpr auto any = std::numeric_limits<float>::infinity();
            const bool fits = box.fits && !options.fixed_canvas;
            const float room = std::max(1.f, available - frame_h - box.margin.horizontal());
            const float tall = page_limit() - line_room - frame_v - box.margin.vertical();
            if (box.image->readable(platform)) {
                const auto size = box.image->size(platform, fits ? room : any,
                                                  fits && !options.continuous ? std::max(1.f, tall) : any);
                width = size.width;
                image_height = size.height;
            } else {
                width = image_height = 0;
                const auto note = "Missing image: " + box.image->path;
                if (scene.warnings.size() < 64 && std::ranges::find(scene.warnings, note) == scene.warnings.end())
                    scene.warnings.push_back(note);
            }
        }
        if (box.media != typeset::InlineMedia::None || !box.poster.empty()) {
            // A replaced media box scales down to the line like an image.
            const float room = std::max(0.f, available - frame_h - box.margin.horizontal());
            if (width > room && width > 0 && !options.fixed_canvas) {
                media_height = box.height * room / width;
                width = room;
            }
        }
        // A box around line breaks alone has no width, but its lines.
        if (!empty && (width > 0 || box.width < 0)) layout->lines = cell_lines(box.content, std::max(width, .01f));
        float height = 0, baseline = -1;
        for (const auto& line : layout->lines) {
            if (line.baseline >= 0) baseline = height + line.baseline;
            height += line.height;
        }
        if (box.height >= 0) height = media_height;
        else height = std::max(box.min_height, std::min(box.max_height, height));
        if (image_height >= 0) height = image_height;
        layout->content_width = width;
        layout->content_height = height;
        if (!box.overlays.empty()) place_overlays(box, *layout);
        Cell cell;
        cell.advance = width + frame_h + box.margin.horizontal();
        cell.size = height + frame_v + box.margin.vertical();
        const float inner_top = box.margin.top + box.top.size + box.padding.top;
        // CSS 2 10.8.1: a box that clips sits on the line by its bottom edge.
        cell.ascent = baseline >= 0 && !box.clips ? inner_top + baseline : cell.size;
        cell.leading = cell.size;
        if (!std::isfinite(cell.size)) throw typeset::Unplaceable("Inline-block height is not finite");
        if (cell.size > page_limit()) warn("Approximated layout: an inline-block taller than the page is cut");
        cell.inline_box = std::move(layout);
        return cell;
    }

    // Placeholder controls, in track units.
    template<class Map>
    static void paint_media(typeset::InlineMedia media, const std::string& poster, float x, float y, float w, float h,
                            const Map& map, std::vector<Command>& out) {
        const auto emit = [&](CommandKind kind, float bx, float by, float bw, float bh, std::uint32_t color) {
            Command c{};
            c.kind = kind;
            c.box = map(bx, by, bw, bh);
            c.color = color;
            out.push_back(std::move(c));
        };
        if (media == typeset::InlineMedia::Audio) {
            emit(CommandKind::Fill, x, y, w, h, 0xfff1f3f4);
            const float button = std::min(30.f, h * .56f);
            emit(CommandKind::Ellipse, x + 12, y + (h - button) / 2, button, button, 0xff303134);
            emit(CommandKind::Fill, x + 54, y + h / 2 - 1, std::max(0.f, w - 70), 2, 0xff9aa0a6);
            return;
        }
        emit(CommandKind::Fill, x, y, w, h, 0xff101010);
        if (!poster.empty()) {
            emit(CommandKind::Image, x, y, w, h, 0);
            out.back().text = poster;
        }
        if (media != typeset::InlineMedia::VideoControls) return;
        const float bar = std::min(36.f, h * .24f);
        emit(CommandKind::Fill, x, y + h - bar, w, bar, 0xb3000000);
        const float button = std::min(18.f, bar * .5f);
        emit(CommandKind::Ellipse, x + 10, y + h - bar / 2 - button / 2, button, button, 0xffeeeeee);
    }

    // Whether text painted since then stands below a line across the column.
    bool text_below(std::size_t from, float v, float slot) const {
        const float edge = axes.map(0, v, 0, 0, slot).y;
        return axes.vertical() || std::any_of(scene.commands.begin() + static_cast<std::ptrdiff_t>(std::min(from, scene.commands.size())),
                                              scene.commands.end(), [&](const Command& c) {
            return c.kind == CommandKind::Text && c.text != " " && c.box.y + c.box.height / 2 > edge;
        });
    }

    void paint_inline_box(const InlineBoxLayout& layout, float u, float y, float slot, std::vector<Command>* local) {
        const auto& box = *layout.box;
        auto& out = local ? *local : scene.commands;
        const auto map = [&](float x, float v, float w, float h) {
            return local ? axes.relative(x, v, w, h) : axes.map(x, v, w, h, slot);
        };
        const float bx = u + box.margin.left, by = y + box.margin.top;
        const float bw = layout.content_width + box.padding.horizontal() + box.left.size + box.right.size;
        const float bh = layout.content_height + box.padding.vertical() + box.top.size + box.bottom.size;
        const auto border_box = map(bx, by, bw, bh);
        const bool drawn = bw > 0 && bh > 0;
        const auto group = out.size();
        if (box.opacity < 1) out.push_back(typeset::open_opacity(box.opacity));
        const auto restore = [&] {
            Command end{};
            end.kind = CommandKind::Restore;
            out.push_back(std::move(end));
        };
        const bool rounds = box.rounded && drawn;
        typeset::paint_box(box, {box.top, box.right, box.bottom, box.left}, map, {bx, by, bw, bh}, {}, 0, out,
                        [this](const std::string& note) { warn(note); });
        if (local && local_target && scrolls()) local_target->wholes.push_back(border_box);
        if (!box.id.empty()) {
            if (local) { if (local_target) local_target->anchors.emplace_back(box.id, border_box); }
            else anchor(box.id, border_box);
        }
        const float cx = bx + box.left.size + box.padding.left;
        float cy = by + box.top.size + box.padding.top;
        Box window{};
        if (box.clips) {
            window = map(bx + box.left.size, by + box.top.size, std::max(0.f, bw - box.left.size - box.right.size),
                         std::max(0.f, bh - box.top.size - box.bottom.size));
            out.push_back(rounds ? typeset::rounded_clip(*box.rounded, border_box, true) : paint::clip(window, {}));
        }
        if (box.media != typeset::InlineMedia::None && layout.content_width > 0 && layout.content_height > 0)
            paint_media(box.media, box.poster, cx, cy, layout.content_width, layout.content_height, map, out);
        if (box.region && layout.content_width > 0 && layout.content_height > 0) {
            auto region = *box.region;
            region.bounds = map(cx, cy, layout.content_width, layout.content_height);
            if (!local) publish(std::move(region));
            else if (local_target) local_target->media.push_back(std::move(region));
        }
        if (box.image && layout.content_width > 0 && layout.content_height > 0) {
            Command image{};
            image.kind = box.image->is_svg ? CommandKind::Svg : CommandKind::Image;
            image.text = box.image->path;
            image.box = map(cx, cy, layout.content_width, layout.content_height);
            if (!local) image_targets(*box.image, image.box);
            else if (local_target) image_targets(*box.image, image.box, *local_target);
            if (!box.image->hidden) typeset::paint_picture(box.image->fitted(std::move(image)), box.image->shape, out);
        }
        const auto overlays = [&](bool beneath) {
            for (const auto& o : layout.overlays)
                if ((o.level < 0) == beneath)
                    paint_inline_box(*o.layout, bx + box.left.size + o.u, by + box.top.size + o.v, slot, local);
        };
        overlays(true);
        for (const auto& line : layout.lines) {
            const auto origin = map(cx, cy, 0, 0);
            if (out.size() + line.commands.size() > detail::scene_command_limit)
                throw std::length_error("Scene command limit reached");
            for (auto cmd : line.commands) {
                typeset::translate_command(cmd, origin.x, origin.y);
                out.push_back(std::move(cmd));
            }
            if (!local) publish(line, origin.x, origin.y, box.clips ? &window : nullptr);
            else if (local_target) {
                auto targets = static_cast<const typeset::LocalTargets&>(line);
                targets.each([&](Box& b) { b.x += origin.x; b.y += origin.y; });
                if (box.clips) {
                    const auto cut = [&](auto& regions) {
                        for (auto& r : regions) r.bounds = intersect(r.bounds, window);
                        std::erase_if(regions, [](const auto& r) { return !(r.bounds.width > 0 && r.bounds.height > 0); });
                    };
                    cut(targets.links);
                    cut(targets.media);
                }
                local_target->append(std::move(targets), 0, 0);
            }
            cy += line.height;
        }
        overlays(false);
        if (box.clips) restore();
        if (box.opacity < 1) typeset::close_opacity(out, group);
    }

    // A cell uses the same shaper, bidi resolver and line builder as prose.
    // Temporary work is charged exactly once when its group becomes visible,
    // including when a cache restore had to re-create a row in progress.
    void prepare_cell(const Block& b, float width, typeset::CellWidths* intrinsic = nullptr) {
        const auto previous = shaped;
        shaped = 0;
        measures.clear();
        prepare(b, width, intrinsic);
        table_work += shaped;
        shaped = previous;
        if (table_work > 500000) throw std::length_error("Table shaping limit reached");
    }

    std::vector<typeset::LocalLine> local_lines(const Block& b, float width, float x = 0) {
        std::vector<typeset::LocalLine> result;
        result.reserve(lines.size());
        first = 0;
        for (const auto& line : lines) {
            if (result.size() % 128 == 0) platform.check_cancelled();
            auto& text = result.emplace_back();
            text.height = line.extent;
            text.baseline = line.lead + (line.baseline ? line.baseline : axes.vertical() ? line.base / 2 :
                                         line.base / 2 + (b.ascent - b.descent) / 2);
            local_target = &text;
            paint_line(b, line, {x, 0, width}, 0, &text.commands);
            local_target = nullptr;
        }
        first = 0;
        atoms.clear();
        return result;
    }

    // M2a: the shared local subtree layout for a cell's child blocks.
    // Children stack in the block direction; adjacent margins collapse and
    // the cell contains its first and last margins (a new formatting
    // context). Every line stays a separate fragmentation unit, so a cell
    // keeps its own progress when its row continues on the next page.
    std::vector<typeset::LocalLine> cell_lines(const Block& c, float width) {
        if (c.columns >= 1) return column_lines(c, width);
        return stacked_lines(c, width);
    }

    // A local multi-column container, balanced: the content is laid out
    // once at the column width; each column break is the line or block
    // boundary nearest to H * k / n, the earlier one on a tie. Margins at
    // a break are dropped, as are the first and the last one.
    std::vector<typeset::LocalLine> column_lines(const Block& c, float width) {
        int n = c.columns;
        const float gap = std::max(0.f, c.column_gap);
        while (n > 1 && gap * float(n - 1) >= width) --n;
        const float column = std::max(0.f, (width - gap * float(n - 1)) / float(n));
        float trailing = 0;
        auto lines = stacked_lines(c, column, &trailing);
        if (lines.empty()) return lines;
        if (!c.column_keep_bottom) lines.back().height = std::max(0.f, lines.back().height - trailing);
        if (n <= 1) {
            // Separate lines still split across pages; the margins collapse
            // out as in the balanced case.
            if (auto& head = lines.front(); !c.column_keep_top && head.lead > 0) {
                advance_local(head, -head.lead);
                head.height = std::max(0.f, head.height - head.lead);
                head.lead = 0;
            }
            return lines;
        }
        // Content tops: a column starts at its first line's content, after
        // the margin that stays at the end of the previous column.
        std::vector<float> top(lines.size() + 1, 0);
        for (std::size_t i = 0; i < lines.size(); ++i) top[i + 1] = top[i] + lines[i].height;
        const auto content = [&](std::size_t i) { return i < lines.size() ? top[i] + lines[i].lead : top[i]; };
        // Where a column starting at line i begins; padding or a border
        // keeps the first margin inside.
        const auto start_of = [&](std::size_t i) { return i == 0 && c.column_keep_top ? 0.f : content(i); };
        std::vector<int> owner(lines.size());
        // Where each balanced column starts, in the content's coordinates.
        std::vector<float> starts(std::size_t(n), 0);
        // Balancing over lines [b, e). Its boundaries are both the
        // end of a line, before the next block's margin, and the next
        // block's top.
        const auto balance = [&](std::size_t b, std::size_t e) {
            const float origin = start_of(b), total = top[e] - origin;
            std::vector<float> candidates{0, total};
            for (auto i = b + 1; i < e; ++i) {
                candidates.push_back(top[i] - origin);
                candidates.push_back(content(i) - origin);
            }
            for (auto& value : candidates) value = std::clamp(value, 0.f, total);
            std::ranges::sort(candidates);
            candidates.erase(std::unique(candidates.begin(), candidates.end(),
                                         [](float x, float y) { return std::abs(x - y) < .01f; }),
                             candidates.end());
            std::ranges::fill(starts, origin);
            float previous = 0;
            for (int k = 1; k < n; ++k) {
                const float target = total * float(k) / float(n);
                auto hi = std::ranges::lower_bound(candidates, target);
                auto chosen = hi;
                if (hi == candidates.end()) chosen = std::prev(candidates.end());
                else if (hi != candidates.begin()) {
                    const auto lo = std::prev(hi);
                    if (target - *lo <= *hi - target) chosen = lo;
                }
                while (chosen != candidates.end() && *chosen <= previous + .01f) ++chosen;
                previous = chosen == candidates.end() || *chosen >= total - .01f ? target : *chosen;
                starts[std::size_t(k)] = origin + previous;
            }
            // Each line goes to the column its content starts in.
            for (auto i = b; i < e; ++i) {
                int k = n - 1;
                while (k > 0 && content(i) < starts[std::size_t(k)] - .01f) --k;
                owner[i] = k;
            }
        };
        const auto compose = [&](std::size_t b, std::size_t e) {
            typeset::LocalLine out;
            std::vector<float> base(std::size_t(n), -1);
            for (auto i = b; i < e; ++i) {
                const auto k = std::size_t(owner[i]);
                if (base[k] < 0) base[k] = start_of(i);
                out.height = std::max(out.height, top[i + 1] - base[k]);
                const auto delta = axes.relative(float(k) * (column + gap), top[i] - base[k], 0, 0);
                if (out.baseline < 0 && lines[i].baseline >= 0) out.baseline = lines[i].baseline + top[i] - base[k];
                for (auto& command : lines[i].commands) {
                    typeset::translate_command(command, delta.x, delta.y);
                    out.commands.push_back(std::move(command));
                }
                out.append(std::move(lines[i]), delta.x, delta.y);
                if (out.commands.size() > detail::scene_command_limit)
                    throw std::length_error("Scene command limit reached");
            }
            // Rules between occupied columns, the columns' full height.
            if (const auto& rule = c.column_rule; rule.size > 0 && (rule.color >> 24) && e > b) {
                const int used = owner[e - 1] + 1;
                for (int k = 1; k < used; ++k) {
                    const float x = float(k) * (column + gap) - gap / 2 - rule.size / 2;
                    detail::rule_commands(axes.relative(x, 0, rule.size, out.height), rule,
                                          [&](Command cmd) { out.commands.push_back(std::move(cmd)); });
                }
            }
            return out;
        };
        // A column runs from its first line's content, without the margin at
        // the break, to the end of its last line.
        const auto height = [&](std::size_t b, std::size_t e) {
            std::vector<float> base(std::size_t(n), -1);
            float h = 0;
            for (auto i = b; i < e; ++i) {
                const auto k = std::size_t(owner[i]);
                if (base[k] < 0) base[k] = start_of(i);
                h = std::max(h, top[i + 1] - base[k]);
            }
            return h;
        };
        // The balanced columns are one unit. Taller than a page,
        // they are filled to the page height in order instead, one unit per
        // page (CSS fragmented multicol),
        // and the rest is balanced; reported.
        // A fresh page also holds the cell's frame and the boxes around it.
        const float limit = options.continuous ? std::numeric_limits<float>::infinity()
                                               : std::max(1.f, axes.block_size() - c.column_reserve);
        std::vector<typeset::LocalLine> out;
        std::size_t b = 0;
        while (b < lines.size()) {
            balance(b, lines.size());
            if (height(b, lines.size()) <= limit + .01f) {
                out.push_back(compose(b, lines.size()));
                break;
            }
            static const std::string note =
                "Approximated layout: multi-column content taller than the page fills columns page by page";
            if (std::ranges::find(scene.warnings, note) == scene.warnings.end()) scene.warnings.push_back(note);
            auto e = b;
            for (int k = 0; k < n && e < lines.size(); ++k) {
                const float start = start_of(e);
                owner[e++] = k;
                while (e < lines.size() && top[e + 1] - start <= limit + .01f) owner[e++] = k;
            }
            if (height(b, e) > limit + .01f)
                warn("Approximated layout: a line taller than the page is cut");
            out.push_back(compose(b, e));
            b = e;
        }
        return out;
    }

    std::vector<typeset::LocalLine> stacked_lines(const Block& c, float width, float* trailing = nullptr) {
        if (c.child_blocks.empty()) {
            prepare_cell(c, width);
            return local_lines(c, width);
        }
        std::vector<typeset::LocalLine> out;
        typeset::Margin gap;
        bool started = false;
        const Block* owner = nullptr;
        // Declared heights: where the boxes still open began.
        std::unordered_map<std::uint32_t, float> starts;
        float bottom = 0;
        const auto place = [&](const Block& child, std::vector<typeset::LocalLine>&& lines, const typeset::Margin& before) {
            if (lines.empty()) return;
            // Before the first line there is nothing to move over.
            float shift = joined(gap, before);
            if (!started) shift = std::max(0.f, shift);
            if (shift < 0) {
                shift = std::max(shift, -bottom);
                bottom += shift;
                auto over = -shift;
                for (auto line = out.rbegin(); line != out.rend() && over > 0; ++line) {
                    const auto part = std::min(over, line->height);
                    line->height -= part;
                    over -= part;
                }
                shift = 0;
            }
            for (const auto& edge : child.anchor_ids) starts[edge.id] = bottom + shift + edge.lead;
            float height = shift;
            for (const auto& line : lines) height += line.height;
            std::vector<std::pair<int, float>> grown;
            for (const auto& edge : child.closing_ids) {
                const auto start = starts.find(edge.id);
                if (start == starts.end()) continue;
                const float content = bottom + height - edge.lead - start->second;
                if (edge.ceiling >= 0 && content - edge.ceiling > .5f)
                    warn("Approximated layout: a box grows with content taller than its height");
                if (edge.height <= 0 || edge.height - content < .5f) continue;
                grown.emplace_back(edge.level, edge.height - content);
                height += grown.back().second;
                lines.back().height += grown.back().second;
            }
            lines.front().height += shift;
            lines.front().lead += shift;
            advance_local(lines.front(), shift);
            if (owner) cell_frames(*owner, lines, shift, width, grown);
            for (auto& line : lines) out.push_back(std::move(line));
            bottom += height;
            started = true;
        };
        for (const auto& original : c.child_blocks) {
            platform.check_cancelled();
            std::optional<Block> fitted_child;
            if (original.caption_of) {
                const auto of = std::ranges::find(c.child_blocks, original.caption_of.get(),
                                                  [](const Block& x) { return x.table.get(); });
                const auto [fitted, shift] = place_nested(*original.caption_of,
                    of == c.child_blocks.end() ? width : of->content.width(width));
                const typeset::TablePager pager(fitted, std::numeric_limits<float>::infinity(), nested_typesetter());
                fitted_child = original;
                fit_caption(*fitted_child, *original.caption_of, pager.x() + original.caption_of->x - original.caption_of->shift + shift, pager.width(),
                            width - original.caption_of->planned);
            }
            if (const auto extra = width - original.planned_track; !fitted_child && original.planned_track > 0 &&
                std::abs(extra) > .01f && (original.content.slack() > 0 ||
                    std::ranges::any_of(original.enclosures, [](const auto& f) { return f.margins.slack() > 0; }))) {
                fitted_child = original;  // boxes of a fixed width keep it
                fitted_child->content = fitted_child->content.in_track(extra);
                fitted_child->margins = fitted_child->margins.in_track(extra);
                for (auto& frame : fitted_child->enclosures) frame.margins = frame.margins.in_track(extra);
            }
            const auto& child = fitted_child ? *fitted_child : original;
            owner = child.enclosures.empty() ? nullptr : &child;
            // Without any room the contents run over the edge of the cell.
            const auto track = std::max(1.f, child.content.width(width));
            if (child.table) {
                auto lines = nested_table_lines(child, track, child.content.start);
                lines.front().height += child.pad_top;
                advance_local(lines.front(), child.pad_top);
                lines.back().height += child.pad_bottom;
                place(child, std::move(lines), child.before);
            } else {
                if (child.pieces.empty()) {
                    if (child.empty_height > 0) {
                        std::vector<typeset::LocalLine> blank(1);
                        blank.front().height = child.empty_height + child.pad_top + child.pad_bottom;
                        place(child, std::move(blank), child.before);
                        gap = child.after;
                    } else {
                        gap.join(child.before);
                        gap.join(child.after);
                    }
                    continue;
                }
                prepare_cell(child, track);
                auto lines = local_lines(child, track, child.content.start);
                if (original.caption_of) for (auto& line : lines) line.baseline = -1;
                if (!lines.empty()) {
                    lines.front().height += child.pad_top;
                    advance_local(lines.front(), child.pad_top);
                    lines.back().height += child.pad_bottom;
                    if (!child.id.empty())
                        for (auto& line : lines)
                            line.anchors.emplace_back(child.id, axes.relative(child.margins.start, 0,
                                child.margins.width(width), line.height));
                }
                place(child, std::move(lines), child.before);
            }
            gap = child.after;
        }
        if (started && gap != 0.f) {
            out.back().height = std::max(0.f, out.back().height + gap);
            if (trailing) *trailing = std::max(0.f, float(gap));
        }
        return out;
    }

    // Decorated containers inside a cell (M3 A). Each line of an enclosed
    // block paints its strip of every enclosure, outermost first, beneath
    // its content, so a row cut between lines keeps the decoration on both
    // sides. A fragment spans its block, including the gap from the
    // preceding sibling unless it opens the container.
    void cell_frames(const Block& child, std::vector<typeset::LocalLine>& lines, float shift, float width,
                     std::span<const std::pair<int, float>> grown) {
        const typeset::BoxMap map = [this](float u, float v, float a, float t) { return axes.relative(u, v, a, t); };
        for (std::size_t i = 0; i < lines.size(); ++i) {
            auto& line = lines[i];
            const bool head = i == 0, tail = i + 1 == lines.size();
            std::vector<Command> strip;
            float from = head ? shift : 0.f, to = line.height;
            for (auto n = child.enclosures.size(); n-- > 0;) {
                const auto& f = child.enclosures[n];
                // The space a box adds to reach its height is outside the boxes in it.
                float bottom = to;
                if (tail) for (const auto& [level, extra] : grown) if (static_cast<int>(n) < level) bottom -= extra;
                const float top = head && f.first ? from : 0.f;
                const Box area{f.margins.start, top, width - f.margins.start - f.margins.end, bottom - top};
                typeset::paint_box(f, {f.top, f.right, f.bottom, f.left}, map, area,
                                {true, true, head && f.first, tail && f.last}, axes.block_size(), strip,
                                [this](const std::string& note) { warn(note); });
                if (head && f.first && !f.id.empty() && area.width > 0 && area.height > 0)
                    line.anchors.emplace_back(f.id, map(area.x, area.y, area.width, area.height));
                if (head) from += f.opening;
                if (tail) to -= f.closing;
            }
            if (strip.size() + line.commands.size() > detail::scene_command_limit)
                throw std::length_error("Scene command limit reached");
            line.commands.insert(line.commands.begin(), std::make_move_iterator(strip.begin()),
                                 std::make_move_iterator(strip.end()));
        }
    }

    // Move a local line's content by v in the block direction.
    void advance_local(typeset::LocalLine& line, float v) const {
        if (v == 0) return;
        const auto delta = axes.relative(0, v, 0, 0);
        if (line.baseline >= 0) line.baseline += v;
        for (auto& command : line.commands) typeset::translate_command(command, delta.x, delta.y);
        line.each([&](Box& box) { box.x += delta.x; box.y += delta.y; });
    }

    typeset::CellWidths cell_intrinsic(const Block& c) {
        typeset::CellWidths result;
        for (const auto& child : c.child_blocks) {
            typeset::CellWidths widths;
            if (child.table) widths = nested_table_intrinsic(child);
            else if (!child.pieces.empty()) {
                prepare_cell(child, std::numeric_limits<float>::max(), &widths);
                atoms.clear();
            }
            if (child.table || !child.pieces.empty() || child.asked_width > 0) {
                const auto insets = child.content.fixed();
                widths.indivisible += insets;
                widths.minimum += insets;
                widths.preferred += insets;
                if (child.asked_width > 0) {
                    widths.indivisible = std::min(widths.indivisible, child.asked_width);
                    widths.minimum = std::min(widths.minimum, child.asked_width);
                    widths.preferred = child.asked_width;
                }
            }
            result.indivisible = std::max(result.indivisible, widths.indivisible);
            result.minimum = std::max(result.minimum, widths.minimum);
            result.preferred = std::max(result.preferred, widths.preferred);
        }
        return result;
    }

    typeset::TableTypesetter nested_typesetter() {
        typeset::TableTypesetter type;
        type.intrinsic = [this](const Block& c) {
            if (!c.child_blocks.empty()) return cell_intrinsic(c);
            typeset::CellWidths widths;
            prepare_cell(c, std::numeric_limits<float>::max(), &widths);
            atoms.clear();
            return widths;
        };
        type.layout = [this](const Block& c, float width) { return cell_lines(c, width); };
        type.check = [this] { platform.check_cancelled(); };
        type.note = [this](const std::string& what) { warn(what); };
        type.work = [this] { return table_work; };
        return type;
    }

    // A nested table takes the inline size of its cell; an author length
    // can only make it narrower. It is one fragmentation unit in the outer
    // row (M2a scope).
    // An auto width shrinks to fit its content (CSS 2 automatic table layout).
    // container: what a percentage width refers to.
    typeset::Table fitted_table(const typeset::Table& source, float width, float container) {
        auto copy = source;
        auto scale = copy.width > 0 && !options.fixed_canvas ? std::min(1.f, width / copy.width) : 1.f;
        copy.x = 0;
        if (copy.scrolls) {  // the window; its content keeps the size asked for
            copy.width = copy.room = width;
            return copy;
        }
        if (copy.requested_width > 0)
            copy.width = options.fixed_canvas ? copy.requested_width : std::min(width, copy.requested_width);
        else if (copy.requested_fraction > 0)
            copy.width = std::min(width, container * copy.requested_fraction + copy.requested_frame);
        else if (!copy.flex.empty()) copy.width = width;
        else {
            // Its lengths give way only where they do not fit.
            const auto wanted = typeset::table_intrinsic(source, nested_typesetter()).preferred;
            copy.width = std::min(width, wanted);
            if (!options.fixed_canvas) scale = wanted > width ? width / wanted : 1.f;
        }
        if (copy.room > 0) copy.room = width;
        copy.align = 0;
        // Lengths planned for a wider table keep their proportions.
        const auto fit = copy.requested_width > copy.width ? copy.width / copy.requested_width : scale;
        for (std::size_t i = 0; i < copy.widths.size(); ++i) {
            if (copy.widths[i] <= 0) continue;
            const bool share = i < copy.shares.size() && copy.shares[i] >= 0;
            copy.widths[i] = share ? copy.shares[i] * copy.width : copy.widths[i] * fit;
        }
        for (auto& row : copy.rows) for (auto& cell : row.cells) if (cell.width > 0) cell.width *= fit;
        return copy;
    }

    // Where a nested table stands in its container, between its margins.
    struct NestedTable {
        typeset::Table table;
        float shift = 0;
    };
    NestedTable place_nested(const typeset::Table& source, float width, bool aligned = true) {
        const float room = std::max(1.f, width - source.margin_start - source.margin_end);
        NestedTable out{fitted_table(source, room, width)};
        if (aligned && source.align > 0) out.shift = std::max(0.f, room - out.table.width) * source.align;
        return out;
    }

    // Move a caption's edges with those of its table.
    // `grown` is how much wider the box around them is than planned.
    void fit_caption(Block& caption, const typeset::Table& planned, float x, float width, float grown = 0) {
        const float start = x - planned.x, end = planned.x + planned.width - x - width + grown;
        for (auto* inset : {&caption.margins, &caption.content}) {
            inset->start = std::max(0.f, inset->start + start);
            inset->end = std::max(0.f, inset->end + end);
        }
        caption.caption_of.reset();
    }

    std::vector<typeset::LocalLine> nested_table_lines(const Block& b, float width, float x = 0, bool aligned = true) {
        auto [table, shift] = place_nested(*b.table, width, aligned);
        table.x = x + table.margin_start + shift;
        typeset::TablePager pager(table, std::numeric_limits<float>::infinity(), nested_typesetter());
        // Zero-sized axes map exactly like Axes::relative for every mode.
        typeset::Axes local;
        local.width = 0;
        local.height = 0;
        local.mode = axes.mode;
        auto page = pager.page({}, std::numeric_limits<float>::infinity(), true, false, local, 0, 0);
        if (page.next.row != table.rows.size()) throw typeset::Unplaceable("Nested table did not complete");
        std::vector<typeset::LocalLine> lines(1);
        auto& line = lines.front();
        line.height = page.height;
        line.baseline = page.baseline;
        line.commands = std::move(page.commands);
        static_cast<typeset::LocalTargets&>(line) = std::move(static_cast<typeset::LocalTargets&>(page));
        if (!b.id.empty()) line.anchors.emplace_back(b.id, axes.relative(table.x, 0, table.width, page.height));
        return lines;
    }

    // A table inside a float (M3 B, M0 case 10): laid out like a nested
    // table, its shrunk box sizes a float of automatic width.
    typeset::FloatChildLayout float_table(const Block& b, float width, bool aligned) {
        const auto [table, shift] = place_nested(*b.table, width, aligned);
        const typeset::TablePager pager(table, std::numeric_limits<float>::infinity(), nested_typesetter());
        return {nested_table_lines(b, width, 0, aligned),
                table.margin_start + shift + pager.x() + pager.width() + table.margin_end};
    }

    typeset::CellWidths nested_table_intrinsic(const Block& b) {
        auto widths = typeset::table_intrinsic(*b.table, nested_typesetter());
        for (auto* width : {&widths.indivisible, &widths.minimum, &widths.preferred})
            *width = std::max(0.f, *width + b.table->margin_start + b.table->margin_end);
        return widths;
    }

    bool balancing() const {
        return axes.columns > 1 && axes.column_fill != ColumnFill::Auto;
    }

    void reset_table_rows() noexcept {
        // Retain at most one table through the bounded page trials. A
        // cancelled page drops even this state before returning to the host.
        if (table && balancing()) table_work = table->rewind_body();
        else table.reset();
    }

    // A cursor has fixed viewport and column widths. Only page placement
    // changes during continuation and balance trials. Keep one local plan.
    struct MixedLayout {
        const Block* owner;
        typeset::OrthogonalPlan plan;
        std::size_t cost;
        std::size_t retired = 0;
    };
    std::optional<MixedLayout> mixed;
    // Receives inline image targets while painting a local line.
    typeset::LocalLine* local_target = nullptr;

    const MixedLayout& mixed_layout(const Block& b) {
        if (!mixed || mixed->owner != &b) {
            mixed.reset();
            std::size_t work = 0;
            auto plan = prepare_orthogonal(b, work);
            mixed.emplace(MixedLayout{&b, std::move(plan), work});
        }
        return *mixed;
    }

    typeset::OrthogonalPlan prepare_orthogonal(const Block& b, std::size_t& work) {
        const bool parallel = axes.vertical() && *b.writing_mode != WritingMode::HorizontalTb;
        const auto track = b.content.width(axes.inline_size());
        const auto capacity = std::max(0.f, page_limit() - b.pad_top - b.pad_bottom);
        const auto max_block = parallel ? capacity : track;
        // A scrolling surface has unbounded block extent, but a line of
        // orthogonal text still needs a finite measure. Honor an explicit
        // author size, otherwise use the initial containing viewport.
        const auto fresh_inline = parallel ? track :
            (options.continuous && b.child_inline_size <= 0 ? axes.block_size() : capacity);
        const float child_inline = b.child_inline_size > 0
            ? std::min(b.child_inline_size, fresh_inline) : fresh_inline;
        ParagraphScope scratch(*this);
        const auto saved_axes = axes;
        struct RestoreAxes {
            Axes& target;
            Axes saved;
            ~RestoreAxes() { target = saved; }
        } restore_axes{axes, saved_axes};
        Axes sub{};
        sub.mode = *b.writing_mode;
        if (sub.vertical()) { sub.width = max_block; sub.height = child_inline; }
        else { sub.width = child_inline; sub.height = max_block; }
        axes = sub;
        auto plan = typeset::plan_orthogonal(b, parallel, max_block, child_inline,
            [&](const Block& kid, float avail) -> typeset::OrthogonalPreparedBlock {
                prepare(kid, avail);
                double widest = 0;
                for (const auto& line : lines) {
                    // Justified non-final lines have already been allocated
                    // the available track. Only shrink natural-width lines.
                    if (kid.justify && line.end && line.end < atoms.size() && !atoms[line.end - 1].newline) {
                        widest = avail;
                        break;
                    }
                    auto width = line_width(line, false);
                    if (!line.begin && kid.indent > 0 && width + kid.indent <= avail)
                        width += kid.indent;
                    widest = std::max(widest, width);
                }
                return {local_lines(kid, avail), static_cast<float>(widest)};
            });
        work = shaped;
        return plan;
    }

    typeset::TablePager& table_for(const typeset::Table& source) {
        if (!table || !table->owns(source)) {
            table.reset();
            table_work = 0;
            grapheme_widths.clear();
            typeset::TableTypesetter type;
            type.balancing = balancing();
            type.intrinsic = [this, cache = std::map<WidthKey, typeset::CellWidths>{}](const Block& c) mutable {
                std::optional<WidthKey> key;
                if (c.pieces.size() == 1 && !c.pieces.front().ruby && c.pieces.front().base.size() == 1) {
                    const auto& span = c.pieces.front().base.front();
                    const auto& style = span.style;
                    const int flags = (span.combine ? 1 : 0) | (style.space_all ? 2 : 0) |
                                      (static_cast<int>(style.hyphens) << 2) |
                                      (static_cast<int>(style.white_space) << 4) |
                                      (static_cast<int>(style.transform) << 8);
                    key.emplace(style.font, style.size, style.language, style.orientation,
                                c.language, c.rtl, flags, content(span));
                    if (auto hit = cache.find(*key); hit != cache.end()) return hit->second;
                }
                if (!c.child_blocks.empty()) return cell_intrinsic(c);
                typeset::CellWidths widths;
                prepare_cell(c, std::numeric_limits<float>::max(), &widths);
                atoms.clear();
                if (key && cache.size() < width_cache_limit) cache.emplace(*key, widths);
                return widths;
            };
            type.layout = [&](const Block& c, float width) { return cell_lines(c, width); };
            type.note = [this](const std::string& what) { warn(what); };
            type.check = [&] { platform.check_cancelled(); };
            type.work = [&] { return table_work; };
            table = std::make_unique<typeset::TablePager>(source, page_limit(), std::move(type));
        }
        return *table;
    }

    typeset::PageCut save_cut(float bottom, const DeferredFloats& waiting,
                           const typeset::NotePage& page) const {
        typeset::PageCut point;
        point.block = block;
        point.first = first;
        point.shaped = first ? paragraph_start : shaped;
        point.commands = scene.commands.size();
        point.anchors = scene.anchors.size();
        point.links = scene.links.size();
        point.link_bytes = link_bytes;
        point.media = scene.media_regions.size();
        point.media_sources = media_sources;
        point.fragments = fragments.size();
        point.bottom = bottom;
        point.waiting = waiting;
        point.notes = page;
        if (first) {
            point.measures = measures;
            point.frozen = frozen;
        }
        return point;
    }

    float apply_cut(typeset::PageCut&& cut, DeferredFloats& waiting, typeset::NotePage& page) {
        truncate_commands(cut.commands);
        truncate_anchors(cut.anchors);
        scene.links.resize(cut.links);
        link_bytes = cut.link_bytes;
        scene.media_regions.resize(cut.media);
        media_sources = cut.media_sources;
        for (auto i = cut.start_anchor; i < cut.end_anchor; ++i)
            scene.anchors[i].bounds = cut.fragment;
        fragments.resize(cut.fragments);
        for (auto i = cut.own_fragments; i < cut.fragments; ++i) {
            fragments[i].bottom = std::min(fragments[i].bottom, cut.fragment_bottom);
            fragments[i].closes = false;
        }
        forget_positioned(cut.block);
        block = cut.block;
        reset_table_rows();
        table_position = {};
        static_cast<ParagraphBuffer&>(*this) = {};
        first = cut.first;
        shaped = paragraph_start = cut.shaped;
        measures = std::move(cut.measures);
        frozen = std::move(cut.frozen);
        waiting = std::move(cut.waiting);
        page = std::move(cut.notes);
        return cut.bottom;
    }

    FragmentationPageSide requested_side(std::size_t index, std::size_t offset,
                                         typeset::TablePosition row) const {
        if (options.continuous) return FragmentationPageSide::Any;
        return typeset::page_request(blocks, index, offset, row).value_or(FragmentationPageSide::Any);
    }

    // The edges of a box with round corners, or of what its shadow leaves
    // out, move as those of a plain fill do. The corners keep their radii.
    static void align_shape(Command& c, Command* next, float scale) {
        auto* shadow = next && next->kind == CommandKind::BoxShadow ? next : nullptr;
        // Around an outer shadow the box is the last part of the clip.
        std::size_t from = 0;
        const auto walk = [](std::vector<float>& path, std::size_t begin, const auto& each) {
            for (std::size_t i = begin; i < path.size();) {
                const int op = static_cast<int>(path[i]);
                const std::size_t points = op == 2 ? 3 : op == 3 ? 0 : 1;
                if (i + 2 * points >= path.size() + (points ? 0 : 1)) return;
                for (std::size_t k = 0; k < points; ++k) each(path[i + 1 + 2 * k], path[i + 2 + 2 * k], i, op);
                i += 1 + 2 * points;
            }
        };
        Box box = c.box;
        if (shadow) {
            walk(c.path, 0, [&](float&, float&, std::size_t at, int op) { if (op == 0) from = at; });
            float left = 1e9f, top = 1e9f, right = -1e9f, bottom = -1e9f;
            walk(c.path, from, [&](float x, float y, std::size_t, int) {
                left = std::min(left, x), right = std::max(right, x), top = std::min(top, y), bottom = std::max(bottom, y);
            });
            box = {left, top, right - left, bottom - top};
        }
        if (!(box.width * scale >= 1) || !(box.height * scale >= 1)) return;
        const auto move = [scale](float v) { return std::floor(v * scale + .5f) / scale - v; };
        const float left = move(box.x), right = move(box.x + box.width);
        const float top = move(box.y), bottom = move(box.y + box.height);
        const float x_mid = box.x + box.width / 2, y_mid = box.y + box.height / 2;
        const auto shift = [&](float& x, float& y, std::size_t, int) {
            x += x < x_mid ? left : right;
            y += y < y_mid ? top : bottom;
        };
        walk(c.path, from, shift);
        if (shadow) {
            walk(shadow->path, 0, shift);
            if (from) return;  // its ink has room around it
        }
        c.box = {box.x + left, box.y + top, box.width + right - left, box.height + bottom - top};
    }

    // Neighbouring fills meet, and thin rules stay sharp, on whole device
    // pixels.
    // The page's own background ends at its edges, wherever they lie.
    // The bars of a formula join its glyphs and stay where they are.
    void align_fills(std::size_t from) {
        if (options.fixed_canvas) return;
        const float scale = platform.device_scale();
        const auto align = [scale](float& at, float& extent) {
            if (!(extent > 0)) return;
            const auto snap = [&](float v) { return std::floor(v * scale + .5f) / scale; };
            const float start = snap(at), end = snap(at + extent);
            if (end > start) extent = end - start;
            at = start;
        };
        auto formula = std::lower_bound(scene.math.begin(), scene.math.end(), from,
            [](const auto& f, auto index) { return f.nodes.front().command_end <= index; });
        for (auto i = from; i < scene.commands.size(); ++i) {
            while (formula != scene.math.end() && formula->nodes.front().command_end <= i) ++formula;
            if (formula != scene.math.end() && formula->nodes.front().command_begin <= i) continue;
            auto& c = scene.commands[i];
            if (c.kind == CommandKind::ClipPath || c.kind == CommandKind::FillPath || c.kind == CommandKind::StrokePath) {
                align_shape(c, i + 1 < scene.commands.size() ? &scene.commands[i + 1] : nullptr, scale);
                continue;
            }
            if (c.kind != CommandKind::Fill) continue;
            if (c.box.width >= scene.width && c.box.height >= (options.continuous ? scene.height : axes.height)) continue;
            align(c.box.x, c.box.width);
            align(c.box.y, c.box.height);
        }
    }

    typeset::ColumnPage layout_page(const typeset::ColumnLimits& limits) {
        const auto slot = axes.height * slot_index();
        axes.column = 0;
        if (!pages) {
            const auto side = requested_side(block, first, table_position);
            const auto rule = side == FragmentationPageSide::Any ? FragmentationRule::Allow
                                                                  : FragmentationRule::Force;
            scene.fragmentation_breaks.push_back({0, rule, side});
            const auto bounds = axes.map(-axes.offset(), 0, axes.full_inline_size(), axes.block_size(), 0);
            anchor(body_id, bounds);
        }
        const auto background_index = scene.commands.size();
        fill({0, slot, axes.width, axes.height}, background);
        if (background_image)
            paint_image_layers(background_image, {0, slot, axes.width, axes.height}, false,
                               Box{0, slot - static_cast<float>(pages) * axes.height, axes.width, axes.height});
        const auto background_end = scene.commands.size();
        typeset::ColumnPage result;
        result.used.resize(axes.columns);
        std::size_t occupied = 0;
        float bottom = 0;
        for (std::size_t i = 0; i < limits.size(); ++i) {
            axes.column = i;
            column_limit = limits[i];
            const auto begin = scene.commands.size(), begin_links = scene.links.size(), begin_media = scene.media_regions.size(),
                       begin_anchors = scene.anchors.size();
            fragments.clear();
            beside = nullptr;
            std::optional<Frontier> prior;
            if (has_floats) prior = frontier();
            if (const auto delay = append_column({}, result, bottom)) {
                // Allow a single alternate placement of the float which
                // displaced all prose after a heading at the column start.
                rollback(*prior);
                if (append_column(delay, result, bottom))
                    throw std::logic_error("Repeated float trial");
            }
            apply_shifts();
            close_fragments();
            typeset::paint_box_fragments(fragments, scene, begin,
                [&](float u, float v, float a, float t) { return axes.map(u, v, a, t, slot); }, axes.block_size(),
                [this](const std::string& note) { warn(note); },
                [&](const std::string& id, Box bounds) {
                    for (auto i = scene.anchors.size(); i-- > begin_anchors;)
                        if (scene.anchors[i].id == id) {
                            // Not the box of a later element with the same id.
                            auto& known = scene.anchors[i].bounds;
                            const float x = known.x + known.width / 2, y = known.y + known.height / 2;
                            if (x >= bounds.x - .5f && x <= bounds.x + bounds.width + .5f && y >= bounds.y - .5f &&
                                y <= bounds.y + bounds.height + .5f)
                                known = {bounds.x, bounds.y, std::max(0.f, bounds.width), std::max(0.f, bounds.height)};
                            return;
                        }
                });
            paint_positioned(slot, bottom, begin);
            link_regions(begin);
            place_inline_ids(begin);
            typeset::publish_scroll_regions(scene, begin, begin_links, begin_media, options.fixed_canvas);
            page_markers.place(scene, begin, platform,
                [this](const auto& id, Box bounds) { anchor(id, bounds); });
            if (!options.continuous && scene.commands.size() > begin) {
                const auto bounds = axes.map(0, 0, axes.inline_size(), axes.block_size(), slot);
                scene.column_fragments.push_back({
                    static_cast<std::uint32_t>(slot_index()), static_cast<std::uint32_t>(i),
                    static_cast<std::uint32_t>(begin), static_cast<std::uint32_t>(scene.commands.size()),
                    // Only out-of-flow content: the track counts as filled.
                    bounds, result.used[i] > 0 ? result.used[i] : axes.block_size(), axes.vertical()});
            }
            ++occupied;
            if (ended || (!options.continuous && typeset::page_request(blocks, block, first, table_position))) {
                result.terminal = true;
                break;
            }
        }
        axes.column = 0;
        if (options.fixed_canvas) {
            scene.height = axes.height;
            // Commands past the canvas stay; its page slot clips them.
            const auto cut = [&](auto& regions) {
                std::erase_if(regions, [&](auto& r) {
                    auto& b = r.bounds;
                    const float right = std::min(b.x + b.width, axes.width), low = std::min(b.y + b.height, axes.height);
                    b.x = std::max(0.f, b.x);
                    b.y = std::max(0.f, b.y);
                    b.width = right - b.x;
                    b.height = low - b.y;
                    return !(b.width > 0 && b.height > 0);
                });
            };
            cut(scene.links);
            cut(scene.media_regions);
            if (background >> 24)
                scene.commands.at(background_index).box = {0, 0, scene.width, scene.height};
        } else if (options.continuous) {
            scene.height = axes.height;
            if (!axes.vertical())
                scene.height = std::max({scene.height, axes.top + bottom + axes.bottom, axes.top + positioned_end});
            else if (bottom > axes.block_size()) {
                const auto extra = bottom - axes.block_size();
                scene.width += extra;
                if (axes.mode == WritingMode::VerticalRl) {
                    for (auto& c : scene.commands) typeset::translate_command(c, extra, 0.f);
                    for (auto& a : scene.anchors) a.bounds.x += extra;
                    for (auto& link : scene.links) link.bounds.x += extra;
                    for (auto& region : scene.media_regions) region.bounds.x += extra;
                    for (auto& region : scene.horizontal_scroll_regions) region.viewport.x += extra;
                }
            }
            if (!body_id.empty() && bottom > 0) {
                auto expanded = axes;
                expanded.width = scene.width;
                scene.anchors.front().bounds = expanded.map(0, 0, axes.inline_size(), bottom, 0);
            }
            if (background >> 24)
                scene.commands.at(background_index).box = {0, 0, scene.width, scene.height};
            if (background_image) {
                // The first screen's layers, now for the whole chapter.
                const Box all{0, 0, scene.width, scene.height};
                std::vector<Command> layers;
                const auto view = background_view();
                typeset::paint_background(*background_image, all, all, layers, &view);
                const auto at = scene.commands.begin() + background_index + (background >> 24 ? 1 : 0);
                scene.commands.insert(scene.commands.erase(at, scene.commands.begin() + background_end),
                                      std::make_move_iterator(layers.begin()), std::make_move_iterator(layers.end()));
                const auto start = background_index + (background >> 24 ? 1 : 0) + layers.size();
                const auto shift = [&](std::uint32_t& index) {
                    if (index >= background_end) index = static_cast<std::uint32_t>(index - background_end + start);
                };
                for (auto& formula : scene.math)
                    for (auto& node : formula.nodes) { shift(node.command_begin); shift(node.command_end); }
                for (auto& column : scene.column_fragments) { shift(column.command_begin); shift(column.command_end); }
            }
        }
        if (occupied > 1 && axes.column_rule.size > 0) {
            const auto& rule = axes.column_rule;
            const auto peak = *std::max_element(result.used.begin(), result.used.end());
            const auto length = (axes.column_fill == ColumnFill::Auto || notes.pending()) ?
                axes.block_size() : peak;
            const auto step = axes.inline_size() + axes.column_gap;
            for (std::size_t i = 1; i < occupied; ++i) {
                const auto center = axes.reverse_columns ? axes.inline_size() - i * step + axes.column_gap / 2 :
                                                           i * step - axes.column_gap / 2;
                rule_fill(axes.map(center - rule.size / 2, 0, rule.size, length, slot), rule);
            }
        }
        if (retired_commands + scene.commands.size() > detail::scene_command_limit)
            throw std::length_error("Scene command limit reached");
        align_fills(background_index);
        return result;
    }

    std::optional<std::size_t> append_column(std::optional<std::size_t> delay,
                                             typeset::ColumnPage& result, float& bottom) {
        platform.check_cancelled();
        float v = 0;
        typeset::Margin gap;
        // At a protected opening, reserve the necessary note lines first.
        // Once prose has started the remaining room returns to the notes.
        bool opening = !options.continuous && !first && !table_position.started() && keep_edges.after(block);
        auto page = notes.start(opening || !deferred.empty(), column_limit);
        if (shortened() && page.height > column_limit) throw typeset::ShortColumn{};
        auto waiting = deferred;
        typeset::KeepRun keep;
        bool forced = false, occupied = page.height > 0, body_started = false;
        const auto slot = axes.height * slot_index();
        const auto side = requested_side(block, first, table_position);
        FloatBands bands(axes.inline_size());
        std::vector<FloatLine> slots;
        bool body_ink = false;
        while (!page.deferred && !waiting.empty()) {
            platform.check_cancelled();
            const auto index = waiting.front();
            const auto& b = blocks[index];
            // Leading floats inside the same paragraph share its top inset.
            // Once the prose has started on another sheet it has paid it.
            const bool opening = !first && b.pad_top && std::all_of(
                blocks.begin() + index + 1, blocks.begin() + block,
                [](const Block& row) { return row.figure && row.figure->in_paragraph; });
            if (!place_waiting(b, bands, opening ? b.pad_top : 0.f, slot, body_limit(page))) {
                if (!occupied && shortened()) throw typeset::ShortColumn{};
                if (!occupied) throw typeset::Unplaceable("Deferred figure cannot fit on a fresh page");
                break;
            }
            waiting.pop();
            body_ink = occupied = true;
        }
        if (!deferred.empty() && !opening)
            notes.share_after_floats(page, bands.clear(0, FloatSide::Both));
        // Never starve the first queued figure behind successive note calls.
        const bool held_by_notes = !deferred.empty() && !waiting.empty() &&
                                   waiting.front() == deferred.front();
        // A named opening belongs to the new text. Finish carried material
        // first so a note-only sheet cannot take the requested physical side.
        const bool carry_only = side != FragmentationPageSide::Any &&
                                (!deferred.empty() || !page.parts.empty());
        while (block < blocks.size() && !page.deferred && !held_by_notes && !carry_only) {
            platform.check_cancelled();
            if (const auto planned = blocks[block].caption_of) {
                const auto& pager = table_for(*planned);
                fit_caption(blocks[block], *planned, pager.x(), pager.width());
            }
            const auto& b = blocks[block];
            close_shift();
            close_fragments();
            if (b.positioned) {
                place_positioned(b, slot);
                ++block;
                continue;
            }
            // Pictures and shadows of a box still open depend on its end.
            if (v >= preview_end && !first && !table_position.started() && !keep.pending &&
                std::ranges::none_of(b.enclosures, [](const auto& f) { return !f.first && (f.bg_image || f.shadows || f.inner_shadows); }))
                break;
            if (b.shift_x || b.shift_y) open_shift(b.shift_x, b.shift_y);
            if (!waiting.permits(b)) break;
            if (!options.continuous && occupied && (forced ||
                (!first && !table_position.started() && (b.force_before || b.column_before) &&
                 (body_started || deferred.empty())))) break;
            const bool linked = !options.continuous && keep_edges.after(block);
            // An ordinary break before the whole run takes priority. If
            // chained headings start a page and cannot all fit, prefer
            // keeping the last subheading with its introduction.
            if (linked && !first && !table_position.started() && body_ink &&
                (!keep.pending || (b.heading && (!keep.cut || keep.last_heading)))) {
                keep.cut = save_cut(bands.clear(v, FloatSide::Both), waiting, page);
                keep.last_heading = keep.pending;
            }
            // An explicit blank line takes space, but it should not cause
            // a whole empty page when the next paragraph needs to split.
            const bool can_relax = !shortened() && ((keep.pending && !keep.cut && !keep.first_float) ||
                                  (!body_ink && page.parts.empty()));
            body_started = true;
            // Margins adjoining a page break are truncated, but the chapter's
            // own start is not a break: as in CSS, the first block
            // keeps its top margin there, collapsed with the body's.
            const bool chapter_top = pages == 0 && axes.column == 0 && v == 0 && !first;
            // Floats ahead of the first in-flow block start where its
            // collapsed margin puts the body's content (they do not advance v).
            float chapter_margin = joined(gap, b.before);
            if (chapter_top && b.figure && b.figure->side != FloatSide::None && !b.figure->in_paragraph) {
                auto next = block + 1;
                while (next < blocks.size() && next < block + 1024 && blocks[next].figure &&
                       blocks[next].figure->side != FloatSide::None)
                    ++next;
                chapter_margin = next < blocks.size() ? joined(gap, blocks[next].before) : gap;
            }
            const auto start = chapter_top ? std::max(0.f, chapter_margin - axes.collapsing_start)
                             : !first && v > 0 ? std::max(0.f, v + joined(gap, b.before)) : v;
            float top = bands.clear(start, b.clear);
            if (b.beside && !first) top = place_beside(blocks[block], bands, top, body_limit(page));
            if (!positioned_paints.empty() || !b.anchor_ids.empty()) block_started(b, top, slot);
            // Paint only committed spans. A legal keep cut may retain a
            // prefix, and a resumed fragment must not repeat the opening.
            const auto preceding = v;
            const bool begins = !first && !table_position.started();
            if (begins) stop_before(b, b.table ? bands.clear(top, FloatSide::Both) : top);
            const auto ink = scene.commands.size(), own_fragments = fragments.size();
            // Add this block's stretch to the boxes around it and, with own,
            // to the box of the block itself.
            const auto frames = [&](float from, float to, bool opens, bool closes, bool own) {
                std::uint64_t parent = 0;
                for (auto i = b.enclosures.size(); i-- > 0;) {
                    const auto& frame = b.enclosures[i];
                    const auto width = frame.margins.width(axes.inline_size());
                    const auto x = frame.margins.start;
                    const auto y = opens && !frame.first ? std::min(preceding, from) : from;
                    if (opens && !frame.id.empty()) anchor(frame.id, axes.map(x, from, width, 0, slot));
                    const typeset::BoxRules rules{frame.top, frame.right, frame.bottom, frame.left};
                    if (frame.paints() || rules.any() || !frame.id.empty()) {
                        fragments.push_back({frame.box, parent, static_cast<int>(i), &frame, rules, x, width, y, to, opens && frame.first,
                                             closes && frame.last, ink, open_range, frame.shift_x, frame.shift_y,
                                             frame.id.empty() ? nullptr : &frame.id});
                        parent = frame.box;
                    }
                    if (opens) from += frame.opening;
                    if (closes) to -= frame.closing;
                }
                if (!own) return;
                const typeset::BoxRules rules{b.top_rule, b.inline_end_rule, b.bottom_rule, b.inline_start_rule};
                if (b.paints() || rules.any() || !b.id.empty())
                    fragments.push_back({(std::uint64_t{1} << 32) | block, parent, typeset::own_level, &b, rules,
                                         b.margins.start, b.margins.width(axes.inline_size()), from, to, opens, closes,
                                         ink, open_range, b.shift_x, b.shift_y, b.id.empty() ? nullptr : &b.id});
            };
            if (b.table) {
                const auto outer = begins ? table_beside(blocks[block], bands, top, body_limit(page), slot)
                                          : bands.clear(top, FloatSide::Both);
                top = outer + (begins ? b.pad_top : 0.f);
                const auto remaining = body_limit(page) - top - b.pad_bottom;
                if (remaining <= 0 && occupied) break;
                auto part = table_for(*b.table).page(table_position, remaining, !occupied, shortened(),
                                              axes, top, slot);
                if (!part.next.started()) break;
                if (b.avoid_inside && (occupied || shortened()) && !can_relax && !table_position.started() &&
                    part.next.row < b.table->rows.size()) {
                    reset_table_rows();
                    break;
                }
                if (scene.commands.size() + part.commands.size() > detail::scene_command_limit)
                    throw std::length_error("Scene command limit reached");
                shaped += part.work;
                if (shaped > 500000) throw std::length_error("Shaping limit reached");
                if (!table_position.started()) {
                    const auto& pager = table_for(*b.table);
                    const auto bounds = axes.map(pager.x(), top, pager.width(), part.height, slot);
                    opening_targets(b, bounds);
                    anchor(b.id, bounds);
                }
                // One anchor per id, extended through the visible part of
                // a spanning cell. Later pages cannot mutate the first box.
                std::unordered_map<std::string_view, std::size_t> local;
                for (auto& [id, bounds] : part.anchors) {
                    if (const auto found = local.find(id); found != local.end()) {
                        auto& box = scene.anchors[found->second].bounds;
                        const auto x0 = std::min(box.x, bounds.x);
                        const auto y0 = std::min(box.y, bounds.y);
                        const auto x1 = std::max(box.x + box.width, bounds.x + bounds.width);
                        const auto y1 = std::max(box.y + box.height, bounds.y + bounds.height);
                        box = {x0, y0, x1 - x0, y1 - y0};
                    } else if (!anchors.contains(id)) {
                        local.emplace(id, scene.anchors.size());
                        anchor(id, bounds);
                    }
                }
                for (auto& cmd : part.commands) scene.commands.push_back(std::move(cmd));
                if (scrolls())
                    for (const auto& [y, rule] : part.rows)
                        scroll_stops.add(axes.map(0, top + y, 0, 0, 0).y,
                                         rule == FragmentationRule::Allow && b.avoid_inside ? FragmentationRule::Avoid : rule);
                part.anchors.clear();
                publish(part, 0, 0);
                body_ink = occupied = true;
                const bool complete = part.next.row == b.table->rows.size();
                v = top + part.height + (complete ? b.pad_bottom : 0.f);
                frames(outer, v, begins, complete, false);
                table_position = part.next;
                if (table_position.row < b.table->rows.size()) {
                    keep.finish(false);
                    break;
                }
                table_position = {};
                reset_table_rows();
                gap = b.after;
            } else if (b.figure) {
                const auto parent = bands.clear(start, b.figure->parent_clear);
                top = parent + b.pad_top;
                const auto cost = first ? paragraph_start : shaped;
                bool more_caption = false;
                const bool blocked = delay == block || !waiting.empty();
                const auto place = [&] {
                    return place_figure(b, bands, top, slot, body_limit(page) - b.pad_bottom,
                                        b.pad_top + b.pad_bottom, &more_caption);
                };
                bool placed = !blocked && place();
                if (!placed && !blocked && !occupied && chapter_top && start > 0 && !shortened()) {
                    top = b.pad_top;  // a full-page figure gives up the chapter's opening margin
                    placed = place();
                }
                if (!placed) {
                    if (!occupied && shortened()) throw typeset::ShortColumn{};
                    if (!occupied) throw typeset::Unplaceable("Figure cannot be placed on a fresh page");
                    shaped = cost;
                    atoms.clear();
                    if (options.continuous || first || more_caption) break;
                    // The queue can only replay whole floats. If another
                    // float blocked measurement, check the caption before
                    // letting subsequent prose pass it.
                    if (blocked && (!b.child_blocks.empty() || !b.pieces.empty())) {
                        ParagraphScope scratch(*this);
                        prepare_figure_caption(b);
                        if (float_parts.size() > 1 || caption_parts.size() > 1) break;
                    }
                    if (!waiting.enqueue(b, block)) break;
                    if (b.figure->in_paragraph && parent <= body_limit(page)) {
                        v = parent;
                        gap = {};
                    }
                } else {
                    if (begins && !delay && body_ink && keep.pending && !keep.cut && !keep.first_float &&
                        b.figure->side != FloatSide::None && !b.force_before && !b.force_after &&
                        !b.column_before && !b.column_after)
                        keep.first_float = block;
                    if (b.figure->side != FloatSide::None) frames(0, 0, false, false, false);
                    if (b.figure->side == FloatSide::None) {
                        top += b.pad_bottom;
                        frames(parent, top, begins, !more_caption, false);
                    }
                    if (b.figure->side == FloatSide::None || b.figure->in_paragraph) {
                        v = b.figure->in_paragraph ? parent : top;
                        gap = b.figure->side == FloatSide::None && !more_caption ? b.after : typeset::Margin();
                    }
                    body_ink = occupied = true;
                    if (more_caption) {
                        keep.finish(false);
                        break;
                    }
                }
            } else if (b.writing_mode) {
                const auto outer = bands.clear(top, FloatSide::Both);
                const auto track = b.content.width(axes.inline_size());
                const auto outer_width = b.margins.width(axes.inline_size());
                const auto& prepared = mixed_layout(b);
                const auto& ortho = prepared.plan;
                const auto it = std::ranges::lower_bound(ortho.strips, first, {},
                                                        &typeset::OrthogonalStrip::line_begin);
                if (it == ortho.strips.end() || it->line_begin != first)
                    throw std::logic_error("Invalid mixed writing-mode boundary");
                auto strip_i = static_cast<std::size_t>(it - ortho.strips.begin());
                float cursor_v = outer;
                bool emitted_any = false;
                bool completed = false;
                for (; strip_i < ortho.strips.size(); ++strip_i) {
                    const auto& st = ortho.strips[strip_i];
                    const bool is_first_strip = strip_i == 0;
                    const bool is_last_strip = strip_i + 1 == ortho.strips.size();
                    const float top_pad = is_first_strip ? b.pad_top : 0.f;
                    const float bot_pad = is_last_strip ? b.pad_bottom : 0.f;
                    const float strip_extent = st.parent_extent + top_pad + bot_pad;
                    if (cursor_v + strip_extent > body_limit(page) + 0.01f) {
                        if (occupied || emitted_any || shortened()) {
                            if (!occupied && !emitted_any && shortened()) throw typeset::ShortColumn{};
                            break;
                        }
                        throw typeset::Unplaceable("Orthogonal block exceeds page");
                    }
                    if (scene.commands.size() + st.commands.size() > detail::scene_command_limit)
                        throw std::length_error("Scene command limit reached");
                    if (!emitted_any) {
                        if (!first) paragraph_start = shaped;
                        shaped = paragraph_start + prepared.cost;
                        if (shaped > 500000) throw std::length_error("Shaping limit reached");
                    }
                    const auto border_box = axes.map(b.margins.start, cursor_v, outer_width, strip_extent, slot);
                    const auto content_box = axes.map(b.content.start, cursor_v + top_pad, track,
                                                      st.parent_extent, slot);
                    if (is_first_strip) {
                        opening_targets(b, border_box);
                        anchor(b.id, border_box);
                    }
                    publish(st, content_box.x, content_box.y);
                    if (scrolls()) {
                        if (!is_first_strip) scroll_stops.add(border_box.y, FragmentationRule::Allow);
                        scroll_stops.keep(content_box.y, content_box.y + content_box.height);
                    }
                    frames(cursor_v, cursor_v + strip_extent, is_first_strip, is_last_strip, true);
                    for (auto cmd : st.commands) {
                        typeset::translate_command(cmd, content_box.x, content_box.y);
                        scene.commands.push_back(std::move(cmd));
                    }
                    cursor_v += strip_extent;
                    v = cursor_v;
                    body_ink = occupied = emitted_any = true;
                    if (is_last_strip) {
                        completed = true;
                        first = 0;
                    } else {
                        first = st.line_end;
                    }
                }
                if (!completed) {
                    if (emitted_any) keep.finish(false);
                    break;
                }
                gap = b.after;
            } else {
                const auto outer_width = b.margins.width(axes.inline_size());
                const auto content_top = top + (first ? 0.f : b.pad_top);
                // Every text line is at least the block strut high. Defer
                // shaping only when an actual line is guaranteed. An empty
                // anchor or collapsed whitespace can still fit at the edge.
                if (occupied && !first && content_top + b.leading > body_limit(page) &&
                    std::ranges::any_of(b.pieces, [&](const auto& piece) {
                        return piece.newline || piece.image || piece.math ||
                            std::ranges::any_of(piece.base, [&](const Span& s) {
                                return !whitespace(content(s));
                            });
                    })) break;
                const auto cost = first ? paragraph_start : shaped;
                bool through = false;
                typeset::NotePage suffix;
                const bool splittable = linked && !b.avoid_inside;
                const auto begin = fit_lines(b, bands, content_top, !occupied && !shortened(), slots, page,
                                             !waiting.empty(), splittable ? &suffix : nullptr, can_relax);
                if (!atoms.empty()) {
                    if (slots.empty()) {
                        if (!first) {
                            atoms.clear();
                            measures.clear();
                            shaped = cost;
                        }
                        break;
                    }
                    if (!first && !b.opening_ids.empty())
                        opening_targets(b, axes.map(b.margins.start, content_top, outer_width, 0, slot));
                    const bool finishes = begin + slots.size() == lines.size();
                    const float frag_end = slots.back().y + lines[begin + slots.size() - 1].extent +
                                           (finishes ? b.pad_bottom : 0.f);
                    frames(top, frag_end, begins, finishes, true);
                    const auto start_anchor = scene.anchors.size();
                    if (!first) {
                        const auto h = slots.back().y + lines[begin + slots.size() - 1].extent - content_top;
                        const auto bounds = axes.map(b.margins.start, content_top, outer_width, h, slot);
                        anchor(b.id, bounds);
                        anchor(b.footnote_id, bounds, &b.footnote_text);
                    }
                    const auto end_anchor = scene.anchors.size();
                    const auto ink_begin = scene.commands.size();
                    for (std::size_t k = 0; k < slots.size(); ++k) {
                        if (k % 128 == 0) platform.check_cancelled();
                        if (splittable && finishes &&
                            k >= b.orphans && slots.size() - k == b.widows &&
                            scene.commands.size() > ink_begin) {
                            // A shorter, legal tail beats moving a whole
                            // paragraph. Keep only the surviving note calls.
                            keep.cut = save_cut(bands.clear(v, FloatSide::Both), waiting, suffix);
                            keep.last_heading = false;
                            keep.cut->start_anchor = start_anchor;
                            keep.cut->end_anchor = end_anchor;
                            keep.cut->fragment = axes.map(b.margins.start, content_top, outer_width,
                                                          v - content_top, slot);
                            keep.cut->own_fragments = own_fragments;
                            keep.cut->fragment_bottom = v;
                        }
                        const auto& line = lines[begin + k];
                        result.line(line.extent);
                        paint_line(b, line, slots[k], slot);
                        if (scrolls()) {
                            const auto top = axes.map(0, slots[k].y, 0, 0, 0).y, at = top - line.reach;
                            const auto n = begin + k;
                            if (n) scroll_stops.add(at, b.avoid_inside || n < b.orphans || lines.size() - n < b.widows
                                                        ? FragmentationRule::Avoid : FragmentationRule::Allow);
                            scroll_stops.keep(at, top + line.extent - (n + 1 < lines.size() ? lines[n + 1].reach : 0.f));
                        }
                        v = slots[k].y + line.extent;
                    }
                    occupied = true;
                    const bool has_ink = scene.commands.size() > ink_begin;
                    body_ink |= has_ink;
                    if (begin + slots.size() < lines.size()) {
                        // A leading line break consumes space without
                        // satisfying the preceding heading's keep.
                        if (has_ink) keep.finish(false);
                        break;
                    }
                    v += b.pad_bottom;
                } else {
                    // A spacer taller than the page ends with it.
                    const auto end = std::min(content_top + b.empty_height + b.pad_bottom, page_limit());
                    if (end > body_limit(page) && occupied) break;
                    if (end > column_limit && shortened()) throw typeset::ShortColumn{};
                    const auto bounds = axes.map(b.margins.start, top, outer_width, end - top, slot);
                    opening_targets(b, bounds);
                    anchor(b.id, bounds);
                    frames(top, end, true, true, true);
                    if (end == start) {  // its margins adjoin through it
                        gap.join(b.before);
                        gap.join(b.after);
                        through = true;
                    } else {
                        v = end;
                    }
                    occupied |= v > 0;
                }
                if (!through) gap = b.after;
            }
            keep.finish(linked);
            if (opening && !linked) {
                notes.share_after_floats(page, bands.clear(v, FloatSide::Both));
                opening = false;
            }
            forced = b.force_after || b.column_after ||
                     (b.table && (b.table->rows.back().force_after || b.table->rows.back().column_after));
            for (const auto& edge : b.closing_ids) {
                const auto start = anchor_starts.find(edge.id);
                if ((edge.height <= 0 && edge.ceiling < 0) || start == anchor_starts.end() ||
                    start->second.slot != slot || start->second.column != axes.column) continue;
                const float content = v - edge.lead - start->second.v, missing = edge.height - content;
                const bool over = edge.ceiling >= 0 && content - edge.ceiling > .5f;
                const bool cuts = over && (options.fixed_canvas ||
                                           (edge.cuts && !text_below(start->second.commands, start->second.v + edge.ceiling, slot)));
                if (over && !cuts)
                    warn("Approximated layout: a box grows with content taller than its height");
                float grown = 0;
                if (cuts) grown = edge.ceiling - content;  // its content runs out of it
                else if (edge.height > 0 && missing >= .5f)
                    grown = std::max(v, std::min(v + missing, body_limit(page))) - v;
                v += grown;
                for (auto i = own_fragments; i < fragments.size(); ++i)
                    if (fragments[i].closes && fragments[i].level >= edge.level) fragments[i].bottom += grown;
            }
            if (!b.closing_ids.empty()) block_closed(b, v, slot);
            ++block;
            reflow.reset();
            frozen.reset();
            chosen.clear();
            atoms.clear();
            measures.clear();
            first = 0;
        }
        if (keep.pending && keep.cut) {
            v = apply_cut(std::move(*keep.cut), waiting, page);
        } else if (keep.pending && keep.first_float && block < blocks.size() &&
                   !blocks[block].table && !blocks[block].figure &&
                   blocks[block].clear == FloatSide::None && !blocks[block].force_after) {
            return keep.first_float;
        } else {
            v = bands.clear(v, FloatSide::Both);
        }
        if (shortened() && (!occupied || (keep.pending && !keep.cut))) throw typeset::ShortColumn{};
        notes.paint(page, v, scene, axes, slot, [&](const auto& id, Box box, const auto* text) {
            anchor(id, box, text);
        }, [this](const typeset::LocalTargets& targets, float dx, float dy) { publish(targets, dx, dy); });
        ended = block == blocks.size() && waiting.empty() && !notes.continues(page);
        if (ended)
            for (const auto& id : keep_edges.trailing_ids)
                anchor(id, axes.map(0, v, axes.inline_size(), 0, slot));
        // A line that overflows an empty page (M3 A) is clipped with it.
        result.used[axes.column] = std::min(static_cast<float>(v + page.height), page_limit());
        // The last margin is space at the end of the surface, as far as it
        // reaches past the body's own.
        bottom = v + (ended && options.continuous && !axes.vertical() ? std::max(0.f, gap - axes.collapsing_end) : 0.f);
        if (waiting.empty()) reflow.reset();
        notes.stage(std::move(page));
        deferred = std::move(waiting);
        return {};
    }
};

PageCursor::PageCursor(const std::string& source, const std::string& path, float w, float h,
                       Platform& platform, FontResolver resolve, PageOptions options,
                       const std::string& css, const std::string& language)
    : PageCursor(source, path, w, h, platform, std::move(resolve), std::move(options), css, language, {}) {}

PageCursor detail::CursorAccess::open(const std::string& source, const std::string& path, float w, float h,
                                    Platform& platform, FontResolver resolve, PageOptions options,
                                    const std::string& css, const std::string& language, const PageSetup& setup) {
    return {source, path, w, h, platform, std::move(resolve), std::move(options), css, language, setup};
}

PageCursor::PageCursor(const std::string& source, const std::string& path, float w, float h,
                       Platform& platform, FontResolver resolve, PageOptions options,
                       const std::string& css, const std::string& language, const detail::PageSetup& setup)
    : impl_(std::make_unique<Impl>(w, h, platform, std::move(resolve), options)) {
    if (setup.scene) *setup.scene = &impl_->scene;
    impl_->preview_heights = setup.preview_heights;
    impl_->preview = setup.preview;
    impl_->input.text(source);
    impl_->input.text(path);
    impl_->input.text(css);
    impl_->input.number(platform.device_scale());
    detail::with_styled_document(source, path, w, h, platform, css, language,
        options.stage_ready, [&](const auto& root, Scene&& scene, const auto& lang) {
            if (setup.inspect) setup.inspect(root);
            if (setup.stack_vertical && options.continuous && !options.fixed_canvas &&
                options.writing_mode.value_or(typeset::document_writing_mode(root)) != WritingMode::HorizontalTb)
                options.continuous = impl_->options.continuous = false;
            auto model = typeset::read_model(root, scene, platform, path, options, w, h, setup);
            detail::collect_reading_order(root, scene, platform, path);
            impl_->initialize(std::move(model), std::move(scene), lang);
        }, options.writing_mode);
}
PageCursor::~PageCursor() = default;
PageCursor::PageCursor(PageCursor&&) noexcept = default;
PageCursor& PageCursor::operator=(PageCursor&&) noexcept = default;
WritingMode PageCursor::writing_mode() const { return impl_->axes.mode; }
ColumnLayout PageCursor::columns() const {
    const auto& axes = impl_->axes;
    return {axes.columns, axes.inline_size(), axes.column_gap, axes.column_fill, axes.reverse_columns};
}
const Scene& PageCursor::scene() const { return impl_->scene; }
bool PageCursor::done() const { return impl_->ended; }
std::size_t PageCursor::pages_emitted() const { return impl_->pages; }
bool PageCursor::next() { return impl_->next(); }
std::vector<std::uint8_t> PageCursor::checkpoint(std::string_view revision) const {
    const auto& cursor = *impl_;
    if (!cursor.pages || cursor.ended || cursor.options.continuous)
        throw std::logic_error("Checkpoint needs a non-final page");
    detail::CheckpointWriter writer;
    writer.word(Impl::magic);
    writer.wide(cursor.identity(revision));
    writer.word(cursor.pages);
    writer.word(cursor.block);
    writer.word(cursor.first);
    writer.word(cursor.first ? cursor.paragraph_start : cursor.shaped);
    writer.word(cursor.first ? cursor.measures.size() : 0);
    if (cursor.first) {
        for (float width : cursor.measures) writer.number(width);
        writer.number(cursor.blocks[cursor.block].beside_shift.start);
        writer.number(cursor.blocks[cursor.block].beside_shift.end);
    }
    writer.word(cursor.table_position.row);
    writer.word(cursor.table_position.part);
    writer.number(cursor.table_position.opening);
    cursor.notes.save(writer);
    if (cursor.has_floats) cursor.deferred.save(writer, cursor.frozen);
    const auto prefix = serialize_scene(cursor.scene);
    writer.data.insert(writer.data.end(), prefix.begin(), prefix.end());
    writer.wide(detail::checksum(writer.data));
    return std::move(writer.data);
}

void PageCursor::restore(std::span<const std::uint8_t> bytes, std::string_view revision) {
    auto& cursor = *impl_;
    if (cursor.pages || cursor.options.continuous)
        throw std::logic_error("Restore needs a new paginated cursor");
    cursor.platform.check_cancelled();
    if (bytes.size() < 52 || bytes.size() > 256U * 1024U * 1024U + 64 + 4 * Impl::max_measures +
        8 * typeset::NotePager::max_parts + 8 * DeferredFloats::frozen_limit + 4 * DeferredFloats::capacity + 24)
        throw std::invalid_argument("Invalid layout checkpoint size");
    detail::CheckpointReader reader{bytes.first(bytes.size() - 8)};
    if (reader.word() != Impl::magic || reader.wide() != cursor.identity(revision) ||
        detail::CheckpointReader{bytes.last(8)}.wide() != detail::checksum(bytes.first(bytes.size() - 8)))
        throw std::invalid_argument("Corrupt or incompatible layout checkpoint");
    const auto pages = reader.word(), block = reader.word(), first = reader.word();
    const auto shaped = reader.word();
    const auto count = reader.word();
    if (count > Impl::max_measures || (count && !first))
        throw std::invalid_argument("Invalid checkpoint line widths");
    std::vector<float> measures;
    for (std::size_t i = 0; i < count; ++i) {
        const auto width = reader.number();
        if (!(width > 0 && width <= (cursor.axes.vertical() ? cursor.axes.height : cursor.axes.width)))
            throw std::invalid_argument("Invalid checkpoint measure");
        measures.push_back(width);
    }
    detail::InlineInsets beside;
    if (first) {
        beside.start = reader.number();
        beside.end = reader.number();
        const auto fits = [&](float x) { return std::isfinite(x) && std::abs(x) <= 100000; };
        if (!fits(beside.start) || !fits(beside.end) || block >= cursor.blocks.size() ||
            ((beside.start || beside.end) && !cursor.blocks[block].beside))
            throw std::invalid_argument("Invalid checkpoint box position");
    }
    const typeset::TablePosition position{reader.word(), reader.word(), reader.number()};
    if (!(position.opening >= 0 && position.opening <= cursor.axes.block_size()) ||
        (position.opening && !position.part))
        throw std::invalid_argument("Invalid opening table height");
    if (position.started() && (first || block >= cursor.blocks.size() || !cursor.blocks[block].table))
        throw std::invalid_argument("Invalid table block checkpoint");
    auto pending = cursor.notes.read(reader);
    DeferredFloats waiting;
    auto frozen = cursor.has_floats ? waiting.read(reader, cursor.blocks, block, first, position.started())
                                    : DeferredFloats::Frozen{};
    auto prefix = deserialize_scene(reader.data);
    if (pages == 0 || pages > 65535 || block > cursor.blocks.size() || shaped > 500000 ||
        (block == cursor.blocks.size() && ((pending.empty() && waiting.empty()) || first)))
        throw std::invalid_argument("Invalid layout checkpoint boundary");
    const auto opening = cursor.requested_side(0, 0, {});
    const auto next_side = waiting.empty() && pending.empty()
        ? cursor.requested_side(block, first, position) : FragmentationPageSide::Any;
    auto prefix_report = typeset::validate_checkpoint_prefix(prefix, {
        cursor.scene, cursor.axes, pages, opening, next_side,
        cursor.nodes, cursor.hidden_nodes, cursor.partly_hidden, cursor.header_nodes,
        cursor.marker_texts, cursor.image_sources, Impl::max_link_bytes, cursor.generated_corpus
    });
    auto& consumed = prefix_report.consumed;
    auto& anchors = prefix_report.anchors;
    const auto link_bytes = prefix_report.link_bytes;
    if (first && cursor.blocks[block].beside) {
        cursor.shift_beside(cursor.blocks[block], beside);
        if (!(cursor.blocks[block].content.width(cursor.axes.inline_size()) > 0))
            throw std::invalid_argument("Invalid checkpoint box position");
    }
    cursor.shaped = shaped;
    cursor.measures = std::move(measures);
    cursor.frozen = std::move(frozen);
    try {
        cursor.platform.check_cancelled();
        cursor.validate_tables(block, position, consumed);
        const typeset::OrthogonalPlan* ortho_resume = nullptr;
        if (first) {
            if (cursor.blocks[block].table) throw std::invalid_argument("Table has paragraph checkpoint");
            const auto& paragraph = cursor.blocks[block];
            if (paragraph.figure) {
                if ((paragraph.child_blocks.empty() && paragraph.pieces.empty()) ||
                    !cursor.measures.empty() || cursor.frozen || !waiting.empty())
                    throw std::invalid_argument("Interrupted atomic figure");
                cursor.prepare_figure_caption(paragraph);
                if (paragraph.child_blocks.empty()) cursor.caption_at(first);
                else if (first >= cursor.float_parts.size())
                    throw std::invalid_argument("Invalid float continuation");
            } else if (paragraph.writing_mode) {
                const auto& prepared = cursor.mixed_layout(paragraph);
                ortho_resume = &prepared.plan;
                cursor.paragraph_start = shaped;
                cursor.shaped += prepared.cost;
                if (cursor.shaped > 500000) throw std::length_error("Shaping limit reached");
                const bool valid_boundary = std::ranges::any_of(ortho_resume->strips,
                    [&](const auto& st) { return st.line_begin == first && first > 0; });
                if (!valid_boundary) throw std::invalid_argument("Invalid orthogonal continuation");
            } else {
                const float width = paragraph.content.width(cursor.axes.inline_size());
                if (std::ranges::any_of(cursor.measures, [&](float w) { return w > width; }))
                    throw std::invalid_argument("Measure exceeds paragraph width");
                // A long word ends where it did on the page before.
                const auto& content = paragraph.content;
                const Impl::RoomAfter room{cursor, width + (paragraph.rtl ? content.start : content.end)};
                cursor.prepare(paragraph, width, nullptr, !waiting.empty());
                if (first >= cursor.atoms.size() || !cursor.atoms[first - 1].line_end)
                    throw std::invalid_argument("Invalid interrupted line");
                if (cursor.frozen && (cursor.frozen->size() >= cursor.lines.size() ||
                    cursor.lines[cursor.frozen->size()].begin > first))
                    throw std::invalid_argument("Invalid frozen paragraph prefix");
            }
        }
        if (cursor.has_floats || (first && cursor.blocks[block].figure)) {
            typeset::BodyCoverage coverage;
            if (first && cursor.blocks[block].figure && !cursor.blocks[block].figure->caption_before)
                for (const auto& img : cursor.blocks[block].figure->images) ++coverage.images[img.path];
            if (first && cursor.blocks[block].figure && !cursor.blocks[block].child_blocks.empty()) {
                for (std::size_t i = 0; i < first; ++i) {
                    for (const auto& child : cursor.float_parts[i].children) {
                        if (!child.images.empty())
                            for (const auto& img : child.block->figure->images) ++coverage.images[img.path];
                        for (const auto& line : child.lines)
                            for (const auto& cmd : line.commands) coverage.add(cmd);
                    }
                }
            } else if (ortho_resume) {
                for (const auto& st : ortho_resume->strips) {
                    if (st.line_end > first) break;
                    for (const auto& cmd : st.commands) coverage.add(cmd);
                }
            } else {
                for (std::size_t i = 0; i < first; ++i) {
                    const auto& a = cursor.atoms[i];
                    if (a.newline || (a.line_end && a.space)) continue;
                    for (const auto& cell : a.base.cells) {
                        if (cell.hidden) continue;
                        if (cell.math) for (const auto& command : cell.math->commands) coverage.add(command);
                        else coverage.add(cell.command);
                    }
                    for (const auto& cell : a.annotation.cells) if (!cell.hidden) coverage.add(cell.command);
                }
            }
            if (cursor.comparable(block))
                coverage.verify(cursor.blocks, block, waiting, prefix, cursor.nodes, consumed, cursor.platform);
        } else if (ortho_resume) {
            const Command* expected = nullptr;
            for (const auto& st : ortho_resume->strips) {
                if (st.line_end > first) break;
                for (const auto& cmd : st.commands)
                    if (cmd.text_node && !whitespace(cmd.text)) expected = &cmd;
            }
            auto tail = prefix.commands.rbegin();
            while (tail != prefix.commands.rend() &&
                   (!tail->text_node || cursor.notes.owns(tail->text_node) || whitespace(tail->text)))
                ++tail;
            if (expected) {
                if (tail == prefix.commands.rend() ||
                    tail->text_node != expected->text_node || tail->source_end != expected->source_end)
                    throw std::invalid_argument("Invalid orthogonal continuation");
            } else if (!cursor.follows(prefix, block, 0)) {
                throw std::invalid_argument("Invalid orthogonal continuation");
            }
        } else if (!position.started() && !cursor.follows(prefix, block, first))
            throw std::invalid_argument("Invalid paragraph continuation");
        cursor.notes.restore(std::move(pending), prefix, consumed, cursor.nodes);
    } catch (...) {
        cursor.mixed.reset();
        cursor.shaped = cursor.paragraph_start = cursor.first = 0;
        cursor.scene.commands.clear();
        cursor.table.reset();
        cursor.measures.clear();
        cursor.reflow.reset();
        cursor.frozen.reset();
        cursor.chosen.clear();
        cursor.atoms.clear();
        throw;
    }
    cursor.deferred = std::move(waiting);
    cursor.block = block;
    cursor.table_position = position;
    cursor.first = first;
    cursor.pages = pages;
    cursor.anchors = std::move(anchors);
    cursor.scene.commands = std::move(prefix.commands);
    cursor.scene.math = std::move(prefix.math);
    cursor.scene.anchors = std::move(prefix.anchors);
    cursor.scene.links = std::move(prefix.links);
    cursor.link_bytes = link_bytes;
    cursor.scene.media_regions = std::move(prefix.media_regions);
    cursor.scene.horizontal_scroll_regions = std::move(prefix.horizontal_scroll_regions);
    for (const auto& region : cursor.scene.media_regions)
        cursor.media_sources += 1 + region.alternative_sources.size();
    cursor.scene.fragmentation_breaks = std::move(prefix.fragmentation_breaks);
    cursor.scene.column_fragments = std::move(prefix.column_fragments);
    cursor.scene.height = prefix.height;
    // What the reader was told about the pages before, in that order.
    auto notes = std::move(prefix.warnings);
    for (auto& note : cursor.scene.warnings)
        if (notes.size() < 64 && std::ranges::find(notes, note) == notes.end()) notes.push_back(std::move(note));
    cursor.scene.warnings = std::move(notes);
}

PageStream::PageStream(PageCursor cursor) : cursor_(std::move(cursor)) {
    if (!cursor_.impl_ || cursor_.impl_->pages || cursor_.impl_->options.continuous)
        throw std::invalid_argument("PageStream requires a fresh paginated cursor");
    cursor_.impl_->streaming = true;
}

const Scene& PageStream::page() const {
    if (!pages_emitted()) throw std::logic_error("No committed page");
    return cursor_.scene();
}

bool PageStream::next() {
    if (done()) return false;
    if (!pages_emitted()) return cursor_.next();
    auto& c = *cursor_.impl_;
    auto& scene = c.scene;
    // Hold the previous slot until the next transaction commits. The model
    // borrows text and font storage, so leave chapter data in place.
    Scene previous;
    auto opening = scene.fragmentation_breaks.back();
    opening.y = 0;
    previous.fragmentation_breaks.push_back(opening);
    const auto exchange = [&]() noexcept {
        previous.commands.swap(scene.commands);
        previous.column_fragments.swap(scene.column_fragments);
        previous.fragmentation_breaks.swap(scene.fragmentation_breaks);
        previous.anchors.swap(scene.anchors);
        previous.links.swap(scene.links);
        previous.media_regions.swap(scene.media_regions);
        previous.horizontal_scroll_regions.swap(scene.horizontal_scroll_regions);
        previous.math.swap(scene.math);
    };
    exchange();
    c.retired_commands += previous.commands.size();
    c.retired_links += previous.links.size();
    c.retired_media += previous.media_regions.size();
    try {
        return cursor_.next();
    } catch (...) {
        c.retired_commands -= previous.commands.size();
        c.retired_links -= previous.links.size();
        c.retired_media -= previous.media_regions.size();
        exchange();
        throw;
    }
}

Scene PageCursor::take_prefix() && {
    if (!impl_ || !impl_->pages) throw std::logic_error("No confirmed prefix");
    auto owner = std::move(impl_);
    return std::move(owner->scene);
}

Scene PageCursor::finish() {
    while (next()) {}
    return std::move(impl_->scene);
}

} // namespace bookcore::html
