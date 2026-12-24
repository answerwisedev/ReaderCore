#pragma once

#include "html_page_model.h"

namespace bookcore::html::typeset {

enum class Orientation { U, R, Tu, Tr };
Orientation orientation(const std::string& cluster);

// Build one horizontal-in-vertical composition. The caller supplies the
// final em square and physical origin after the line is confirmed.
Command combine_upright(const Span& span, std::string_view raw,
                        const FontCascade& fonts, const FontDefinition& definition);

// Space ruby between adjacent CJK characters, retaining Latin and phonetic
// runs as units. The return value is independent of the writing direction.
bool ruby_spacing(const Command& first, const Command& second);

} // namespace bookcore::html::typeset
