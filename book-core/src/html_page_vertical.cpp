#include "html_page_vertical.h"
#include "book/core/bidi_engine.h"
#include "html_text.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace bookcore::html::typeset {
namespace {

struct Range { char32_t first, last; Orientation type; };
constexpr Range ranges[] = {
#include "../data/unicode/orientation.inc"
};

std::uint32_t width_variant(std::size_t units) {
    switch (units) {
    case 2: return 0x68776964; // hwid
    case 3: return 0x74776964; // twid
    case 4: return 0x71776964; // qwid
    default: return 0;
    }
}

bool ruby_character(const Command& c) {
    if (c.text_axis == TextAxis::VerticalCombined || c.text.empty()) return false;
    const auto cp = first_codepoint(c.text);
    // Bopomofo syllables, like Latin words, do not expand internally.
    if ((cp >= 0x3100 && cp <= 0x312f) || (cp >= 0x31a0 && cp <= 0x31bf)) return false;
    return has_cjk_typographic_context(c.text);
}

} // namespace

Orientation orientation(const std::string& cluster) {
    const auto cp = first_codepoint(cluster);
    const auto entry = std::lower_bound(std::begin(ranges), std::end(ranges), cp,
        [](const Range& r, char32_t c) { return r.last < c; });
    return entry != std::end(ranges) && entry->first <= cp ? entry->type : Orientation::R;
}

bool ruby_spacing(const Command& first, const Command& second) {
    return ruby_character(first) && ruby_character(second);
}

Command combine_upright(const Span& span, std::string_view raw,
                        const FontCascade& fonts, const FontDefinition& definition) {
    const CollapsedSource source(raw, span.begin);
    const auto size = span.style.size;
    if (source.text.empty() || !(size > 0)) throw std::invalid_argument("Empty vertical combination");
    const auto units = grapheme_clusters(source.text, span.style.language).size();
    const auto analysis = text::BidiAnalysis::analyze(source.text);
    // Bidi is local to this one upright cell. Keep the source ranges in
    // DOM coordinates even when visual order is different.
    const auto compose = [&](std::uint32_t width_feature) {
        auto shape = std::make_shared<ShapedText>();
        shape->font_size = size;
        text::ShapeRequest request;
        request.font_size = size;
        request.language = span.style.language;
        request.context_utf8 = source.text;
        for (const auto& f : definition.features) request.features.push_back({f.tag, f.value});
        if (width_feature) request.features.push_back({width_feature, 1});
        for (std::size_t i = 0; i < analysis.paragraphs().size(); ++i) {
            const auto& p = analysis.paragraphs()[i];
            if (p.source_begin == p.content_end) continue;
            const auto line = analysis.line(i, p.source_begin, p.content_end);
            for (const auto& segment : line.visual_runs) {
                const auto start = segment.source_begin;
                const auto rtl = segment.right_to_left();
                request.direction = rtl ? text::Direction::RightToLeft : text::Direction::LeftToRight;
                request.context_begin = start;
                request.utf8 = std::string_view(source.text).substr(start, segment.source_end - start);
                auto result = text::shape_with_fallback(fonts.faces, request);
                if (rtl) std::reverse(result.runs.begin(), result.runs.end());
                for (const auto& part : result.runs) {
                    auto& run = shape->runs.emplace_back();
                    run.right_to_left = rtl;
                    run.font = fonts.descriptors.at(part.font_index);
                    const auto face = fonts.faces.at(part.font_index).metrics(size);
                    shape->em_ascent = std::max(shape->em_ascent, face.em_ascent);
                    const auto begin = start + part.source_begin;
                    run.source_begin = source.offsets.at(begin);
                    run.source_end = source.offsets.at(start + part.source_end);
                    for (const auto& g : part.glyphs.glyphs) {
                        run.glyphs.push_back({g.id, source.offsets.at(begin + g.source_begin),
                            source.offsets.at(begin + g.source_end), shape->x_advance + g.x_offset,
                            shape->y_advance + g.y_offset, g.x_advance, g.y_advance});
                        shape->x_advance += g.x_advance;
                        shape->y_advance += g.y_advance;
                    }
                }
            }
        }
        return shape;
    };

    // CSS Writing Modes 4, §9.1. Try the font's width-specific forms
    // before geometric compression. A font without the requested feature
    // simply produces its usual glyphs. Letter spacing is outside this run.
    auto shape = compose(width_variant(units));
    if (shape->runs.empty() || !std::isfinite(shape->x_advance) || shape->x_advance < 0)
        throw std::invalid_argument("Invalid combined text advance");
    Command c{};
    c.kind = CommandKind::Text;
    c.font = span.style.font;
    c.color = span.style.color;
    c.text = raw;
    c.text_node = span.node;
    c.source_begin = span.begin;
    c.source_end = span.end;
    // A span containing only directional controls has no visible cell.
    // Keep its DOM bytes and horizontal metrics without reserving an em.
    c.text_axis = shape->x_advance > 0 ? TextAxis::VerticalCombined : TextAxis::VerticalSideways;
    c.text_scale_x = shape->x_advance > size ? size / shape->x_advance : 1;
    c.shaped_text = std::move(shape);
    return c;
}

} // namespace bookcore::html::typeset
