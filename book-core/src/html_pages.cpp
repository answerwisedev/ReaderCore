#include "book/core/html_pages.h"
#include "book/core/text_itemizer.h"
#include "html_page_boxes.h"
#include "html_page_bidi.h"
#include "html_page_checkpoint.h"
#include "html_page_columns.h"
#include "html_page_deferred.h"
#include "html_page_float_box.h"
#include "html_page_keep.h"
#include "html_page_line_painter.h"
#include "html_page_list.h"
#include "html_page_math.h"
#include "html_page_model.h"
#include "html_page_notes.h"
#include "html_page_orthogonal.h"
#include "html_page_paragraph.h"
#include "html_page_scroll.h"
#include "html_page_stops.h"
#include "html_page_table.h"
#include "html_page_typography.h"
#include "html_page_vertical.h"
#include "embedded_images.h"
#include "html_scene_limits.h"
#include "html_page_input.h"
#include "html_reading_input.h"
#include "html_checkpoint.h"
#include "book/core/html_scene_cache.h"
#include "html_text.h"
#include "html_paragraph.h"

#include <deque>
#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <limits>
#include <map>
#include <optional>
#include <tuple>
#include <unordered_map>
#include <unordered_set>

namespace bookcore::html {
namespace {

using detail::FloatSide;
using detail::FloatBands;
using detail::FloatLine;
using typeset::Axes;
using typeset::Block;
using typeset::DeferredFloats;
using typeset::Span;
using typeset::whitespace;

using typeset::Atom;
using typeset::CaptionPart;
using typeset::Cell;
using typeset::InlineBoxLayout;
using typeset::LineMetrics;
using typeset::ParagraphBuffer;
using typeset::ParagraphScope;
using typeset::ReflowInput;
using typeset::WidthKey;
using typeset::has_first_line;
using typeset::intersect;
using RoomAfter = typeset::ParagraphBuilder::RoomAfter;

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

} // namespace

struct PageCursor::Impl : ParagraphBuffer {
    Axes axes;
    detail::EmbeddedImages pictures;
    Platform& platform;
    PageOptions options;
    Scene scene;
    std::string language, body_id;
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
        typeset::warn(scene, note);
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
            painter.paint_inline_box(*paint.layout, paint.u, paint.v, slot, nullptr);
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
    std::unordered_set<std::string> anchors;
    std::vector<Block> blocks;
    std::unique_ptr<typeset::TablePager> table;
    typeset::TablePosition table_position;
    std::size_t table_work = 0;
    std::unordered_set<std::uint32_t> header_nodes;
    std::unordered_set<std::string_view> marker_texts;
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

    bool scrolls() const { return typeset::scrolls(axes, options); }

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
    // Text to glyphs, to lines and to paint. The latter two share the
    // paragraph buffer, which this cursor swaps for notes, floats and cells.
    typeset::TextShaper shaper;
    typeset::ParagraphBuilder builder;
    typeset::LinePainter painter;
    detail::PrintPageMarkers<std::string> page_markers, inline_ids;
    std::unordered_map<std::string, std::uint32_t> inline_ends;
    // Border boxes of the line fragments of inline boxes with an id.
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
        : axes{w, h}, pictures(host), platform(pictures), options(opts), shaper(axes, nodes, platform, std::move(fn), options.shape_cache_bytes),
          builder(*this, axes, platform, options, shaper, links, {
              [this](const typeset::InlineBlockBox& box, float available, float leading, float room) {
                  return inline_block_cell(box, available, leading, room);
              },
              [this](const detail::InlineImage& image) { missing(image); }}),
          painter(*this, axes, platform, options, scene, {
              [this](const std::string& id, const Box& bounds) { anchor(id, bounds); },
              [this](const typeset::LocalTargets& targets, float dx, float dy, const Box* window) {
                  publish(targets, dx, dy, window);
              },
              [this] { return background_view(); }}) {}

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
        for (const auto& f : scene.fonts) shaper.define(f);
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
            builder.prepare(note, width);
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
            if (b.figure && b.figure->side != FloatSide::None) has_floats = builder.keeps_ends = true;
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
            std::string text(shaper.content(span));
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
                        const auto last = shaper.content(span).find_last_not_of(" \n\r\t\f");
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
                            const auto pos = shaper.content(*span).find_last_not_of(" \n\r\t\f");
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

    // A rollback always lands between whole inline objects, including
    // the earlier cut chosen by a heading or a page-local note.
    void truncate_commands(std::size_t end) {
        scene.commands.resize(end);
        while (!shift_ranges.empty() && shift_ranges.back().begin >= end) shift_ranges.pop_back();
        for (auto& r : shift_ranges) r.end = std::min(r.end, end);
        while (!scene.math.empty() && scene.math.back().nodes.front().command_begin >= end)
            scene.math.pop_back();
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
    void image_targets(const detail::InlineImage& image, const Box& box) {
        typeset::LocalTargets targets;
        typeset::image_targets(image, box, targets);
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
        const auto frames = painter.take_frame_boxes();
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
            void reset() { self.shaper.speak(self.language); }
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
        return typeset::page_limit(axes, options);
    }

    // A float has less room than the page around it. Its pictures shrink to
    // what its own margins, frame and padding leave them.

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
        if (f.text_only && !options.continuous) builder.prepare_within(b, caption_width, room);
        else builder.prepare(b, caption_width);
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
            float_parts = typeset::measure_float_children(b, width, limit, f.width < 0,
                stack_host([&](const Block& kid, float avail, float x) -> typeset::ChildLayout {
                    if (kid.table) return float_table(kid, avail, x, f.width >= 0);
                    if (kid.figure || options.continuous) builder.prepare(kid, avail);
                    else builder.prepare_within(kid, avail, detail::inner_extent(limit, kid.pad_top + kid.pad_bottom +
                             std::max(0.f, float(kid.before)) + std::max(0.f, float(kid.after))));
                    double widest = 0;
                    for (const auto& line : lines) widest = std::max(widest, builder.line_width(line, kid.justify));
                    return {local_lines(kid, avail, x), static_cast<float>(widest)};
                }, f.width >= 0));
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
        const typeset::BlockStack* multi_box = nullptr;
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
                width = std::min(width, static_cast<float>(builder.line_width(lines.front(), b.justify)));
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
                painter.paint_line(b, line, {cap_x, cap_y, label_width}, slot);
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

    // A deferred float changes the available width for an interrupted
    // paragraph. Freeze the published line ends (including discretionary
    // hyphens), then solve the suffix against this sheet's exclusions.
    void freeze_prefix(const Block& b, float full) {
        if (atoms.empty()) {
            shaped = paragraph_start;
            builder.prepare(b, full, nullptr, true);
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
        const RoomAfter room{builder, full + (b.rtl ? b.content.start : b.content.end)};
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
                    builder.prepare(b, full, nullptr, waiting);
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
                    double minimum = builder.line_width(line, b.justify);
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
    Cell inline_block_cell(const typeset::InlineBlockBox& box, float available, float leading = 0,
                           float highest = std::numeric_limits<float>::infinity()) {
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
                widths = cell_intrinsic(box.content, highest);
            } else if (!empty) {
                prepare_cell(box.content, std::numeric_limits<float>::max(), &widths, highest);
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
            const float tall = std::min(page_limit(), highest) - leading - frame_v - box.margin.vertical();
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
        if (!empty && (width > 0 || box.width < 0)) layout->lines = cell_lines(box.content, std::max(width, .01f),
                                                                                std::max(1.f, highest - frame_v - box.margin.vertical()));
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

    // Whether text painted since then stands below a line across the column.
    bool text_below(std::size_t from, float v, float slot) const {
        const float edge = axes.map(0, v, 0, 0, slot).y;
        return axes.vertical() || std::any_of(scene.commands.begin() + static_cast<std::ptrdiff_t>(std::min(from, scene.commands.size())),
                                              scene.commands.end(), [&](const Command& c) {
            return c.kind == CommandKind::Text && c.text != " " && c.box.y + c.box.height / 2 > edge;
        });
    }

    // A cell uses the same shaper, bidi resolver and line builder as prose.
    // Temporary work is charged exactly once when its group becomes visible,
    // including when a cache restore had to re-create a row in progress.
    void prepare_cell(const Block& b, float width, typeset::CellWidths* intrinsic = nullptr,
                      float room = std::numeric_limits<float>::infinity()) {
        const auto previous = shaped;
        shaped = 0;
        measures.clear();
        builder.prepare_within(b, width, room, intrinsic);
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
            painter.paint_line(b, line, {x, 0, width}, 0, &text);
        }
        first = 0;
        atoms.clear();
        return result;
    }

    // The content of a cell or an atomic box. Every line stays a separate
    // fragmentation unit, so a cell keeps its own progress when its row
    // continues on the next page.
    std::vector<typeset::LocalLine> cell_lines(const Block& c, float width, float room) {
        if (c.columns >= 1) return column_lines(c, width, room);
        return stacked_lines(c, width, room);
    }

    // A local multi-column container, balanced: the content is laid out
    // once at the column width; each column break is the line or block
    // boundary nearest to H * k / n, the earlier one on a tie. Margins at
    // a break are dropped, as are the first and the last one.
    std::vector<typeset::LocalLine> column_lines(const Block& c, float width, float room) {
        int n = c.columns;
        const float gap = std::max(0.f, c.column_gap);
        while (n > 1 && gap * float(n - 1) >= width) --n;
        const float column = std::max(0.f, (width - gap * float(n - 1)) / float(n));
        float trailing = 0;
        auto lines = stacked_lines(c, column, room, &trailing);
        if (lines.empty()) return lines;
        if (!c.column_keep_bottom) lines.back().height = std::max(0.f, lines.back().height - trailing);
        if (n <= 1) {
            // Separate lines still split across pages; the margins collapse
            // out as in the balanced case.
            if (auto& head = lines.front(); !c.column_keep_top && head.lead > 0) {
                typeset::advance_line(head, axes, -head.lead);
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

    std::vector<typeset::LocalLine> stacked_lines(const Block& c, float width, float room, float* trailing = nullptr) {
        if (c.child_blocks.empty()) {
            prepare_cell(c, width, nullptr, room);
            return local_lines(c, width);
        }
        const auto host = stack_host([this, room](const Block& child, float track, float x) -> typeset::ChildLayout {
            if (child.table) return {nested_table_lines(child, track, x, true, room)};
            prepare_cell(child, track, nullptr, room);
            return {local_lines(child, track, x)};
        }, true, room);
        auto stack = typeset::stack_children(c, width, width, std::numeric_limits<float>::infinity(), host);
        if (trailing) *trailing = std::max(0.f, stack.trailing);
        return typeset::stack_lines(std::move(stack), axes, host.note);
    }

    // The stack of a cell or a float. `aligned` says whether a table may
    // stand off the start of its track.
    typeset::StackHost stack_host(decltype(typeset::StackHost::layout) layout, bool aligned = true,
                                  float highest = std::numeric_limits<float>::infinity()) {
        return {platform, std::move(layout), [this, aligned, highest](Block& caption, const Block* holder, float width) {
            const auto planned = caption.caption_of;
            const auto [table, shift] = place_nested(*planned,
                holder ? typeset::usable_width(holder->content.width(width)) : width, aligned, highest);
            const typeset::TablePager pager(table, std::numeric_limits<float>::infinity(), nested_typesetter(), highest);
            fit_caption(caption, *planned, pager.x() + planned->x - planned->shift + shift, pager.width(),
                        width - planned->planned);
        }, [this](const std::string& note) { warn(note); }};
    }

    typeset::CellWidths cell_intrinsic(const Block& c, float room) {
        typeset::CellWidths result;
        for (const auto& child : c.child_blocks) {
            typeset::CellWidths widths;
            if (child.table) widths = nested_table_intrinsic(child, room);
            else if (!child.pieces.empty()) {
                prepare_cell(child, std::numeric_limits<float>::max(), &widths, room);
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
        type.intrinsic = [this](const Block& c, float room) {
            if (!c.child_blocks.empty()) return cell_intrinsic(c, room);
            typeset::CellWidths widths;
            prepare_cell(c, std::numeric_limits<float>::max(), &widths, room);
            atoms.clear();
            return widths;
        };
        type.layout = [this](const Block& c, float width, float room) { return cell_lines(c, width, room); };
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
    typeset::Table fitted_table(const typeset::Table& source, float width, float container, float highest) {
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
            const auto wanted = typeset::table_intrinsic(source, nested_typesetter(), highest).preferred;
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
    NestedTable place_nested(const typeset::Table& source, float width, bool aligned, float highest) {
        const float room = std::max(1.f, width - source.margin_start - source.margin_end);
        NestedTable out{fitted_table(source, room, width, highest)};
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

    std::vector<typeset::LocalLine> nested_table_lines(const Block& b, float width, float x, bool aligned, float highest) {
        auto [table, shift] = place_nested(*b.table, width, aligned, highest);
        table.x = x + table.margin_start + shift;
        typeset::TablePager pager(table, std::numeric_limits<float>::infinity(), nested_typesetter(), highest);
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
    typeset::ChildLayout float_table(const Block& b, float width, float x, bool aligned) {
        const auto [table, shift] = place_nested(*b.table, width, aligned, std::numeric_limits<float>::infinity());
        const typeset::TablePager pager(table, std::numeric_limits<float>::infinity(), nested_typesetter());
        return {nested_table_lines(b, width, x, aligned, std::numeric_limits<float>::infinity()),
                table.margin_start + shift + pager.x() + pager.width() + table.margin_end};
    }

    typeset::CellWidths nested_table_intrinsic(const Block& b, float room) {
        auto widths = typeset::table_intrinsic(*b.table, nested_typesetter(), room);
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
                builder.prepare(kid, avail);
                double widest = 0;
                for (const auto& line : lines) {
                    // Justified non-final lines have already been allocated
                    // the available track. Only shrink natural-width lines.
                    if (kid.justify && line.end && line.end < atoms.size() && !atoms[line.end - 1].newline) {
                        widest = avail;
                        break;
                    }
                    auto width = builder.line_width(line, false);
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
            builder.forget_widths();
            typeset::TableTypesetter type;
            type.balancing = balancing();
            type.intrinsic = [this, cache = std::map<WidthKey, typeset::CellWidths>{}](const Block& c, float room) mutable {
                std::optional<WidthKey> key;
                if (c.pieces.size() == 1 && !c.pieces.front().ruby && c.pieces.front().base.size() == 1) {
                    const auto& span = c.pieces.front().base.front();
                    const auto& style = span.style;
                    const int flags = (span.combine ? 1 : 0) | (style.space_all ? 2 : 0) |
                                      (static_cast<int>(style.hyphens) << 2) |
                                      (static_cast<int>(style.white_space) << 4) |
                                      (static_cast<int>(style.transform) << 8);
                    key.emplace(style.font, style.size, style.language, style.orientation,
                                c.language, c.rtl, flags, shaper.content(span));
                    if (auto hit = cache.find(*key); hit != cache.end()) return hit->second;
                }
                if (!c.child_blocks.empty()) return cell_intrinsic(c, room);
                typeset::CellWidths widths;
                prepare_cell(c, std::numeric_limits<float>::max(), &widths, room);
                atoms.clear();
                if (key && cache.size() < typeset::width_cache_limit) cache.emplace(*key, widths);
                return widths;
            };
            type.layout = [&](const Block& c, float width, float room) { return cell_lines(c, width, room); };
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
                                return !whitespace(shaper.content(s));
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
                        painter.paint_line(b, line, slots[k], slot);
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
                       Platform& host, FontResolver resolve, PageOptions options,
                       const std::string& css, const std::string& language, const detail::PageSetup& setup)
    : impl_(std::make_unique<Impl>(w, h, host, std::move(resolve), options)) {
    auto& platform = impl_->platform;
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
            // After the drawings of the chapter, which are counted off above.
            const auto& embedded = impl_->pictures.resources();
            scene.svgs.insert(scene.svgs.end(), embedded.begin(), embedded.end());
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
                const RoomAfter room{cursor.builder, width + (paragraph.rtl ? content.start : content.end)};
                cursor.builder.prepare(paragraph, width, nullptr, !waiting.empty());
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
