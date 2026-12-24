#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace bookcore::html::detail {

// EPUB chapters are XML, while the document parser follows the HTML syntax.
// Rewrite only what the two read differently: self-closed elements, prefixed
// element names, CDATA sections, escapes in style sheets and an internal DTD
// subset. Text nodes keep their contents and order. Returns nothing if the
// source is not XHTML or needs no change.
std::optional<std::string> html_from_xhtml(std::string_view source, std::string_view path);

} // namespace bookcore::html::detail
