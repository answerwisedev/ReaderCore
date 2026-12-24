#include "html_page_typography.h"

#include <algorithm>
#include <cmath>

namespace bookcore::html::typeset {
namespace {

bool is_cjk_or_hangul_letter(std::uint32_t cp) {
    return (cp >= 0x3040 && cp <= 0x309f) || // Hiragana
           (cp >= 0x30a0 && cp <= 0x30ff) || // Katakana
           (cp >= 0x3400 && cp <= 0x4dbf) || // CJK Unified Ideographs Ext A
           (cp >= 0x4e00 && cp <= 0x9fff) || // CJK Unified Ideographs
           (cp >= 0xac00 && cp <= 0xd7af) || // Hangul Syllables
           (cp >= 0x1100 && cp <= 0x11ff) || // Hangul Jamo
           (cp >= 0x3130 && cp <= 0x318f) || // Hangul Compatibility Jamo
           (cp >= 0xf900 && cp <= 0xfaff) || // CJK Compatibility Ideographs
           (cp >= 0x20000 && cp <= 0x323af); // CJK Extensions B..I
}

std::size_t utf8_char_start(std::string_view s, std::size_t end_byte) {
    std::size_t i = end_byte;
    while (i > 0 && (static_cast<unsigned char>(s[i]) & 0xc0) == 0x80) --i;
    return i;
}

} // namespace

std::vector<unsigned char> compute_break_opportunities(const std::string& plain,
                                                       const std::string& language,
                                                       LineBreakMode line_break,
                                                       WordBreak word_break) {
    if (plain.empty()) return {};
    auto breaks = text_breaks(plain, language, line_break);
    if (word_break == WordBreak::BreakAll) {
        // Letters break like ideographs. What may not start a line under
        // line-break, such as a small kana, still may not.
        auto all = break_all_text_breaks(plain, language);
        for (std::size_t i = 0; i + 1 < plain.size(); ++i)
            if (all[i] && !breaks[i] && is_cjk_or_hangul_letter(first_codepoint(std::string_view(plain).substr(i + 1))))
                all[i] = 0;
        return all;
    }
    if (word_break == WordBreak::KeepAll) {
        const std::string_view sv(plain);
        for (std::size_t i = 0; i + 1 < plain.size(); ++i) {
            if (!breaks[i]) continue;
            const auto before_cp = first_codepoint(sv.substr(utf8_char_start(sv, i)));
            const auto after_cp = first_codepoint(sv.substr(i + 1));
            // CSS Text 3 §5.2: `keep-all` suppresses soft breaks between
            // contiguous CJK/Hangul letters while preserving whitespace & punctuation breaks.
            if (is_cjk_or_hangul_letter(before_cp) && is_cjk_or_hangul_letter(after_cp))
                breaks[i] = 0;
        }
    }
    return breaks;
}

std::vector<double> compute_justification_deltas(std::span<const JustifyAtomInfo> atoms,
                                                 TextJustify mode,
                                                 double slack) {
    const std::size_t n = atoms.size();
    std::vector<double> deltas(n, 0.0);
    if (n <= 1 || slack == 0.0 || !std::isfinite(slack)) return deltas;

    double space_adv = 0.0;
    for (const auto& a : atoms)
        if (a.is_space) space_adv += a.advance;

    // Negative slack (from Knuth-Plass space shrinking) adjusts only word spaces.
    if (slack < 0.0) {
        if (space_adv > 0.0) {
            for (std::size_t i = 0; i < n; ++i)
                if (atoms[i].is_space) deltas[i] = slack * atoms[i].advance / space_adv;
        }
        return deltas;
    }

    if (mode == TextJustify::InterWord) {
        if (space_adv > 0.0) {
            for (std::size_t i = 0; i < n; ++i)
                if (atoms[i].is_space) deltas[i] = slack * atoms[i].advance / space_adv;
        }
        return deltas;
    }

    if (mode == TextJustify::InterCharacter) {
        std::size_t gaps = 0;
        for (std::size_t i = 0; i + 1 < n; ++i) {
            if (atoms[i].is_space || atoms[i].is_breakable_text) ++gaps;
        }
        if (gaps > 0) {
            const double each = slack / static_cast<double>(gaps);
            for (std::size_t i = 0; i + 1 < n; ++i) {
                if (atoms[i].is_space || atoms[i].is_breakable_text) deltas[i] = each;
            }
        }
        return deltas;
    }

    // TextJustify::Auto (CSS Text 3 §7.1):
    // - Pure non-CJK lines with word spaces expand word spaces only (unchanged Latin behavior).
    // - Pure CJK lines (no word spaces) distribute slack evenly across inter-character CJK gaps.
    // - Mixed CJK + Latin lines share slack proportionally across word spaces (2x weight)
    //   and CJK expansion gaps (1x weight), preventing giant rivers around a lone Latin word.
    std::vector<double> weights(n, 0.0);
    double total_weight = 0.0;
    bool has_cjk = false;
    for (const auto& a : atoms)
        if (a.is_cjk) { has_cjk = true; break; }

    if (!has_cjk) {
        if (space_adv > 0.0) {
            for (std::size_t i = 0; i < n; ++i)
                if (atoms[i].is_space) deltas[i] = slack * atoms[i].advance / space_adv;
        }
        return deltas;
    }

    for (std::size_t i = 0; i + 1 < n; ++i) {
        if (atoms[i].is_space) {
            weights[i] = 2.0;
            total_weight += 2.0;
        } else if (!atoms[i + 1].is_space && (atoms[i].is_cjk || atoms[i + 1].is_cjk)) {
            weights[i] = 1.0;
            total_weight += 1.0;
        }
    }
    if (total_weight > 0.0) {
        for (std::size_t i = 0; i + 1 < n; ++i)
            if (weights[i] > 0.0) deltas[i] = slack * weights[i] / total_weight;
    }
    return deltas;
}

namespace {

bool blank(const Command& c) {
    return c.text.find_first_not_of(" \n\r\t\f") == std::string::npos;
}

bool joins(const Command& a, const Command& b) {
    const auto plain = [](const Command& c) {
        return c.kind == CommandKind::Text && c.text_node && !c.text.empty() && c.text_axis == TextAxis::Horizontal && c.shaped_text &&
               !c.shaped_text->runs.empty() && !c.text_offset_x && c.text_scale_x == 1 && c.text_x == c.box.x &&
               c.path.empty() && !c.gradient && c.text != "\xC2\xA0" &&
               std::ranges::none_of(c.shaped_text->runs, [](const auto& run) {
                   return run.right_to_left || run.glyphs.empty();
               }) &&
               // A trimmed opening bracket is drawn back from its cell, which
               // only a command of its own can tell.
               std::abs(c.shaped_text->runs.front().glyphs.front().x) < c.shaped_text->font_size / 8;
    };
    if (!plain(a) || !plain(b)) return false;
    const auto& x = *a.shaped_text;
    const float gap = b.box.x - a.box.x - x.x_advance;
    return a.text_node == b.text_node && a.source_end == b.source_begin && a.font == b.font && a.color == b.color &&
           a.box.y == b.box.y && a.box.height == b.box.height && a.text_baseline == b.text_baseline &&
           a.stroke_width == b.stroke_width && a.blur_radius == b.blur_radius && a.viewport_fixed == b.viewport_fixed &&
           a.text_paint_order == b.text_paint_order && a.decoration_origin == b.decoration_origin &&
           a.scroll_region == b.scroll_region && x.font_size == b.shaped_text->font_size &&
           gap > -.01f && gap < x.font_size;
}

bool same_font(const GlyphFont& a, const GlyphFont& b) {
    return a.source == b.source && a.collection_index == b.collection_index && a.weight == b.weight &&
           a.italic == b.italic && std::ranges::equal(a.axes, b.axes, [](const auto& x, const auto& y) {
               return x.tag == y.tag && x.value == y.value;
           });
}

} // namespace

void join_text_runs(std::vector<Command>& commands, std::size_t begin) {
    auto out = begin;
    for (auto i = begin; i < commands.size();) {
        auto end = i + 1;
        if (!blank(commands[i])) {
            while (end < commands.size() && joins(commands[end - 1], commands[end])) ++end;
            while (blank(commands[end - 1])) --end;
        }
        if (out != i) commands[out] = std::move(commands[i]);
        if (end > i + 1) {
            auto& c = commands[out];
            auto shape = std::make_shared<ShapedText>(*c.shaped_text);
            for (auto k = i + 1; k < end; ++k) {
                const auto& next = commands[k];
                const auto& add = *next.shaped_text;
                const float at = next.box.x - c.box.x;
                // Selections and hits cover the space between characters.
                shape->runs.back().glyphs.back().x_advance += std::max(0.f, at - shape->x_advance);
                for (const auto& run : add.runs) {
                    auto& last = shape->runs.back();
                    if (!same_font(last.font, run.font) || last.script_tag != run.script_tag) {
                        shape->runs.push_back(run);
                        for (auto& glyph : shape->runs.back().glyphs) glyph.x += at;
                        continue;
                    }
                    last.source_end = run.source_end;
                    for (auto glyph : run.glyphs) {
                        glyph.x += at;
                        last.glyphs.push_back(glyph);
                    }
                }
                shape->x_advance = at + add.x_advance;
                shape->ascent = std::max(shape->ascent, add.ascent);
                shape->descent = std::max(shape->descent, add.descent);
                c.text += next.text;
                c.source_end = next.source_end;
                c.box.width = next.box.x + next.box.width - c.box.x;
            }
            c.shaped_text = std::move(shape);
        }
        ++out;
        i = end;
    }
    commands.resize(out);
}

Box text_from(const Command& c, std::uint32_t offset, bool word) {
    constexpr auto spaces = " \n\r\t\f";
    auto box = c.box;
    if (c.text_axis != TextAxis::Horizontal || c.text_scale_x != 1 || !c.shaped_text ||
        std::ranges::any_of(c.shaped_text->runs, &PositionedGlyphRun::right_to_left)) return box;
    // White space between words is a place of its own.
    const std::size_t place = offset > c.source_begin ? offset - c.source_begin : 0;
    if (place >= c.text.size()) return box;
    const bool white = std::string_view(spaces).find(c.text[place]) != std::string_view::npos;
    const auto before = white ? c.text.find_last_not_of(spaces, place) : c.text.find_last_of(spaces, place);
    const auto begin = before == std::string::npos ? 0 : before + 1;
    const auto end = !word ? std::string::npos :
                     white ? c.text.find_first_not_of(spaces, place) : c.text.find_first_of(spaces, place);
    // Where the glyph at a byte of the text stands in the box.
    const auto at = [&](std::size_t byte, float otherwise) {
        for (const auto& run : c.shaped_text->runs)
            for (const auto& glyph : run.glyphs)
                if (glyph.source_begin >= c.source_begin + byte) return std::clamp(glyph.x, 0.f, box.width);
        return otherwise;
    };
    const float left = begin ? at(begin, 0) : 0;
    const float right = end == std::string::npos ? box.width : at(end, box.width);
    box.x += left;
    box.width = std::max(0.f, right - left);
    return box;
}

} // namespace bookcore::html::typeset
