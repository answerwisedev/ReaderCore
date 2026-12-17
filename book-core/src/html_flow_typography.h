#pragma once

#include "html_flow_model.h"
#include "html_text.h"
#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace bookcore::html::flow {

// Compute UTF-8 byte-indexed line-break opportunities honoring CSS Text 3
// `line-break` and `word-break` (including `keep-all` for Korean/CJK titles
// and `break-all` for narrow columns).
std::vector<unsigned char> compute_break_opportunities(const std::string& plain,
                                                       const std::string& language,
                                                       LineBreakMode line_break,
                                                       WordBreak word_break);

struct JustifyAtomInfo {
    bool is_space = false;
    bool is_cjk = false;
    bool is_breakable_text = false;
    float advance = 0;
};

// Compute additional inline spacing to place after each atom on a justified line.
// Negative slack (Knuth-Plass space shrink) adjusts only word spaces; positive
// slack honors `text-justify: auto | inter-word | inter-character` so pure CJK
// and mixed CJK/Latin lines justify cleanly without wide rivers.
std::vector<double> compute_justification_deltas(std::span<const JustifyAtomInfo> atoms,
                                                 TextJustify mode,
                                                 double slack);

} // namespace bookcore::html::flow
