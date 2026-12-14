#ifndef LITEHTML_TEXT_DECORATION_H
#define LITEHTML_TEXT_DECORATION_H

#include "types.h"
#include "web_color.h"
#include <vector>

namespace litehtml
{
    // A decorating box's line fragment, not an inherited font flag. Baseline
    // offsets are relative to the receiving text box, so scrolling, columns,
    // and subsequent subtree placement cannot leave stale document positions.
    struct text_decoration_fragment
    {
        uint_ptr origin = 0; // document-local identity, never serialized
        uint_ptr font = 0;   // originating decoration style and font metrics
        web_color color;
        pixel_t baseline_offset = 0;
        uint_ptr strike_font = 0; // baseline-aligned descendant size, if any
        int skip_ink = text_decoration_skip_ink_auto;
        pixel_t ascent = 0;
        pixel_t descent = 0;
    };

    // Non-text inline endpoint space belongs to the affected descendant box.
    // It has paint effects, but no glyphs or semantic text source of its own.
    struct text_decoration_span
    {
        position box;
        std::vector<text_decoration_fragment> fragments;
    };
}

#endif
