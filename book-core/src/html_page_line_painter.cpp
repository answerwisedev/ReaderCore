#include "html_page_line_painter.h"
#include "html_page_boxes.h"
#include "html_page_typography.h"
#include "html_paint.h"
#include "html_scene_limits.h"
#include "html_text.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <stdexcept>

namespace bookcore::html::typeset {
namespace {

void expand_space(Atom& a, float extra) {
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

// Placeholder controls, in track units.
template<class Map>
void paint_media(InlineMedia media, const std::string& poster, float x, float y, float w, float h,
                 const Map& map, std::vector<Command>& out) {
    const auto emit = [&](CommandKind kind, float bx, float by, float bw, float bh, std::uint32_t color) {
        Command c{};
        c.kind = kind;
        c.box = map(bx, by, bw, bh);
        c.color = color;
        out.push_back(std::move(c));
    };
    if (media == InlineMedia::Audio) {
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
    if (media != InlineMedia::VideoControls) return;
    const float bar = std::min(36.f, h * .24f);
    emit(CommandKind::Fill, x, y + h - bar, w, bar, 0xb3000000);
    const float button = std::min(18.f, bar * .5f);
    emit(CommandKind::Ellipse, x + 10, y + h - bar / 2 - button / 2, button, button, 0xffeeeeee);
}

} // namespace

Box intersect(const Box& a, const Box& b) {
    const float x = std::max(a.x, b.x), y = std::max(a.y, b.y);
    return {x, y, std::max(0.f, std::min(a.x + a.width, b.x + b.width) - x),
            std::max(0.f, std::min(a.y + a.height, b.y + b.height) - y)};
}

void warn(Scene& scene, const std::string& note) {
    if (std::ranges::find(scene.warnings, note) == scene.warnings.end()) scene.warnings.emplace_back(note);
}

void image_targets(const detail::InlineImage& image, const Box& box, LocalTargets& out) {
    if (!image.id.empty()) out.anchors.emplace_back(image.id, box);
    if (image.link_href.empty() || !(box.width > 0 && box.height > 0)) return;
    out.links.push_back({image.link_href, box, image.link_footnote});
    if (!image.link_id.empty()) out.anchors.emplace_back(image.link_id, box);
}

void LinePainter::picture_targets(const detail::InlineImage& image, const Box& box, LocalLine* local) {
    if (local) return image_targets(image, box, *local);
    LocalTargets targets;
    image_targets(image, box, targets);
    host.publish(targets, 0, 0, nullptr);
}

void LinePainter::paint_line(const Block& b, const LineMetrics& line, detail::FloatLine area, float slot,
                             LocalLine* local) {
    const bool first_line = !p.first;
    const auto indent = p.first ? 0.f : first_indent(b, area.width, options);
    const auto main_v = area.y + line.lead;
    if (first_line && p.outside_marker) {
        const auto& cell = *p.outside_marker;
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
            commands(local).push_back(std::move(c));
        }
    }
    auto& out = commands(local);
    const auto ink = out.size(), formulas = scene.math.size();
    put_line(b, line.end, indent, main_v, line.base, slot, area.x, area.width, line.baseline, local);
    // The parts of a formula are known by the position of their commands.
    if (scene.math.size() == formulas) join_text_runs(out, ink);
    p.first = line.end;
}

void LinePainter::put_line(const Block& b, std::size_t end, float indent, float main_v, float base,
                           float slot,
                           float left, float width, float baseline, LocalLine* local) {
    auto stop = end;
    if (stop > p.first && (p.atoms[stop - 1].newline || p.atoms[stop - 1].space)) --stop;
    if (p.first == stop) return;
    double used = 0, spaces = 0;
    for (auto i = p.first; i < stop; ++i) {
        used += p.atoms[i].advance();
        if (p.atoms[i].space) spaces += p.atoms[i].advance();
    }
    const bool last = end == p.atoms.size() || p.atoms[end - 1].newline;
    const bool adjust = last ? b.justify_last : b.justify;
    const auto align = last ? b.last_align.value_or(b.align) : b.align;
    const auto shrink = adjust && spaces > 0 && options.paragraph == ParagraphStrategy::Optimized ?
                        detail::max_space_shrink * spaces : 0.;
    // Intrinsic widths are stored in float; a box sized to them may be
    // narrower than the double sum of its atoms by a rounding error.
    const float room = local ? 0.f : b.rtl ? left + width : axes.inline_size() - left;
    // What a box of its own cannot hold sticks out of it.
    const float limit = local ? std::numeric_limits<float>::infinity() : std::max(width, text_limit(b, room, options));
    if (used - shrink + std::min(indent, 0.f) > limit + 0.01)
        throw Unplaceable("Indivisible object exceeds inline extent");
    if (used - shrink + indent > (local ? std::max(width, text_limit(b, room, options)) : limit)) indent = 0;
    auto slack = width - used - indent;
    if (p.bidi) move_edges(p.first, stop);
    const auto order = visual_order(p.first, stop);
    const auto visual_index = [&](std::size_t k) {
        return order.empty() ? p.first + k : order[k];
    };
    measure_frames(b, stop);  // before the spaces grow
    std::vector<double> extra_gaps(stop - p.first, 0.0);
    if (adjust && slack != 0) {
        const auto deltas = justification(b, stop - p.first, visual_index, slack);
        double applied = 0.0;
        for (std::size_t k = 0; k < deltas.size(); ++k) {
            if (deltas[k] == 0.0) continue;
            applied += deltas[k];
            const auto idx = visual_index(k);
            if (p.atoms[idx].space) expand_space(p.atoms[idx], deltas[k]);
            else extra_gaps[k] = deltas[k];
        }
        slack -= applied;
    }
    // Text wider than its line starts at the line's start, however aligned.
    const auto offset = slack < 0 ? (b.rtl ? slack : 0) :
                        align == Alignment::Right ? slack : align == Alignment::Center ? slack / 2 : 0;
    double u = left + (b.rtl ? 0 : indent) + offset;
    std::vector<float> starts(stop - p.first);
    for (std::size_t k = 0; k < starts.size(); ++k) {
        const auto index = visual_index(k);
        starts[index - p.first] = static_cast<float>(u);
        u += p.atoms[index].advance() + extra_gaps[k];
    }
    frame_runs.clear();
    decoration_runs.clear();
    line_begin = commands(local).size();
    line_marks = line_fades = false;
    line_fade = nullptr;
    struct FlushRuns {
        LinePainter& self;
        LocalLine* local;
        float slot;
        ~FlushRuns() noexcept(false) {
            if (std::uncaught_exceptions() != 0) return;
            self.enter_fade(nullptr, local, slot);
            auto outlines = self.flush_frame_runs(local, slot);
            self.flush_decorations(local, slot);
            auto& out = self.commands(local);
            out.insert(out.end(), std::make_move_iterator(outlines.begin()), std::make_move_iterator(outlines.end()));
        }
    } flush{*this, local, slot};
    // Retain DOM order in scene storage even for a visually reordered line.
    for (auto i = p.first; i < stop; ++i) {
        auto& a = p.atoms[i];
        const auto origin = starts[i - p.first] - (a.rtl ? a.hang_end : a.hang_start);
        const auto align = a.ruby ? a.ruby->ruby_align : RubyAlign::Center;
        const auto [top, bottom] = base_extent(axes, a, base, baseline);  // painting moves the glyphs away
        paint_row(a.base, origin, main_v, base, slot, baseline, local, a.measure(), align);
        if (a.marks || (a.ruby && !a.annotation.cells.empty())) {
            const auto note_v = main_v + (noted_before(axes, a) ? top - a.annotation.size : bottom);
            annotating = true;
            struct Done { bool& flag; ~Done() { flag = false; } } done{annotating};
            paint_row(a.annotation, origin, note_v, a.annotation.size, slot, 0, local,
                      a.measure(), a.marks ? RubyAlign::SpaceAround : a.ruby->annotation_align,
                      a.marks ? 0.f : 2 * a.annotation.size);
            line_marks |= a.marks;
        }
    }
}

void LinePainter::paint_row(Row& row, float u, float v, float thickness, float slot, float baseline,
                            LocalLine* local, float measure, RubyAlign align, float inset_limit) {
    const auto extra = measure - row.advance;
    float gap = 0;
    if (extra > 0 && align != RubyAlign::Start) {
        std::size_t spaces = 0;
        if (align != RubyAlign::Center) {
            for (std::size_t i = 1; i < row.cells.size(); ++i)
                spaces += ruby_spacing(row.cells[i - 1].command, row.cells[i].command);
        }
        if (!spaces) u += extra / 2;
        else {
            float inset = align == RubyAlign::SpaceAround ? extra / (spaces + 1) : 0.f;
            if (inset_limit > 0) inset = std::min(inset, inset_limit);
            gap = (extra - inset) / spaces;
            u += inset / 2;
        }
    }
    for (std::size_t i = 0; i < row.cells.size(); ++i) {
        auto& cell = row.cells[i];
        auto& c = cell.command;
        const float place = u;
        if (cell.image) place_relative(axes, cell, *cell.image);
        if (!cell.hidden) enter_fade(cell.fade, local, slot);
        u += cell.slide;
        const auto ascent = axes.vertical() && !cell.image ? cell.size / 2 : cell.ascent;
        const float shift = cell.image ? 0.f
            : (axes.mode == WritingMode::VerticalLr ? cell.baseline_shift : -cell.baseline_shift);
        const auto y = v + (baseline ? baseline - ascent : (thickness - cell.size) / 2) + shift +
                       cell.offset;
        if ((cell.inline_box || cell.math || cell.image) && cell.frame && !axes.vertical() && !annotating && cell.advance > 0)
            gather_frames(cell, place, cell.advance, y, commands(local));
        if (cell.inline_box || cell.math || cell.image) u += cell.lead;
        if (cell.inline_box) {
            paint_inline_box(*cell.inline_box, u, y, slot, local);
            u = place + cell.advance;
            continue;
        }
        if (cell.math) {
            if (local) {
                // Drawn with its line. Only body formulae also publish
                // their structure in Scene::math.
                const auto at = axes.relative(u, y, cell.advance - cell.lead - cell.trail, cell.size);
                for (const auto& node : cell.math->expression.nodes)
                    if (!node.id.empty())
                        local->anchors.emplace_back(node.id, Box{node.bounds.x + at.x, node.bounds.y + at.y,
                                                                        node.bounds.width, node.bounds.height});
                for (const auto& item : cell.math->commands) {
                    local->commands.push_back(item);
                    translate_math_ink(local->commands.back(), at.x, at.y);
                }
            } else {
                paint_math(*cell.math, axes.map(u, y, cell.advance - cell.lead - cell.trail, cell.size, slot));
            }
            u = place + cell.advance;
            continue;
        }
        if (cell.image) {
            const auto& m = cell.image->margin;
            c.box = local ? axes.relative(u + m.left, y + m.top, c.box.width, c.box.height)
                          : axes.map(u + m.left, y + m.top, c.box.width, c.box.height, slot);
            picture_targets(*cell.image, c.box, local);
            if (cell.image->shadows) paint_shadows(*cell.image->shadows, c.box, commands(local));
            if (!cell.image->hidden) paint_picture(cell.image->fitted(std::move(c)), cell.image->shape, commands(local));
            u = place + cell.advance;
            continue;
        }
        const bool expand = gap && i + 1 < row.cells.size() && ruby_spacing(c, row.cells[i + 1].command);
        if (cell.hidden) {
            // Keep the exact advance, including discretionary hyphens
            // and ruby spacing, but emit no selectable or clickable ink.
            u = place + cell.advance + (expand ? gap : 0.f);
            continue;
        }
        auto& out_cmds = commands(local);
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
            !(cell.frame->image && has_border_image(*cell.frame->image))) {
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

void LinePainter::paint_math(const MathLayout& math, const Box& box) {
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
        if (!node.id.empty()) host.anchor(node.id, node.bounds);
    }
    for (const auto& item : math.commands) {
        auto& command = scene.commands.emplace_back(item);
        translate_math_ink(command, box.x, box.y);
    }
}

std::vector<std::size_t> LinePainter::visual_order(std::size_t begin, std::size_t end) const {
    std::vector<std::size_t> order;
    if (!p.bidi || begin == end) return order;
    const auto left = begin ? p.atoms[begin - 1].end : 0;
    const auto right = p.atoms[end - 1].end;
    const auto at = [&](auto byte) {
        return std::upper_bound(p.atoms.begin() + begin, p.atoms.begin() + end, byte,
            [](auto value, const auto& atom) { return value < atom.end; }) - p.atoms.begin();
    };
    for (const auto& run : p.bidi->visual_runs(left, right)) {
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

// Reordered text does not end where its boxes do: their edges go to the
// outermost cells of the line that are inside them.
void LinePainter::move_edges(std::size_t begin, std::size_t end) {
    struct Edge { const InlineFrame* frame; bool left; std::size_t from; };
    // An edge on its own is all advance: lines of the boxes around cross it.
    const auto own = [](const Atom& a, std::uint32_t bit) { return a.edge && bit == 1; };
    std::vector<Edge> edges;
    const auto carried = [&](Atom& a, const auto& visit) {
        for (auto& cell : a.base.cells) {
            std::uint32_t bit = 1;
            for (const auto* f = cell.frame.get(); f && bit; f = f->outer.get(), bit <<= 1)
                if (visit(a, cell, *f, bit)) return true;
        }
        return false;
    };
    for (auto i = begin; i < end; ++i)
        carried(p.atoms[i], [&](Atom& a, Cell& cell, const auto& f, std::uint32_t bit) {
            for (const bool left : {true, false}) {
                auto& mask = left ? cell.opens : cell.closes;
                if (!(mask & bit)) continue;
                const float room = left ? f.start_edge() : f.end_edge();
                mask &= ~bit;
                if (!own(a, bit)) (left ? cell.lead : cell.trail) -= room;
                cell.advance -= room;
                a.base.advance -= room;
                edges.push_back({&f, left, i});
            }
            return false;
        });
    if (edges.empty()) return;
    const auto order = visual_order(begin, end);
    const auto count = end - begin;
    for (const auto& edge : edges) {
        // An edge on its own is not in its box, and stays if nothing is.
        const auto put = [&](Atom& atom, bool alone) {
            return carried(atom, [&](Atom& a, Cell& cell, const auto& f, std::uint32_t bit) {
                if (&f != edge.frame || own(a, bit) != alone) return false;
                const float before = cell.advance;
                add_edge(cell, f, bit, edge.left);
                a.base.advance += cell.advance - before;
                if (alone) (edge.left ? cell.lead : cell.trail) -= cell.advance - before;
                return true;
            });
        };
        bool placed = false;
        for (std::size_t k = 0; k < count && !placed; ++k) {
            const auto at = edge.left ? k : count - 1 - k;
            placed = put(p.atoms[order.empty() ? begin + at : order[at]], false);
        }
        if (!placed) put(p.atoms[edge.from], true);
    }
}

template <typename At> std::vector<double> LinePainter::justification(const Block& b, std::size_t count, At at, double slack) const {
    std::vector<JustifyAtomInfo> info;
    info.reserve(count);
    for (std::size_t k = 0; k < count; ++k) {
        const auto& a = p.atoms[at(k)];
        const bool has_text = !a.space && !a.newline && !a.edge && !a.base.cells.empty() &&
                              !a.base.cells.front().image && !a.base.cells.front().math &&
                              !a.base.cells.front().inline_box;
        const bool is_cjk = has_text && has_cjk_typographic_context(a.base.cells.front().command.text);
        info.push_back({a.space, is_cjk, has_text, a.advance()});
    }
    return compute_justification_deltas(info, b.text_justify, slack);
}

// An inline box broken across lines is painted as if it were on one, and
// then cut (box-decoration-break: slice). Its parts are measured before
// the first line that needs them is painted, so that a page which begins
// with a later line finds the same.
void LinePainter::measure_frames(const Block& b, std::size_t stop) {
    if (p.frame_parts || axes.vertical() || p.lines.size() < 2) return;
    const auto needs = [](const InlineFrame* f) {
        for (std::size_t n = 0; f && n < 64; f = f->outer.get(), ++n) if (f->spans_lines()) return true;
        return false;
    };
    bool any = false;
    for (auto i = p.first; i < stop && !any; ++i)
        for (const auto& cell : p.atoms[i].base.cells) any |= needs(cell.frame.get());
    if (!any) return;
    auto& parts = p.frame_parts.emplace();
    for (std::size_t n = 0; n < p.lines.size(); ++n) {
        platform.check_cancelled();
        const auto& line = p.lines[n];
        auto end = line.end;
        if (end > line.begin && (p.atoms[end - 1].newline || p.atoms[end - 1].space)) --end;
        std::vector<double> gaps;
        if (line.end != p.atoms.size() && !p.atoms[line.end - 1].newline ? b.justify : b.justify_last) {
            const float width = n >= p.confirmed_lines && n - p.confirmed_lines < p.measures.size() ?
                                p.measures[n - p.confirmed_lines] : p.measure;
            double slack = width - (n ? 0.f : first_indent(b, width, options));
            for (auto i = line.begin; i < end; ++i) slack -= p.atoms[i].advance();
            gaps = justification(b, end - line.begin, [&](std::size_t k) { return line.begin + k; }, slack);
        }
        const auto from = parts.size();
        double u = 0;
        struct Extent { double begin, end; };
        std::vector<Extent> extents;
        for (auto i = line.begin; i < end; ++i) {
            const auto& a = p.atoms[i];
            const double gap = gaps.empty() ? 0. : gaps[i - line.begin];
            double at = u - a.hang_start + (a.measure() - a.base.advance) / 2;
            for (const auto& cell : a.base.cells) {
                std::array<const InlineFrame*, 64> chain;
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
std::pair<float, float> LinePainter::joined_frame(const FrameRun& run) const {
    const auto alone = std::pair{run.u0, run.u1 - run.u0};
    if (!p.frame_parts || !run.frame->spans_lines() || (run.opens && run.closes)) return alone;
    if (std::ranges::count_if(frame_runs, [&](const auto& r) { return r.frame == run.frame; }) != 1) return alone;
    const auto line = std::ranges::upper_bound(p.lines, p.first, {}, &LineMetrics::begin) - p.lines.begin() - 1;
    float before = 0, after = 0;
    for (const auto& part : *p.frame_parts)
        if (part.frame == run.frame && std::ptrdiff_t(part.line) != line)
            (std::ptrdiff_t(part.line) < line ? before : after) += part.width;
    return {run.u0 - (run.frame->rtl ? after : before), run.u1 - run.u0 + before + after};
}

// Extend every frame around a cell over it, outermost first. An inner
// frame starts after the edges of the outer ones the cell opens.
void LinePainter::gather_frames(const Cell& cell, float u, float span, float y, std::vector<Command>& out) {
    std::array<const InlineFrame*, 64> chain;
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
                   (!p.bidi || std::abs(r.u1 - u0) < .5f || std::abs(r.u0 - u1) < .5f);
        });
        if (run != frame_runs.rend()) {
            if (p.bidi && std::abs(run->u1 - u0) >= .5f) run->u0 = u0;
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

// Each run's border box spans its content area, padding and borders.
// The left edge is drawn on the first fragment, the right on the last.
// Returns their outlines, which belong over the text.
std::vector<Command> LinePainter::flush_frame_runs(LocalLine* local, float slot) {
    std::vector<Command> outlines;
    // Text painted later may have joined two fragments.
    for (std::size_t i = 0; p.bidi && i < frame_runs.size(); ++i)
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
        const bool border_image = f.image && has_border_image(*f.image);
        const bool layers = f.image && has_layers(*f.image);
        const SplitSides sides{it->opens, it->closes};
        // With only a part of a known whole, the whole is painted and cut.
        const auto [joined_u, joined_width] = joined_frame(*it);
        const auto whole = map(joined_u, top, joined_width, bottom - top);
        const bool split = !(it->opens && it->closes);
        const bool joined = split && joined_width > it->u1 - it->u0;
        const auto around = joined ? SplitSides{} : sides;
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
            cut(split, shadow_reach(*f.shadows), [&] { paint_shadows(*f.shadows, whole, pieces); });
        if (drawn && ((f.background >> 24) || layers)) cut(joined && f.rounded, 0, [&] {
            if (f.rounded) pieces.push_back(rounded_clip(*f.rounded, whole, false, around));
            if (f.background >> 24) {
                Command fill{};
                fill.kind = CommandKind::Fill;
                fill.box = border_box;
                fill.color = f.background;
                pieces.push_back(std::move(fill));
            }
            const auto view = host.view();
            if (layers)
                paint_background(*f.image, border_box, whole, pieces, local ? nullptr : &view, around,
                                           [this](const std::string& note) { warn(scene, note); });
            if (f.rounded) restore();
        });
        if (f.inner_shadows && drawn)
            cut(split, 0, [&] { paint_shadows(*f.inner_shadows, whole, pieces); });
        if (f.link && drawn) pieces.push_back(link_mark(f.link, border_box));
        if (f.look && drawn)
            paint_outline(*f.look, map, {it->u0, top, it->u1 - it->u0, bottom - top}, {}, outlines);
        if (border_image && joined)
            paint_background_border(*f.image, border_box, whole, pieces);
        else if (border_image)
            paint_background_border(*f.image, border_box,
                map(it->opens ? it->u0 : it->u0 - extend, top,
                    it->u1 - it->u0 + extend * (2 - it->opens - it->closes), bottom - top), pieces);
        else if (f.rounded && drawn)
            cut(joined, 0, [&] { paint_rounded_borders(*f.rounded, whole, pieces, around); });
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

// Extend the lines of every decorating box over a cell. A run stays one
// path, so that dashes and waves keep their phase between words. The
// edges of a box are crossed by the lines around it, not by its own.
void LinePainter::gather_decorations(const Cell& cell, float u, float span, float y) {
    const float start = u + cell.lead, stop = u + span - cell.trail;
    const float baseline = axes.vertical() ? y : y + cell.ascent + cell.baseline_shift - cell.offset;
    std::vector<DecorationShadow> shadows;
    if (cell.shadows) for (const auto& s : *cell.shadows)
        shadows.push_back({s.x, s.y, s.blur, s.current ? cell.color : s.color});
    const float area = cell.area > 0 ? cell.area : cell.size;
    const float ascent = area / 2 + cell.ascent - cell.size / 2, descent = area - ascent;
    const auto decorate = [&](const Decoration& box, float from, float to) -> DecorationRun* {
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
    struct Edge { const TextDecorations* around; float from, to; };
    std::vector<Edge> edges, after;
    float a = start, z = stop;
    std::size_t n = 0;
    for (const auto* f = cell.frame.get(); f && n < 32 && (cell.opens | cell.closes) >> n; f = f->outer.get(), ++n) {
        if (n == 0 && cell.command.text.empty()) continue;  // an edge on its own is all there is
        if (cell.opens >> n & 1) {
            edges.push_back({f->around.get(), a - f->start_edge(), a});
            a -= f->start_edge();
        }
        if (cell.closes >> n & 1) {
            after.push_back({f->around.get(), z, z + f->end_edge()});
            z += f->end_edge();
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
        if (!axes.vertical() && !whitespace(c.text) && avoids_ink(*cell.decorations, c.text))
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
void LinePainter::enter_fade(const FadeRef& next, LocalLine* local, float slot) {
    if (next == line_fade) return;
    paint_decoration_runs(local, slot);
    line_fades = line_marks = true;
    auto& out = commands(local);
    std::vector<const Fade*> now, then;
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
    for (auto it = then.rbegin(); it != then.rend(); ++it) out.push_back(open_opacity((*it)->opacity));
    line_fade = next;
}

void LinePainter::paint_decoration_runs(LocalLine* local, float slot) {
    auto& out = commands(local);
    const auto place = [&](float along, float across) {
        const auto at = local ? axes.relative(along, across, 0, 0) : axes.map(along, across, 0, 0, slot);
        return std::pair{at.x, at.y};
    };
    const auto runs = std::exchange(decoration_runs, {});
    for (const auto& run : runs)
        paint_decoration(run, axes.vertical(), place, platform, out, scene.warnings);
    line_marks |= !runs.empty();
}

void LinePainter::flush_decorations(LocalLine* local, float slot) {
    auto& out = commands(local);
    paint_decoration_runs(local, slot);
    if (line_marks) order_text_paint(out, line_begin, local ? std::span<MathExpression>{} : scene.math);
    if (std::exchange(line_fades, false)) bound_opacity(out, line_begin);
}

void LinePainter::paint_inline_box(const InlineBoxLayout& layout, float u, float y, float slot, LocalLine* local) {
    const auto& box = *layout.box;
    auto& out = commands(local);
    const auto map = [&](float x, float v, float w, float h) {
        return local ? axes.relative(x, v, w, h) : axes.map(x, v, w, h, slot);
    };
    const float bx = u + box.margin.left, by = y + box.margin.top;
    const float bw = layout.content_width + box.padding.horizontal() + box.left.size + box.right.size;
    const float bh = layout.content_height + box.padding.vertical() + box.top.size + box.bottom.size;
    const auto border_box = map(bx, by, bw, bh);
    const bool drawn = bw > 0 && bh > 0;
    const auto group = out.size();
    if (box.opacity < 1) out.push_back(open_opacity(box.opacity));
    const auto restore = [&] {
        Command end{};
        end.kind = CommandKind::Restore;
        out.push_back(std::move(end));
    };
    const bool rounds = box.rounded && drawn;
    paint_box(box, {box.top, box.right, box.bottom, box.left}, map, {bx, by, bw, bh}, {}, 0, out,
                    [this](const std::string& note) { warn(scene, note); });
    if (local && scrolls(axes, options)) local->wholes.push_back(border_box);
    if (!box.id.empty()) {
        if (local) local->anchors.emplace_back(box.id, border_box);
        else host.anchor(box.id, border_box);
    }
    const float cx = bx + box.left.size + box.padding.left;
    float cy = by + box.top.size + box.padding.top;
    Box window{};
    if (box.clips) {
        window = map(bx + box.left.size, by + box.top.size, std::max(0.f, bw - box.left.size - box.right.size),
                     std::max(0.f, bh - box.top.size - box.bottom.size));
        out.push_back(rounds ? rounded_clip(*box.rounded, border_box, true) : paint::clip(window, {}));
    }
    if (box.media != InlineMedia::None && layout.content_width > 0 && layout.content_height > 0)
        paint_media(box.media, box.poster, cx, cy, layout.content_width, layout.content_height, map, out);
    if (box.region && layout.content_width > 0 && layout.content_height > 0) {
        auto region = *box.region;
        region.bounds = map(cx, cy, layout.content_width, layout.content_height);
        if (local) local->media.push_back(std::move(region));
        else {
            LocalTargets targets;
            targets.media.push_back(std::move(region));
            host.publish(targets, 0, 0, nullptr);
        }
    }
    if (box.image && layout.content_width > 0 && layout.content_height > 0) {
        Command image{};
        image.kind = box.image->is_svg ? CommandKind::Svg : CommandKind::Image;
        image.text = box.image->path;
        image.box = map(cx, cy, layout.content_width, layout.content_height);
        picture_targets(*box.image, image.box, local);
        if (!box.image->hidden) paint_picture(box.image->fitted(std::move(image)), box.image->shape, out);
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
            translate_command(cmd, origin.x, origin.y);
            out.push_back(std::move(cmd));
        }
        if (!local) host.publish(line, origin.x, origin.y, box.clips ? &window : nullptr);
        else {
            auto targets = static_cast<const LocalTargets&>(line);
            targets.each([&](Box& b) { b.x += origin.x; b.y += origin.y; });
            if (box.clips) {
                const auto cut = [&](auto& regions) {
                    for (auto& r : regions) r.bounds = intersect(r.bounds, window);
                    std::erase_if(regions, [](const auto& r) { return !(r.bounds.width > 0 && r.bounds.height > 0); });
                };
                cut(targets.links);
                cut(targets.media);
            }
            local->append(std::move(targets), 0, 0);
        }
        cy += line.height;
    }
    overlays(false);
    if (box.clips) restore();
    if (box.opacity < 1) close_opacity(out, group);
}

} // namespace bookcore::html::typeset
