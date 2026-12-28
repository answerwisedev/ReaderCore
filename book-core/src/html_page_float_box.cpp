#include "html_page_float_box.h"
#include "html_scene_limits.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <utility>

namespace bookcore::html::typeset {

std::vector<FloatPart> split_float_lines(
    const std::vector<FloatLine>& lines, float room, std::size_t orphans, std::size_t widows,
    bool picture, bool leading, float image_margins, double image_height,
    bool continuous, Platform& platform, float first_room) {
    std::vector<FloatPart> parts;
    if (lines.empty()) return parts;
    const auto shared = detail::inner_extent(room, image_margins);
    float full = 0;
    for (const auto& line : lines) full += line.height;
    if ((picture ? full < shared : full <= room) || continuous) {
        parts.push_back({0, 0, lines.size(), full, picture});
        return parts;
    }

    // Keep the caption edge adjacent to the picture, preserving the
    // configured widow/orphan count when it leaves space for the image.
    const auto n = lines.size();
    const auto wanted = leading ? widows : orphans;
    std::size_t together = 0;
    float edge = 0;
    const auto opposite = leading ? orphans : widows;
    while (picture && together + 1 < n) {
        const auto i = leading ? n - 1 - together : together;
        if (edge + lines[i].height >= shared) break;
        // Fill spare space without further shrinking the picture or
        // leaving a lone line in the adjacent fragment.
        if (together >= wanted &&
            (n - together <= opposite || edge + lines[i].height + image_height > shared)) break;
        edge += lines[i].height;
        ++together;
    }
    if (picture && !together) throw Unplaceable("Cannot fit image and one caption line");
    FloatPart attached = picture && leading
        ? FloatPart{lines[n - together].atom, n - together, n, edge, true}
        : FloatPart{0, 0, together, edge, true};
    if (picture && !leading) parts.push_back(attached);

    const auto stop = leading ? n - together : n;
    for (auto begin = leading ? std::size_t{0} : together; begin < stop;) {
        platform.check_cancelled();
        auto end = begin;
        float h = 0;
        // A sibling such as a sidebar heading may already occupy this
        // track. Use the remaining space only for a legal opening run.
        if (!begin && first_room > 0 && first_room < room) {
            while (end < stop && h + lines[end].height <= first_room) h += lines[end++].height;
            if (end < stop && (end < orphans ||
                (stop - end < widows && stop < orphans + widows))) {
                end = 0;
                h = 0;
            }
        }
        if (end == begin)
            while (end < stop && h + lines[end].height <= room) h += lines[end++].height;
        if (end == begin) throw Unplaceable("Float line exceeds page extent");
        if (end < stop && stop - end < widows) {
            const auto move = widows - (stop - end);
            if (end - begin >= orphans + move) {
                end -= move;
                h = 0;
                for (auto i = begin; i < end; ++i) h += lines[i].height;
            }
        }
        parts.push_back({lines[begin].atom, begin, end, h, false});
        begin = end;
    }
    if (picture && leading) {
        // The maximum attached suffix minimizes the number of tracks.
        // Fill the preceding track first so prose can follow the image.
        auto& previous = parts.back();
        const float capacity = parts.size() == 1 && previous.height <= first_room ? first_room : room;
        while (n - previous.end > wanted && previous.height + lines[previous.end].height <= capacity)
            previous.height += lines[previous.end++].height;
        attached.begin = previous.end;
        attached.atom = lines[attached.begin].atom;
        attached.height = 0;
        for (auto i = attached.begin; i < n; ++i) attached.height += lines[i].height;
        parts.push_back(attached);
    }
    return parts;
}

namespace {

void fit_images(BlockStack& stack, float max_height) {
    double natural = 0;
    for (const auto& item : stack.children)
        for (const auto& image : item.images) natural += image.height;
    if (natural > 0) {
        // A scrolling surface has no height to fit: pictures keep their size
        // but still take their place above or below the caption.
        const double scale = !std::isfinite(max_height) ? 1. :
            std::min(1., double(usable_width(detail::inner_extent(max_height, stack.height))) / natural);
        double offset = 0;
        for (auto& item : stack.children) {
            item.top += static_cast<float>(offset);
            if (item.images.empty()) continue;
            const double added = detail::scale_images(item.images, scale);
            item.fig_h += static_cast<float>(added);
            item.box_height = item.fig_h;
            if (!item.block->figure->caption_before) item.caption_y += static_cast<float>(added);
            offset += added;
        }
        stack.height += static_cast<float>(offset);
    }
}

// Keep the original common image scale when the non-scaling content fits.
// Otherwise partition in reading order before sizing each track's pictures.
std::vector<BlockStack> paginate(BlockStack whole, float limit, Platform& platform) {
    std::vector<BlockStack> pages;
    const bool pictures = std::ranges::any_of(whole.children, [](const auto& child) { return !child.images.empty(); });
    if (whole.height < limit || (whole.height == limit && !pictures)) {
        fit_images(whole, limit);
        pages.push_back(std::move(whole));
        return pages;
    }

    BlockStack page;
    page.width = whole.width;
    StackCursor at;
    double natural = 0;
    const auto finish = [&] {
        if (page.children.empty()) return;
        page.trailing = at.trailing();
        page.height = at.bottom() + page.trailing;
        fit_images(page, limit);
        pages.push_back(std::exchange(page, {}));
        page.width = whole.width;
        at = {};
        natural = 0;
    };

    for (auto& item : whole.children) {
        platform.check_cancelled();
        const auto& b = *item.block;
        const auto* fig = b.figure.get();
        // Named one by one: the HarmonyOS compiler keeps bindings out of lambdas.
        const auto around = child_edges(b);
        const auto before = around.before, after = around.after;
        const auto lead = around.lead, trail = around.trail;
        const float edges = lead + trail, last = std::max(0.f, float(after));
        const float frame = fig ? fig->padding.vertical() + fig->caption_gap + fig->caption_after
                                : b.pad_top + b.pad_bottom;
        const float blank = !fig && item.lines.empty() ? b.empty_height : 0.f;
        const float room = detail::inner_extent(limit, std::max(0.f, float(before)) + last + frame + edges);
        const bool breaks_before = b.force_before || b.column_before;
        float margins = 0;
        double height = 0;
        if (fig) for (const auto& image : fig->images) margins += image.margin.vertical();
        for (const auto& image : item.images) height += image.height;
        std::vector<FloatLine> rows;
        rows.reserve(item.lines.size());
        for (const auto& line : item.lines) rows.push_back({rows.size(), line.height});
        const float first_room = page.children.empty() || breaks_before ? 0.f :
            detail::inner_extent(limit, at.bottom() + std::max(0.f, at.gap(before)) + frame + edges + last +
                                        static_cast<float>(natural));
        auto parts = split_float_lines(rows, room, b.orphans, b.widows, fig != nullptr,
            fig && fig->caption_before, margins, height, false, platform, first_room);
        if (parts.empty()) parts.push_back({0, 0, 0, 0, fig != nullptr});
        for (const auto& part : parts) {
            StackedChild child;
            child.block = &b;
            child.fitted = item.fitted;
            child.opening = part.begin == 0;
            child.closing = part.end == rows.size();
            for (auto i = part.begin; i < part.end; ++i)
                child.lines.push_back(std::move(item.lines[i]));
            child.box_height = frame + part.height + blank;
            if (fig) {
                child.fig_x = item.fig_x;
                child.fig_w = item.fig_w;
                child.caption_w = item.caption_w;
                child.caption_h = part.height;
                if (part.picture) {
                    child.images = std::move(item.images);
                    child.box_height += margins;
                }
                child.fig_h = child.box_height;
                child.caption_y = fig->padding.top + fig->caption_gap +
                    (!fig->caption_before && part.picture ? margins : 0.f);
                child.picture_y = fig->padding.top + (fig->caption_before ?
                    part.height + fig->caption_gap + fig->caption_after : 0.f);
            }
            child.lead = lead;
            child.trail = trail;
            const double pictures_here = part.picture ? height : 0;
            const auto needed = [&] {
                return at.bottom() + at.gap(before) + child.box_height + edges + last + natural + pictures_here;
            };
            if (!child.opening || breaks_before || needed() > limit) finish();
            if (!fig && child.lines.empty() && item.grown.empty() && !(child.box_height > 0)) {
                child.top = at.bottom();
                at.pass(before, after);
            } else {
                // A box taller than the page ends with it.
                if (child.closing)
                    for (float spare = std::max(0.f, static_cast<float>(limit - needed())); auto growth : item.grown) {
                        growth.size = std::min(growth.size, spare);
                        spare -= growth.size;
                        if (growth.size > 0) child.grown.push_back(growth);
                    }
                child.gap = at.gap(before);
                child.top = at.bottom() + child.gap + lead;
                at.place(child.gap + lead + child.box_height + trail + child.growth(), after);
            }
            natural += pictures_here;
            page.children.push_back(std::move(child));
            if (b.force_after || b.column_after) finish();
        }
    }
    finish();
    return pages;
}

} // namespace

std::vector<BlockStack> measure_float_children(const Block& container, float available_width, float max_height,
                                               bool auto_width, const StackHost& host) {
    auto stack = stack_children(container, available_width, available_width, max_height, host);
    // Lay out again at the exact shrink-to-fit width so center/right aligned children
    // and child box backgrounds match the tightened float box cleanly.
    if (auto_width && stack.one_line && stack.widest > 0 && stack.widest < available_width)
        stack = stack_children(container, stack.widest, available_width, max_height, host);
    return paginate(std::move(stack), max_height, host.platform);
}

void paint_float_children(
    const BlockStack& stack, const Axes& axes, float x, float y, float slot, Scene& scene,
    const std::function<void(const std::string&, const Box&)>& anchor,
    const std::function<void(const Block&, const Box&)>& opening_targets,
    const PublishTargets& publish,
    const std::function<void(const detail::InlineImage&, const Box&)>& image_targets, const BoxNotes& note) {
    const BoxMap map = [&](float u, float v, float a, float t) { return axes.map(u, v, a, t, slot); };
    const auto begin = scene.commands.size();
    std::vector<BoxFragment> fragments;
    for (std::size_t index = 0; index < stack.children.size(); ++index) {
        const auto& item = stack.children[index];
        const auto& child = *item.block;
        const auto* figure = child.figure && !child.figure->text_only ? child.figure.get() : nullptr;
        const float child_top = y + item.top;
        const auto ink = scene.commands.size(), own = fragments.size();

        // What is between two children belongs to the boxes around both.
        const float reach = index ? std::max(0.f, item.gap) : 0.f;

        // This child's stretch of the boxes around it, outermost first.
        float from = child_top - item.lead, to = child_top + item.box_height + item.trail;
        std::uint64_t parent = 0;
        for (auto n = child.enclosures.size(); n-- > 0;) {
            const auto& frame = child.enclosures[n];
                        const bool opens = item.opening && frame.first, closes = item.closing && frame.last;
            fragments.push_back({frame.box, parent, static_cast<int>(n), &frame,
                                 {frame.top, frame.right, frame.bottom, frame.left},
                                 x + frame.margins.start, frame.margins.width(stack.width),
                                 opens ? from : from - reach, to + item.growth(static_cast<int>(n)), opens, closes, ink, ink, 0, 0,
                                 frame.id.empty() ? nullptr : &frame.id});
            parent = frame.box;
            if (opens) from += frame.opening;
            if (closes) to -= frame.closing;
        }
        const float bx = x + (figure ? item.fig_x : child.margins.start);
        const float bw = figure ? item.fig_w : child.margins.width(stack.width);
        const float top = figure ? child_top : from;
        const float bottom = (figure ? child_top + item.box_height : to) + item.growth(own_level);
        const auto bounds = map(bx, top, bw, std::max(0.f, bottom - top));
        if (item.opening) {
            opening_targets(child, bounds);
            anchor(child.id, bounds);
        }
        fragments.push_back({(std::uint64_t{1} << 32) | index, parent, own_level, &child,
                             {child.top_rule, child.inline_end_rule, child.bottom_rule, child.inline_start_rule},
                             bx, bw, top, bottom, item.opening, item.closing, ink, ink, 0, 0, nullptr});

        const auto paint_lines = [&](float line_x, float line_y) {
            for (const auto& line : item.lines) {
                const auto origin = map(line_x, line_y, 0, 0);
                if (scene.commands.size() + line.commands.size() > detail::scene_command_limit)
                    throw std::length_error("Scene command limit reached");
                for (auto cmd : line.commands) {
                    translate_command(cmd, origin.x, origin.y);
                    scene.commands.push_back(std::move(cmd));
                }
                publish(line, origin.x, origin.y);
                line_y += line.height;
            }
        };
        if (figure) {
            const auto& cf = *figure;
            const float inner_x = bx + cf.padding.left;
            const float inner_w = item.fig_w - cf.padding.horizontal();
            const auto paint_caption = [&] {
                if (!(item.caption_h > 0)) return;
                const float cap_x = inner_x + cf.caption_start, cap_y = child_top + item.caption_y;
                if (item.opening) anchor(cf.caption_id, map(cap_x, cap_y, item.caption_w, item.caption_h));
                paint_lines(cap_x, cap_y);
            };
            if (cf.caption_before) paint_caption();
            float img_y = child_top + item.picture_y;
            for (std::size_t i = 0; i < item.images.size(); ++i) {
                const auto& img = cf.images[i];
                const auto& img_box = item.images[i];
                Command command{};
                command.kind = img.is_svg ? CommandKind::Svg : CommandKind::Image;
                command.text = img.path;
                const auto& m = img.margin;
                if (!detail::InlineImage::visible(img_box)) {
                    image_targets(img, map(inner_x + m.left, img_y + m.top, 0, 0));
                    img_y += m.vertical();
                    continue;
                }
                const float spare = std::max(0.f, inner_w - m.horizontal() - img_box.width);
                const float inset = !img.auto_left ? 0.f : img.auto_right ? spare / 2.f : spare;
                command.box = map(inner_x + m.left + inset, img_y + m.top, img_box.width, img_box.height);
                image_targets(img, command.box);
                if (img.shadows) typeset::paint_shadows(*img.shadows, command.box, scene.commands);
                if (!img.hidden) typeset::paint_picture(img.fitted(std::move(command)), img.shape, scene.commands);
                img_y += img_box.height + m.vertical();
            }
            if (!cf.caption_before) paint_caption();
        } else {
            paint_lines(x, child_top + child.pad_top);
        }
        for (auto i = own; i < fragments.size(); ++i) fragments[i].end = scene.commands.size();
    }
    paint_box_fragments(fragments, scene, begin, map, axes.block_size(), note, anchor);
}

} // namespace bookcore::html::typeset
