#pragma once
#include "book/core/html_document.h"
#include <litehtml/background.h>
#include <litehtml/css_shadow.h>
#include <array>
#include <cstdint>
#include <functional>

namespace bookcore::html::paint {
using Radii = std::array<float, 8>; // clockwise TL, TR, BR, BL, x/y each
using Sink = std::function<void(Command)>;
Radii radii(const litehtml::border_radiuses& value);
bool rounded(const Radii& value);
Command clip(Box box, Radii radii);
Command background_clip(const litehtml::background_layer& layer);
void borders(const litehtml::borders& value, Box box, const Sink& emit);
void shadow(const litehtml::css_shadow& value, const litehtml::borders& borders,
            Box box, std::uint32_t color, const Sink& emit);
}
