#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace bookcore::html {

// The bytes of a data: URL (RFC 2397), base64 or percent-encoded. Nothing for
// any other address and for one whose data cannot be read.
//
// Pictures a book writes into its own text this way are kept in Scene::svgs.
// The text of an Image, ImageSlice or Svg command that is a key there names
// that entry and no file of the book. Its source is an SVG document, or the
// data: URL of a PNG, JPEG, GIF, WebP or BMP picture.
std::optional<std::string> data_url_bytes(std::string_view url);

} // namespace bookcore::html
