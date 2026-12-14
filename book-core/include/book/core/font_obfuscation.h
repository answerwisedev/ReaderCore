#pragma once

#include <cstdint>
#include <span>
#include <string_view>

namespace bookcore::fonts {

inline constexpr std::string_view idpf_obfuscation = "http://www.idpf.org/2008/embedding";
inline constexpr std::string_view adobe_obfuscation = "http://ns.adobe.com/pdf/enc#RC";

// EPUB font embedding obfuscation, NOT a general encryption/DRM API.
// IDPF takes the package unique identifier (UTF-8, XML whitespace removed).
// Adobe takes the first UUID URN identifier in package metadata, not necessarily
// the package's unique identifier. The host owns metadata/path resolution.
// Only the first 1040/1024 bytes are XORed; applying twice restores the input.
// Validate algorithm/identifier before modifying any bytes. Never edits files.
void transform_obfuscated_font(std::span<std::uint8_t> bytes,
                               std::string_view algorithm,
                               std::string_view identifier);

} // namespace bookcore::fonts
