#include "html_flow_typography.h"

#include <algorithm>
#include <cmath>

namespace bookcore::html::flow {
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
    if (word_break == WordBreak::BreakAll)
        return break_all_text_breaks(plain, language);

    auto breaks = text_breaks(plain, language, line_break);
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

} // namespace bookcore::html::flow
