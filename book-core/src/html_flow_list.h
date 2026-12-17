#pragma once

#include "book/core/text_engine.h"
#include <litehtml/types.h>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_set>

namespace litehtml { class element; }

namespace bookcore::html::flow {

std::optional<int> parse_int_attr(const litehtml::element& el, const char* attr);
std::string format_list_marker(litehtml::list_style_type type, int index);
void register_list_marker_fallbacks(std::string_view marker,
                                    std::unordered_set<std::string_view>& allowed);
std::string_view resolve_list_marker_glyph(std::string_view marker,
                                           std::span<const text::FontFace> faces);

} // namespace bookcore::html::flow
