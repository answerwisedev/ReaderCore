#include "html_flow_math.h"
#include "html_text.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <stdexcept>

namespace bookcore::html::flow {
namespace {

using Role = MathRole;
using text::MathMetrics;

// During measurement y is the downward offset of the child's baseline
// from the parent baseline. No glyphs are moved until flattening.
struct Part {
    explicit Part(const MathNode* source) : node(source) {}
    const MathNode* node = nullptr;
    float x = 0, y = 0, width = 0, up = 0, down = 0, correction = 0;
    std::vector<Part> children;
    std::vector<Command> ink;

    void include(const Part& child) {
        width = std::max(width, child.x + child.width);
        up = std::max(up, child.up - child.y);
        down = std::max(down, child.down + child.y);
    }
    void rule(float start, float top, float length, float stroke, std::uint32_t color) {
        auto& c = ink.emplace_back();
        c.kind = CommandKind::Fill;
        c.box = {start, top, length, stroke};
        c.color = color;
        up = std::max(up, -top);
        down = std::max(down, top + stroke);
    }
};

struct Level {
    unsigned depth;
    bool display, cramped;
    Level script(bool below) const { return {depth + 1, false, below || cramped}; }
    Level operand(bool below) const { return {depth + !display, false, below || cramped}; }
};

// MathML Core §5.1 fallback constants. For fonts without a MATH table,
// use their x-height and rule metrics. No device-dependent minimum stroke.
MathMetrics fallback(const text::FontMetrics& f, float size) {
    MathMetrics m;
    const auto rule = f.underline_thickness > 0 ? f.underline_thickness : size / 20;
    m.script_percent_scale_down = 71;
    m.script_script_percent_scale_down = 50.41f;
    m.axis_height = f.x_height / 2;
    m.superscript_shift_up = m.superscript_shift_up_cramped = f.x_height;
    m.superscript_baseline_drop_max = f.x_height;
    m.superscript_bottom_min = f.x_height / 4;
    m.superscript_bottom_max_with_subscript = m.subscript_top_max = 4 * f.x_height / 5;
    m.subscript_shift_down = f.em_descent;
    m.sub_superscript_gap_min = 4 * rule;
    m.space_after_script = size / 24;
    m.fraction_rule_thickness = m.radical_rule_thickness = rule;
    m.fraction_numerator_gap_min = m.fraction_denominator_gap_min = rule;
    m.fraction_num_display_style_gap_min = m.fraction_denom_display_style_gap_min = 3 * rule;
    m.radical_vertical_gap = rule * 1.25f;
    m.radical_display_style_vertical_gap = rule + f.x_height / 4;
    m.radical_extra_ascender = rule;
    m.radical_kern_before_degree = 5 * size / 18;
    m.radical_kern_after_degree = -10 * size / 18;
    m.radical_degree_bottom_raise_percent = 60;
    return m;
}

struct Metrics {
    MathMetrics values;
    bool native;
};

bool fence(std::string_view op) {
    return op == "(" || op == ")" || op == "[" || op == "]" || op == "{" ||
           op == "}" || op == "|" || op == "⟨" || op == "⟩" || op == "‖";
}

bool opening(std::string_view op) {
    return op == "(" || op == "[" || op == "{" || op == "⟨";
}

// Lengths from the MathML operator dictionary, in eighteenths of an em.
float spacing(std::string_view op, bool prefix, bool before, float size) {
    if (fence(op) || prefix || op == "!") return 0;
    if (op == "\u2061" || op == "\u2062" || op == "\u2063" || op == "\u2064") return 0;
    if (op == "," || op == ";") return before ? 0 : size * 3 / 18;
    if (op == "+" || op == "−" || op == "-" || op == "×" || op == "÷" || op == "±" ||
        op == "∓" || op == "·" || op == "⋅") return size * 4 / 18;
    if (op == "/") return 0;
    return size * 5 / 18;
}

// Single Latin identifiers use the mathematical italic in the same
// face when available. Mapping is for glyph lookup only.
std::string italic(std::string_view s, const text::FontFace& face) {
    if (s.size() != 1) return {};
    const char ch = s[0];
    const char32_t cp = ch >= 'A' && ch <= 'Z' ? 0x1d434 + ch - 'A' :
                        ch == 'h' ? 0x210e : ch >= 'a' && ch <= 'z' ? 0x1d44e + ch - 'a' : 0;
    if (!cp || !face.has_glyph(cp)) return {};
    if (cp == 0x210e) return "ℎ";
    return {char(0xf0 | (cp >> 18)), char(0x80 | ((cp >> 12) & 63)),
            char(0x80 | ((cp >> 6) & 63)), char(0x80 | (cp & 63))};
}

struct Layout {
    const MathContext& context;
    std::map<std::pair<std::uint32_t, float>, Metrics> cache;
    float first_scale = 1, second_scale = 1, scale = 1;
    std::size_t total_parts = 0;

    const Metrics& metrics(const Style& s, float size) {
        const auto key = std::pair{s.font, size};
        if (auto it = cache.find(key); it != cache.end()) return it->second;
        const auto& face = context.fonts(s).faces.front();
        const auto native = face.math_metrics(size);
        const auto result = native ? *native : fallback(face.metrics(size), size);
        return cache.emplace(key, Metrics{result, native.has_value()}).first->second;
    }

    float size_of(const Style& s, Level level) const {
        const auto size = s.size * scale * (!level.depth ? 1.f : level.depth == 1 ? first_scale : second_scale);
        if (!(size > 0 && size <= 65536)) throw std::invalid_argument("Invalid math font size");
        return size;
    }

    // A token can span multiple original text nodes. Each command keeps
    // a single source id even if its glyphs require several fallback fonts.
    Part token(const MathNode& node, Level level) {
        Part out{&node};
        for (const auto& span : node.spans) {
            const auto& fonts = context.fonts(span.style);
            const auto source = context.content(span);
            const auto& def = context.definition(span.style.font);
            const auto substitution = node.role == Role::Identifier && node.spans.size() == 1 && !def.italic ?
                italic(source, fonts.faces.front()) : std::string{};
            const CollapsedSource normalized(source, span.begin);
            text::ShapeRequest req;
            req.utf8 = substitution.empty() ? std::string_view(normalized.text) : std::string_view(substitution);
            req.font_size = size_of(span.style, level);
            req.direction = text::Direction::LeftToRight;
            req.language = span.style.language;
            req.script_tag = 0x5a6d7468; // Zmth
            if (level.depth) req.features.push_back({0x73737479, std::min(level.depth, 2u)}); // ssty
            for (const auto& f : def.features) req.features.push_back({f.tag, f.value});
            const auto shaped = text::shape_with_fallback(fonts.faces, req);
            auto data = std::make_shared<ShapedText>();
            data->font_size = req.font_size;
            float up = 0, down = 0, left = 0, right = 0;
            for (const auto& part : shaped.runs) {
                const auto& face = fonts.faces.at(part.font_index);
                auto& run = data->runs.emplace_back();
                run.font = fonts.descriptors.at(part.font_index);
                const auto begin = part.source_begin;
                run.source_begin = substitution.empty() ? normalized.offsets.at(begin) : span.begin;
                run.source_end = substitution.empty() ? normalized.offsets.at(part.source_end) : span.end;
                for (const auto& g : part.glyphs.glyphs) {
                    const auto x = data->x_advance + g.x_offset;
                    if (const auto ink = face.ink_bounds(g.id, req.font_size)) {
                        up = std::max(up, -ink->top - g.y_offset);
                        down = std::max(down, ink->bottom + g.y_offset);
                        left = std::min(left, x + ink->left);
                        right = std::max(right, x + ink->right);
                    }
                    run.glyphs.push_back({g.id,
                        substitution.empty() ? normalized.offsets.at(begin + g.source_begin) : span.begin,
                        substitution.empty() ? normalized.offsets.at(begin + g.source_end) : span.end,
                        x, g.y_offset, g.x_advance, 0});
                    data->x_advance += g.x_advance;
                }
                if (!run.glyphs.empty())
                    out.correction = face.math_italic_correction(run.glyphs.back().id, req.font_size);
            }
            if (!(up + down > 0)) up = fonts.faces.front().metrics(req.font_size).x_height;
            auto& cmd = out.ink.emplace_back();
            cmd.kind = CommandKind::Text;
            cmd.text = source;
            cmd.font = span.style.font;
            cmd.color = span.style.color;
            cmd.text_node = span.node;
            cmd.source_begin = span.begin;
            cmd.source_end = span.end;
            cmd.box = {out.width, -up, std::max(data->x_advance, right) - left, up + down};
            // The same unscaled positions are consumed by the painter and
            // text index, including an overhanging italic first character.
            for (auto& run : data->runs) for (auto& g : run.glyphs) g.x -= left;
            cmd.text_x = out.width;
            cmd.shaped_text = std::move(data);
            out.width += cmd.box.width;
            out.up = std::max(out.up, up);
            out.down = std::max(out.down, down);
        }
        return out;
    }

    struct Segment {
        std::uint32_t glyph;
        float bottom; // Distance from the bottom of the construction.
    };

    // OpenType MATH, MathVariants. Repeat every extender the same number
    // of times. Use connector lengths to distribute the actual overlap.
    static std::vector<Segment> assemble(const text::MathStretch& recipe, float target) {
        constexpr std::size_t limit = 512;
        std::vector<const text::MathPart*> parts;
        if (recipe.parts.empty() || recipe.parts.size() > limit || recipe.min_overlap < 0) return {};
        const auto extenders = std::ranges::count_if(recipe.parts, &text::MathPart::extender);
        if (!extenders) return {};
        float fixed = recipe.min_overlap, extra = 0;
        for (const auto& part : recipe.parts) {
            if (part.full_advance <= 0) return {};
            (part.extender ? extra : fixed) += part.full_advance - recipe.min_overlap;
        }
        if (!(extra > 0)) return {};
        const auto copies = std::max(0.f, std::ceil((target - fixed) / extra));
        if (copies * extenders + recipe.parts.size() - extenders > limit)
            throw std::length_error("Math glyph assembly exceeds part limit");
        for (const auto& part : recipe.parts) {
            const auto n = part.extender ? static_cast<std::size_t>(copies) : 1u;
            parts.insert(parts.end(), n, &part);
        }
        if (parts.size() < 2) return {};
        float max_length = parts.front()->full_advance, room = 0;
        for (std::size_t i = 1; i < parts.size(); ++i) {
            const auto limit = std::min(parts[i - 1]->end_connector, parts[i]->start_connector);
            if (limit < recipe.min_overlap) return {};
            room += limit - recipe.min_overlap;
            max_length += parts[i]->full_advance - recipe.min_overlap;
        }
        const auto fraction = room ? std::clamp((max_length - target) / room, 0.f, 1.f) : 0;
        float offset = 0;
        std::vector<Segment> segments;
        for (std::size_t i = 0; i < parts.size(); ++i) {
            if (i) {
                const auto limit = std::min(parts[i - 1]->end_connector, parts[i]->start_connector);
                offset -= recipe.min_overlap + fraction * (limit - recipe.min_overlap);
            }
            segments.push_back({parts[i]->glyph_id, offset});
            offset += parts[i]->full_advance;
        }
        return segments;
    }

    // Return a single selectable fence, or a generated radical sign. Pieces
    // of an assembly share a glyph cluster and never add text to a quote.
    std::optional<Command> stretch(const Style& style, std::string_view symbol, float size, float target,
                                   const Span* span) {
        const auto& fonts = context.fonts(style);
        const auto cp = first_codepoint(symbol);
        auto face = std::ranges::find_if(fonts.faces, [&](const auto& f) { return f.has_glyph(cp); });
        if (face == fonts.faces.end()) return std::nullopt;
        text::ShapeRequest request;
        request.utf8 = symbol;
        request.font_size = size;
        request.direction = text::Direction::LeftToRight;
        const auto base = face->shape(request);
        if (base.glyphs.size() != 1) throw std::invalid_argument("Invalid math operator glyph");
        const auto id = base.glyphs.front().id;
        auto recipe = face->math_stretch(id, size);
        const auto bounds = [&](std::uint32_t glyph) {
            const auto b = face->ink_bounds(glyph, size);
            if (!b || !(b->bottom > b->top)) throw std::invalid_argument("Empty math operator outline");
            return *b;
        };
        const auto height = [&](std::uint32_t glyph) {
            const auto b = bounds(glyph);
            return b.bottom - b.top;
        };
        auto chosen = id;
        const auto natural_size = size;
        float extent = height(id);
        for (const auto& v : recipe.variants) {
            if (extent >= target) break;
            const auto h = height(v.glyph_id);
            if (h > extent) {
                extent = h;
                chosen = v.glyph_id;
            }
        }
        std::vector<Segment> segments;
        if (extent < target) segments = assemble(recipe, target);
        if (segments.empty()) {
            // Without a construction stretch along the requested axis only.
            // Measure the larger outline, then restore its natural width.
            if (extent < target) {
                size *= target / extent;
                if (!(size <= 65536)) throw std::length_error("Math operator exceeds font size limit");
            }
            segments.push_back({chosen, 0});
        }
        total_parts += segments.size();
        if (total_parts > 16384) throw std::length_error("Math expression exceeds glyph part limit");
        auto data = std::make_shared<ShapedText>();
        data->font_size = size;
        auto& run = data->runs.emplace_back();
        run.font = fonts.descriptors.at(face - fonts.faces.begin());
        if (span) {
            run.source_begin = span->begin;
            run.source_end = span->end;
        }
        float left = 0, right = 0, top = 0;
        for (const auto& s : segments) {
            const auto b = bounds(s.glyph);
            const auto y = -s.bottom - b.bottom;
            left = std::min(left, b.left);
            right = std::max(right, b.right);
            // The overbar must join the top of the radical at the edge
            // of the ink, even when the glyph has a right side bearing.
            if (span) right = std::max(right, face->glyph_advance(s.glyph, size));
            top = std::min(top, y + b.top);
            run.glyphs.push_back({s.glyph, run.source_begin, run.source_end, 0, y, 0, 0});
        }
        data->x_advance = right - left;
        for (auto& g : run.glyphs) g.x -= left;
        run.glyphs.front().x_advance = data->x_advance;
        Command cmd{};
        cmd.kind = CommandKind::Text;
        cmd.font = style.font;
        cmd.color = style.color;
        cmd.text = symbol;
        if (span) {
            cmd.text_node = span->node;
            cmd.source_begin = span->begin;
            cmd.source_end = span->end;
        }
        if (size > natural_size) {
            cmd.text_axis = TextAxis::MathStretch;
            cmd.text_scale_x = natural_size / size;
        }
        cmd.box = {0, top, data->x_advance * cmd.text_scale_x, -top};
        cmd.shaped_text = std::move(data);
        return cmd;
    }

    Part row(const MathNode& node, Level level, float size, const MathMetrics& m) {
        Part out{&node};
        std::vector<std::string_view> ops;
        float up = 0, down = 0;
        for (const auto& child : node.children) {
            const auto op = child.role == Role::Operator && child.spans.size() == 1 ?
                context.content(child.spans.front()) : std::string_view{};
            ops.push_back(op);
            auto& item = out.children.emplace_back(build(child, level));
            if (!fence(op)) {
                up = std::max(up, item.up);
                down = std::max(down, item.down);
            }
        }
        const auto target = 2 * std::max(up - m.axis_height, down + m.axis_height);
        for (std::size_t i = 0; i < out.children.size(); ++i) {
            auto& child = out.children[i];
            const auto op = ops[i];
            if (fence(op) && target > child.up + child.down && up + down > 0) {
                const auto& s = child.node->spans.front();
                // Retain the original missing glyph and its source range if
                // none of the supplied faces covers this author character.
                if (auto symbol = stretch(s.style, op, size_of(s.style, level), target, &s)) {
                    child.width = symbol->box.width;
                    child.up = symbol->box.height / 2 + m.axis_height;
                    child.down = symbol->box.height - child.up;
                    symbol->text_baseline = child.down;
                    symbol->box.y = -child.up;
                    child.ink.clear();
                    child.ink.push_back(std::move(*symbol));
                }
            }
            const bool pad = !level.depth && !op.empty();
            const auto prefix = !i || (!ops[i - 1].empty() && (!fence(ops[i - 1]) || opening(ops[i - 1])));
            child.x = out.width + (pad && i ? spacing(op, prefix, true, size) : 0);
            out.include(child);
            if (pad && i + 1 < out.children.size()) out.width += spacing(op, prefix, false, size);
        }
        if (!out.children.empty()) out.correction = out.children.back().correction;
        return out;
    }

    Part scripts(const MathNode& node, Level level, const MathMetrics& m) {
        Part out{&node};
        const bool sub = node.role != Role::Superscript, sup = node.role != Role::Subscript;
        out.children.reserve(node.children.size());
        auto& base = out.children.emplace_back(build(node.children[0], level));
        out.include(base);
        Part* below = sub ? &out.children.emplace_back(build(node.children[1], level.script(true))) : nullptr;
        Part* above = sup ? &out.children.emplace_back(build(node.children.back(), level.script(false))) : nullptr;
        const bool compact = level.cramped && m.superscript_shift_up_cramped > 0;
        auto rise = above ? std::max({compact ? m.superscript_shift_up_cramped : m.superscript_shift_up,
                    base.up - m.superscript_baseline_drop_max, above->down + m.superscript_bottom_min}) : 0;
        auto drop = below ? std::max({m.subscript_shift_down, base.down + m.subscript_baseline_drop_min,
                    below->up - m.subscript_top_max}) : 0;
        if (above && below) {
            const auto gap = rise - above->down + drop - below->up;
            auto shortage = std::max(0.f, m.sub_superscript_gap_min - gap);
            const auto raise = std::clamp(m.superscript_bottom_max_with_subscript - rise + above->down,
                                          0.f, shortage);
            rise += raise;
            drop += shortage - raise;
        }
        if (below) {
            below->x = base.width;
            below->y = drop;
            out.include(*below);
        }
        if (above) {
            above->x = base.width + std::max(0.f, base.correction);
            above->y = -rise;
            out.include(*above);
        }
        out.width += std::max(0.f, m.space_after_script);
        return out;
    }

    Part fraction(const MathNode& node, Level level, const MathMetrics& m) {
        Part out{&node};
        out.children.push_back(build(node.children[0], level.operand(false)));
        out.children.push_back(build(node.children[1], level.operand(true)));
        auto& num = out.children[0];
        auto& den = out.children[1];
        const auto stroke = m.fraction_rule_thickness;
        const auto top = -m.axis_height - stroke / 2;
        const auto up = level.display ? m.fraction_numerator_display_style_shift_up : m.fraction_numerator_shift_up;
        const auto down = level.display ? m.fraction_denominator_display_style_shift_down : m.fraction_denominator_shift_down;
        const auto above = level.display ? m.fraction_num_display_style_gap_min : m.fraction_numerator_gap_min;
        const auto below = level.display ? m.fraction_denom_display_style_gap_min : m.fraction_denominator_gap_min;
        num.y = std::min(-up, top - above - num.down);
        den.y = std::max(down, top + stroke + below + den.up);
        out.width = std::max(num.width, den.width);
        num.x = (out.width - num.width) / 2;
        den.x = (out.width - den.width) / 2;
        out.rule(0, top, out.width, stroke, node.style.color);
        out.include(num);
        out.include(den);
        return out;
    }

    // A generated radical has no corresponding source character. When no
    // face supplies it, connect a closed outline to the measured overbar.
    // Limit the hook to the x-height even on a tall matrix.
    static Command radical_outline(float height, float ex, float stroke, std::uint32_t color) {
        Command c{};
        c.kind = CommandKind::FillPath;
        c.color = color;
        const auto width = std::max(2 * ex, 8 * stroke);
        const auto hook = std::min(ex, height / 2);
        const auto foot = width / 2, shoulder = width / 4;
        const auto top = -height;
        const auto weight = std::min(stroke, hook / 2);
        c.box = {0, top, width, height};
        c.path = {0, 0, -hook + weight,
                  1, shoulder, -hook,
                  1, foot, -2 * weight,
                  1, width - 2 * weight, top,
                  1, width, top,
                  1, width, top + stroke,
                  1, width - weight, top + stroke,
                  1, foot + weight / 2, 0,
                  1, foot - weight / 2, 0,
                  1, shoulder - weight / 2, -hook + weight,
                  1, 0, -hook + 2 * weight, 3};
        return c;
    }

    Part radical(const MathNode& node, Level level, float size, const MathMetrics& m) {
        Part out{&node};
        const auto indexed = node.role == Role::Root;
        level.cramped = true;
        auto base = indexed ? build(node.children[0], level) : row(node, level, size, m);
        const auto stroke = m.radical_rule_thickness;
        const auto gap = level.display ? m.radical_display_style_vertical_gap : m.radical_vertical_gap;
        const auto top = -(base.up + gap + stroke);
        const auto& faces = context.fonts(node.style).faces;
        auto glyph_sign = stretch(node.style, "√", size, base.down - top, nullptr);
        auto sign = glyph_sign ? std::move(*glyph_sign) :
            radical_outline(base.down - top, faces.front().metrics(size).x_height, stroke, node.style.color);
        float left = 0;
        if (indexed) {
            auto degree = build(node.children[1], level.script(true).script(true));
            degree.x = std::max(0.f, m.radical_kern_before_degree);
            degree.y = top + sign.box.height * (1 - m.radical_degree_bottom_raise_percent / 100) - degree.down;
            left = std::max(0.f, degree.x + degree.width + m.radical_kern_after_degree);
            // Negative degree kern may enter the open space to the
            // left of the slant. Never cross the actual radical ink.
            if (sign.shaped_text) {
                const auto face = std::ranges::find_if(faces, [](const auto& f) { return f.has_glyph(U'√'); });
                const auto& shape = *sign.shaped_text;
                for (const auto& glyph : shape.runs.front().glyphs) {
                    const auto y = top + sign.box.height + glyph.y;
                    const auto intervals = face->ink_intervals(glyph.id, shape.font_size,
                        degree.y - degree.up - y, degree.y + degree.down - y);
                    for (const auto& band : intervals) {
                        const auto edge = (glyph.x + band.left) * sign.text_scale_x;
                        left = std::max(left, degree.x + degree.width + stroke - edge);
                    }
                }
            } else left = degree.x + degree.width + stroke;
            out.include(degree);
            out.children.push_back(std::move(degree));
        }
        translate_math_ink(sign, left, top + sign.box.height);
        base.x = sign.box.x + sign.box.width;
        out.include(base);
        out.up = std::max(out.up, -top + m.radical_extra_ascender);
        out.down = std::max(out.down, top + sign.box.height);
        out.ink.push_back(std::move(sign));
        out.rule(base.x, top, base.width, stroke, node.style.color);
        // mroot has radicand before degree in source order. msqrt has
        // an inferred row, whose children belong directly to the radical.
        if (indexed) out.children.insert(out.children.begin(), std::move(base));
        else {
            out.children = std::move(base.children);
            for (auto& child : out.children) child.x += base.x;
        }
        return out;
    }

    Part matrix(const MathNode& node, Level level, float size, const MathMetrics& m) {
        Part out{&node};
        // MathML's default column and row spacing: .8em and 1ex.
        const auto column_gap = size * .8f;
        const auto row_gap = context.fonts(node.style).faces.front().metrics(size).x_height;
        std::vector<float> widths(node.children.front().children.size());
        for (const auto& source : node.children) {
            context.account();
            auto& r = out.children.emplace_back(&source);
            for (std::size_t j = 0; j < source.children.size(); ++j) {
                auto& cell = r.children.emplace_back(build(source.children[j], {level.depth, false, level.cramped}));
                widths.at(j) = std::max(widths.at(j), cell.width);
                r.up = std::max(r.up, cell.up);
                r.down = std::max(r.down, cell.down);
            }
        }
        float height = 0;
        for (auto& r : out.children) {
            if (height) height += row_gap;
            r.y = height + r.up;
            height += r.up + r.down;
            for (std::size_t j = 0; j < r.children.size(); ++j) {
                if (j) r.width += column_gap;
                r.children[j].x = r.width + (widths[j] - r.children[j].width) / 2;
                r.width += widths[j];
            }
        }
        for (auto& r : out.children) {
            r.y -= height / 2 + m.axis_height;
            out.include(r);
        }
        return out;
    }

    Part build(const MathNode& node, Level level) {
        context.account();
        const auto size = size_of(node.style, level);
        const auto& m = metrics(node.style, size).values;
        switch (node.role) {
        case Role::Identifier: case Role::Number: case Role::Text: case Role::Operator:
            return token(node, level);
        case Role::Superscript: case Role::Subscript: case Role::SubSup:
            return scripts(node, level, m);
        case Role::Fraction:
            return fraction(node, level, m);
        case Role::Root: case Role::SquareRoot:
            return radical(node, level, size, m);
        case Role::Matrix:
            return matrix(node, level, size, m);
        case Role::Formula: case Role::Row: case Role::MatrixCell:
            return row(node, level, size, m);
        case Role::MatrixRow: break;
        }
        throw std::invalid_argument("Invalid math layout role");
    }
};

void flatten(MathLayout& out, Part& part, float x, float baseline, std::uint32_t parent) {
    x += part.x;
    baseline += part.y;
    const auto index = out.expression.nodes.size();
    out.expression.nodes.push_back({part.node->role, parent,
        static_cast<std::uint32_t>(out.commands.size()), 0,
        {x, baseline - part.up, part.width, part.up + part.down}, baseline, part.node->id});
    for (auto& cmd : part.ink) {
        translate_math_ink(cmd, x, baseline);
        out.commands.push_back(std::move(cmd));
    }
    for (auto& child : part.children)
        flatten(out, child, x, baseline, static_cast<std::uint32_t>(index + 1));
    out.expression.nodes[index].command_end = static_cast<std::uint32_t>(out.commands.size());
}

} // namespace

void translate_math_ink(Command& cmd, float dx, float dy) {
    cmd.box.x += dx;
    cmd.box.y += dy;
    if (cmd.kind == CommandKind::Text) {
        cmd.text_x += dx;
        cmd.text_baseline += dy;
    } else if (cmd.kind == CommandKind::FillPath) {
        // The generated outline contains only move/line triples and close.
        for (std::size_t i = 0; i + 2 < cmd.path.size(); i += 3) {
            cmd.path[i + 1] += dx;
            cmd.path[i + 2] += dy;
        }
    }
}

MathLayout layout_math(const MathNode& source, const MathContext& context) {
    Layout engine{context, {}};
    const auto& primary = engine.metrics(source.style, source.style.size);
    engine.first_scale = primary.values.script_percent_scale_down / 100;
    engine.second_scale = primary.values.script_script_percent_scale_down / 100;
    if (!(engine.first_scale > 0 && engine.first_scale <= 1 &&
          engine.second_scale > 0 && engine.second_scale <= 1))
        throw std::invalid_argument("Invalid math script scale");
    auto box = engine.build(source, {0, source.display, false});
    // Preserve the requested size unless the entire empty column cannot
    // hold this expression. Never fit against only the end of a page or
    // a temporary float band. Rebuild from the font for each trial, since
    // variant choices and script metrics are not a linear transform.
    const auto fits = [&](const Part& p) {
        return p.width <= context.width && std::max(p.up, context.minimum_above) +
            std::max(p.down, context.minimum_below) <= context.height;
    };
    float scale = 1;
    if (!fits(box)) {
        // Use the same 26.6 point-size grid as the text engine. The
        // highest size is an exclusive bound already known not to fit.
        const double units = source.style.size * 64.;
        int lo = 0, hi = static_cast<int>(std::ceil(units));
        const auto ratio = std::min(context.width / box.width, context.height / (box.up + box.down));
        int candidate = std::max(1, static_cast<int>(std::floor(units * ratio)));
        while (hi - lo > 1) {
            if (candidate <= lo || candidate >= hi) candidate = lo + (hi - lo) / 2;
            engine.scale = static_cast<float>(candidate / units);
            engine.total_parts = 0;
            auto trial = engine.build(source, {0, source.display, false});
            if (fits(trial)) {
                box = std::move(trial);
                lo = candidate;
                scale = engine.scale;
            } else hi = candidate;
            candidate = lo + (hi - lo) / 2;
        }
        if (!lo) throw std::length_error("Math expression cannot fit in a fresh column");
    }
    if (!(box.width > 0 && box.up + box.down > 0) || !std::isfinite(box.width + box.up + box.down))
        throw std::invalid_argument("Invalid math expression geometry");
    MathLayout out;
    out.expression.alt_text = source.alt_text;
    out.expression.display = source.display;
    out.expression.math_font = primary.native;
    out.expression.scale = scale;
    out.advance = box.width;
    out.ascent = box.up;
    out.descent = box.down;
    flatten(out, box, 0, box.up, 0);
    return out;
}

} // namespace bookcore::html::flow
