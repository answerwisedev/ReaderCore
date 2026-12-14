#include "book/core/font_woff.h"
#include <algorithm>
#include <array>
#include <cstring>
#include <stdexcept>
#include <vector>
#include <zlib.h>

namespace bookcore::fonts {
namespace {
[[noreturn]] void invalid(const char* message) { throw std::invalid_argument(message); }
struct Bytes {
    std::span<const std::uint8_t> data;
    std::uint32_t u32(std::size_t p) const {
        if (p > data.size() || data.size() - p < 4) invalid("Truncated WOFF header/directory");
        return std::uint32_t(data[p]) << 24 | std::uint32_t(data[p + 1]) << 16 |
               std::uint32_t(data[p + 2]) << 8 | data[p + 3];
    }
    std::uint16_t u16(std::size_t p) const {
        if (p > data.size() || data.size() - p < 2) invalid("Truncated WOFF header/directory");
        return std::uint16_t(data[p]) << 8 | data[p + 1];
    }
    void range(std::size_t p, std::size_t n) const {
        if (p > data.size() || n > data.size() - p) invalid("WOFF block outside file");
    }
    void padding(std::size_t end, std::size_t next) const {
        if (next < end || next - end > 3) invalid("Extraneous/overlapping WOFF data");
        range(end, next - end);
        for (auto p = end; p < next; ++p) if (data[p]) invalid("Nonzero WOFF padding");
    }
};
std::size_t aligned(std::size_t n) { return (n + 3) & ~std::size_t(3); }
struct Table {
    std::uint32_t tag, offset, compressed, original, checksum;
    std::size_t output = 0;
};
struct Container {
    std::uint32_t flavor;
    std::size_t size;
    std::vector<Table> tables;
};
Container inspect(std::span<const std::uint8_t> input, std::size_t limit) {
    if (input.size() < 44 || input.size() > max_woff_font_bytes)
        invalid("WOFF input size exceeds font bounds");
    const Bytes bytes{input};
    if (bytes.u32(0) != 0x774f4646) invalid("Invalid WOFF signature");
    Container result{bytes.u32(4), bytes.u32(16), {}};
    if (result.flavor != 0x00010000 && result.flavor != 0x4f54544f && result.flavor != 0x74727565)
        invalid("Unsupported WOFF sfnt flavor");
    if (bytes.u32(8) != input.size() || bytes.u16(14)) invalid("Invalid WOFF length/reserved field");
    const auto count = bytes.u16(12);
    if (!count || count > 256) invalid("WOFF table count exceeds limit");
    if (result.size > std::min(limit, max_woff_font_bytes)) invalid("Decoded WOFF byte budget exceeded");
    bytes.range(44, std::size_t(count) * 20);
    std::size_t computed = 12 + std::size_t(count) * 16;
    for (std::size_t i = 0; i < count; ++i) {
        const auto p = 44 + i * 20;
        Table table{bytes.u32(p), bytes.u32(p + 4), bytes.u32(p + 8), bytes.u32(p + 12), bytes.u32(p + 16)};
        if (table.offset % 4 || table.compressed > table.original ||
            (!table.compressed && table.original) || table.original > max_woff_font_bytes)
            invalid("Invalid WOFF table offset/length");
        bytes.range(table.offset, table.compressed);
        const auto size = aligned(table.original);
        if (computed > std::min(limit, max_woff_font_bytes) ||
            size > std::min(limit, max_woff_font_bytes) - computed)
            invalid("Decoded WOFF byte budget exceeded");
        computed += size;
        result.tables.push_back(table);
    }
    if (computed != result.size) invalid("Incorrect WOFF totalSfntSize");
    // Preserve the physical table ordering: offsets/checkSumAdjustment and
    // any DSIG are then unchanged for a well-formed lossless source font.
    std::stable_sort(result.tables.begin(), result.tables.end(), [](const auto& a, const auto& b) {
        return a.offset < b.offset;
    });
    std::size_t end = 44 + std::size_t(count) * 20;
    std::size_t output = 12 + std::size_t(count) * 16;
    for (auto& table : result.tables) {
        if (table.offset != end) invalid("Extraneous/overlapping WOFF font tables");
        end = std::size_t(table.offset) + table.compressed;
        const auto padded = aligned(end);
        bytes.padding(end, padded);
        end = padded;
        table.output = output;
        output += aligned(table.original);
    }
    const auto metadata = bytes.u32(24), metadata_size = bytes.u32(28), metadata_original = bytes.u32(32);
    if (metadata) {
        if (metadata != end || !metadata_size || !metadata_original) invalid("Invalid WOFF metadata range");
        bytes.range(metadata, metadata_size);
        end = std::size_t(metadata) + metadata_size;
    } else if (metadata_size || metadata_original) invalid("Invalid absent WOFF metadata");
    const auto private_offset = bytes.u32(36), private_size = bytes.u32(40);
    if (private_offset) {
        if (private_offset % 4 || !private_size) invalid("Invalid WOFF private range");
        bytes.padding(end, private_offset);
        bytes.range(private_offset, private_size);
        end = std::size_t(private_offset) + private_size;
    } else if (private_size) invalid("Invalid absent WOFF private data");
    // Optional final alignment padding is at most three null bytes. Never
    // decompress metadata: even invalid metadata must not affect font display.
    if (input.size() != end && input.size() != aligned(end)) invalid("Extraneous trailing WOFF data");
    bytes.padding(end, input.size());
    std::sort(result.tables.begin(), result.tables.end(), [](const auto& a, const auto& b) { return a.tag < b.tag; });
    for (std::size_t i = 1; i < result.tables.size(); ++i)
        if (result.tables[i - 1].tag == result.tables[i].tag) invalid("Duplicate WOFF table tag");
    return result;
}
void put16(std::span<std::uint8_t> output, std::size_t p, std::uint16_t value) {
    output[p] = static_cast<std::uint8_t>(value >> 8);
    output[p + 1] = static_cast<std::uint8_t>(value);
}
void put32(std::span<std::uint8_t> output, std::size_t p, std::uint32_t value) {
    put16(output, p, static_cast<std::uint16_t>(value >> 16));
    put16(output, p + 2, static_cast<std::uint16_t>(value));
}
void inflate_table(std::span<const std::uint8_t> input, std::span<std::uint8_t> output) {
    z_stream stream{};
    // Both buffers are already capped at 16 MiB (well below uInt's range).
    stream.next_in = const_cast<Bytef*>(input.data());
    stream.avail_in = static_cast<uInt>(input.size());
    stream.next_out = output.data();
    stream.avail_out = static_cast<uInt>(output.size());
    if (inflateInit(&stream) != Z_OK) invalid("WOFF inflater initialization failed");
    const auto status = inflate(&stream, Z_FINISH);
    const bool valid = status == Z_STREAM_END && stream.total_out == output.size() && stream.avail_in == 0;
    inflateEnd(&stream);
    if (!valid) invalid("Invalid compressed WOFF table or decoded length");
}
}

std::size_t woff_decoded_size(std::span<const std::uint8_t> input, std::size_t limit) {
    return inspect(input, limit).size;
}
void decode_woff(std::span<const std::uint8_t> input, std::span<std::uint8_t> output) {
    const auto container = inspect(input, output.size());
    if (output.size() != container.size) invalid("Incorrect WOFF output buffer size");
    const auto input_start = reinterpret_cast<std::uintptr_t>(input.data());
    const auto output_start = reinterpret_cast<std::uintptr_t>(output.data());
    if (output_start >= input_start ? output_start - input_start < input.size() :
        input_start - output_start < output.size()) invalid("Overlapping WOFF input/output buffers");
    std::fill(output.begin(), output.end(), 0);
    put32(output, 0, container.flavor);
    const auto count = static_cast<std::uint16_t>(container.tables.size());
    put16(output, 4, count);
    std::uint16_t power = 1, selector = 0;
    while (power <= count / 2) { power *= 2; ++selector; }
    put16(output, 6, power * 16);
    put16(output, 8, selector);
    put16(output, 10, count * 16 - power * 16);
    for (std::size_t i = 0; i < container.tables.size(); ++i) {
        const auto& table = container.tables[i];
        const auto p = 12 + i * 16;
        put32(output, p, table.tag);
        put32(output, p + 4, table.checksum);
        put32(output, p + 8, static_cast<std::uint32_t>(table.output));
        put32(output, p + 12, table.original);
        const auto source = input.subspan(table.offset, table.compressed);
        const auto target = output.subspan(table.output, table.original);
        if (table.compressed == table.original) std::copy(source.begin(), source.end(), target.begin());
        else inflate_table(source, target);
    }
}
}
