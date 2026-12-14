#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace bookcore::fonts {
// Read-only, bounded SFNT/TTC metadata. No filesystem, font loading, shaping,
// Android types, or book-specific aliases. Throws invalid_argument for malformed
// containers/tables. Unsupported legacy string encodings are not guessed.
// Result contains CSS local() full/PostScript names, never family+style guesses.
std::vector<std::string> local_names(const std::uint8_t* data, std::size_t size,
                                   std::uint32_t collection_index = 0);
}
