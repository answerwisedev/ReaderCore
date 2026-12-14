#pragma once
#include <cstddef>
#include <cstdint>
#include <optional>

namespace bookcore::fonts {
// Baseline location within one em, not the font's potentially taller line box.
// Missing/invalid typographic values return nullopt; malformed SFNT throws.
std::optional<float> typo_ascent_ratio(const std::uint8_t* data, std::size_t size,
                                      std::uint32_t face_index = 0);
}
