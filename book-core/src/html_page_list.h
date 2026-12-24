#pragma once

#include "html_page_model.h"
#include <litehtml/types.h>
#include <optional>
#include <string>

namespace litehtml { class element; }

namespace bookcore::html::typeset {

std::optional<int> parse_int_attr(const litehtml::element& el, const char* attr);
// The bullet a type stands for, or None; the text of any other type.
ListMarker::Shape list_marker_shape(litehtml::list_style_type type);
// The value alone, as counter() shows it, and with the mark that follows it in a list.
std::string format_counter(litehtml::list_style_type type, int index);
std::string format_list_marker(litehtml::list_style_type type, int index);

} // namespace bookcore::html::typeset
