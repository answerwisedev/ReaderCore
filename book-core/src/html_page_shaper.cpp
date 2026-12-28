#include "html_page_shaper.h"
#include "book/core/text_itemizer.h"
#include "html_page_input.h"
#include "html_page_typography.h"
#include "html_text.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace bookcore::html::typeset {

std::shared_ptr<const ShapedText> TextShaper::Token::at(std::uint32_t start) const {
    if (start == origin) return text;
    auto copy = std::make_shared<ShapedText>(*text);
    const auto shift = [&](auto& range) {
        range.source_begin = range.source_begin - origin + start;
        range.source_end = range.source_end - origin + start;
    };
    for (auto& run : copy->runs) {
        shift(run);
        for (auto& g : run.glyphs) shift(g);
    }
    return copy;
}

std::size_t TextShaper::Token::cost() const {
    auto bytes = sizeof(Token) + sizeof(ShapedText) + text->runs.capacity() * sizeof(PositionedGlyphRun);
    for (const auto& run : text->runs)
        bytes += run.font.source.capacity() + run.font.axes.capacity() * sizeof(GlyphAxis)
                 + run.glyphs.capacity() * sizeof(PositionedGlyph);
    return bytes;
}

std::string_view TextShaper::content(const Span& s) const {
    const auto& text = nodes.at(s.node)->text;
    if (s.begin > s.end || s.end > text.size()) throw std::runtime_error("Invalid text range");
    return std::string_view(text).substr(s.begin, s.end - s.begin);
}

bool TextShaper::starts_word(const Span& span, std::uint32_t at) const {
    const auto node = span.node ? nodes.find(span.node) : nodes.end();
    return at == 0 || node == nodes.end() || at > node->second->text.size() ||
           std::isspace(static_cast<unsigned char>(node->second->text[at - 1]));
}

const FontCascade& TextShaper::cascade_for(const Style& style) {
    if (!fonts.contains(style.font)) {
        auto resolved = resolve ? resolve(style.font) : FontCascade{};
        if (resolved.faces.size() != resolved.descriptors.size())
            throw std::invalid_argument("Missing font cascade");
        fonts.emplace(style.font, std::move(resolved));
    }
    return fonts.at(style.font);
}

// Vertical text and formulae place single glyphs and cannot do without faces.
const FontCascade& TextShaper::faces_for(const Style& style) {
    const auto& cascade = cascade_for(style);
    if (cascade.faces.empty()) throw detail::FacesNeeded();
    return cascade;
}

// Horizontal text without faces is measured, shaped where it can, and
// painted by the host. Lines, justification and pages stay the same.
bool TextShaper::host_text(const Style& style) {
    return !axes.vertical() && (platform.measures_horizontal_text() || cascade_for(style).faces.empty());
}

// Whether the letter at this place of the source is painted as a reduced
// capital: it has that form, and its face has no small capitals.
bool TextShaper::small_capital(const Span& span, std::uint32_t offset) {
    if (!span.style.small_font || !span.node) return false;
    const auto text = content(span);
    if (offset >= text.size()) return false;
    std::size_t size = 1;
    if (!short_scalar(text, offset, size)) return false;
    std::string letter(text.substr(offset, size));
    apply_text_transform(letter, span.style.transform, starts_word(span, span.begin + offset));
    const auto painted = short_scalar(letter, 0, size);
    const bool lower = other_case(painted, true) != painted;
    if (!lower && !(span.style.small_capitals && other_case(painted, false) != painted)) return false;
    if (host_text(span.style)) return true;
    const auto& faces = cascade_for(span.style).faces;
    if (faces.empty()) return true;
    const auto face = text::font_for_cluster(faces, letter);
    const auto [known, fresh] = own_small_capitals.try_emplace({span.style.font, face, lower});
    if (fresh) known->second = faces.at(face).has_substitution(
        lower ? text::small_caps_feature : text::capitals_to_small_caps_feature);
    return !known->second;
}

std::optional<std::string> TextShaper::encoded_text(const Style& style, std::string_view source) {
    if (host_text(style)) return std::nullopt;
    const auto& faces = cascade_for(style).faces;
    if (std::ranges::none_of(faces, &text::FontFace::has_substituted_cjk)) return std::nullopt;
    return text::encoded_text(source, faces, {}, style.language);
}

TextShaper::Token TextShaper::shape_token(const Style& style, std::string_view utf8, std::uint32_t start,
                                          Orientation vo, bool rtl, std::uint32_t script, std::string_view context,
                                          std::uint32_t context_begin, std::uint32_t width_feature, float size) {
    // The cursor fixes writing mode, features and font cascades. Shaping
    // with paragraph context (e.g. Arabic joining) bypasses reuse.
    std::string key;
    if (reuses && context.empty() && !context_begin &&
        utf8.size() <= 128 && style.language.size() <= 128) {
        const auto append = [&](auto value) {
            key.append(reinterpret_cast<const char*>(&value), sizeof(value));
        };
        append(style.font);
        append(style.size);
        append(size);
        append(script);
        append(static_cast<unsigned char>(vo));
        append(static_cast<unsigned char>(rtl));
        append(width_feature);
        append(static_cast<unsigned char>(axes.vertical()));
        append(static_cast<unsigned char>(style.language.size()));
        key += style.language;
        key += utf8;
        if (auto hit = tokens.find(key); hit.text) return hit;
    }
    const auto keep = [&](Token token) {
        if (!key.empty()) {
            const auto cost = token.cost() + 2 * key.capacity();
            tokens.insert(std::move(key), token, cost);
        }
        return token;
    };
    if (host_text(style)) return keep(host_token(style, utf8, start, rtl, context, context_begin, width_feature, size));
    const auto& cascade = faces_for(style);
    const auto& definition = *definitions.at(style.font);
    bool upright = axes.vertical() && !rtl && vo != Orientation::R;
    text::ShapeRequest request;
    // Shape one ordinary space, preserving the original decoded range
    // for copy, selection and portable quotes. Tabs expand to four spaces.
    const bool tab = utf8 == "\t";
    const bool collapsed = whitespace(utf8);
    request.utf8 = collapsed ? std::string_view(" ") : utf8;
    if (request.utf8 == utf8) {  // no letter joins into a tab
        request.context_utf8 = context;
        request.context_begin = context_begin;
    }
    request.font_size = size;
    request.language = style.language;
    request.script_tag = script;
    request.direction = upright ? text::Direction::TopToBottom :
                        rtl ? text::Direction::RightToLeft : text::Direction::LeftToRight;
    for (const auto& f : definition.features) request.features.push_back({f.tag, f.value});
    if (width_feature) request.features.push_back({width_feature, 1});
    // The quotes of Latin words are as wide as an ideograph in many
    // Chinese and Japanese fonts, which have a proportional form too.
    else if (vo == Orientation::R)
        for (const auto quote : {"\u2018", "\u2019", "\u201c", "\u201d"})
            if (utf8.find(quote) != std::string_view::npos) {
                request.features.push_back({pwid, 1});
                break;
            }
    auto glyphs = text::shape_with_fallback(cascade.faces, request);
    if (upright && vo == Orientation::Tr) {
        // A transformed-rotated character needs a real vertical alternate.
        // In its absence rotate the horizontal glyph and its advances.
        request.direction = text::Direction::LeftToRight;
        auto horizontal = text::shape_with_fallback(cascade.faces, request);
        if (std::ranges::equal(glyphs.runs, horizontal.runs, [](const auto& a, const auto& b) {
            return a.font_index == b.font_index &&
                std::ranges::equal(a.glyphs.glyphs, b.glyphs.glyphs, {},
                                   &text::Glyph::id, &text::Glyph::id);
        })) {
            upright = false;
            glyphs = std::move(horizontal);
        }
    }
    if (rtl) std::reverse(glyphs.runs.begin(), glyphs.runs.end());
    auto result = std::make_shared<ShapedText>();
    result->font_size = size;
    for (const auto& item : glyphs.runs) {
        auto& run = result->runs.emplace_back();
        run.font = cascade.descriptors.at(item.font_index);
        run.right_to_left = rtl;
        run.script_tag = script;
        run.source_begin = start + item.source_begin;
        run.source_end = start + (collapsed ? static_cast<std::uint32_t>(utf8.size()) :
                                              item.source_end);
        // Reduced capitals stand on the line as the letters around them do.
        const auto metrics = cascade.faces.at(item.font_index).metrics(style.size);
        result->em_ascent = std::max(result->em_ascent, metrics.em_ascent);
        result->ascent = std::max(result->ascent, metrics.ascent);
        result->descent = std::max(result->descent, metrics.descent);
        run.glyphs.reserve(item.glyphs.glyphs.size());
        for (const auto& g : item.glyphs.glyphs) {
            const float dx = tab ? g.x_advance * 4.f : g.x_advance;
            const float dy = tab ? g.y_advance * 4.f : g.y_advance;
            run.glyphs.push_back({g.id, run.source_begin + g.source_begin,
                collapsed ? run.source_end : run.source_begin + g.source_end,
                result->x_advance + g.x_offset, result->y_advance + g.y_offset, dx, dy});
            result->x_advance += dx;
            result->y_advance += dy;
        }
    }
    return keep({std::move(result), start, upright});
}

TextShaper::Token TextShaper::host_token(const Style& style, std::string_view utf8, std::uint32_t start, bool rtl,
                             std::string_view context, std::uint32_t context_begin, std::uint32_t width_feature,
                             float size) {
    const auto font = style.font;
    if (host_language != style.language) platform.set_language(host_language = style.language);
    const bool tab = utf8 == "\t", collapsed = whitespace(utf8);
    const std::string text(collapsed ? std::string_view(" ") : utf8);
    // Joining needs only the neighbouring characters.
    std::string around;
    std::uint32_t begin = 0;
    if (!collapsed && !context.empty() && context.substr(context_begin, utf8.size()) == utf8) {
        constexpr std::size_t reach = 64;
        const auto inside = [&](std::size_t at) {
            return at < context.size() && (static_cast<unsigned char>(context[at]) & 0xc0) == 0x80;
        };
        std::size_t from = context_begin > reach ? context_begin - reach : 0;
        std::size_t to = std::min(context.size(), context_begin + utf8.size() + reach);
        while (inside(from)) ++from;
        while (inside(to)) --to;
        // Text never joins across a line break.
        if (const auto at = context.substr(from, context_begin - from).rfind('\n'); at != context.npos) from += at + 1;
        if (const auto at = context.substr(0, to).find('\n', context_begin + utf8.size()); at != context.npos) to = at;
        around = context.substr(from, to - from);
        begin = static_cast<std::uint32_t>(context_begin - from);
    }
    const auto end = begin + static_cast<std::uint32_t>(utf8.size());
    float width = around.empty() ? platform.measure_directional(text, font, rtl)
                                 : platform.measure_contextual_range_directional(around, begin, end, font, rtl);
    if (!std::isfinite(width)) throw std::invalid_argument("Invalid host text width");
    Token token{nullptr, start, false, true};
    if (tab) width *= 4;
    const bool cjk = style.language.starts_with("zh") || style.language.starts_with("ja") ||
                     style.language.starts_with("ko");
    const bool quote = text == "‘" || text == "’" || text == "“" || text == "”" || text == "·";
    if ((cjk && quote) || width_feature == halt) {
        const float em = platform.measure_directional("水", font, rtl);
        if (cjk && quote) width = em;
        if (width_feature == halt && width >= em * .75f && width > em / 2) {
            // The blank half of opening punctuation is on its left.
            if (cjk_opening_spacing_boundary("\u3000", text)) token.offset_x = em / 2 - width;
            width = em / 2;
        }
    }
    const auto shaped = around.empty()
        ? platform.shape_directional(text, font, style.language, rtl)
        : platform.shape_contextual_range_directional(around, begin, end, font, style.language, rtl);
    auto result = shaped ? std::make_shared<ShapedText>(*shaped) : std::make_shared<ShapedText>();
    const auto length = static_cast<std::uint32_t>(utf8.size());
    const auto place = [&](auto& range) {
        range.source_begin = collapsed ? start : start + std::min(range.source_begin, length);
        range.source_end = collapsed ? start + length : start + std::min(range.source_end, length);
    };
    for (auto& run : result->runs) {
        place(run);
        for (auto& glyph : run.glyphs) place(glyph);
    }
    result->font_size = size;
    result->x_advance = width;
    if (style.ascent > 0) result->em_ascent = style.size * style.ascent;
    else if (const auto em = platform.text_em(text, font); em[0] + em[1] > 0) result->em_ascent = em[0];
    else result->em_ascent = style.size * .88f;
    token.text = std::move(result);
    return token;
}

} // namespace bookcore::html::typeset
