#include "html_page_boxes.h"

#include "html_page_float_box.h"
#include "html_page_media.h"
#include "html_paint.h"
#include "html_scene_limits.h"

#include <algorithm>
#include <cmath>
#include <optional>
#include <stdexcept>
#include <unordered_map>
#include <utility>

namespace bookcore::html::typeset {
namespace {
Command restore() {
    Command c{};
    c.kind = CommandKind::Restore;
    return c;
}
} // namespace

void paint_outline(const BoxDecoration& look, const BoxMap& map, Box area, SplitSides sides,
                   std::vector<Command>& out) {
    const auto& outline = look.outline;
    if (!(outline.size > 0) || !(area.width > 0) || !(area.height > 0)) return;
    // Far inside the box, the ring closes on its middle.
    const float across = outline.size + std::max(look.outline_offset, -area.width / 2);
    const float reach = outline.size + std::max(look.outline_offset, -area.height / 2);
    const float up = sides.top ? reach : 0.f, down = sides.bottom ? reach : 0.f;
    const Box frame{area.x - across, area.y - up, area.width + 2 * across, area.height + up + down};
    if (!(frame.width > 0) || !(frame.height > 0)) return;
    if (look.outline_shape) {
        paint_rounded_outline(*look.outline_shape, map(area.x, area.y, area.width, area.height),
                              map(frame.x, frame.y, frame.width, frame.height), std::min(across, reach), out, sides);
        return;
    }
    const auto edge = [&](float x, float y, float w, float h) {
        detail::rule_commands(map(x, y, w, h), outline, [&](Command c) { out.push_back(std::move(c)); });
    };
    const float inner = std::max(0.f, frame.height - (sides.top ? outline.size : 0.f) - (sides.bottom ? outline.size : 0.f));
    const float y = frame.y + (sides.top ? outline.size : 0.f);
    if (sides.top) edge(frame.x, frame.y, frame.width, outline.size);
    if (sides.bottom) edge(frame.x, frame.y + frame.height - outline.size, frame.width, outline.size);
    edge(frame.x, y, outline.size, inner);
    edge(frame.x + frame.width - outline.size, y, outline.size, inner);
}

void paint_box(const BoxDecoration& look, const BoxRules& rules, const BoxMap& map, Box area, SplitSides sides,
               float page, std::vector<Command>& out, const BoxNotes& note, bool outlined) {
    if (!(area.width > 0) || !(area.height > 0)) return;
    const auto box = map(area.x, area.y, area.width, area.height);
    const bool split = !sides.top || !sides.bottom;
    if (look.shadows) {
        // A box split across pages shows its shadow cut at the page's edge.
        const float reach = split ? shadow_reach(*look.shadows) : 0.f;
        const float up = sides.top ? 0.f : reach, down = sides.bottom ? 0.f : reach;
        const auto from = out.size();
        if (split)
            out.push_back(paint::clip(map(area.x - reach, sides.top ? area.y - reach : area.y, area.width + 2 * reach,
                                          area.height + (sides.top ? reach : 0.f) + (sides.bottom ? reach : 0.f)), {}));
        paint_shadows(*look.shadows, map(area.x, area.y - up, area.width, area.height + up + down), out);
        if (split && out.size() == from + 1) out.pop_back();
        else if (split) out.push_back(restore());
    }
    if (look.background >> 24 || look.bg_image) {
        const auto from = out.size();
        if (look.rounded) out.push_back(rounded_clip(*look.rounded, box, false, sides));
        if (look.background >> 24) {
            Command fill{};
            fill.kind = CommandKind::Fill;
            fill.box = box;
            fill.color = look.background;
            if (look.ground) {
                auto clip = rounded_clip(*look.ground, box, true, sides);
                if (!look.rounded) fill.box = clip.box;
                else out.push_back(std::move(clip));
            }
            const bool cut = look.ground && look.rounded;
            if (fill.box.width > 0 && fill.box.height > 0) out.push_back(std::move(fill));
            if (cut) out.push_back(restore());
        }
        if (look.bg_image && !paint_background(*look.bg_image, box, box, out, nullptr, sides, note).empty() && !sides.top)
            note("Approximated style: background image restarts on each box fragment");
        if (look.rounded) {
            if (out.size() == from + 1) out.pop_back();
            else out.push_back(restore());
        }
    }
    if (look.inner_shadows) paint_shadows(*look.inner_shadows, box, out);
    if (look.link) out.push_back(link_mark(look.link, box));
    const bool pictured = look.bg_image && has_border_image(*look.bg_image);
    if (look.rounded && !pictured) {
        paint_rounded_borders(*look.rounded, box, out, sides);
    } else if (!pictured) {
        const auto rule = [&](float u, float v, float w, float h, const detail::BorderRule& r) {
            if (r.size > 0) detail::rule_commands(map(u, v, w, h), r, [&](Command c) { out.push_back(std::move(c)); });
        };
        if (sides.top) rule(area.x, area.y, area.width, rules.top.size, rules.top);
        if (sides.bottom)
            rule(area.x, area.y + area.height - rules.bottom.size, area.width, rules.bottom.size, rules.bottom);
        // The corners belong to the top and bottom edges; see-through
        // edges would show there twice.
        const auto clear = [](const detail::BorderRule& r) { return r.size > 0 && (r.color >> 24) < 255; };
        const float above = sides.top && (clear(rules.top) || clear(rules.left) || clear(rules.right)) ? rules.top.size : 0.f;
        const float below = sides.bottom && (clear(rules.bottom) || clear(rules.left) || clear(rules.right)) ? rules.bottom.size : 0.f;
        const float height = std::max(0.f, area.height - above - below);
        rule(area.x, area.y + above, rules.left.size, height, rules.left);
        rule(area.x + area.width - rules.right.size, area.y + above, rules.right.size, height, rules.right);
    } else {
        // Page by page the box's full extent is not known yet: each part is
        // painted as if the box ran one page further.
        if (split)
            note("Approximated style: border image of a box split across pages is fitted to each fragment");
        const float up = sides.top ? 0.f : page, down = sides.bottom ? 0.f : page;
        paint_background_border(*look.bg_image, box, map(area.x, area.y - up, area.width, area.height + up + down), out);
    }
    if (outlined) paint_outline(look, map, area, sides, out);
}

Command box_window(const BoxDecoration& look, const BoxRules& rules, const BoxMap& map, Box area, SplitSides sides) {
    if (look.rounded) return rounded_clip(*look.rounded, map(area.x, area.y, area.width, area.height), true, sides);
    const float top = sides.top ? rules.top.size : 0.f, bottom = sides.bottom ? rules.bottom.size : 0.f;
    return paint::clip(map(area.x + rules.left.size, area.y + top,
                           std::max(0.f, area.width - rules.left.size - rules.right.size),
                           std::max(0.f, area.height - top - bottom)), {});
}

void close_clip(std::vector<Command>& out) { out.push_back(restore()); }

Command open_opacity(float opacity) {
    Command c{};
    c.kind = CommandKind::OpacityBegin;
    c.color = std::uint32_t(std::lround(std::clamp(opacity, 0.f, 1.f) * 255.f)) << 24;
    return c;
}

namespace {
// What the commands from `begin` to `end` paint. Null when nothing.
std::optional<Box> painted(const std::vector<Command>& out, std::size_t begin, std::size_t end) {
    std::optional<Box> ink;
    for (auto i = begin; i < end; ++i) {
        const auto& c = out[i];
        if (c.kind == CommandKind::Clip || c.kind == CommandKind::Restore || c.kind == CommandKind::OpacityBegin ||
            c.kind == CommandKind::OpacityEnd || !(c.box.width > 0 && c.box.height > 0)) continue;
        if (!ink) { ink = c.box; continue; }
        const float right = std::max(ink->x + ink->width, c.box.x + c.box.width);
        const float low = std::max(ink->y + ink->height, c.box.y + c.box.height);
        ink->x = std::min(ink->x, c.box.x);
        ink->y = std::min(ink->y, c.box.y);
        ink->width = right - ink->x;
        ink->height = low - ink->y;
    }
    return ink;
}
} // namespace

void close_opacity(std::vector<Command>& out, std::size_t begin) {
    const auto ink = painted(out, begin + 1, out.size());
    if (!ink) {
        out.erase(out.begin() + static_cast<std::ptrdiff_t>(begin), out.end());
        return;
    }
    out[begin].box = *ink;
    Command end{};
    end.kind = CommandKind::OpacityEnd;
    end.box = *ink;
    out.push_back(std::move(end));
}

void bound_opacity(std::vector<Command>& out, std::size_t begin) {
    std::vector<std::size_t> open;
    for (auto i = begin; i < out.size(); ++i) {
        if (out[i].kind == CommandKind::OpacityBegin) open.push_back(i);
        if (out[i].kind != CommandKind::OpacityEnd || open.empty()) continue;
        const auto from = open.back();
        open.pop_back();
        if (out[i].box.width > 0) continue;
        // Formula nodes record command indices: an empty group stays.
        const auto ink = painted(out, from + 1, i).value_or(Box{0, 0, 1, 1});
        out[from].box = out[i].box = ink;
    }
}

void paint_box_fragments(std::vector<BoxFragment>& fragments, Scene& scene, std::size_t begin, const BoxMap& map,
                         float page, const BoxNotes& note, const BoxNames& named) {
    if (fragments.empty()) return;
    auto& commands = scene.commands;
    std::vector<BoxFragment> boxes;
    std::unordered_map<std::uint64_t, std::size_t> index;
    for (auto& f : fragments) {
        const auto [at, fresh] = index.emplace(f.box, boxes.size());
        if (fresh) {
            boxes.push_back(std::move(f));
            continue;
        }
        auto& box = boxes[at->second];
        box.begin = std::min(box.begin, f.begin);
        box.end = std::max(box.end, f.end);
        if (!(f.bottom > f.top)) continue;  // only a float inside the box
        if (box.bottom > box.top) {
            box.top = std::min(box.top, f.top);
            box.bottom = std::max(box.bottom, f.bottom);
        } else {
            box.top = f.top;
            box.bottom = f.bottom;
        }
        box.opens |= f.opens;
        if (f.id) box.id = f.id;
        box.closes |= f.closes;
        if (f.opens) box.rules.top = f.rules.top;
        if (f.closes) box.rules.bottom = f.rules.bottom;
    }
    fragments.clear();
    for (const auto& b : boxes)
        if (b.id && b.opens && b.bottom > b.top) {
            auto bounds = map(b.x, b.top, b.width, b.bottom - b.top);
            bounds.x += b.dx;
            bounds.y += b.dy;
            named(*b.id, bounds);
        }

    // A box that fades, clips or moves its content is painted with it. All
    // others go beneath everything else in the nearest such box around them.
    const auto window = [&](const BoxFragment& b) {
        auto clip = box_window(*b.look, b.rules, map, {b.x, b.top, b.width, b.bottom - b.top},
                               {true, true, b.opens, b.closes});
        translate_command(clip, b.dx, b.dy);
        return clip;
    };
    std::vector<bool> cut(boxes.size());
    for (std::size_t i = 0; i < boxes.size(); ++i) {
        const auto& b = boxes[i];
        cut[i] = b.look->clips;
        if (cut[i] || !b.look->trims || !(b.bottom > b.top)) continue;
        const auto inside = window(b).box;
        cut[i] = std::all_of(commands.begin() + static_cast<std::ptrdiff_t>(b.begin),
                             commands.begin() + static_cast<std::ptrdiff_t>(std::max(b.begin, b.end)), [&](const Command& c) {
            if (c.kind != CommandKind::Text || c.text == " ") return true;
            const float middle = c.box.y + c.box.height / 2;
            return c.box.x > inside.x - 1 && c.box.x + c.box.width < inside.x + inside.width + 1 &&
                   middle > inside.y && middle < inside.y + inside.height;
        });
    }
    struct Group {
        std::size_t box = 0, begin = 0, end = 0;
        // Its own decoration; those of the boxes inside it; their outlines,
        // over the content; and its own outline, which it does not clip.
        std::vector<Command> own, ground, rims, rim;
        std::vector<std::size_t> inner;
    };
    std::vector<Group> groups{{0, begin, commands.size(), {}, {}, {}, {}, {}}};
    std::vector<std::size_t> owner(boxes.size(), 0);
    for (std::size_t i = 0; i < boxes.size(); ++i) {
        const auto& b = boxes[i];
        const auto found = index.find(b.parent);
        const auto* parent = b.parent && found != index.end() && found->second < i ? &boxes[found->second] : nullptr;
        const auto around = parent ? owner[found->second] : 0;
        const bool moved = b.dx != (parent ? parent->dx : 0.f) || b.dy != (parent ? parent->dy : 0.f);
        owner[i] = around;
        if (b.look->opacity < 1 || cut[i] || moved) {
            owner[i] = groups.size();
            groups[around].inner.push_back(groups.size());
            groups.push_back({i, b.begin, b.end, {}, {}, {}, {}, {}});
        }
        auto& group = groups[owner[i]];
        const bool leads = owner[i] != around;
        const Box area{b.x, b.top, b.width, b.bottom - b.top};
        const SplitSides sides{true, true, b.opens, b.closes};
        const auto shifted = [&](std::vector<Command>& out, const auto& paint) {
            const auto from = out.size();
            paint(out);
            if (b.dx || b.dy)
                for (auto c = from; c < out.size(); ++c) translate_command(out[c], b.dx, b.dy);
        };
        shifted(leads ? group.own : group.ground,
                [&](auto& out) { paint_box(*b.look, b.rules, map, area, sides, page, out, note, false); });
        shifted(leads ? group.rim : group.rims, [&](auto& out) { paint_outline(*b.look, map, area, sides, out); });
    }

    std::vector<Command> source(std::make_move_iterator(commands.begin() + static_cast<std::ptrdiff_t>(begin)),
                                std::make_move_iterator(commands.end()));
    std::vector<std::uint32_t> moved(source.size() + 1);
    commands.resize(begin);
    const auto emit = [&](const auto& self, const Group& group, std::size_t from, std::size_t to) -> void {
        const BoxDecoration* look = &group == &groups.front() ? nullptr : boxes[group.box].look;
        const auto opening = commands.size();
        if (look && look->opacity < 1) commands.push_back(open_opacity(look->opacity));
        for (const auto& c : group.own) commands.push_back(c);
        if (look && cut[group.box]) commands.push_back(window(boxes[group.box]));
        for (const auto& c : group.ground) commands.push_back(c);
        auto at = from;
        const auto copy = [&](std::size_t end) {
            for (; at < end; ++at) {
                moved[at - begin] = static_cast<std::uint32_t>(commands.size());
                commands.push_back(std::move(source[at - begin]));
            }
        };
        for (const auto n : group.inner) {
            const auto start = std::clamp(groups[n].begin, at, to), stop = std::clamp(groups[n].end, start, to);
            copy(start);
            self(self, groups[n], start, stop);
            at = stop;
        }
        copy(to);
        for (const auto& c : group.rims) commands.push_back(c);
        if (look && cut[group.box]) commands.push_back(restore());
        for (const auto& c : group.rim) commands.push_back(c);
        if (look && look->opacity < 1) close_opacity(commands, opening);
        if (commands.size() > detail::scene_command_limit)
            throw std::length_error("Scene command limit reached");
    };
    emit(emit, groups.front(), begin, begin + source.size());
    moved.back() = static_cast<std::uint32_t>(commands.size());
    for (auto& expression : scene.math)
        for (auto& node : expression.nodes) {
            if (node.command_begin < begin) continue;
            const auto last = node.command_end > node.command_begin ? moved[node.command_end - 1 - begin] + 1
                                                                     : moved[node.command_begin - begin];
            node.command_begin = moved[node.command_begin - begin];
            node.command_end = last;
        }
}

} // namespace bookcore::html::typeset
