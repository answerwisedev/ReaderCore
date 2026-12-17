#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <functional>
#include <string>
#include <vector>
#include <utility>

namespace bookcore::html {
// Input comes from validated UTF-8 DOM text.
std::uint32_t first_codepoint(std::string_view text);
enum class LineBreakMode { Auto, Loose, Normal, Strict, Anywhere };
// UTF-8 [begin,end) ranges for CSS word separators, not all Unicode spaces.
std::vector<std::pair<std::size_t, std::size_t>> word_separators(const std::string& text);
// One flag per UTF-8 byte: a safe line opportunity follows this byte.
std::vector<unsigned char> text_breaks(const std::string& text, const std::string& language,
    LineBreakMode mode = LineBreakMode::Auto);
std::vector<unsigned char> break_all_text_breaks(const std::string& text, const std::string& language);
// Original UTF-8 substrings, one per extended grapheme cluster.
std::vector<std::string> grapheme_clusters(const std::string& text, const std::string& language);
// True when the UTF-8 text contains Han/Kana/Hangul or CJK punctuation whose
// contextual spacing applies even when the document omitted lang/xml:lang.
bool has_cjk_typographic_context(const std::string& text);
// Cheap, metric-independent gates for contextual punctuation work. A false
// result guarantees that grapheme/ideograph measurement cannot change spacing.
bool may_need_cjk_spacing(const std::string& text);
bool cjk_closing_spacing_boundary(const std::string& before, const std::string& after,
    bool include_following_opening = true);
bool cjk_opening_spacing_boundary(const std::string& before, const std::string& after);
bool cjk_line_end_spacing_boundary(const std::string& text);
// CSS Text 4 `text-spacing-trim: normal`: collapse the blank half of a
// fullwidth closing punctuation mark before an adjacent CJK punctuation mark.
// `ideograph_advance` is the current font's fullwidth reference advance.
float collapse_cjk_closing_spacing(const std::string& before, const std::string& after,
    float before_advance, float closing_advance, float ideograph_advance,
    bool include_following_opening = true);
// Symmetric half-em compression for an opening CJK punctuation mark following
// adjacent punctuation. Returns the adjusted opening glyph advance.
float collapse_cjk_opening_spacing(const std::string& before, const std::string& after,
    float opening_advance, float ideograph_advance);
// CSS Text line-end contextual spacing. Returns the complete run advance after
// replacing a trailing fullwidth closing punctuation advance with half an em.
float trim_cjk_line_end_spacing(const std::string& text, float text_advance,
    float closing_advance, float ideograph_advance);
void split_html_text(const std::string& text, const std::string& language,
    const std::function<void(const char*)>& word, const std::function<void(const char*)>& space);
}
