#include "book/core/font_woff.h"
#include <algorithm>
#include <array>
#include <cassert>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace {
void put16(std::vector<std::uint8_t>& b, std::size_t p, std::uint16_t v) {
    b[p] = static_cast<std::uint8_t>(v >> 8); b[p + 1] = static_cast<std::uint8_t>(v);
}
void put32(std::vector<std::uint8_t>& b, std::size_t p, std::uint32_t v) {
    put16(b, p, static_cast<std::uint16_t>(v >> 16)); put16(b, p + 2, static_cast<std::uint16_t>(v));
}
// Frozen independently produced zlib stream (Node zlib.deflateSync of twenty
// zero bytes). Tests never use the decoder's compression implementation.
std::vector<std::uint8_t> fixture(bool compressed = true) {
    const std::array<std::uint8_t, 11> stream{120,156,99,96,192,4,0,0,20,0,1};
    std::vector<std::uint8_t> b(compressed ? 76 : 84);
    put32(b, 0, 0x774f4646); put32(b, 4, 0x00010000);
    put32(b, 8, static_cast<std::uint32_t>(b.size())); put16(b, 12, 1); put32(b, 16, 48);
    put32(b, 44, 0x74657374); put32(b, 48, 64);
    put32(b, 52, compressed ? 11 : 20); put32(b, 56, 20);
    if (compressed) std::copy(stream.begin(), stream.end(), b.begin() + 64);
    return b;
}
void reject(const std::vector<std::uint8_t>& b, bool payload = false) {
    bool rejected = false;
    try {
        const auto size = bookcore::fonts::woff_decoded_size(b);
        if (payload) {
            std::vector<std::uint8_t> out(size);
            bookcore::fonts::decode_woff(b, out);
        }
    } catch (const std::invalid_argument&) { rejected = true; }
    assert(rejected);
}
}
int main() {
    using namespace bookcore::fonts;
    std::vector<std::uint8_t> expected(48);
    put32(expected, 0, 0x00010000); put16(expected, 4, 1); put16(expected, 6, 16);
    put32(expected, 12, 0x74657374); put32(expected, 20, 28); put32(expected, 24, 20);
    for (const bool compressed : {false, true}) {
        const auto b = fixture(compressed), original = b;
        assert(woff_decoded_size(b) == expected.size());
        std::vector<std::uint8_t> out(expected.size()); decode_woff(b, out);
        assert(out == expected && b == original);
    }
    // Header/directory mutation, decoded size lies, overlapping ranges,
    // compression failures, input/output limits, and every truncation.
    const auto valid = fixture();
    for (std::size_t size = 0; size < valid.size(); ++size)
        reject(std::vector<std::uint8_t>(valid.begin(), valid.begin() + size));
    for (const auto [p, v] : std::array<std::pair<std::size_t,std::uint32_t>, 14>{
         {{0,0}, {4,0x74746366}, {8,75}, {12,0}, {12,0x01010000}, {12,0x00010001},
          {16,47}, {16,0xfffffffc}, {48,60}, {48,65}, {48,0xfffffffc}, {52,21}, {56,0}, {56,0xfffffff0}}}) {
        auto b = valid; put32(b, p, v); reject(b);
    }
    auto b = valid; b.back() = 1; reject(b); // padding
    b = valid; b.push_back(0); put32(b, 8, static_cast<std::uint32_t>(b.size())); reject(b); // gap past table padding
    b = valid; b[65] ^= 0xff; reject(b, true); // damaged zlib header
    b = valid; b[74] ^= 1; reject(b, true); // damaged Adler checksum
    b = valid; put32(b, 52, 12); reject(b, true); // hidden bytes after compressed stream
    b = valid; put32(b, 56, 21); put32(b, 16, 52); reject(b, true); // decoded length mismatch
    bool bounded = false;
    try { (void)woff_decoded_size(valid, 47); } catch (const std::invalid_argument&) { bounded = true; }
    assert(bounded);
    std::vector<std::uint8_t> small(47, 0xa5); bounded = false;
    try { decode_woff(valid, small); } catch (const std::invalid_argument&) { bounded = true; }
    assert(bounded && std::all_of(small.begin(), small.end(), [](auto c) { return c == 0xa5; }));
    auto aliased = valid; bounded = false;
    try { decode_woff(aliased, std::span(aliased).first(48)); } catch (const std::invalid_argument&) { bounded = true; }
    assert(bounded && aliased == valid);
    // Metadata is not needed for rendering. Its content/claimed decoded size
    // must not trigger inflation; structural overlap still rejects the font.
    b = valid; b.resize(85); put32(b, 8, 85); put32(b, 24, 76); put32(b, 28, 5);
    put32(b, 32, 0xffffffff); put32(b, 36, 84); put32(b, 40, 1);
    std::fill(b.begin() + 76, b.begin() + 81, 0xff); b[84] = 0xab;
    std::vector<std::uint8_t> out(48); decode_woff(b, out); assert(out == expected);
    put32(b, 36, 80); reject(b);
    // Unsorted directory -> sorted SFNT, physical table order preserved.
    b.assign(92, 0); put32(b, 0, 0x774f4646); put32(b, 4, 0x4f54544f); put32(b, 8, 92);
    put16(b, 12, 2); put32(b, 16, 52);
    for (std::size_t i = 0; i < 2; ++i) {
        const auto p = 44 + i * 20;
        put32(b, p, i == 0 ? 0x7a7a7a7a : 0x61616161); put32(b, p + 4, i == 0 ? 84 : 88);
        put32(b, p + 8, 4); put32(b, p + 12, 4);
    }
    b[84] = 1; b[88] = 2; out.resize(52); decode_woff(b, out);
    assert(out[12] == 'a' && out[28] == 'z' && out[44] == 1 && out[48] == 2);
    put32(b, 64, 0x7a7a7a7a); reject(b); // duplicate tags
    std::cout << "WOFF: lossless raw/compressed tables, sorted directory, metadata isolation, bounds and malformed rejection passed\n";
}
