#pragma once

#include <string>
#include <vector>

namespace bookcore::html {

// One byte per original UTF-8 byte. A nonzero value at i means an automatic
// hyphen may be painted after the complete grapheme ending at i. The language
// is a BCP 47 tag. Unknown primary languages and invalid UTF-8 yield all zeros.
// The caller handles explicit U+00AD opportunities and CSS hyphens policy.
std::vector<unsigned char> automatic_hyphen_breaks(
    const std::string& text, const std::string& language);

}
