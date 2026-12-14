#include "book/core/font_woff.h"
#include "table_tags.h"
#include <woff2/decode.h>
#include <woff2/output.h>
#include <algorithm>
#include <cstring>
#include <set>
#include <stdexcept>

namespace bookcore::fonts {
namespace {
[[noreturn]] void invalid(const char* reason) { throw std::invalid_argument(reason); }
struct Reader {
    std::span<const std::uint8_t> bytes;
    std::size_t offset = 0;
    std::uint8_t byte() {
        if (offset >= bytes.size()) invalid("Truncated WOFF2 directory");
        return bytes[offset++];
    }
    std::uint16_t word() { const auto a = byte(); return (a << 8) | byte(); }
    std::uint32_t dword() { const auto a = word(); return (std::uint32_t(a) << 16) | word(); }
    std::uint32_t base128() {
        std::uint32_t result = 0;
        for (int i = 0; i < 5; ++i) {
            const auto b = byte();
            if ((!i && b == 0x80) || (result & 0xfe000000)) invalid("Invalid WOFF2 UIntBase128");
            result = (result << 7) | (b & 0x7f);
            if (!(b & 0x80)) return result;
        }
        invalid("Invalid WOFF2 UIntBase128");
    }
    std::uint16_t ushort255() {
        const auto b = byte();
        if (b == 253) return word();
        if (b == 254) return byte() + 506;
        if (b == 255) return byte() + 253;
        return b;
    }
};
bool sfnt_flavor(std::uint32_t tag) {
    return tag == 0x00010000 || tag == 0x4f54544f || tag == 0x74727565;
}
struct Table { std::uint32_t tag; bool transformed; };
std::size_t round4(std::size_t value) { return (value + 3) & ~std::size_t(3); }
void inspect(std::span<const std::uint8_t> input, std::size_t limit) {
    if (input.size() < 48 || input.size() > max_woff_font_bytes || !limit)
        invalid("Invalid WOFF2 input/output size");
    Reader r{input};
    if (r.dword() != 0x774f4632) invalid("Invalid WOFF2 signature");
    const auto flavor = r.dword();
    const bool collection = flavor == 0x74746366;
    if (!collection && !sfnt_flavor(flavor)) invalid("Unsupported WOFF2 SFNT flavor");
    if (r.dword() != input.size()) invalid("Invalid WOFF2 file length");
    const auto count = r.word();
    if (!count || count > (collection ? 4096 : 256)) invalid("WOFF2 table count limit exceeded");
    (void)r.word();  // WOFF2 reserved: decoder MUST NOT reject a nonzero value.
    (void)r.dword(); // totalSfntSize is reference-only, never an allocation hint.
    const auto compressed_size = r.dword();
    (void)r.dword(); // major/minor version
    const auto meta_offset = r.dword(), meta_length = r.dword(), meta_original = r.dword();
    const auto private_offset = r.dword(), private_length = r.dword();
    if ((!meta_offset && (meta_length || meta_original)) ||
        (meta_offset && (!meta_length || !meta_original)) ||
        (bool(private_offset) != bool(private_length))) invalid("Invalid WOFF2 optional block header");
    std::vector<Table> tables;
    tables.reserve(count);
    std::size_t stream_size = 0;
    for (std::size_t i = 0; i < count; ++i) {
        const auto flags = r.byte();
        const auto version = flags >> 6;
        const auto tag = (flags & 63) == 63 ? r.dword() : woff2::kKnownTags[flags & 63];
        const bool glyf_loca = tag == woff2::kGlyfTableTag || tag == woff2::kLocaTableTag;
        if ((glyf_loca && version != 0 && version != 3) ||
            (!glyf_loca && version != 0 && !(tag == woff2::kHmtxTableTag && version == 1)))
            invalid("Unknown WOFF2 table transform");
        const bool transformed = glyf_loca ? version == 0 : version != 0;
        const auto original = r.base128();
        const auto size = transformed ? r.base128() : original;
        if (transformed && tag == woff2::kLocaTableTag && size)
            invalid("Invalid transformed WOFF2 loca size");
        if (size > max_woff_font_bytes - stream_size) invalid("WOFF2 transform stream byte budget exceeded");
        stream_size += size;
        tables.push_back({tag, transformed});
    }
    if (!stream_size) invalid("Empty WOFF2 transform stream");
    auto check_face = [&](const std::vector<std::uint16_t>& indices) {
        std::set<std::uint32_t> tags;
        std::size_t glyf = count, loca = count;
        for (auto index : indices) {
            if (index >= count) invalid("Invalid WOFF2 collection table index");
            const auto& table = tables[index];
            if (!tags.insert(table.tag).second) invalid("Duplicate WOFF2 face table tag");
            if (table.tag == woff2::kGlyfTableTag) glyf = index;
            if (table.tag == woff2::kLocaTableTag) loca = index;
        }
        if ((glyf == count) != (loca == count)) invalid("Missing WOFF2 glyf/loca pair");
        // WOFF2 5.5 allows intervening tables in an individual font (fontTools
        // produces this); only collections require adjacent paired entries.
        if (glyf != count && (tables[glyf].transformed != tables[loca].transformed ||
            loca <= glyf || (collection && loca != glyf + 1)))
            invalid("Invalid WOFF2 glyf/loca transforms");
    };
    std::size_t output_header = 12 + 16 * count;
    if (collection) {
        const auto version = r.dword();
        if (version != 0x00010000 && version != 0x00020000) invalid("Invalid WOFF2 collection version");
        const auto fonts = r.ushort255();
        if (!fonts || fonts > 256) invalid("WOFF2 collection face count limit exceeded");
        output_header = 12 + 4 * fonts + (version == 0x00020000 ? 12 : 0);
        for (std::size_t i = 0; i < fonts; ++i) {
            const auto n = r.ushort255();
            if (!n || n > 256 || !sfnt_flavor(r.dword())) invalid("Invalid WOFF2 collection face");
            output_header += 12 + 16 * n;
            if (output_header > limit) invalid("WOFF2 output byte budget exceeded");
            std::vector<std::uint16_t> indices;
            indices.reserve(n);
            for (std::size_t j = 0; j < n; ++j) indices.push_back(r.ushort255());
            check_face(indices);
        }
    } else {
        std::vector<std::uint16_t> indices;
        for (std::uint16_t i = 0; i < count; ++i) indices.push_back(i);
        check_face(indices);
    }
    if (output_header > limit) invalid("WOFF2 output byte budget exceeded");
    if (!compressed_size || compressed_size > input.size() - r.offset)
        invalid("Invalid WOFF2 compressed block length");
    std::size_t end = r.offset + compressed_size;
    auto padding = [&](std::size_t next) {
        if (next > input.size() || next < end || next - end > 3)
            invalid("Extraneous/overlapping WOFF2 data");
        while (end < next) if (input[end++]) invalid("Nonzero WOFF2 padding");
    };
    auto block = [&](std::size_t offset, std::size_t length) {
        if (offset != round4(end) || offset > input.size() || length > input.size() - offset)
            invalid("Invalid WOFF2 optional block placement");
        padding(offset);
        end = offset + length;
    };
    // Upstream requires the compressed block's alignment even without an
    // optional following block. Metadata contents are deliberately not decoded.
    padding(round4(end));
    if (meta_offset) block(meta_offset, meta_length);
    if (private_offset) block(private_offset, private_length);
    if (input.size() != end && input.size() != round4(end)) invalid("Extraneous WOFF2 trailing data");
    padding(input.size());
}
class BoundedOutput final : public woff2::WOFF2Out {
public:
    explicit BoundedOutput(std::size_t limit) : limit_(limit) {}
    bool Write(const void* source, std::size_t count) override { return Write(source, bytes.size(), count); }
    bool Write(const void* source, std::size_t offset, std::size_t count) override {
        if (offset > limit_ || count > limit_ - offset) return false;
        const auto end = offset + count;
        if (end > bytes.capacity()) {
            // Explicit capacity growth prevents vector's implicit geometric
            // allocation from exceeding the caller's remaining output budget.
            bytes.reserve(std::min(limit_, std::max(end, bytes.capacity() * 2)));
        }
        if (end > bytes.size()) bytes.resize(end);
        if (count) std::memcpy(bytes.data() + offset, source, count);
        return true;
    }
    std::size_t Size() override { return bytes.size(); }
    std::vector<std::uint8_t> bytes;
private:
    std::size_t limit_;
};
}
std::vector<std::uint8_t> decode_woff2(std::span<const std::uint8_t> input, std::size_t limit) {
    limit = std::min(limit, max_woff_font_bytes);
    inspect(input, limit);
    BoundedOutput output(limit);
    if (!woff2::ConvertWOFF2ToTTF(input.data(), input.size(), &output))
        invalid("Invalid WOFF2 compressed font/output budget");
    return std::move(output.bytes);
}
}
