#include "book/core/html_native_text.h"
#include "book/core/bounded_lru.h"
#include "book/core/text_itemizer.h"

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace bookcore::html {

struct NativeTextPlatform::State {
    struct Style {
        float size, spacing;
        FontCascade fonts;
        std::vector<text::Feature> features;
        std::vector<text::FontMetrics> metrics;
    };
    std::string language;
    std::vector<Style> styles;
    BoundedLru<std::shared_ptr<text::TextItemizer>> analyses{8 << 20, 256};
    BoundedLru<Shape> shapes{8 << 20, 2048};
};

NativeTextPlatform::NativeTextPlatform() : state_(std::make_unique<State>()) {}
NativeTextPlatform::~NativeTextPlatform() = default;

void NativeTextPlatform::set_language(const std::string& language) { state_->language = language; }

FontCascade NativeTextPlatform::font_cascade(std::uint32_t id) const {
    return state_->styles.at(id - 1).fonts;
}

Font NativeTextPlatform::register_style(FontCascade fonts, float size, float spacing,
                                        const std::vector<FontFeature>& features) {
    if (fonts.faces.empty() || fonts.faces.size() != fonts.descriptors.size())
        throw std::invalid_argument("Incomplete font cascade");
    if (fonts.faces.size() > 64 || state_->styles.size() >= 4096)
        throw std::length_error("Font cascade or style limit exceeded");
    State::Style style{size, spacing, std::move(fonts), {}, {}};
    for (const auto& face : style.fonts.faces) style.metrics.push_back(face.metrics(size));
    for (const auto feature : features) style.features.push_back({feature.tag, feature.value});
    const auto& metrics = style.metrics.front();
    text::ShapeRequest zero;
    zero.utf8 = "0";
    zero.font_size = size;
    zero.features = style.features;
    const auto index = text::font_for_cluster(style.fonts.faces, "0");
    const auto width = style.fonts.faces[index].shape(zero).x_advance;
    const auto id = static_cast<std::uint32_t>(state_->styles.size() + 1);
    const Font font{id, metrics.ascent, metrics.descent, metrics.x_height, width};
    state_->styles.push_back(std::move(style));
    return font;
}

NativeTextPlatform::Shape NativeTextPlatform::shape_contextual_range_directional(
    const std::string& context, std::uint32_t begin, std::uint32_t end,
    std::uint32_t id, const std::string& language, bool rtl) {
    if (begin > end || end > context.size()) throw std::invalid_argument("Invalid shape range");
    const auto& style = state_->styles.at(id - 1);
    // Never key by a caller's string address. The same buffer can serve many
    // different DOM fragments during measurement and final display-list paint.
    auto key = std::to_string(id) + ":" + std::to_string(begin) + ":" + std::to_string(end) +
        ":" + std::to_string(language.size()) + ":" + language + (rtl ? "R" : "L") + context;
    if (auto hit = state_->shapes.find(key)) return hit;
    auto analysis_key = (rtl ? "R" : "L") + context;
    auto analysis = state_->analyses.find(analysis_key);
    if (!analysis) {
        analysis = std::make_shared<text::TextItemizer>(text::TextItemizer::analyze(context,
            rtl ? text::BaseDirection::RightToLeft : text::BaseDirection::AutoLeftToRight));
        state_->analyses.insert(std::move(analysis_key), analysis, 1024 + 128 * context.size());
    }

    auto result = std::make_shared<ShapedText>();
    result->font_size = style.size;
    text::LineShapeRequest request;
    request.font_size = style.size;
    request.language = language;
    request.features = style.features;
    std::size_t cost = 2 * key.size() + sizeof(ShapedText);
    const auto& paragraphs = analysis->paragraphs();
    for (std::size_t i = 0; i < paragraphs.size(); ++i) {
        request.paragraph_index = i;
        request.source_begin = std::max(begin, paragraphs[i].source_begin);
        request.source_end = std::min(end, paragraphs[i].content_end);
        if (request.source_begin >= request.source_end) continue;
        const auto line = analysis->shape_line(style.fonts.faces, request);
        for (const auto& item : line.visual_runs) {
            const auto& metrics = style.metrics.at(item.font_index);
            if (result->runs.empty()) {
                result->underline_position = metrics.underline_position;
                result->underline_thickness = metrics.underline_thickness;
            }
            result->ascent = std::max(result->ascent, metrics.ascent);
            result->descent = std::max(result->descent, metrics.descent);
            result->em_ascent = std::max(result->em_ascent, metrics.em_ascent);
            result->em_descent = std::max(result->em_descent, metrics.em_descent);
            result->x_height = std::max(result->x_height, metrics.x_height);

            // TextItemizer returns absolute UTF-8 ranges in paint order.
            // HTML adds its DOM node offset later, so rebase this slice once.
            PositionedGlyphRun run;
            run.font = style.fonts.descriptors.at(item.font_index);
            run.script_tag = item.script_tag;
            run.right_to_left = item.right_to_left();
            run.source_begin = item.source_begin - begin;
            run.source_end = item.source_end - begin;
            run.glyphs.reserve(item.glyphs.glyphs.size());
            for (const auto& glyph : item.glyphs.glyphs) {
                // Track only between clusters. The line breaker accounts for
                // the spacing between separate text fragments.
                if (style.spacing != 0 &&
                    (run.glyphs.empty() || run.glyphs.back().source_begin != glyph.source_begin - begin)) {
                    if (!run.glyphs.empty()) {
                        run.glyphs.back().x_advance += style.spacing;
                        result->x_advance += style.spacing;
                    } else if (!result->runs.empty()) {
                        result->runs.back().glyphs.back().x_advance += style.spacing;
                        result->x_advance += style.spacing;
                    }
                }
                run.glyphs.push_back({glyph.id, glyph.source_begin - begin, glyph.source_end - begin,
                    result->x_advance + glyph.x_offset, result->y_advance + glyph.y_offset,
                    glyph.x_advance, glyph.y_advance});
                result->x_advance += glyph.x_advance;
                result->y_advance += glyph.y_advance;
            }
            if (run.glyphs.empty()) continue;
            cost += 2 * sizeof(run) + run.font.source.size() + run.glyphs.size() * sizeof(PositionedGlyph);
            result->runs.push_back(std::move(run));
        }
    }
    state_->shapes.insert(std::move(key), result, cost);
    return result;
}

NativeTextPlatform::Shape NativeTextPlatform::shape_contextual_directional(const std::string& text,
    std::uint32_t id, const std::string& language, const std::string& before,
    const std::string& after, bool rtl) {
    if (before.empty() && after.empty()) return shape_directional(text, id, language, rtl);
    return shape_contextual_range_directional(before + text + after, before.size(),
        before.size() + text.size(), id, language, rtl);
}

NativeTextPlatform::Shape NativeTextPlatform::shape_directional(const std::string& text,
    std::uint32_t id, const std::string& language, bool rtl) {
    return shape_contextual_range_directional(text, 0, text.size(), id, language, rtl);
}

NativeTextPlatform::Shape NativeTextPlatform::shape(const std::string& text, std::uint32_t id,
                                        const std::string& language) {
    return shape_directional(text, id, language, false);
}

float NativeTextPlatform::measure(const std::string& text, std::uint32_t id) {
    return shape(text, id, state_->language)->x_advance;
}

float NativeTextPlatform::measure_directional(const std::string& text, std::uint32_t id, bool rtl) {
    return shape_directional(text, id, state_->language, rtl)->x_advance;
}

float NativeTextPlatform::measure_contextual_directional(const std::string& text, std::uint32_t id,
    const std::string& before, const std::string& after, bool rtl) {
    return shape_contextual_directional(text, id, state_->language, before, after, rtl)->x_advance;
}

float NativeTextPlatform::measure_contextual_range_directional(const std::string& context,
    std::uint32_t begin, std::uint32_t end, std::uint32_t id, bool rtl) {
    return shape_contextual_range_directional(context, begin, end, id, state_->language, rtl)->x_advance;
}

std::vector<float> NativeTextPlatform::measure_advances(const std::string& text,
    const std::vector<std::string>& clusters, std::uint32_t id) {
    return measure_advances_directional(text, clusters, id, false);
}

std::vector<float> NativeTextPlatform::measure_advances_directional(const std::string& text,
    const std::vector<std::string>& clusters, std::uint32_t id, bool rtl) {
    std::vector<std::size_t> ends;
    ends.reserve(clusters.size());
    std::size_t offset = 0;
    for (const auto& cluster : clusters) {
        offset += cluster.size();
        ends.push_back(offset);
    }
    if (offset != text.size()) throw std::invalid_argument("Invalid cluster boundaries");
    const auto shaped = shape_directional(text, id, state_->language, rtl);
    std::vector<float> advances(clusters.size());
    for (const auto& run : shaped->runs) {
        for (const auto& glyph : run.glyphs) {
            const auto found = std::upper_bound(ends.begin(), ends.end(), glyph.source_begin);
            advances.at(found - ends.begin()) += glyph.x_advance;
        }
    }
    return advances;
}

std::array<float, 2> NativeTextPlatform::text_em(const std::string& text, std::uint32_t id) {
    const auto shaped = shape(text, id, state_->language);
    return {shaped->em_ascent, shaped->em_descent};
}

std::array<float, 2> NativeTextPlatform::text_line_metrics(const std::string& text, std::uint32_t id) {
    const auto shaped = shape(text, id, state_->language);
    return {shaped->ascent, shaped->descent};
}

std::array<float, 2> NativeTextPlatform::text_decoration_metrics(const std::string& text,
                                                            std::uint32_t id, bool rtl) {
    const auto shaped = shape_directional(text, id, state_->language, rtl);
    return {shaped->underline_position, shaped->underline_thickness};
}

std::vector<DecorationInkInterval> NativeTextPlatform::text_decoration_ink(
    const std::string& text, std::uint32_t id, const std::string& language,
    const std::string& before, const std::string& after, bool rtl, float top, float bottom) {
    const auto shaped = shape_contextual_directional(text, id, language, before, after, rtl);
    std::vector<DecorationInkInterval> intervals;
    for (const auto& run : shaped->runs) {
        const auto& fonts = state_->styles.at(id - 1).fonts;
        const auto it = std::find_if(fonts.descriptors.begin(), fonts.descriptors.end(),
            [&](const auto& d) {
                return d.source == run.font.source && d.collection_index == run.font.collection_index &&
                       d.weight == run.font.weight && d.italic == run.font.italic && std::equal(
                           d.axes.begin(), d.axes.end(), run.font.axes.begin(), run.font.axes.end(),
                           [](auto a, auto b) { return a.tag == b.tag && a.value == b.value; });
            });
        const auto& face = fonts.faces.at(it - fonts.descriptors.begin());
        for (const auto& g : run.glyphs) {
            for (const auto& span : face.ink_intervals(g.id, shaped->font_size, top - g.y, bottom - g.y)) {
                if (intervals.size() >= 65536) throw std::length_error("Too many text ink intervals");
                intervals.push_back({g.x + span.left, g.x + span.right, run.script_tag});
            }
        }
    }
    return intervals;
}

} // namespace bookcore::html
