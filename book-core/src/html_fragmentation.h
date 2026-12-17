#pragma once

#include "book/core/html_document.h"
#include <litehtml.h>

namespace bookcore::html::detail {

// Keep logical sides unresolved until a host selects the binding and
// opening side of the book. Both layout engines use the same conversion.
constexpr FragmentationPageSide page_side(litehtml::css_fragmentation_break value) {
    switch (value) {
        case litehtml::fragmentation_break_force_left: return FragmentationPageSide::Left;
        case litehtml::fragmentation_break_force_right: return FragmentationPageSide::Right;
        case litehtml::fragmentation_break_force_recto: return FragmentationPageSide::Recto;
        case litehtml::fragmentation_break_force_verso: return FragmentationPageSide::Verso;
        default: return FragmentationPageSide::Any;
    }
}

} // namespace bookcore::html::detail
