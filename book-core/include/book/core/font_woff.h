#pragma once
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace bookcore::fonts {
inline constexpr std::size_t max_woff_font_bytes = 16 * 1024 * 1024;

// Document-local WOFF 1.0 -> SFNT. No filesystem, font installation, platform
// APIs or font-table rewriting. Validate container/output bounds before any
// decompression or allocation. Metadata/private payloads are not interpreted.
std::size_t woff_decoded_size(std::span<const std::uint8_t> input,
                             std::size_t limit = max_woff_font_bytes);

// Output must have exactly woff_decoded_size bytes. It is caller-owned and must
// not be published until this returns: corrupt compressed tables may leave a
// partially written output. Input is never modified. Throws on invalid input.
void decode_woff(std::span<const std::uint8_t> input, std::span<std::uint8_t> output);

// WOFF 2.0 -> SFNT/TTC, with bounded directory/transform stream and actual
// reconstructed output. Unlike WOFF 1.0, totalSfntSize/transformed origLength
// are NOT allocation bounds. Decode once into owned bytes; publish only after
// success. Optional metadata/private payloads are not interpreted. The caller
// may supply the remaining document budget, not just the per-font limit.
std::vector<std::uint8_t> decode_woff2(std::span<const std::uint8_t> input,
                                     std::size_t limit = max_woff_font_bytes);
}
