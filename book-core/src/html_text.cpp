#include "html_text.h"
#include <linebreak.h>
#include <graphemebreak.h>
#include <wordbreak.h>
extern "C" {
#include <linebreakdef.h>
#include <eastasianwidthdef.h>
}
#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace bookcore::html {
std::uint32_t first_codepoint(std::string_view text) {
    if (text.empty()) return 0;
    const auto first = static_cast<unsigned char>(text[0]);
    if (first < 0x80) return first;
    std::uint32_t value = 0;
    std::size_t length = 0;
    if ((first & 0xe0) == 0xc0) { value = first & 0x1f; length = 2; }
    else if ((first & 0xf0) == 0xe0) { value = first & 0x0f; length = 3; }
    else if ((first & 0xf8) == 0xf0) { value = first & 0x07; length = 4; }
    else return 0xfffd;
    if (text.size() < length) return 0xfffd;
    for (std::size_t i = 1; i < length; ++i) {
        const auto byte = static_cast<unsigned char>(text[i]);
        if ((byte & 0xc0) != 0x80) return 0xfffd;
        value = (value << 6) | (byte & 0x3f);
    }
    return value;
}

namespace {
bool is_single_codepoint(const std::string& text) {
    if (text.empty()) return false;
    const auto first = static_cast<unsigned char>(text[0]);
    const std::size_t length = first < 0x80 ? 1 :
        (first & 0xe0) == 0xc0 ? 2 :
        (first & 0xf0) == 0xe0 ? 3 :
        (first & 0xf8) == 0xf0 ? 4 : 0;
    return length != 0 && text.size() == length;
}

std::uint32_t last_codepoint(std::string_view text) {
    if (text.empty()) return 0;
    std::size_t start = text.size() - 1;
    while (start > 0 && (static_cast<unsigned char>(text[start]) & 0xc0) == 0x80) --start;
    return first_codepoint(text.substr(start));
}

template<std::size_t N>
bool contains(const std::array<std::uint32_t, N>& values, std::uint32_t value) {
    return std::find(values.begin(), values.end(), value) != values.end();
}

// CSS Text 4 fullwidth opening/closing punctuation classes. The table lives in
// the platform-neutral core so Android/iOS/Harmony make the same typographic
// decisions even when their native text APIs do not enable OpenType `halt`.
constexpr std::array<std::uint32_t, 31> cjk_opening = {
    0x2018, 0x201c, 0x2329, 0x3008, 0x300a, 0x300c, 0x300e, 0x3010,
    0x3014, 0x3016, 0x3018, 0x301a, 0x301d, 0xfe17, 0xfe35, 0xfe37,
    0xfe39, 0xfe3b, 0xfe3d, 0xfe3f, 0xfe41, 0xfe43, 0xfe47, 0xfe59,
    0xfe5b, 0xfe5d, 0xff08, 0xff3b, 0xff5b, 0xff5f, 0xff62
};
constexpr std::array<std::uint32_t, 38> cjk_closing = {
    0x2019, 0x201d, 0x232a, 0x3001, 0x3002, 0x3009, 0x300b, 0x300d,
    0x300f, 0x3011, 0x3015, 0x3017, 0x3019, 0x301b, 0x301e, 0x301f,
    0xfe18, 0xfe36, 0xfe38, 0xfe3a, 0xfe3c, 0xfe3e, 0xfe40, 0xfe42,
    0xfe44, 0xfe48, 0xfe5a, 0xfe5c, 0xfe5e, 0xff01, 0xff09, 0xff0c,
    0xff0e, 0xff1a, 0xff1b, 0xff1f, 0xff3d, 0xff5d
};
constexpr std::array<std::uint32_t, 4> cjk_middle = {0x00b7, 0x2027, 0x30fb, 0xff65};

bool is_adjacent_punctuation(std::uint32_t value) {
    return contains(cjk_opening, value) || contains(cjk_closing, value) ||
        contains(cjk_middle, value) || value == 0x3000 || value == '(' || value == ')';
}

bool compresses_following_opening(std::uint32_t value) {
    // CSS Text contextual spacing collapses the leading half-em of a fullwidth
    // opening mark after another opening, middle or closing mark, or U+3000.
    return contains(cjk_opening, value) || contains(cjk_middle, value) ||
        contains(cjk_closing, value) || value == 0x3000;
}

bool cjk_language(const std::string& language) {
    if (language.size() < 2) return false;
    const auto a = static_cast<char>(std::tolower(static_cast<unsigned char>(language[0])));
    const auto b = static_cast<char>(std::tolower(static_cast<unsigned char>(language[1])));
    return (a == 'j' && b == 'a') || (a == 'z' && b == 'h');
}

bool cjk_writing_codepoint(std::uint32_t value) {
    return (value >= 0x2e80 && value <= 0xa4cf) ||
        (value >= 0xac00 && value <= 0xd7af) ||
        (value >= 0xf900 && value <= 0xfaff) ||
        (value >= 0xfe30 && value <= 0xfe4f) ||
        (value >= 0xff00 && value <= 0xffef) ||
        (value >= 0x20000 && value <= 0x323af);
}

bool iteration_mark(std::uint32_t value) {
    return value == 0x3005 || value == 0x303b || value == 0x309d ||
        value == 0x309e || value == 0x30fd || value == 0x30fe;
}

bool loose_centered_punctuation(std::uint32_t value) {
    return value == 0x30fb || value == 0xff1a || value == 0xff1b ||
        value == 0xff65 || value == 0x203c || value == 0x2047 ||
        value == 0x2048 || value == 0x2049 || value == 0xff01 ||
        value == 0xff1f;
}

bool east_asian_suffix_or_prefix(std::uint32_t value) {
    const auto width = ub_get_char_eaw_class(value);
    return width == EAW_A || width == EAW_F || width == EAW_W;
}

std::string strict_language(const std::string& language) {
    if (language.size() >= 7 && language.compare(language.size() - 7, 7, "-strict") == 0)
        return language;
    return language.empty() ? std::string("-strict") : language + "-strict";
}
}

bool has_cjk_typographic_context(const std::string& text) {
    for (std::size_t offset = 0; offset < text.size();) {
        const auto value = first_codepoint(std::string_view(text).substr(offset));
        if ((value >= 0x2e80 && value <= 0xa4cf) ||
            (value >= 0xac00 && value <= 0xd7af) ||
            (value >= 0xf900 && value <= 0xfaff) ||
            (value >= 0xfe30 && value <= 0xfe4f) ||
            (value >= 0xff00 && value <= 0xffef) ||
            (value >= 0x20000 && value <= 0x323af) ||
            contains(cjk_opening, value) || contains(cjk_closing, value) ||
            contains(cjk_middle, value) || value == 0x3000) return true;
        const auto first = static_cast<unsigned char>(text[offset]);
        offset += first < 0x80 ? 1 : (first & 0xe0) == 0xc0 ? 2 :
            (first & 0xf0) == 0xe0 ? 3 : 4;
    }
    return false;
}

bool may_need_cjk_spacing(const std::string& text) {
    for (std::size_t offset = 0; offset < text.size();) {
        const auto value = first_codepoint(std::string_view(text).substr(offset));
        if (contains(cjk_opening, value) || contains(cjk_closing, value) || value == 0x00b7)
            return true;
        const auto first = static_cast<unsigned char>(text[offset]);
        offset += first < 0x80 ? 1 : (first & 0xe0) == 0xc0 ? 2 :
            (first & 0xf0) == 0xe0 ? 3 : 4;
    }
    return false;
}

bool cjk_closing_spacing_boundary(const std::string& before, const std::string& after,
    bool include_following_opening) {
    const auto following = first_codepoint(after);
    return contains(cjk_closing, last_codepoint(before)) && is_adjacent_punctuation(following) &&
        (include_following_opening || !contains(cjk_opening, following));
}

bool cjk_opening_spacing_boundary(const std::string& before, const std::string& after) {
    return compresses_following_opening(last_codepoint(before)) &&
        contains(cjk_opening, first_codepoint(after));
}

bool cjk_line_end_spacing_boundary(const std::string& text) {
    return contains(cjk_closing, last_codepoint(text));
}

std::vector<std::pair<std::size_t, std::size_t>> word_separators(const std::string& text) {
    // CSS Text 3: SPACE, NBSP, Ethiopic, Aegean, Ugaritic, Phoenician.
    // Fixed-width spaces (including U+3000) and ZWSP do not receive spacing.
    static const std::string separators[] = {" ", "\xC2\xA0", "\xE1\x8D\xA1",
        "\xF0\x90\x84\x80", "\xF0\x90\x84\x81", "\xF0\x90\x8E\x9F", "\xF0\x90\xA4\x9F"};
    std::vector<std::pair<std::size_t, std::size_t>> result;
    for (std::size_t i = 0; i < text.size(); ++i) {
        for (const auto& separator : separators) {
            if (text.compare(i, separator.size(), separator) == 0) {
                result.emplace_back(i, i + separator.size());
                i += separator.size() - 1;
                break;
            }
        }
    }
    return result;
}

std::vector<unsigned char> text_breaks(const std::string& text, const std::string& language,
    LineBreakMode mode) {
    std::vector<unsigned char> result(text.size(), 0);
    if (text.empty()) return result;
    std::vector<char> lines(text.size()), graphemes(text.size());
    const auto* utf8 = reinterpret_cast<const utf8_t*>(text.data());
    // Chromium/WebView still uses the long-standing CSS Text behavior where
    // `normal` resolves CJ like ID and only `strict` treats it as NS. BookCore's
    // author-fidelity oracle is the deployed browser, so request libunibreak's
    // strict tailoring only for the explicit strict value.
    const auto strict = mode == LineBreakMode::Strict
        ? strict_language(language) : language;
    const char* lang = strict.empty() ? nullptr : strict.c_str();
    set_linebreaks_utf8(utf8, text.size(), lang, lines.data());
    set_graphemebreaks_utf8(utf8, text.size(), lang, graphemes.data());
    for (std::size_t i = 0; i < text.size(); ++i)
        result[i] = graphemes[i] == GRAPHEMEBREAK_BREAK &&
                    (lines[i] == LINEBREAK_ALLOWBREAK || lines[i] == LINEBREAK_MUSTBREAK);
    if (mode != LineBreakMode::Auto) {
        const char* raw_language = language.empty() ? nullptr : language.c_str();
        for (std::size_t i = 0; i + 1 < text.size(); ++i) {
            if (graphemes[i] != GRAPHEMEBREAK_BREAK) continue;
            if (mode == LineBreakMode::Anywhere) {
                result[i] = 1;
                continue;
            }
            const auto before_start = [&] {
                std::size_t offset = i;
                while (offset > 0 && (static_cast<unsigned char>(text[offset]) & 0xc0) == 0x80)
                    --offset;
                return offset;
            }();
            const auto before = first_codepoint(text.substr(before_start));
            const auto after = first_codepoint(text.substr(i + 1));
            const bool cjk = cjk_language(language) ||
                cjk_writing_codepoint(before) || cjk_writing_codepoint(after);
            const auto before_class = ub_get_char_lb_class_lang(before, raw_language);
            const auto after_class = ub_get_char_lb_class_lang(after, raw_language);

            // CSS Text 3 required distinctions. Start from Unicode 17 UAX #14,
            // then tailor only grapheme-safe boundaries; source text and glyph
            // clusters remain untouched.
            if (after == 0x301c || after == 0x30a0)
                result[i] = mode != LineBreakMode::Strict && cjk;
            if (mode == LineBreakMode::Normal || mode == LineBreakMode::Strict) {
                if ((mode == LineBreakMode::Strict && after_class == LBP_CJ) ||
                    iteration_mark(after) || after_class == LBP_IN)
                    result[i] = 0;
            } else if (mode == LineBreakMode::Loose) {
                if (after_class == LBP_CJ || iteration_mark(after) ||
                    (after_class == LBP_IN && before_class == LBP_IN))
                    result[i] = 1;
                if ((after == 0x2010 || after == 0x2013) &&
                    (before_class == LBP_ID || (cjk && before_class == LBP_AI)))
                    result[i] = 1;
                if (cjk && loose_centered_punctuation(after)) result[i] = 1;
                if (cjk && after_class == LBP_PO && east_asian_suffix_or_prefix(after))
                    result[i] = 1;
                if (cjk && before_class == LBP_PR && east_asian_suffix_or_prefix(before))
                    result[i] = 1;
            }
        }
    }
    // Keep libunibreak/UAX #14 punctuation opportunities, including the one
    // after '/'. Narrow reader measures benefit from wrapping long paths and
    // URLs; CSS permits UAs to prioritize such opportunities but does not
    // require browser-specific suppression.
    result.back() = 1;
    return result;
}

std::vector<unsigned char> break_all_text_breaks(const std::string& text, const std::string& language) {
    auto result = text_breaks(text, language, LineBreakMode::Auto);
    if (text.empty()) return result;
    std::vector<char> words(text.size()), graphemes(text.size());
    const auto* utf8 = reinterpret_cast<const utf8_t*>(text.data());
    const char* lang = language.empty() ? nullptr : language.c_str();
    set_wordbreaks_utf8(utf8, text.size(), lang, words.data());
    set_graphemebreaks_utf8(utf8, text.size(), lang, graphemes.data());
    for (std::size_t i = 0; i < text.size(); ++i)
        if (graphemes[i] == GRAPHEMEBREAK_BREAK && words[i] == WORDBREAK_NOBREAK)
            result[i] = 1;
    result.back() = 1;
    return result;
}

std::vector<std::string> grapheme_clusters(const std::string& text, const std::string& language) {
    std::vector<std::string> result;
    if (text.empty()) return result;
    std::vector<char> breaks(text.size());
    const auto* utf8 = reinterpret_cast<const utf8_t*>(text.data());
    const char* lang = language.empty() ? nullptr : language.c_str();
    set_graphemebreaks_utf8(utf8, text.size(), lang, breaks.data());
    std::size_t start = 0;
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (breaks[i] == GRAPHEMEBREAK_BREAK || i + 1 == text.size()) {
            result.push_back(text.substr(start, i + 1 - start));
            start = i + 1;
        }
    }
    return result;
}

float collapse_cjk_closing_spacing(const std::string& before, const std::string& after,
    float before_advance, float closing_advance, float ideograph_advance,
    bool include_following_opening) {
    if (!std::isfinite(ideograph_advance) || ideograph_advance <= 0 ||
        !std::isfinite(closing_advance) || closing_advance <= 0 ||
        !cjk_closing_spacing_boundary(before, after, include_following_opening))
        return before_advance;
    const float half = ideograph_advance / 2;
    // A proportional punctuation glyph is already simultaneously full- and
    // half-width per CSS Text 4 and must not be artificially compressed.
    // The layout pipeline may revisit a boundary after break-all has split a
    // measured text run into one-grapheme fragments. Keep that second pass
    // idempotent: a standalone closing mark whose fragment advance is already
    // half an ideograph must not be collapsed to zero.
    if (is_single_codepoint(before) && before_advance <= half + .01f)
        return before_advance;
    return closing_advance >= ideograph_advance * .75f ?
        std::max(0.f, before_advance - closing_advance + std::min(closing_advance, half)) :
        before_advance;
}

float collapse_cjk_opening_spacing(const std::string& before, const std::string& after,
    float opening_advance, float ideograph_advance) {
    if (!std::isfinite(ideograph_advance) || ideograph_advance <= 0 ||
        !std::isfinite(opening_advance) || opening_advance <= 0 ||
        !cjk_opening_spacing_boundary(before, after)) return opening_advance;
    return opening_advance >= ideograph_advance * .75f ?
        std::min(opening_advance, ideograph_advance / 2) : opening_advance;
}

float trim_cjk_line_end_spacing(const std::string& text, float text_advance,
    float closing_advance, float ideograph_advance) {
    if (!std::isfinite(ideograph_advance) || ideograph_advance <= 0 ||
        !std::isfinite(closing_advance) || closing_advance <= 0 ||
        !cjk_line_end_spacing_boundary(text)) return text_advance;
    const float half = ideograph_advance / 2;
    return closing_advance >= ideograph_advance * .75f ?
        std::max(0.f, text_advance - closing_advance + std::min(closing_advance, half)) :
        text_advance;
}

void split_html_text(const std::string& text, const std::string& language,
    const std::function<void(const char*)>& word, const std::function<void(const char*)>& space) {
    const auto breaks = text_breaks(text, language);
    std::size_t start = 0;
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char ch = text[i];
        if (ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r' || ch == '\f') {
            if (i > start) word(text.substr(start, i - start).c_str());
            space(text.substr(i, 1).c_str());
            start = i + 1;
        } else if (breaks[i]) {
            word(text.substr(start, i + 1 - start).c_str());
            start = i + 1;
        }
    }
}
}
