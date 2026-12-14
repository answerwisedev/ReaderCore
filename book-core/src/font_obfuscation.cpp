#include "book/core/font_obfuscation.h"

#include <algorithm>
#include <array>
#include <bit>
#include <stdexcept>
#include <string>

namespace bookcore::fonts {
namespace {
bool xml_space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

// SHA-1 is mandated by EPUB's public font-obfuscation format. It is not used
// for authentication, signatures, password storage or security decisions.
std::array<std::uint8_t, 20> sha1(std::string_view text) {
    std::array<std::uint32_t, 5> hash{0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476, 0xc3d2e1f0};
    const auto length = text.size();
    const auto padded = (length + 9 + 63) / 64 * 64;
    for (std::size_t offset = 0; offset < padded; offset += 64) {
        std::array<std::uint32_t, 80> words{};
        for (std::size_t i = 0; i < 64; ++i) {
            const auto position = offset + i;
            const std::uint8_t value = position < length ? static_cast<std::uint8_t>(text[position]) :
                position == length ? 0x80 : position >= padded - 8 ?
                static_cast<std::uint8_t>((static_cast<std::uint64_t>(length) * 8) >>
                    ((padded - 1 - position) * 8)) : 0;
            words[i / 4] |= static_cast<std::uint32_t>(value) << ((3 - i % 4) * 8);
        }
        for (std::size_t i = 16; i < words.size(); ++i)
            words[i] = std::rotl(words[i - 3] ^ words[i - 8] ^ words[i - 14] ^ words[i - 16], 1);
        auto [a, b, c, d, e] = hash;
        for (std::size_t i = 0; i < words.size(); ++i) {
            const auto f = i < 20 ? (b & c) | (~b & d) : i < 40 ? b ^ c ^ d :
                i < 60 ? (b & c) | (b & d) | (c & d) : b ^ c ^ d;
            const std::uint32_t k = i < 20 ? 0x5a827999 : i < 40 ? 0x6ed9eba1 :
                i < 60 ? 0x8f1bbcdc : 0xca62c1d6;
            const auto next = std::rotl(a, 5) + f + e + k + words[i];
            e = d; d = c; c = std::rotl(b, 30); b = a; a = next;
        }
        hash[0] += a; hash[1] += b; hash[2] += c; hash[3] += d; hash[4] += e;
    }
    std::array<std::uint8_t, 20> output{};
    for (std::size_t i = 0; i < output.size(); ++i)
        output[i] = static_cast<std::uint8_t>(hash[i / 4] >> ((3 - i % 4) * 8));
    return output;
}

int hex(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    throw std::invalid_argument("Invalid Adobe font UUID");
}

std::array<std::uint8_t, 16> uuid_key(std::string_view identifier) {
    while (!identifier.empty() && xml_space(identifier.front())) identifier.remove_prefix(1);
    while (!identifier.empty() && xml_space(identifier.back())) identifier.remove_suffix(1);
    if (identifier.size() != 45 || identifier.substr(0, 9) != "urn:uuid:")
        throw std::invalid_argument("Adobe font requires a UUID URN");
    identifier.remove_prefix(9);
    std::array<std::uint8_t, 16> key{};
    std::size_t index = 0;
    for (std::size_t i = 0; i < identifier.size();) {
        if (i == 8 || i == 13 || i == 18 || i == 23) {
            if (identifier[i++] != '-') throw std::invalid_argument("Invalid Adobe font UUID");
        } else {
            key[index++] = static_cast<std::uint8_t>(hex(identifier[i]) * 16 + hex(identifier[i + 1]));
            i += 2;
        }
    }
    return key;
}
} // namespace

void transform_obfuscated_font(std::span<std::uint8_t> bytes, std::string_view algorithm,
                               std::string_view identifier) {
    if (identifier.size() > 1024 * 1024) throw std::length_error("Font identifier exceeds limit");
    if (algorithm == idpf_obfuscation) {
        std::string normalized;
        normalized.reserve(identifier.size());
        for (char c : identifier) if (!xml_space(c)) normalized.push_back(c);
        if (normalized.empty()) throw std::invalid_argument("Missing EPUB unique identifier");
        const auto key = sha1(normalized);
        for (std::size_t i = 0; i < std::min<std::size_t>(bytes.size(), 1040); ++i)
            bytes[i] ^= key[i % key.size()];
    } else if (algorithm == adobe_obfuscation) {
        const auto key = uuid_key(identifier);
        for (std::size_t i = 0; i < std::min<std::size_t>(bytes.size(), 1024); ++i)
            bytes[i] ^= key[i % key.size()];
    } else {
        throw std::invalid_argument("Unsupported EPUB font obfuscation algorithm");
    }
}
} // namespace bookcore::fonts
