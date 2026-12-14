#pragma once

#include <string>
#include <vector>

namespace bookcore::html {

// UTF-8 byte-indexed opportunities. A nonzero value at byte i means a word
// may be broken after that byte and a language-appropriate hyphen painted.
std::vector<unsigned char> automatic_hyphen_breaks(
    const std::string& text, const std::string& language);

}
