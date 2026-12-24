#include "html_page_orthogonal.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace bookcore::html::typeset {
namespace {

struct FlatLine {
    const Block* block = nullptr;
    std::size_t paragraph_end = 0;
    bool block_first = false;
    bool block_last = false;
    float margin_before = 0;
    float pad_top = 0;
    float pad_bottom = 0;
    float line_x = 0;
    float height = 0;
    LocalLine local;
};

} // namespace

OrthogonalPlan plan_orthogonal(const Block& outer, bool parallel,
                               float max_block, float child_inline,
                               const OrthogonalTypesetter& typeset) {
    if (!(child_inline > 0 && max_block > 0))
        throw Unplaceable("No space for orthogonal block");

    const auto kids = outer.paragraphs();
    const bool multi = !outer.child_blocks.empty();

    std::vector<FlatLine> flat;
    float max_used_inline = 0;
    Margin prev_after;
    bool has_prev = false;

    for (const auto& kid : kids) {
        const float k_avail = multi ? kid.content.width(child_inline) : child_inline;
        if (!(k_avail > 0))
            throw Unplaceable("No inline space inside orthogonal block");
        auto prepared = typeset(kid, k_avail);
        const float k_used = multi ? (prepared.widest_line + kid.content.start + kid.content.end)
                                   : prepared.widest_line;
        max_used_inline = std::max(max_used_inline, k_used);

        const float gap = multi ? std::max(0.f, float(joined(prev_after, kid.before))) : 0.f;
        const float k_pad_top = multi ? kid.pad_top : 0.f;
        const float k_pad_bottom = multi ? kid.pad_bottom : 0.f;
        const float k_line_x = multi ? kid.content.start : 0.f;

        if (prepared.lines.empty()) {
            const float h = kid.empty_height;
            if (h > 0 || !kid.id.empty() || (kid.background >> 24) ||
                kid.top_rule.size > 0 || kid.bottom_rule.size > 0) {
                flat.push_back({&kid, flat.size() + 1, true, true, gap, k_pad_top, k_pad_bottom,
                                k_line_x, h, LocalLine{}});
                has_prev = true;
                prev_after = multi ? kid.after : Margin();
            }
            continue;
        }

        const std::size_t n = prepared.lines.size();
        const auto paragraph_end = flat.size() + n;
        for (std::size_t i = 0; i < n; ++i) {
            auto& ll = prepared.lines[i];
            flat.push_back({&kid, paragraph_end, i == 0, i + 1 == n,
                            i == 0 ? gap : 0.f,
                            i == 0 ? k_pad_top : 0.f,
                            i + 1 == n ? k_pad_bottom : 0.f,
                            k_line_x, ll.height, std::move(ll)});
        }
        has_prev = true;
        prev_after = multi ? kid.after : Margin();
    }

    float used_inline = child_inline;
    if (outer.child_inline_size <= 0 && max_used_inline > 0 && max_used_inline < child_inline)
        used_inline = max_used_inline;

    OrthogonalPlan plan;
    plan.total_lines = flat.size();
    if (flat.empty()) {
        OrthogonalStrip empty_strip;
        empty_strip.parent_extent = parallel ? 0.f : (outer.child_inline_size > 0 ? used_inline : 0.f);
        plan.strips.push_back(std::move(empty_strip));
        return plan;
    }

    std::size_t cursor = 0;
    while (cursor < flat.size()) {
        const std::size_t strip_begin = cursor;
        float sub_v = 0;
        while (cursor < flat.size()) {
            const auto& fl = flat[cursor];
            const float margin = (cursor == strip_begin) ? 0.f : fl.margin_before;
            const float needed = margin + fl.pad_top + fl.height + fl.pad_bottom;
            if (cursor > strip_begin && sub_v + needed > max_block + 0.01f) break;
            if (cursor == strip_begin && needed > max_block + 0.01f)
                throw Unplaceable("Orthogonal line exceeds available inline track");
            sub_v += needed;
            ++cursor;
        }
        // Prefer a complete paragraph or a legal widow/orphan split. If
        // even a fresh strip is too short, retain the greedy cut for progress.
        if (cursor < flat.size() && !flat[cursor].block_first) {
            const auto& next = flat[cursor];
            auto begin = cursor;
            while (begin > strip_begin && flat[begin - 1].block == next.block) --begin;
            const auto remaining = next.paragraph_end - cursor;
            const auto reserve = std::min(cursor - begin,
                std::max(remaining, next.block->widows) - remaining);
            auto cut = cursor - reserve;
            if (cut - begin < next.block->orphans ||
                (begin > strip_begin && next.block->avoid_inside))
                cut = begin;
            if (cut > strip_begin && cut < cursor) {
                cursor = cut;
                sub_v = 0;
                for (auto i = strip_begin; i < cursor; ++i) {
                    const auto& line = flat[i];
                    sub_v += (i == strip_begin ? 0.f : line.margin_before) +
                             line.pad_top + line.height + line.pad_bottom;
                }
            }
        }
        const std::size_t strip_end = cursor;

        Axes sub{};
        sub.mode = *outer.writing_mode;
        if (sub.vertical()) {
            sub.width = parallel ? sub_v : max_block;
            sub.height = used_inline;
        } else {
            sub.width = used_inline;
            sub.height = max_block;
        }

        OrthogonalStrip strip;
        strip.line_begin = strip_begin;
        strip.line_end = strip_end;
        strip.block_extent = sub_v;
        strip.parent_extent = parallel ? sub_v : used_inline;

        const auto push_fill = [&](Box rect, std::uint32_t color) {
            if (!(color >> 24) || rect.width <= 0 || rect.height <= 0) return;
            Command cmd{};
            cmd.kind = CommandKind::Fill;
            cmd.box = rect;
            cmd.color = color;
            strip.commands.push_back(std::move(cmd));
        };

        float v = 0;
        for (std::size_t i = strip_begin; i < strip_end;) {
            const Block* kid = flat[i].block;
            const float margin = (i == strip_begin) ? 0.f : flat[i].margin_before;
            const float block_top = v + margin;
            std::size_t j = i;
            float block_end = block_top;
            while (j < strip_end && flat[j].block == kid) {
                block_end += flat[j].pad_top + flat[j].height + flat[j].pad_bottom;
                ++j;
            }
            if (multi) {
                const float k_outer_w = kid->margins.width(used_inline);
                const Box k_box = sub.map(kid->margins.start, block_top, k_outer_w, block_end - block_top, 0);
                if (flat[i].block_first && !kid->id.empty())
                    strip.anchors.emplace_back(kid->id, k_box);
                push_fill(k_box, kid->background);
                if (flat[i].block_first && kid->top_rule.size > 0)
                    detail::rule_commands(sub.map(kid->margins.start, block_top, k_outer_w, kid->top_rule.size, 0),
                                          kid->top_rule, [&](Command c) { strip.commands.push_back(std::move(c)); });
                if (flat[j - 1].block_last && kid->bottom_rule.size > 0)
                    detail::rule_commands(sub.map(kid->margins.start, block_end - kid->bottom_rule.size,
                                                  k_outer_w, kid->bottom_rule.size, 0),
                                          kid->bottom_rule, [&](Command c) { strip.commands.push_back(std::move(c)); });
            }
            // Local line positions include alignment against the original
            // measure. Rebase them to the final shrink-to-fit inline size.
            const float delta = used_inline - child_inline;
            const float shift = kid->align == Alignment::Right ? delta :
                                kid->align == Alignment::Center ? delta / 2 : 0.f;
            float line_v = block_top;
            for (std::size_t k = i; k < j; ++k) {
                line_v += flat[k].pad_top;
                const auto origin = sub.map(flat[k].line_x + shift, line_v, 0, 0, 0);
                for (auto& cmd : flat[k].local.commands) {
                    translate_command(cmd, origin.x, origin.y);
                    strip.commands.push_back(std::move(cmd));
                }
                strip.append(std::move(flat[k].local), origin.x, origin.y);
                line_v += flat[k].height + flat[k].pad_bottom;
            }
            v = block_end;
            i = j;
        }

        plan.strips.push_back(std::move(strip));
    }

    return plan;
}

} // namespace bookcore::html::typeset
