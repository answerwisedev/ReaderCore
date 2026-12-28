#include "html_page_stack.h"
#include "html_scene_limits.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <unordered_map>
#include <utility>

namespace bookcore::html::typeset {

ChildEdges child_edges(const Block& b) {
    if (!b.figure || b.figure->text_only) return {b.before, b.after};
    const auto& m = b.figure->margin;
    ChildEdges edges{joined(b.before, Margin(m.top)), joined(b.after, Margin(m.bottom))};
    if (b.pad_top > 0) edges.before = b.before, edges.lead = b.pad_top + std::max(0.f, m.top);
    if (b.pad_bottom > 0) edges.after = b.after, edges.trail = b.pad_bottom + std::max(0.f, m.bottom);
    return edges;
}

void advance_line(LocalLine& line, const Axes& axes, float v) {
    if (v == 0) return;
    const auto delta = axes.relative(0, v, 0, 0);
    if (line.baseline >= 0) line.baseline += v;
    for (auto& command : line.commands) translate_command(command, delta.x, delta.y);
    line.each([&](Box& box) { box.x += delta.x; box.y += delta.y; });
}

namespace {

float height_of(const std::vector<LocalLine>& lines) {
    float height = 0;
    for (const auto& line : lines) height += line.height;
    return height;
}

// Boxes of a fixed width keep it in a wider or narrower track, and a caption
// follows its table.
void fit_to_track(StackedChild& item, const Block& container, float width, float planned, const StackHost& host) {
    const auto& original = *item.block;
    const float extra = width - (original.planned_track > 0 ? original.planned_track : planned);
    const auto loose = [](const auto& frame) { return frame.margins.slack() > 0; };
    const bool moves = std::abs(extra) > .01f && (original.content.slack() > 0 || original.margins.slack() > 0 ||
                                                  std::ranges::any_of(original.enclosures, loose));
    if (!original.caption_of && !moves) return;
    auto copy = std::make_shared<Block>(original);
    if (original.caption_of) {
        const auto table = std::ranges::find(container.child_blocks, original.caption_of.get(),
                                             [](const Block& b) { return b.table.get(); });
        host.fit_caption(*copy, table == container.child_blocks.end() ? nullptr : &*table, width);
    } else {
        copy->content = copy->content.in_track(extra);
        copy->margins = copy->margins.in_track(extra);
        for (auto& frame : copy->enclosures) frame.margins = frame.margins.in_track(extra);
    }
    item.block = copy.get();
    item.fitted = std::move(copy);
}

// A figure that does not float: its caption, and pictures of their own size.
void measure_figure(StackedChild& item, BlockStack& stack, float max_height, const StackHost& host) {
    using detail::inner_extent;
    const auto& child = *item.block;
    const auto& cf = *child.figure;
    const float track = child.content.width(stack.width);
    const float avail = inner_extent(inner_extent(track, cf.margin.horizontal()), cf.padding.horizontal());
    const float limit = inner_extent(inner_extent(max_height, cf.margin.vertical()), cf.padding.vertical());
    if (!(avail > 0 && limit > 0)) throw Unplaceable("Invalid nested figure dimensions inside float");

    const float max_w = cf.width > 0 ? std::min(cf.width, avail) : avail;
    float max_img_w = 0, pic_h = 0;
    item.images.reserve(cf.images.size());
    for (const auto& img : cf.images) {
        item.images.push_back(img.size(host.platform, max_w, std::numeric_limits<float>::infinity()));
        max_img_w = std::max(max_img_w, item.images.back().width + img.margin.horizontal());
        pic_h += img.margin.vertical();
    }
    const float inner_w = cf.width > 0 ? max_w : std::min(avail, max_img_w);
    item.caption_w = usable_width(inner_extent(inner_w, cf.caption_start + cf.caption_end));
    if (!child.pieces.empty()) {
        item.lines = host.layout(child, item.caption_w, 0).lines;
        if (item.lines.size() > 1 && !(child.asked_width > 0)) stack.one_line = false;
        item.caption_h = height_of(item.lines);
    }
    const float label = item.caption_h + cf.caption_gap + cf.caption_after;
    item.fig_w = inner_w + cf.padding.horizontal();
    item.fig_h = item.box_height = pic_h + label + cf.padding.vertical();
    item.fig_x = child.content.start + cf.margin.left;
    if (cf.auto_start) item.fig_x += (avail - inner_w) / (cf.auto_end ? 2.f : 1.f);
    item.picture_y = cf.padding.top + (cf.caption_before ? label : 0.f);
    item.caption_y = cf.padding.top + cf.caption_gap + (cf.caption_before ? 0.f : pic_h);
}

} // namespace

BlockStack stack_children(const Block& container, float width, float planned, float max_height, const StackHost& host) {
    BlockStack stack;
    stack.width = width;
    stack.children.reserve(container.child_blocks.size());
    StackCursor at;
    double pictures = 0;  // so far, at their natural size
    std::unordered_map<std::uint32_t, float> starts;  // of the boxes with a declared height

    for (const auto& original : container.child_blocks) {
        host.platform.check_cancelled();
        StackedChild item;
        item.block = &original;
        fit_to_track(item, container, width, planned, host);
        const auto& child = *item.block;
        const auto edges = child_edges(child);
        item.lead = edges.lead;
        item.trail = edges.trail;

        // Text in a box of a given width does not make the container wider,
        // nor does a caption, which has the width of its table.
        const auto widen = [&](float inner) {
            if (original.caption_of) return;
            stack.widest = std::max(stack.widest, child.asked_width > 0 ? child.asked_width :
                                                  inner + child.content.start + child.content.end);
        };
        const bool figure = child.figure && !child.figure->text_only;
        if (figure) {
            measure_figure(item, stack, max_height, host);
            widen(item.fig_w + child.figure->margin.horizontal());
        } else {
            if (child.table || !child.pieces.empty()) {
                // Without any room the content runs over the edge.
                auto laid = host.layout(child, usable_width(child.content.width(width)), child.content.start);
                item.lines = std::move(laid.lines);
                if (item.lines.size() > 1 && !(child.asked_width > 0) && !original.caption_of) stack.one_line = false;
                if (original.caption_of) for (auto& line : item.lines) line.baseline = -1;
                widen(laid.widest);
            } else if (child.asked_width > 0) {
                widen(0);
            }
            item.box_height = child.pad_top + (item.lines.empty() ? child.empty_height : height_of(item.lines)) +
                              child.pad_bottom;
        }

        const bool empty = !figure && item.lines.empty() && !(item.box_height > 0);
        const float gap = at.gap(edges.before);
        const float top = at.bottom() + gap, reached = static_cast<float>(pictures);
        for (const auto& image : item.images) pictures += image.height;
        for (const auto& edge : child.anchor_ids) starts[edge.id] = top + reached + edge.lead;
        for (const auto& edge : child.closing_ids) {
            const auto start = starts.find(edge.id);
            if (start == starts.end()) continue;
            // The margins of an empty block at the end adjoin the box's own.
            const float end = (empty ? at.bottom() : top + item.lead + item.box_height + item.trail) +
                              static_cast<float>(pictures) + item.growth();
            const float content = std::max(0.f, end - edge.lead - start->second);
            if (edge.ceiling >= 0 && content - edge.ceiling > .5f)
                host.note("Approximated layout: a box grows with content taller than its height");
            if (edge.height > 0 && edge.height - content >= .5f) item.grown.push_back({edge.level, edge.height - content});
        }
        if (empty && item.grown.empty()) {
            // Still where its anchors point to.
            item.top = at.bottom();
            at.pass(edges.before, edges.after);
        } else {
            const bool opens = std::ranges::any_of(child.closing_ids, [&](const auto& edge) {
                return std::ranges::any_of(child.anchor_ids, [&](const auto& start) { return start.id == edge.id; });
            });
            item.gap = empty && !opens ? 0.f : gap;
            item.top = at.bottom() + item.gap + item.lead;
            at.place(item.gap + item.lead + item.box_height + item.trail + item.growth(), edges.after);
        }
        stack.children.push_back(std::move(item));
    }
    stack.trailing = at.trailing();
    stack.height = at.bottom() + stack.trailing;
    return stack;
}

namespace {

// Decorated containers inside a cell (M3 A). Each line of an enclosed
// block paints its strip of every enclosure, outermost first, beneath
// its content, so a row cut between lines keeps the decoration on both
// sides. A fragment spans its block, including the gap from the
// preceding sibling unless it opens the container.
void paint_strips(const StackedChild& item, std::vector<LocalLine>& lines, float shift, float width, const Axes& axes,
                  const BoxNotes& note) {
    const auto& child = *item.block;
    const BoxMap map = [&](float u, float v, float a, float t) { return axes.relative(u, v, a, t); };
    for (std::size_t i = 0; i < lines.size(); ++i) {
        auto& line = lines[i];
        const bool head = i == 0, tail = i + 1 == lines.size();
        std::vector<Command> strip;
        float from = head ? shift : 0.f, to = line.height - (tail ? item.growth() : 0.f);
        for (auto n = child.enclosures.size(); n-- > 0;) {
            const auto& f = child.enclosures[n];
            const float top = head && f.first ? from : 0.f;
            const float bottom = to + (tail ? item.growth(static_cast<int>(n)) : 0.f);
            const Box area{f.margins.start, top, width - f.margins.start - f.margins.end, bottom - top};
            paint_box(f, {f.top, f.right, f.bottom, f.left}, map, area,
                      {true, true, head && f.first, tail && f.last}, axes.block_size(), strip, note);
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

} // namespace

std::vector<LocalLine> stack_lines(BlockStack stack, const Axes& axes, const BoxNotes& note) {
    std::vector<LocalLine> out;
    std::vector<std::pair<std::string, Box>> waiting;  // the anchors of empty blocks go to the next line
    for (auto& item : stack.children) {
        const auto& child = *item.block;
        if (child.figure && !child.figure->text_only) throw std::logic_error("Figure in a stack of lines");
        auto& lines = item.lines;
        const bool blank = lines.empty();
        if (blank && !(item.box_height + item.growth() > 0)) {
            const auto wait = [&](const std::string& id) {
                if (!id.empty()) waiting.emplace_back(id, axes.relative(child.margins.start, 0, child.margins.width(stack.width), 0));
            };
            for (const auto& frame : child.enclosures) if (frame.first) wait(frame.id);
            wait(child.id);
            continue;
        }
        if (blank) lines.emplace_back().height = item.box_height;
        else {
            lines.front().height += child.pad_top;
            advance_line(lines.front(), axes, child.pad_top);
            lines.back().height += child.pad_bottom;
        }
        if (!child.table && !child.id.empty())
            for (auto& line : lines)
                line.anchors.emplace_back(child.id, axes.relative(child.margins.start, 0,
                    child.margins.width(stack.width), line.height));
        // A negative margin takes from the lines before it.
        const float shift = std::max(0.f, item.gap);
        auto over = std::max(0.f, -item.gap);
        for (auto line = out.rbegin(); line != out.rend() && over > 0; ++line) {
            const auto part = std::min(over, line->height);
            line->height -= part;
            over -= part;
        }
        auto& head = lines.front();
        head.height += shift;
        head.lead += shift;
        advance_line(head, axes, shift);
        lines.back().height += item.growth();
        if (!child.enclosures.empty()) paint_strips(item, lines, shift, stack.width, axes, note);
        for (auto& anchor : std::exchange(waiting, {})) head.anchors.push_back(std::move(anchor));
        for (auto& line : lines) out.push_back(std::move(line));
    }
    if (out.empty()) return out;
    for (auto& [id, box] : waiting) {
        const auto end = axes.relative(0, out.back().height, 0, 0);
        out.back().anchors.emplace_back(std::move(id), Box{box.x + end.x, box.y + end.y, box.width, box.height});
    }
    out.back().height = std::max(0.f, out.back().height + stack.trailing);
    return out;
}

} // namespace bookcore::html::typeset
