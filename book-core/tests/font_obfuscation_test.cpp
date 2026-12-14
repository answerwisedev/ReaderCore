#include "book/core/font_obfuscation.h"
#include <algorithm>
#include <array>
#include <cassert>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

int main() {
    using namespace bookcore::fonts;
    const std::array<std::uint8_t, 20> abc{
        0xa9,0x99,0x3e,0x36,0x47,0x06,0x81,0x6a,0xba,0x3e,0x25,0x71,0x78,0x50,0xc2,0x6c,0x9c,0xd0,0xd8,0x9d};
    std::vector<std::uint8_t> bytes(1100);
    transform_obfuscated_font(bytes, idpf_obfuscation, " a\tb\nc\r ");
    for (std::size_t i = 0; i < bytes.size(); ++i) assert(bytes[i] == (i < 1040 ? abc[i % 20] : 0));
    transform_obfuscated_font(bytes, idpf_obfuscation, "abc");
    assert(std::all_of(bytes.begin(), bytes.end(), [](auto value) { return value == 0; }));
    // SHA-1 two-block padding boundary, NIST published vector.
    const std::array<std::uint8_t, 20> multi{
        0x84,0x98,0x3e,0x44,0x1c,0x3b,0xd2,0x6e,0xba,0xae,0x4a,0xa1,0xf9,0x51,0x29,0xe5,0xe5,0x46,0x70,0xf1};
    bytes.assign(20, 0);
    transform_obfuscated_font(bytes, idpf_obfuscation, "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq");
    assert(std::equal(bytes.begin(), bytes.end(), multi.begin()));
    bytes.assign(1100, 0);
    const std::array<std::uint8_t, 16> uuid{0x95,0x00,0x4b,0x02,0xdb,0x54,0x4d,0x7e,0xb1,0xb2,0x53,0xac,0xa6,0xe2,0xb3,0x9a};
    transform_obfuscated_font(bytes, adobe_obfuscation, "urn:uuid:95004B02-db54-4d7e-b1b2-53aca6e2b39a");
    for (std::size_t i = 0; i < bytes.size(); ++i) assert(bytes[i] == (i < 1024 ? uuid[i % 16] : 0));
    for (const auto size : {0, 1, 15, 16, 1023, 1024, 1039, 1040, 1041}) {
        bytes.assign(size, 0xa5);
        const auto original = bytes;
        for (const auto alg : {idpf_obfuscation, adobe_obfuscation}) {
            const auto id = alg == idpf_obfuscation ? "abc" : "urn:uuid:95004b02-db54-4d7e-b1b2-53aca6e2b39a";
            transform_obfuscated_font(bytes, alg, id);
            transform_obfuscated_font(bytes, alg, id);
            assert(bytes == original);
        }
    }
    for (const auto alg : {idpf_obfuscation, adobe_obfuscation, std::string_view("aes256")}) {
        bytes.assign(1200, 0xa5);
        const auto original = bytes;
        bool rejected = false;
        try { transform_obfuscated_font(bytes, alg, "\n\t "); }
        catch (const std::invalid_argument&) { rejected = true; }
        assert(rejected && bytes == original);
    }
    std::cout << "EPUB font obfuscation: known vectors, bounds, inverse and atomic rejection passed\n";
}
