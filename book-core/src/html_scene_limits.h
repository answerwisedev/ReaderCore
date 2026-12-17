#pragma once
#include <cstdint>
#include <cstddef>

namespace bookcore::html::detail {
inline constexpr std::size_t html_source_limit = 16 * 1024 * 1024;
inline constexpr std::size_t reader_style_limit = 256 * 1024;

// Bound generated paint, including repeated table headings, before the
// renderer or a future checkpoint tries to retain a non-cacheable scene.
inline constexpr std::uint32_t scene_command_limit = 500000;
}
