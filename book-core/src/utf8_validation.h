#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace bookcore::encoding {

inline bool valid_utf8(std::string_view text) {
    for (std::size_t index = 0; index < text.size();) {
        const auto first = static_cast<unsigned char>(text[index]);
        std::size_t length = 0;
        std::uint32_t value = 0;
        if (first <= 0x7fU) { length = 1; value = first; }
        else if (first >= 0xc2U && first <= 0xdfU) { length = 2; value = first & 0x1fU; }
        else if (first >= 0xe0U && first <= 0xefU) { length = 3; value = first & 0x0fU; }
        else if (first >= 0xf0U && first <= 0xf4U) { length = 4; value = first & 0x07U; }
        else return false;
        if (index + length > text.size()) return false;
        for (std::size_t part = 1; part < length; ++part) {
            const auto byte = static_cast<unsigned char>(text[index + part]);
            if ((byte & 0xc0U) != 0x80U) return false;
            value = (value << 6U) | (byte & 0x3fU);
        }
        if ((length == 3 && value < 0x800U) || (length == 4 && value < 0x10000U) ||
            (value >= 0xd800U && value <= 0xdfffU) || value > 0x10ffffU) return false;
        index += length;
    }
    return true;
}

} // namespace bookcore::encoding
