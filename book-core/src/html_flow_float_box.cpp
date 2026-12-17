#include "html_flow_float_box.h"
#include "html_scene_limits.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace bookcore::html::flow {

void paint_box_borders(const Axes& axes, float x, float y, float w, float h, float slot,
                       const detail::FlowRule& top, const detail::FlowRule& bottom,
                       const detail::FlowRule& inline_start, const detail::FlowRule& inline_end,
                       const std::function<void(const Box&, std::uint32_t)>& fill) {
    if (top.size > 0 && h > 0)
        fill(axes.map(x, y, w, std::min(top.size, h), slot), top.color);
    if (bottom.size > 0 && h > 0) {
        const float size = std::min(bottom.size, h);
        fill(axes.map(x, y + h - size, w, size, slot), bottom.color);
    }
    if (inline_start.size > 0 && w > 0)
        fill(axes.map(x, y, std::min(inline_start.size, w), h, slot), inline_start.color);
    if (inline_end.size > 0 && w > 0) {
        const float size = std::min(inline_end.size, w);
        fill(axes.map(x + w - size, y, size, h, slot), inline_end.color);
    }
}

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
    if (picture && !together) throw std::length_error("Cannot fit image and one caption line");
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
        if (end == begin) throw std::length_error("Float line exceeds page extent");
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

MeasuredFloatBox layout_children_pass(
    const Block& container, float width, float max_height, Platform& platform,
    const std::function<FloatChildLayout(const Block&, float)>& layout_paragraph,
    float& out_widest, bool& out_all_single_line) {
    using detail::inner_extent;
    MeasuredFloatBox result;
    result.width = width;
    result.children.reserve(container.child_blocks.size());
    out_widest = 0;
    out_all_single_line = true;

    float v = 0;
    float prev_after = 0;
    bool has_prev = false;

    for (const auto& child : container.child_blocks) {
        platform.check_cancelled();
        MeasuredFloatChild item;
        item.block = &child;

        if (child.figure && !child.figure->text_only) {
            const auto& cf = *child.figure;
            const float gap = has_prev ? std::max(prev_after, cf.margin.top) : cf.margin.top;
            item.prev_gap = has_prev ? gap : 0.f;
            v += gap;
            item.top = v;

            const float track = child.content.width(width);
            const float avail = inner_extent(inner_extent(track, cf.margin.horizontal()),
                                             cf.padding.horizontal());
            const float limit = inner_extent(inner_extent(max_height, cf.margin.vertical()),
                                             cf.padding.vertical());
            if (!(avail > 0 && limit > 0))
                throw std::length_error("Invalid nested figure dimensions inside float");

            const float max_w = cf.width > 0 ? std::min(cf.width, avail) : avail;
            float max_img_w = 0, total_margin_v = 0;
            item.images.reserve(cf.images.size());
            for (const auto& img : cf.images) {
                item.images.push_back(img.size(platform, max_w, std::numeric_limits<float>::infinity()));
                max_img_w = std::max(max_img_w, item.images.back().width + img.margin.horizontal());
                total_margin_v += img.margin.vertical();
            }
            const float inner_w = cf.width > 0 ? max_w : std::min(avail, max_img_w);
            const float cap_w = inner_extent(inner_w, cf.caption_start + cf.caption_end);
            float cap_h = 0;
            if (!child.pieces.empty()) {
                if (!(cap_w > 0)) throw std::length_error("No inline space for float figure caption");
                auto laid = layout_paragraph(child, cap_w);
                if (laid.lines.size() > 1) out_all_single_line = false;
                for (const auto& l : laid.lines) cap_h += l.height;
                item.lines = std::move(laid.lines);
            }
            const float label = cap_h + cf.caption_gap + cf.caption_after;
            // Reserve non-scaling geometry first. All pictures share
            // the remaining space after the last sibling is measured.
            const float pic_h = total_margin_v;
            item.fig_w = inner_w + cf.padding.horizontal();
            item.fig_h = pic_h + label + cf.padding.vertical();
            item.fig_x = child.content.start + cf.margin.left;
            if (cf.auto_start)
                item.fig_x += (avail - inner_w) / (cf.auto_end ? 2.f : 1.f);
            item.caption_w = cap_w;
            item.caption_h = cap_h;
            if (cf.caption_before) {
                item.caption_y = cf.padding.top + cf.caption_gap;
                item.picture_y = cf.padding.top + label;
            } else {
                item.picture_y = cf.padding.top;
                item.caption_y = cf.padding.top + pic_h + cf.caption_gap;
            }
            item.box_height = item.fig_h;
            out_widest = std::max(out_widest,
                                  item.fig_w + cf.margin.horizontal() + child.content.start + child.content.end);
            v += item.fig_h;
            prev_after = cf.margin.bottom;
            has_prev = true;
            result.children.push_back(std::move(item));
            continue;
        }

        const float gap = has_prev ? std::max(prev_after, child.before) : child.before;
        item.prev_gap = has_prev ? gap : 0.f;
        v += gap;
        item.top = v;

        const float content_w = child.content.width(width);
        if (!(content_w > 0))
            throw std::length_error("No inline space for child block inside float");
        float text_h = 0;
        if (!child.pieces.empty()) {
            auto laid = layout_paragraph(child, content_w);
            if (laid.lines.size() > 1) out_all_single_line = false;
            for (const auto& l : laid.lines) text_h += l.height;
            out_widest = std::max(out_widest, laid.widest + child.content.start + child.content.end);
            item.lines = std::move(laid.lines);
        }
        item.box_height = child.pad_top + std::max(text_h, child.empty_height) + child.pad_bottom;
        v += item.box_height;
        prev_after = child.after;
        has_prev = true;
        result.children.push_back(std::move(item));
    }
    if (has_prev) v += prev_after;
    result.height = v;
    return result;
}

void fit_images(MeasuredFloatBox& measured, float max_height) {
    double natural = 0;
    for (const auto& item : measured.children)
        for (const auto& image : item.images) natural += image.height;
    if (natural > 0) {
        const auto available = detail::inner_extent(max_height, measured.height);
        if (!(available > 0)) throw std::length_error("No space for pictures inside float");
        const double scale = std::min(1., double(available) / natural);
        double offset = 0;
        for (auto& item : measured.children) {
            item.top += static_cast<float>(offset);
            if (item.images.empty()) continue;
            const double added = detail::scale_images(item.images, scale);
            item.fig_h += static_cast<float>(added);
            item.box_height = item.fig_h;
            if (!item.block->figure->caption_before) item.caption_y += static_cast<float>(added);
            offset += added;
        }
        measured.height += static_cast<float>(offset);
    }

}

// Keep the original common image scale when the non-scaling content fits.
// Otherwise partition in reading order before sizing each track's pictures.
std::vector<MeasuredFloatBox> paginate_float(MeasuredFloatBox box, float limit, Platform& platform) {
    std::vector<MeasuredFloatBox> pages;
    const bool pictures = std::any_of(box.children.begin(), box.children.end(),
        [](const auto& child) { return !child.images.empty(); });
    if (box.height < limit || (box.height == limit && !pictures)) {
        fit_images(box, limit);
        pages.push_back(std::move(box));
        return pages;
    }

    MeasuredFloatBox current;
    current.width = box.width;
    float after = 0;
    double natural = 0;
    auto finish = [&] {
        if (current.children.empty()) return;
        current.height += after;
        fit_images(current, limit);
        pages.push_back(std::move(current));
        current = {};
        current.width = box.width;
        after = 0;
        natural = 0;
    };

    for (auto& item : box.children) {
        platform.check_cancelled();
        const auto& b = *item.block;
        const auto* fig = b.figure.get();
        const float before = fig ? fig->margin.top : b.before;
        const float bottom = fig ? fig->margin.bottom : b.after;
        const float frame = fig ? fig->padding.vertical() + fig->caption_gap + fig->caption_after
                                : b.pad_top + b.pad_bottom;
        const float room = detail::inner_extent(limit, before + bottom + frame);
        float margins = 0;
        double height = 0;
        if (fig) for (const auto& image : fig->images) margins += image.margin.vertical();
        for (const auto& image : item.images) height += image.height;
        std::vector<FloatLine> rows;
        rows.reserve(item.lines.size());
        for (const auto& line : item.lines) rows.push_back({rows.size(), line.height});
        const float first_room = current.children.empty() || b.force_before || b.column_before ?
            0.f : detail::inner_extent(limit, current.height + std::max(after, before) + frame +
                                              bottom + static_cast<float>(natural));
        auto parts = split_float_lines(rows, room, b.orphans, b.widows, fig != nullptr,
            fig && fig->caption_before, margins, height, false, platform, first_room);
        if (parts.empty()) parts.push_back({0, 0, 0, 0, fig != nullptr});
        for (const auto& part : parts) {
            MeasuredFloatChild child;
            child.block = &b;
            child.opening = part.begin == 0;
            child.closing = part.end == rows.size();
            for (auto i = part.begin; i < part.end; ++i)
                child.lines.push_back(std::move(item.lines[i]));
            child.box_height = frame + std::max(part.height, fig ? 0.f : b.empty_height);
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
            const double pictures_here = part.picture ? height : 0;
            const float gap = std::max(after, before);
            if (!child.opening || b.force_before || b.column_before ||
                current.height + gap + child.box_height + bottom + natural + pictures_here > limit)
                finish();
            child.prev_gap = current.children.empty() ? 0.f : gap;
            child.top = current.height + (current.children.empty() ? before : gap);
            current.height = child.top + child.box_height;
            natural += pictures_here;
            after = bottom;
            current.children.push_back(std::move(child));
            if (b.force_after || b.column_after) finish();
        }
    }
    finish();
    return pages;
}

} // namespace

std::vector<MeasuredFloatBox> measure_float_children(
    const Block& container, float available_width, float max_height, bool auto_width,
    Platform& platform,
    const std::function<FloatChildLayout(const Block&, float)>& layout_paragraph) {
    float widest = 0;
    bool all_single_line = true;
    auto measured = layout_children_pass(container, available_width, max_height, platform,
                                         layout_paragraph, widest, all_single_line);
    if (auto_width && all_single_line && widest > 0 && widest < available_width) {
        // Re-layout at the exact shrink-to-fit width so center/right aligned children
        // and child box backgrounds match the tightened float box cleanly.
        bool dummy_single = true;
        float dummy_widest = 0;
        measured = layout_children_pass(container, widest, max_height, platform,
                                        layout_paragraph, dummy_widest, dummy_single);
    }
    return paginate_float(std::move(measured), max_height, platform);
}

void paint_float_children(
    const MeasuredFloatBox& measured, const Axes& axes, float x, float y, float slot,
    Scene& scene,
    const std::function<void(const Box&, std::uint32_t)>& fill,
    const std::function<void(const std::string&, const Box&)>& anchor,
    const std::function<void(const Block&, const Box&)>& opening_targets) {
    for (const auto& item : measured.children) {
        const auto& child = *item.block;
        const float child_top = y + item.top;

        for (const auto& frame : child.enclosures) {
            const float fx = x + frame.margins.start;
            const float fw = std::max(0.f, measured.width - frame.margins.start - frame.margins.end);
            const float ftop = child_top - (frame.first ? frame.opening : item.prev_gap);
            const float fh = item.box_height + (frame.first ? frame.opening : item.prev_gap) + frame.closing;
            if (fw > 0 && fh > 0) {
                const auto fbox = axes.map(fx, ftop, fw, fh, slot);
                if (item.opening && frame.first) anchor(frame.id, fbox);
                fill(fbox, frame.background);
                paint_box_borders(axes, fx, ftop, fw, fh, slot,
                                  item.opening && frame.first ? frame.top : detail::FlowRule{},
                                  item.closing ? frame.bottom : detail::FlowRule{}, frame.left, frame.right, fill);
            }
        }

        if (child.figure && !child.figure->text_only) {
            const auto& cf = *child.figure;
            const float fx = x + item.fig_x;
            const auto bounds = axes.map(fx, child_top, item.fig_w, item.fig_h, slot);
            if (item.opening) {
                opening_targets(child, bounds);
                anchor(child.id, bounds);
            }
            fill(bounds, child.background);
            paint_box_borders(axes, fx, child_top, item.fig_w, item.fig_h, slot,
                              item.opening ? child.top_rule : detail::FlowRule{},
                              item.closing ? child.bottom_rule : detail::FlowRule{},
                              child.inline_start_rule, child.inline_end_rule, fill);
            const float inner_x = fx + cf.padding.left;
            const float inner_w = item.fig_w - cf.padding.horizontal();
            const auto paint_caption = [&] {
                if (!(item.caption_h > 0)) return;
                const float cap_x = inner_x + cf.caption_start;
                float cap_y = child_top + item.caption_y;
                if (item.opening) anchor(cf.caption_id, axes.map(cap_x, cap_y, item.caption_w, item.caption_h, slot));
                for (const auto& line : item.lines) {
                    const auto origin = axes.map(cap_x, cap_y, 0, 0, slot);
                    if (scene.commands.size() + line.commands.size() > detail::scene_command_limit)
                        throw std::length_error("Flow scene command limit reached");
                    for (auto cmd : line.commands) {
                        translate_flow_command(cmd, origin.x, origin.y);
                        scene.commands.push_back(std::move(cmd));
                    }
                    cap_y += line.height;
                }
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
                const float spare = std::max(0.f, inner_w - m.horizontal() - img_box.width);
                const float inset = !img.auto_left ? 0.f : img.auto_right ? spare / 2.f : spare;
                command.box = axes.map(inner_x + m.left + inset, img_y + m.top,
                                       img_box.width, img_box.height, slot);
                anchor(img.id, command.box);
                scene.commands.push_back(std::move(command));
                img_y += img_box.height + m.vertical();
            }
            if (!cf.caption_before) paint_caption();
            continue;
        }

        const float bx = x + child.margins.start;
        const float bw = std::max(0.f, measured.width - child.margins.start - child.margins.end);
        const auto bounds = axes.map(bx, child_top, bw, item.box_height, slot);
        if (item.opening) {
            opening_targets(child, bounds);
            anchor(child.id, bounds);
        }
        fill(bounds, child.background);
        paint_box_borders(axes, bx, child_top, bw, item.box_height, slot,
                          item.opening ? child.top_rule : detail::FlowRule{},
                          item.closing ? child.bottom_rule : detail::FlowRule{},
                          child.inline_start_rule, child.inline_end_rule, fill);

        float line_y = child_top + child.pad_top;
        const float line_x = x + child.content.start;
        for (const auto& line : item.lines) {
            const auto origin = axes.map(line_x, line_y, 0, 0, slot);
            if (scene.commands.size() + line.commands.size() > detail::scene_command_limit)
                throw std::length_error("Flow scene command limit reached");
            for (auto cmd : line.commands) {
                translate_flow_command(cmd, origin.x, origin.y);
                scene.commands.push_back(std::move(cmd));
            }
            line_y += line.height;
        }
    }
}

} // namespace bookcore::html::flow
