#pragma once

#include "book/core/html_document.h"
#include <litehtml/css_tokenizer.h>
#include <functional>
#include <optional>

namespace bookcore::html {
std::vector<std::string> font_families(const std::string& css);
std::optional<std::vector<UnicodeRange>> parse_unicode_ranges(const std::string& css, bool* limited = nullptr);
std::optional<FontFace> parse_font_face(const litehtml::css_token_vector& tokens,
    const std::string& base, Platform& platform,
    const std::function<void(const std::string&)>& warn);
}
