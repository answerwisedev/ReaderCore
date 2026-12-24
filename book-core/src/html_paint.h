#pragma once
#include "book/core/html_document.h"
#include <litehtml/background.h>
#include <litehtml/css_shadow.h>
#include <litehtml/border_image.h>
#include <string>
#include <array>
#include <cstdint>
#include <functional>

namespace bookcore::html::paint {
using Radii = std::array<float, 8>; // clockwise TL, TR, BR, BL, x/y each
using Sink = std::function<void(Command)>;
using Warn = std::function<void(const std::string&)>;
Radii radii(const litehtml::border_radiuses& value);
// The 3-D border shades (inset, outset, groove, ridge).
std::uint32_t shade(std::uint32_t color, bool light);
bool rounded(const Radii& value);
Command clip(Box box, Radii radii);
Command background_clip(const litehtml::background_layer& layer);
// The clip of a border box, or of its padding box, with its rounded corners.
Command box_clip(const litehtml::borders& borders, Box border_box, bool padding_box);
void borders(const litehtml::borders& value, Box box, const Sink& emit);
void shadow(const litehtml::css_shadow& value, const litehtml::borders& borders,
            Box box, std::uint32_t color, const Sink& emit);
// CSS Backgrounds 3 §6 nine-slice border image over `border_box`, given the
// resolved resource and its intrinsic size. Widths are top, right, bottom,
// left.
void border_image(const litehtml::border_image& image, const std::string& path, Box intrinsic,
                  std::array<float, 4> widths, Box border_box, const Sink& emit, const Warn& warn);
}
