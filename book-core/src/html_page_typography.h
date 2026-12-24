#pragma once

#include "html_page_model.h"
#include "html_text.h"
#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace bookcore::html::typeset {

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

// Text is placed word by word, and CJK text one character at a time. Paint the
// neighbours of one line that share their style as a single run, with every
// glyph where it was, so that a chapter does not need a command per word.
// A run begins and ends at ink: resuming a paragraph and placing an anchor
// look at the first and the last of it. White space at its ends, right to left
// text and trimmed punctuation keep commands of their own.
void join_text_runs(std::vector<Command>& commands, std::size_t begin);

// The word or the white space at a position of the source of a joined command,
// or all of the command from there on.
Box text_from(const Command& command, std::uint32_t offset, bool word);

} // namespace bookcore::html::typeset
