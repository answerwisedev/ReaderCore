#include "book/core/font_woff.h"
#include <algorithm>
#include <cassert>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace {
using Bytes = std::vector<std::uint8_t>;
void put16(Bytes& b, std::size_t p, std::uint16_t v) { b[p] = v >> 8; b[p + 1] = v; }
void put32(Bytes& b, std::size_t p, std::uint32_t v) { put16(b, p, v >> 16); put16(b, p + 2, v); }
std::uint32_t get32(const Bytes& b, std::size_t p) {
    return (std::uint32_t(b[p]) << 24) | (std::uint32_t(b[p + 1]) << 16) | (b[p + 2] << 8) | b[p + 3];
}
void base128(Bytes& b, std::uint32_t v) {
    unsigned shift = 0;
    while ((v >> shift) > 127 && shift < 28) shift += 7;
    while (shift) { b.push_back(((v >> shift) & 127) | 128); shift -= 7; }
    b.push_back(v & 127);
}
// Frozen independent Node zlib.brotliCompressSync streams of zero bytes. These
// table-only fixtures test the container; they are not claimed renderable fonts.
const Bytes twenty{27,19,0,248,39,0,66,140,0,64};
const Bytes twelve_k{27,255,47,248,39,0,226,177,64,32,247,4,0};
Bytes fixture(std::uint32_t size = 20, const Bytes& stream = twenty, bool collection = false) {
    Bytes b(48);
    put32(b, 0, 0x774f4632); put32(b, 4, collection ? 0x74746366 : 0x00010000);
    put16(b, 12, 1); put32(b, 16, 28 + size); put32(b, 20, stream.size());
    b.push_back(63); b.insert(b.end(), {'T','E','S','T'}); base128(b, size);
    if (collection) {
        b.insert(b.end(), {0,1,0,0,2}); // TTC v1, two fonts sharing one table
        for (int i = 0; i < 2; ++i) b.insert(b.end(), {1,0,1,0,0,0});
    }
    b.insert(b.end(), stream.begin(), stream.end());
    while (b.size() % 4) b.push_back(0);
    put32(b, 8, b.size());
    return b;
}
void reject(const Bytes& b, std::size_t limit = bookcore::fonts::max_woff_font_bytes) {
    bool failed = false;
    try { (void)bookcore::fonts::decode_woff2(b, limit); }
    catch (const std::invalid_argument&) { failed = true; }
    assert(failed);
}
}
int main() {
    using bookcore::fonts::decode_woff2;
    const auto valid = fixture();
    const auto output = decode_woff2(valid);
    assert(output.size() == 48 && get32(output, 0) == 0x00010000);
    assert(get32(output, 12) == 0x54455354 && get32(output, 20) == 28 && get32(output, 24) == 20);
    assert(std::all_of(output.begin() + 28, output.end(), [](auto c) { return !c; }));
    auto b = valid; put16(b, 14, 99); put32(b, 16, 0xffffffff);
    assert(decode_woff2(b) == output); // reference-only WOFF2 fields MUST NOT reject
    b = fixture(12288, twelve_k);
    assert(decode_woff2(b).size() == 12316); // valid >100:1 is not an error
    reject(b, 12315); reject(valid, 47); reject(valid, 0);
    b = fixture(bookcore::fonts::max_woff_font_bytes + 1); reject(b);
    for (std::size_t i = 0; i < valid.size(); ++i) {
        b.assign(valid.begin(), valid.begin() + i);
        if (i >= 12) put32(b, 8, i);
        reject(b);
    }
    b = valid; b[0] = 0; reject(b);
    b = valid; put32(b, 4, 0); reject(b);
    b = valid; put32(b, 8, valid.size() + 1); reject(b);
    b = valid; put16(b, 12, 0); reject(b);
    b = valid; b[48] |= 64; reject(b); // unknown table transform
    b = valid; b.insert(b.begin() + 53, 0x80); put32(b, 8, b.size()); reject(b); // noncanonical Base128
    b = valid; b.insert(b.begin() + 53, {0xff,0xff,0xff,0xff,0x7f}); put32(b, 8, b.size()); reject(b);
    b = valid; put16(b, 12, 2); b.insert(b.begin() + 54, valid.begin() + 48, valid.begin() + 54);
    put32(b, 8, b.size()); reject(b); // duplicate face tag
    b = valid; put32(b, 20, 9); reject(b); // compressed bytes length mismatch/nonzero padding
    b = valid; put32(b, 20, 11); b.resize(68); put32(b, 8, b.size()); reject(b); // hidden Brotli trailing byte
    b = valid; b[54] = 0xff; reject(b);
    b = valid; put32(b, 28, 1); reject(b); // optional length without offset
    b = valid; put32(b, 32, 1); reject(b);
    b = valid; put32(b, 44, 1); reject(b);
    b = valid; b.resize(73); put32(b, 8, 73); put32(b, 28, 64); put32(b, 32, 5);
    put32(b, 36, 0xffffffff); put32(b, 40, 72); put32(b, 44, 1);
    std::fill(b.begin() + 64, b.begin() + 69, 0xff); b[72] = 0xab;
    assert(decode_woff2(b) == output); // metadata payload must not be decoded/allocated
    b[69] = 1; reject(b);
    b = valid; b.resize(68); put32(b, 8, b.size()); reject(b); // extraneous bytes
    const auto ttc = fixture(20, twenty, true);
    const auto fonts = decode_woff2(ttc);
    assert(fonts.size() == 96 && get32(fonts, 0) == 0x74746366 && get32(fonts, 8) == 2);
    assert(get32(fonts, 12) == 20 && get32(fonts, 16) == 48);
    assert(get32(fonts, 40) == 76 && get32(fonts, 68) == 76); // actual shared table
    b = ttc; b[58] = 0; reject(b); // empty collection
    b = ttc; b[64] = 1; reject(b); // table index outside global directory
    // WOFF2 5.5 permits non-adjacent glyf/loca in an individual font. A frozen
    // stream of 56 zeros contains a transformed empty glyf header + TEST data;
    // glyf origLength is deliberately wrong because it is reference-only.
    const Bytes fifty_six{27,55,0,248,39,0,194,140,0,192,1};
    b.assign(48, 0); put32(b, 0, 0x774f4632); put32(b, 4, 0x00010000); put16(b, 12, 3);
    put32(b, 20, fifty_six.size());
    b.insert(b.end(), {10,1,36,63,'T','E','S','T',20,11,2,0});
    b.insert(b.end(), fifty_six.begin(), fifty_six.end());
    while (b.size() % 4) b.push_back(0);
    put32(b, 8, b.size());
    assert(decode_woff2(b).size() == 84);
    // Transformed glyf: one simple glyph, two contours, 65535 + 2 points.
    // The decoded flag stream contains enough bytes, so the early semantic
    // point bound must reject before Point[]/glyph buffer allocation.
    const Bytes oversized_points{91,49,0,129,255,145,24,199,138,172,48,244,36,18,211,205,157,168,
        0,250,227,63,78,12,4,246,247,30,0,4,134,151,16,224,192,54};
    b.assign(48, 0); put32(b, 0, 0x774f4632); put32(b, 4, 0x00010000); put16(b, 12, 2);
    put32(b, 20, oversized_points.size()); b.push_back(10); base128(b, 1); base128(b, 65586);
    b.insert(b.end(), {11,4,0}); b.insert(b.end(), oversized_points.begin(), oversized_points.end());
    while (b.size() % 4) b.push_back(0);
    put32(b, 8, b.size()); reject(b);
    assert(valid == fixture()); // input was never modified
    std::cout << "WOFF2 bounded decode, reference fields, TTC, transforms and malformed streams passed\n";
}
