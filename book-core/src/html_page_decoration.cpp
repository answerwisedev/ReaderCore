#include "html_page_decoration.h"

#include "html_page_input.h"
#include "html_text.h"
#include <litehtml.h>
#include <algorithm>
#include <cmath>
#include <functional>
#include <map>

namespace bookcore::html::typeset {
namespace {

std::uint32_t argb(litehtml::web_color c) {
    return (std::uint32_t(c.alpha) << 24) | (std::uint32_t(c.red) << 16) | (std::uint32_t(c.green) << 8) | c.blue;
}

bool cjk_script(std::uint32_t tag) {
    static constexpr std::uint32_t tags[] = {
        0x48616e69U, 0x48697261U, 0x4b616e61U, 0x426f706fU, 0x48616e67U, 0x48726b74U,  // Hani Hira Kana Bopo Hang Hrkt
        0x4a70616eU, 0x4b6f7265U, 0x48616e73U, 0x48616e74U};                           // Jpan Kore Hans Hant
    return std::ranges::find(tags, tag) != std::end(tags);
}

float resolve(litehtml::css_length length, const litehtml::css_properties& css, litehtml::document& doc, float fallback) {
    if (length.is_predefined()) return fallback;
    const float size = float(css.get_font_size());
    if (length.units() == litehtml::css_units_percentage) return length.calc_percent(size);
    doc.cvt_units(length, css.get_font_metrics(), size);
    return length.val();
}

} // namespace

TextDecorationsRef read_decorations(const litehtml::element& element, const TextDecorationsRef& parent,
                                    float shift) {
    const auto& css = element.css();
    const auto& origins = css.decoration_origins();
    if (origins.empty()) return nullptr;
    TextDecorations own;
    own.skip_ink = css.get_text_decoration_skip_ink();
    own.language = const_cast<litehtml::element&>(element).language();
    for (const auto* origin : origins) {
        const auto id = reinterpret_cast<std::uintptr_t>(origin);
        if (origin != &css) {
            // What an atomic box or a float does not take over is not listed.
            if (!parent) continue;
            const auto known = std::ranges::find(parent->boxes, id, &Decoration::origin);
            if (known != parent->boxes.end()) own.boxes.push_back(*known);
            continue;
        }
        Decoration box;
        box.origin = id;
        box.lines = static_cast<std::uint8_t>(css.get_text_decoration_line());
        box.style = static_cast<std::uint8_t>(css.get_text_decoration_style());
        const auto& color = css.get_text_decoration_color();
        box.color = argb(color.is_current_color ? css.get_color() : color);
        box.font = static_cast<std::uint32_t>(css.get_font());
        box.size = float(css.get_font_size());
        const auto& metrics = css.get_font_metrics();
        box.ascent = metrics.ascent;
        box.descent = metrics.descent;
        box.x_height = metrics.x_height;
        const auto& thickness = css.get_text_decoration_thickness();
        box.from_font = thickness.is_predefined() &&
                        thickness.predef() == litehtml::text_decoration_thickness_from_font;
        auto& doc = *element.get_document();
        box.thickness = std::max(0.f, resolve(thickness, css, doc, box.size / 16));
        box.offset = resolve(css.get_text_underline_offset(), css, doc, 0);
        if (!std::isfinite(box.thickness) || box.thickness > 100000) box.thickness = 0;
        if (!std::isfinite(box.offset) || std::abs(box.offset) > 100000) box.offset = 0;
        box.under = css.get_text_underline_position() & litehtml::text_underline_position_under;
        box.position_from_font = css.get_text_underline_position() & litehtml::text_underline_position_from_font;
        // Beside vertical text it is on the left, and on the right in Japanese
        // and Korean, unless the author names a side.
        const auto position = css.get_text_underline_position();
        box.right = position & litehtml::text_underline_position_right ||
                    (!(position & litehtml::text_underline_position_left) &&
                     (own.language.starts_with("ja") || own.language.starts_with("ko")));
        box.shift = shift;
        own.boxes.push_back(box);
    }
    if (own.boxes.empty()) return nullptr;
    if (parent && *parent == own) return parent;
    return std::make_shared<const TextDecorations>(std::move(own));
}

EmphasisRef read_emphasis(const litehtml::element& element, const EmphasisRef& parent) {
    const auto& css = element.css();
    const auto mark = detail::emphasis_mark(css.get_text_emphasis_style());
    const auto font = static_cast<std::uint32_t>(css.get_font_metrics().emphasis_font);
    if (!mark || !font) return nullptr;
    const auto color = css.get_text_emphasis_color();
    Emphasis own{*mark, font, argb(color.is_current_color ? css.get_color() : color),
                 (css.get_text_emphasis_position() & litehtml::text_emphasis_position_under) != 0};
    if (parent && *parent == own) return parent;
    return std::make_shared<const Emphasis>(std::move(own));
}

bool avoids_ink(const TextDecorations& style, const std::string& text) {
    // `auto` lets lines run through ideographs, so these need no query.
    return style.skip_ink != litehtml::text_decoration_skip_ink_none &&
           (style.skip_ink != litehtml::text_decoration_skip_ink_auto || !has_cjk_typographic_context(text));
}

void paint_decoration(const DecorationRun& run, bool vertical, const PlacePoint& place, Platform& platform,
                      std::vector<Command>& out, std::vector<std::string>& warnings) {
    const auto& box = *run.box;
    if (!(run.end > run.begin)) return;
    const float hairline = 1.f / platform.device_scale();
    const bool wavy = box.style == litehtml::text_decoration_style_wavy;
    float thickness = std::max(hairline, box.thickness);
    std::array<float, 2> font_metrics{};
    if (box.from_font || box.position_from_font) {
        font_metrics = platform.text_decoration_metrics(run.texts.empty() ? " " : run.texts.front().text, box.font,
                                                        !run.texts.empty() && run.texts.front().rtl);
        if (box.from_font && std::isfinite(font_metrics[1]) && font_metrics[1] > 0)
            thickness = std::max(hairline, font_metrics[1]);
    }
    const float amplitude = wavy ? std::max(.75f * thickness, box.size / 24.f) : 0.f;

    // Where glyph ink crosses a band around `v`, with one stroke of clearance
    // so that antialiased edges do not touch.
    const auto ink = [&](float v) {
        std::vector<std::pair<float, float>> found;
        const float half = amplitude + thickness / 2, gap = std::max(hairline, thickness);
        for (const auto& text : run.texts) {
            const int skip = text.style->skip_ink;
            if (vertical || skip == litehtml::text_decoration_skip_ink_none) continue;
            for (const auto& glyph : platform.text_decoration_ink(text.text, text.font, text.style->language, {}, {},
                                                                  text.rtl, v - half - text.baseline,
                                                                  v + half - text.baseline)) {
                if (skip == litehtml::text_decoration_skip_ink_auto && cjk_script(glyph.script_tag)) continue;
                const float left = std::max(text.begin, text.x + glyph.left - gap);
                const float right = std::min(text.end, text.x + glyph.right + gap);
                if (right > left) found.emplace_back(left, right);
            }
        }
        std::ranges::sort(found);
        std::vector<std::pair<float, float>> merged;
        for (const auto& part : found) {
            if (merged.empty() || part.first > merged.back().second) merged.push_back(part);
            else merged.back().second = std::max(merged.back().second, part.second);
        }
        return merged;
    };
    const auto stroke = [&](float v, bool skips, TextPaintOrder order) {
        constexpr std::size_t limit = 4096;
        std::vector<float> path;
        const auto point = [&](float along, float across) {
            const auto [x, y] = place(along, across);
            path.push_back(x);
            path.push_back(y);
        };
        float step = std::max(.5f, amplitude);
        bool budget = false;
        if (wavy && (run.end - run.begin) / step > limit) {
            step = (run.end - run.begin) / limit;
            budget = true;
        }
        std::size_t segments = 0;
        // A cubic Hermite sine. One phase runs along the whole line, across
        // gaps and from word to word.
        const double frequency = 6.2831853071795864769 / (4 * step);
        const auto wave = [&](double x) { return v + std::sin((x - run.begin) * frequency) * amplitude; };
        const auto slope = [&](double x) { return std::cos((x - run.begin) * frequency) * amplitude * frequency; };
        const auto draw = [&](float from, float to) {
            if (to <= from) return;
            path.push_back(0);
            point(from, wavy ? float(wave(from)) : v);
            if (!wavy) {
                path.push_back(1);
                point(to, v);
                return;
            }
            for (double x = from; x < to;) {
                if (segments++ >= limit) { budget = true; break; }
                const double next = std::min(double(to), run.begin + (std::floor((x - run.begin) / step) + 1) * step);
                if (next <= x) break;
                const double third = (next - x) / 3;
                path.push_back(2);
                point(float(x + third), float(wave(x) + third * slope(x)));
                point(float(next - third), float(wave(next) - third * slope(next)));
                point(float(next), float(wave(next)));
                x = next;
            }
        };
        float cursor = run.begin;
        if (skips) for (const auto& [from, to] : ink(v)) {
            draw(cursor, std::max(cursor, from));
            cursor = std::max(cursor, to);
        }
        draw(cursor, run.end);
        if (budget && std::ranges::find(warnings, "Text decoration wave segment budget exceeded") == warnings.end())
            warnings.push_back("Text decoration wave segment budget exceeded");
        if (path.empty()) return;

        Command line{};
        line.kind = CommandKind::TextDecoration;
        line.color = box.color;
        line.stroke_width = thickness;
        line.text_paint_order = order;
        line.decoration_origin = box.origin;
        const auto [x0, y0] = place(run.begin, v - amplitude - thickness / 2);
        const auto [x1, y1] = place(run.end, v + amplitude + thickness / 2);
        line.box = {std::min(x0, x1), std::min(y0, y1), std::abs(x1 - x0), std::abs(y1 - y0)};
        line.path = std::move(path);
        if (box.style == litehtml::text_decoration_style_dotted) {
            line.dashes = {0, 2 * thickness};
            line.round_caps = true;
        } else if (box.style == litehtml::text_decoration_style_dashed) {
            line.dashes = {3 * thickness, thickness};
        }
        for (std::size_t i = run.shadows.size(); i--;) {
            const auto& layer = run.shadows[i];
            if (!(layer.color >> 24)) continue;
            auto shadow = line;
            shadow.kind = CommandKind::TextDecorationShadow;
            shadow.color = layer.color;
            shadow.blur_radius = layer.blur;
            shadow.shadow_layer = static_cast<std::uint16_t>(run.shadows.size() - 1 - i);
            const float padding = std::ceil(1.5f * layer.blur + 2.f);
            shadow.box = {line.box.x + layer.x - padding, line.box.y + layer.y - padding,
                          line.box.width + 2 * padding, line.box.height + 2 * padding};
            for (std::size_t at = 0; at < shadow.path.size();) {
                const int points = shadow.path[at++] == 2 ? 3 : 1;
                for (int n = 0; n < points; ++n, at += 2) {
                    shadow.path[at] += layer.x;
                    shadow.path[at + 1] += layer.y;
                }
            }
            out.push_back(std::move(shadow));
        }
        if (box.color >> 24) out.push_back(std::move(line));
    };
    const auto line = [&](float v, bool skips, TextPaintOrder order) {
        if (box.style == litehtml::text_decoration_style_double) {
            stroke(v - .6f * thickness, skips, order);
            stroke(v + .6f * thickness, skips, order);
        } else stroke(v, skips, order);
    };
    if (vertical) {
        // Beside the text, clear of its glyphs, and through it. Lines follow
        // each other leftward or rightward.
        const bool leftward = place(run.begin, run.line + 1).first < place(run.begin, run.line).first;
        const float gap = amplitude + thickness / 2;
        const auto beside = [&](bool right, float away) {
            return right == leftward ? run.line - gap - away : run.line + run.size + gap + away;
        };
        if (box.lines & litehtml::text_decoration_line_underline)
            line(beside(box.right, box.offset), false, TextPaintOrder::Underline);
        if (box.lines & litehtml::text_decoration_line_overline)
            line(beside(!box.right, 0), false, TextPaintOrder::Overline);
        if (box.lines & litehtml::text_decoration_line_line_through)
            line(run.line + run.size / 2, false, TextPaintOrder::LineThrough);
        return;
    }
    if (box.lines & litehtml::text_decoration_line_underline) {
        const float automatic = run.line + std::max(thickness, run.descent * .15f) - hairline;
        const float at = box.position_from_font && std::isfinite(font_metrics[0]) && font_metrics[0] > 0
            ? run.line + font_metrics[0]
            : box.under ? std::max(automatic, run.line + run.descent - thickness / 2) : automatic;
        line(at + box.offset + (wavy ? .75f * thickness : 0.f), true, TextPaintOrder::Underline);
    }
    if (box.lines & litehtml::text_decoration_line_overline)
        line(run.line - run.ascent - 1.1f * thickness, true, TextPaintOrder::Overline);
    if (!(box.lines & litehtml::text_decoration_line_line_through)) return;
    if (run.strikes.size() > 1) {
        for (const auto& part : run.strikes) {
            auto own = box;
            own.lines = litehtml::text_decoration_line_line_through;
            if (box.size > 0) own.x_height *= part.size / box.size;
            DecorationRun piece;
            piece.box = &own;
            piece.begin = part.begin;
            piece.end = part.end;
            piece.line = run.line;
            piece.size = part.size;
            piece.shadows = run.shadows;
            piece.texts = run.texts;
            paint_decoration(piece, vertical, place, platform, out, warnings);
        }
        return;
    }
    const float x_height = run.strikes.empty() || !(box.size > 0) ? box.x_height
                         : box.x_height * run.strikes.front().size / box.size;
    line(run.line - x_height / 2 - .75f * thickness, false, TextPaintOrder::LineThrough);
}

void order_text_paint(std::vector<Command>& commands, std::size_t begin, std::span<MathExpression> formulas) {
    // A formula is one piece of text: its nodes name a range of commands.
    struct Unit {
        std::size_t begin, end;
        int rank;
        bool text;
        MathExpression* formula;
    };
    const auto text = [](const Command& c) {
        return c.kind == CommandKind::Text || c.kind == CommandKind::TextShadow ||
               c.kind == CommandKind::TextDecoration || c.kind == CommandKind::TextDecorationShadow;
    };
    const auto rank = [](const Command& c) {
        return c.kind == CommandKind::TextShadow || c.kind == CommandKind::TextDecorationShadow
            ? int(c.shadow_layer) : 65536 + int(c.text_paint_order);
    };
    const auto starts = [](const MathExpression& f) { return f.nodes.front().command_begin; };
    formulas = formulas.subspan(std::size_t(std::ranges::lower_bound(formulas, begin, {}, starts) - formulas.begin()));
    auto formula = formulas.begin();
    std::vector<Unit> units;
    for (auto i = begin; i < commands.size();) {
        if (formula != formulas.end() && formula->nodes.front().command_begin == i) {
            const std::size_t end = formula->nodes.front().command_end;
            const auto token = std::find_if(commands.begin() + std::ptrdiff_t(i), commands.begin() + std::ptrdiff_t(end),
                                            [](const auto& c) { return c.kind == CommandKind::Text; });
            units.push_back({i, end, rank(token == commands.begin() + std::ptrdiff_t(end) ? commands[i] : *token), true,
                             &*formula++});
            i = end;
        } else {
            units.push_back({i, i + 1, rank(commands[i]), text(commands[i]), nullptr});
            ++i;
        }
    }
    bool changed = false;
    const auto less = [](const Unit& a, const Unit& b) { return a.rank < b.rank; };
    for (auto at = units.begin(); at != units.end();) {
        at = std::find_if(at, units.end(), [](const Unit& u) { return u.text; });
        const auto end = std::find_if_not(at, units.end(), [](const Unit& u) { return u.text; });
        if (!std::is_sorted(at, end, less)) {
            std::stable_sort(at, end, less);
            changed = true;
        }
        at = end;
    }
    if (!changed) return;
    std::vector<Command> ordered;
    ordered.reserve(commands.size() - begin);
    for (const auto& unit : units) {
        const auto to = begin + ordered.size();
        if (unit.formula)
            for (auto& node : unit.formula->nodes) {
                node.command_begin = std::uint32_t(node.command_begin - unit.begin + to);
                node.command_end = std::uint32_t(node.command_end - unit.begin + to);
            }
        for (auto i = unit.begin; i < unit.end; ++i) ordered.push_back(std::move(commands[i]));
    }
    std::ranges::move(ordered, commands.begin() + std::ptrdiff_t(begin));
    // Formulas are listed in the order of their commands.
    std::ranges::sort(formulas, {}, starts);
}

} // namespace bookcore::html::typeset
