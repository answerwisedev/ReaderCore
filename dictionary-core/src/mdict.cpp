#include "dictionary/core/mdict.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>
#include <fstream>
#include <limits>
#include <map>
#include <mutex>
#include <regex>
#include <stdexcept>
#include <string_view>
#include <utility>

#include <lzokay.hpp>
#include <zlib.h>

namespace dictionary::core {
namespace {

constexpr std::size_t kBlockHeaderSize = 8;
constexpr std::uint64_t kMaximumBlockBytes = 256ULL * 1024ULL * 1024ULL;
constexpr std::array<std::uint8_t, 3> kRecordDelimiter{0x0d, 0x0a, 0x00};

[[noreturn]] void fail(const std::string& message) {
    throw std::runtime_error(message);
}

std::uint64_t checked_add(std::uint64_t left, std::uint64_t right) {
    if (right > std::numeric_limits<std::uint64_t>::max() - left) {
        fail("Dictionary offset overflow");
    }
    return left + right;
}

std::size_t checked_size(std::uint64_t value, const char* field) {
    if (value > kMaximumBlockBytes || value > std::numeric_limits<std::size_t>::max()) {
        fail(std::string(field) + " exceeds the block limit");
    }
    return static_cast<std::size_t>(value);
}

std::uint32_t read_be32(const std::uint8_t* value) {
    return (static_cast<std::uint32_t>(value[0]) << 24U) |
           (static_cast<std::uint32_t>(value[1]) << 16U) |
           (static_cast<std::uint32_t>(value[2]) << 8U) |
           static_cast<std::uint32_t>(value[3]);
}

std::uint64_t read_be64(const std::uint8_t* value) {
    std::uint64_t result = 0;
    for (int index = 0; index < 8; ++index) {
        result = (result << 8U) | value[index];
    }
    return result;
}

class Cursor {
public:
    explicit Cursor(std::vector<std::uint8_t> bytes, const char* structure = "dictionary structure")
        : bytes_(std::move(bytes)), structure_(structure) {}

    [[nodiscard]] std::size_t remaining() const { return bytes_.size() - offset_; }

    std::uint8_t u8() {
        require(1);
        return bytes_[offset_++];
    }

    std::uint16_t be16() {
        require(2);
        const auto result = static_cast<std::uint16_t>(
            (static_cast<std::uint16_t>(bytes_[offset_]) << 8U) |
            bytes_[offset_ + 1]);
        offset_ += 2;
        return result;
    }

    std::uint32_t be32() {
        require(4);
        const auto result = read_be32(bytes_.data() + offset_);
        offset_ += 4;
        return result;
    }

    std::uint64_t be64() {
        require(8);
        const auto result = read_be64(bytes_.data() + offset_);
        offset_ += 8;
        return result;
    }

    std::vector<std::uint8_t> take(std::size_t count) {
        require(count);
        std::vector<std::uint8_t> result(
            bytes_.begin() + static_cast<std::ptrdiff_t>(offset_),
            bytes_.begin() + static_cast<std::ptrdiff_t>(offset_ + count));
        offset_ += count;
        return result;
    }

    void skip(std::size_t count) {
        require(count);
        offset_ += count;
    }

private:
    void require(std::size_t count) const {
        if (count > remaining()) fail(std::string("Truncated ") + structure_);
    }

    std::vector<std::uint8_t> bytes_;
    const char* structure_;
    std::size_t offset_ = 0;
};

void append_utf8(std::string& target, std::uint32_t codepoint) {
    if (codepoint <= 0x7fU) {
        target.push_back(static_cast<char>(codepoint));
    } else if (codepoint <= 0x7ffU) {
        target.push_back(static_cast<char>(0xc0U | (codepoint >> 6U)));
        target.push_back(static_cast<char>(0x80U | (codepoint & 0x3fU)));
    } else if (codepoint <= 0xffffU) {
        target.push_back(static_cast<char>(0xe0U | (codepoint >> 12U)));
        target.push_back(static_cast<char>(0x80U | ((codepoint >> 6U) & 0x3fU)));
        target.push_back(static_cast<char>(0x80U | (codepoint & 0x3fU)));
    } else if (codepoint <= 0x10ffffU) {
        target.push_back(static_cast<char>(0xf0U | (codepoint >> 18U)));
        target.push_back(static_cast<char>(0x80U | ((codepoint >> 12U) & 0x3fU)));
        target.push_back(static_cast<char>(0x80U | ((codepoint >> 6U) & 0x3fU)));
        target.push_back(static_cast<char>(0x80U | (codepoint & 0x3fU)));
    } else {
        append_utf8(target, 0xfffdU);
    }
}

std::string decode_utf16(
    std::span<const std::uint8_t> bytes,
    bool little_endian) {
    std::string result;
    result.reserve(bytes.size());
    std::size_t offset = 0;
    while (offset + 1 < bytes.size()) {
        const auto unit = static_cast<std::uint16_t>(little_endian
            ? bytes[offset] | (static_cast<std::uint16_t>(bytes[offset + 1]) << 8U)
            : (static_cast<std::uint16_t>(bytes[offset]) << 8U) | bytes[offset + 1]);
        offset += 2;
        if (unit == 0) continue;
        if (unit >= 0xd800U && unit <= 0xdbffU && offset + 1 < bytes.size()) {
            const auto low = static_cast<std::uint16_t>(little_endian
                ? bytes[offset] | (static_cast<std::uint16_t>(bytes[offset + 1]) << 8U)
                : (static_cast<std::uint16_t>(bytes[offset]) << 8U) | bytes[offset + 1]);
            if (low >= 0xdc00U && low <= 0xdfffU) {
                offset += 2;
                append_utf8(result, 0x10000U +
                    ((static_cast<std::uint32_t>(unit) - 0xd800U) << 10U) +
                    (static_cast<std::uint32_t>(low) - 0xdc00U));
                continue;
            }
        }
        append_utf8(result, unit >= 0xdc00U && unit <= 0xdfffU ? 0xfffdU : unit);
    }
    return result;
}

std::string upper_ascii(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char ch) {
        return static_cast<char>(std::toupper(ch));
    });
    return value;
}

std::string normalize_lookup(std::string_view value) {
    constexpr std::string_view removed = ".,;:!?()#'\"<>";
    std::string result;
    result.reserve(value.size());
    for (unsigned char ch : value) {
        if (ch <= 0x7fU && (std::isspace(ch) || removed.find(static_cast<char>(ch)) != std::string_view::npos)) {
            continue;
        }
        result.push_back(ch <= 0x7fU ? static_cast<char>(std::tolower(ch)) : static_cast<char>(ch));
    }
    return result;
}

std::vector<std::uint8_t> normalize_encoded_ascii(std::span<const std::uint8_t> value) {
    constexpr std::string_view removed = ".,;:!?()#'\"<>";
    std::vector<std::uint8_t> result;
    result.reserve(value.size());
    for (std::uint8_t ch : value) {
        if (ch <= 0x7fU && (std::isspace(ch) || removed.find(static_cast<char>(ch)) != std::string_view::npos)) {
            continue;
        }
        result.push_back(ch <= 0x7fU ? static_cast<std::uint8_t>(std::tolower(ch)) : ch);
    }
    return result;
}

int compare_bytes(std::span<const std::uint8_t> left, std::span<const std::uint8_t> right) {
    const auto count = std::min(left.size(), right.size());
    for (std::size_t index = 0; index < count; ++index) {
        if (left[index] < right[index]) return -1;
        if (left[index] > right[index]) return 1;
    }
    if (left.size() < right.size()) return -1;
    if (left.size() > right.size()) return 1;
    return 0;
}

std::uint32_t rotate_left(std::uint32_t value, std::uint32_t amount) {
    return (value << amount) | (value >> (32U - amount));
}

std::array<std::uint8_t, 16> ripemd128(std::span<const std::uint8_t> message) {
    static constexpr std::array<std::uint8_t, 64> r{
        0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,
        7,4,13,1,10,6,15,3,12,0,9,5,2,14,11,8,
        3,10,14,4,9,15,8,1,2,7,0,6,13,11,5,12,
        1,9,11,10,0,8,12,4,13,3,7,15,14,5,6,2};
    static constexpr std::array<std::uint8_t, 64> rp{
        5,14,7,0,9,2,11,4,13,6,15,8,1,10,3,12,
        6,11,3,7,0,13,5,10,14,15,8,12,4,9,1,2,
        15,5,1,3,7,14,6,9,11,8,12,2,10,0,4,13,
        8,6,4,1,3,11,15,0,5,12,2,13,9,7,10,14};
    static constexpr std::array<std::uint8_t, 64> s{
        11,14,15,12,5,8,7,9,11,13,14,15,6,7,9,8,
        7,6,8,13,11,9,7,15,7,12,15,9,11,7,13,12,
        11,13,6,7,14,9,13,15,14,8,13,6,5,12,7,5,
        11,12,14,15,14,15,9,8,9,14,5,6,8,6,5,12};
    static constexpr std::array<std::uint8_t, 64> sp{
        8,9,9,11,13,15,15,5,7,7,8,11,14,14,12,6,
        9,13,15,7,12,8,9,11,7,7,12,7,6,15,13,11,
        9,7,15,11,8,6,6,14,12,13,5,14,13,13,7,5,
        15,5,8,11,14,14,6,14,6,9,12,9,12,5,15,8};
    auto function = [](std::uint32_t round, std::uint32_t x, std::uint32_t y, std::uint32_t z) {
        if (round < 16U) return x ^ y ^ z;
        if (round < 32U) return (x & y) | (~x & z);
        if (round < 48U) return (x | ~y) ^ z;
        return (x & z) | (y & ~z);
    };
    auto constant = [](std::uint32_t round) {
        if (round < 16U) return 0x00000000U;
        if (round < 32U) return 0x5a827999U;
        if (round < 48U) return 0x6ed9eba1U;
        return 0x8f1bbcdcU;
    };
    auto parallel_constant = [](std::uint32_t round) {
        if (round < 16U) return 0x50a28be6U;
        if (round < 32U) return 0x5c4dd124U;
        if (round < 48U) return 0x6d703ef3U;
        return 0x00000000U;
    };

    std::vector<std::uint8_t> padded(message.begin(), message.end());
    const auto bit_length = static_cast<std::uint64_t>(message.size()) * 8U;
    padded.push_back(0x80U);
    while (padded.size() % 64U != 56U) padded.push_back(0);
    for (int index = 0; index < 8; ++index) {
        padded.push_back(static_cast<std::uint8_t>(bit_length >> (index * 8U)));
    }

    std::uint32_t h0 = 0x67452301U;
    std::uint32_t h1 = 0xefcdab89U;
    std::uint32_t h2 = 0x98badcfeU;
    std::uint32_t h3 = 0x10325476U;
    for (std::size_t block = 0; block < padded.size(); block += 64U) {
        std::array<std::uint32_t, 16> words{};
        for (std::size_t index = 0; index < words.size(); ++index) {
            const auto* value = padded.data() + block + index * 4U;
            words[index] = value[0] | (static_cast<std::uint32_t>(value[1]) << 8U) |
                (static_cast<std::uint32_t>(value[2]) << 16U) |
                (static_cast<std::uint32_t>(value[3]) << 24U);
        }
        auto a = h0, b = h1, c = h2, d = h3;
        auto ap = h0, bp = h1, cp = h2, dp = h3;
        for (std::uint32_t round = 0; round < 64U; ++round) {
            auto next = rotate_left(a + function(round, b, c, d) + words[r[round]] + constant(round), s[round]);
            a = d; d = c; c = b; b = next;
            next = rotate_left(ap + function(63U - round, bp, cp, dp) + words[rp[round]] + parallel_constant(round), sp[round]);
            ap = dp; dp = cp; cp = bp; bp = next;
        }
        const auto temporary = h1 + c + dp;
        h1 = h2 + d + ap;
        h2 = h3 + a + bp;
        h3 = h0 + b + cp;
        h0 = temporary;
    }

    std::array<std::uint8_t, 16> result{};
    const std::array<std::uint32_t, 4> words{h0, h1, h2, h3};
    for (std::size_t index = 0; index < words.size(); ++index) {
        for (int byte = 0; byte < 4; ++byte) {
            result[index * 4U + byte] = static_cast<std::uint8_t>(words[index] >> (byte * 8U));
        }
    }
    return result;
}

std::vector<std::uint8_t> decrypt_key_info(const std::vector<std::uint8_t>& input) {
    if (input.size() < kBlockHeaderSize) fail("Encrypted key info is truncated");
    std::array<std::uint8_t, 8> seed{};
    std::copy_n(input.begin() + 4, 4, seed.begin());
    seed[4] = 0x95;
    seed[5] = 0x36;
    const auto key = ripemd128(seed);
    std::vector<std::uint8_t> result(input.begin(), input.end());
    std::uint8_t previous = 0x36;
    for (std::size_t index = 8; index < input.size(); ++index) {
        const auto source = input[index];
        auto value = static_cast<std::uint8_t>((source >> 4U) | (source << 4U));
        value = static_cast<std::uint8_t>(value ^ previous ^
            static_cast<std::uint8_t>(index - 8U) ^ key[(index - 8U) % key.size()]);
        previous = source;
        result[index] = value;
    }
    return result;
}

std::vector<std::uint8_t> decompress_block(
    const std::vector<std::uint8_t>& compressed,
    std::size_t expected_size) {
    if (compressed.size() < kBlockHeaderSize) fail("Compressed block is truncated");
    const auto type = compressed[0];
    if (compressed[1] != 0 || compressed[2] != 0 || compressed[3] != 0) {
        fail("Unknown dictionary compression marker");
    }
    const auto* source = compressed.data() + kBlockHeaderSize;
    const auto source_size = compressed.size() - kBlockHeaderSize;
    if (type == 0) {
        if (expected_size != 0 && expected_size != source_size) {
            fail("Uncompressed dictionary block has an invalid size");
        }
        return {source, source + source_size};
    }
    std::vector<std::uint8_t> result(expected_size);
    if (type == 1) {
        std::size_t output_size = result.size();
        const auto status = lzokay::decompress(
            source, source_size, result.data(), result.size(), output_size);
        if (status != lzokay::EResult::Success || output_size != expected_size) {
            fail("LZO dictionary block could not be decompressed");
        }
        return result;
    }
    if (type == 2) {
        z_stream stream{};
        stream.next_in = const_cast<Bytef*>(reinterpret_cast<const Bytef*>(source));
        stream.avail_in = static_cast<uInt>(source_size);
        stream.next_out = reinterpret_cast<Bytef*>(result.data());
        stream.avail_out = static_cast<uInt>(result.size());
        if (inflateInit(&stream) != Z_OK) fail("Zlib dictionary decoder could not start");
        const auto status = inflate(&stream, Z_FINISH);
        const auto output_size = stream.total_out;
        inflateEnd(&stream);
        if (status != Z_STREAM_END || output_size != expected_size) {
            fail("Zlib dictionary block could not be decompressed");
        }
        return result;
    }
    fail("Unsupported dictionary compression type");
}

}  // namespace

struct Mdict::Impl {
    struct KeyBlock {
        std::uint64_t compressed_offset = 0;
        std::uint64_t compressed_size = 0;
        std::uint64_t decompressed_size = 0;
        std::uint64_t entry_count = 0;
        std::uint64_t entry_offset = 0;
        std::vector<std::uint8_t> first;
        std::vector<std::uint8_t> last;
    };

    struct RecordBlock {
        std::uint64_t compressed_offset = 0;
        std::uint64_t compressed_size = 0;
        std::uint64_t decompressed_offset = 0;
        std::uint64_t decompressed_size = 0;
    };

    struct KeyEntry {
        std::uint64_t record_offset = 0;
        std::vector<std::uint8_t> key;
    };

    explicit Impl(const std::filesystem::path& path) : file(path, std::ios::binary) {
        resource_archive = upper_ascii(path.extension().string()) == ".MDD";
        if (!file) fail("Dictionary file could not be opened");
        file.seekg(0, std::ios::end);
        const auto end = file.tellg();
        if (end < 0) fail("Dictionary file size could not be read");
        file_size = static_cast<std::uint64_t>(end);
        file.seekg(0, std::ios::beg);
    }

    std::vector<std::uint8_t> read_at(std::uint64_t offset, std::uint64_t count, const char* field) const {
        const auto end = checked_add(offset, count);
        if (end > file_size) fail(std::string(field) + " exceeds the dictionary file");
        const auto size = checked_size(count, field);
        std::vector<std::uint8_t> result(size);
        file.clear();
        file.seekg(static_cast<std::streamoff>(offset), std::ios::beg);
        if (!file || (size != 0 && !file.read(reinterpret_cast<char*>(result.data()), static_cast<std::streamsize>(size)))) {
            fail(std::string(field) + " could not be read");
        }
        return result;
    }

    std::uint64_t value(Cursor& cursor) const {
        return number_width == 4 ? cursor.be32() : cursor.be64();
    }

    [[nodiscard]] bool is_gb() const { return metadata.encoding.rfind("GB", 0) == 0; }
    [[nodiscard]] bool is_utf16() const { return metadata.encoding.rfind("UTF-16", 0) == 0; }

    std::string decode_key(std::span<const std::uint8_t> bytes) const {
        if (is_utf16()) return decode_utf16(bytes, metadata.encoding != "UTF-16BE");
        if (metadata.encoding == "UTF-8") {
            return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
        }
        return {};
    }

    int compare_key(
        std::span<const std::uint8_t> key,
        std::span<const std::uint8_t> encoded_keyword,
        const std::string& utf8_keyword,
        bool normalized) const {
        if (is_gb()) {
            if (!normalized) return compare_bytes(key, encoded_keyword);
            const auto normalized_key = normalize_encoded_ascii(key);
            const auto normalized_keyword = normalize_encoded_ascii(encoded_keyword);
            return compare_bytes(normalized_key, normalized_keyword);
        }
        const auto decoded = decode_key(key);
        const auto& left = normalized ? normalize_lookup(decoded) : decoded;
        const auto& right = normalized ? normalize_lookup(utf8_keyword) : utf8_keyword;
        return left.compare(right);
    }

    void parse() {
        if (file_size < 12) fail("Dictionary header is truncated");
        const auto header_size_bytes = read_at(0, 4, "Dictionary header size");
        const auto header_size = read_be32(header_size_bytes.data());
        const auto header_offset = 4ULL;
        const auto header = read_at(header_offset, header_size, "Dictionary header");
        const auto header_text = decode_utf16(header, true);
        std::regex attribute("([A-Za-z0-9_]+)=\"([^\"]*)\"");
        for (auto match = std::sregex_iterator(header_text.begin(), header_text.end(), attribute);
             match != std::sregex_iterator(); ++match) {
            header_tags[(*match)[1].str()] = (*match)[2].str();
        }
        metadata.title = header_tags["Title"];
        metadata.encoding = upper_ascii(header_tags["Encoding"]);
        if (metadata.encoding == "GBK" || metadata.encoding == "GB2312") metadata.encoding = "GB18030";
        if (metadata.encoding.empty()) metadata.encoding = "UTF-8";
        if (metadata.encoding == "UTF-16") metadata.encoding = "UTF-16LE";
        if (const auto found = header_tags.find("GeneratedByEngineVersion"); found != header_tags.end()) {
            metadata.version = std::stod(found->second);
        }
        if (const auto found = header_tags.find("Encrypted"); found != header_tags.end()) {
            if (found->second != "No" && found->second != "0") {
                try {
                    encrypted = std::stoi(found->second);
                } catch (const std::exception&) {
                    encrypted = found->second == "Yes" ? 1 : 0;
                }
            }
        }
        number_width = metadata.version < 2.0 ? 4 : 8;
        delimiter_width = is_utf16() ? 2 : 1;

        auto offset = checked_add(header_offset, checked_add(header_size, 4));
        const auto key_layout_size = metadata.version >= 2.0 ? 44ULL : 16ULL;
        Cursor key_layout(read_at(offset, key_layout_size, "Key block layout"), "key block layout");
        const auto key_block_count = value(key_layout);
        metadata.word_count = value(key_layout);
        const auto key_info_unpacked_size = metadata.version >= 2.0 ? value(key_layout) : 0;
        const auto key_info_size = value(key_layout);
        const auto key_content_size = value(key_layout);
        if (key_block_count > 4'000'000ULL || metadata.word_count > 200'000'000ULL) {
            fail("Dictionary key count exceeds the safety limit");
        }
        offset = checked_add(offset, key_layout_size);
        auto key_info = read_at(offset, key_info_size, "Key block info");
        if (metadata.version >= 2.0) {
            if ((encrypted & 2) != 0) key_info = decrypt_key_info(key_info);
            key_info = decompress_block(key_info, checked_size(key_info_unpacked_size, "Key block info"));
        }
        Cursor key_cursor(std::move(key_info), "key block info");
        std::uint64_t compressed_accumulator = 0;
        std::uint64_t entry_accumulator = 0;
        key_blocks.reserve(static_cast<std::size_t>(key_block_count));
        for (std::uint64_t index = 0; index < key_block_count; ++index) {
            KeyBlock block;
            block.entry_count = value(key_cursor);
            block.entry_offset = entry_accumulator;
            entry_accumulator = checked_add(entry_accumulator, block.entry_count);
            const auto first_length = metadata.version < 2.0 ? key_cursor.u8() : key_cursor.be16();
            block.first = key_cursor.take(static_cast<std::size_t>(first_length) * delimiter_width);
            if (metadata.version >= 2.0) key_cursor.skip(delimiter_width);
            const auto last_length = metadata.version < 2.0 ? key_cursor.u8() : key_cursor.be16();
            block.last = key_cursor.take(static_cast<std::size_t>(last_length) * delimiter_width);
            if (metadata.version >= 2.0) key_cursor.skip(delimiter_width);
            block.compressed_offset = compressed_accumulator;
            block.compressed_size = value(key_cursor);
            block.decompressed_size = value(key_cursor);
            compressed_accumulator = checked_add(compressed_accumulator, block.compressed_size);
            key_blocks.push_back(std::move(block));
        }
        if (entry_accumulator != metadata.word_count || compressed_accumulator > key_content_size) {
            fail("Dictionary key block totals are inconsistent");
        }
        key_content_offset = checked_add(offset, key_info_size);

        offset = checked_add(key_content_offset, key_content_size);
        const auto record_layout_size = metadata.version >= 2.0 ? 32ULL : 16ULL;
        Cursor record_layout(read_at(offset, record_layout_size, "Record block layout"), "record block layout");
        const auto record_block_count = value(record_layout);
        const auto record_count = value(record_layout);
        const auto record_info_size = value(record_layout);
        const auto record_content_size = value(record_layout);
        if (record_block_count > 4'000'000ULL || record_count != metadata.word_count) {
            fail("Dictionary record count is inconsistent");
        }
        offset = checked_add(offset, record_layout_size);
        Cursor record_cursor(read_at(offset, record_info_size, "Record block info"), "record block info");
        compressed_accumulator = 0;
        std::uint64_t decompressed_accumulator = 0;
        record_blocks.reserve(static_cast<std::size_t>(record_block_count));
        for (std::uint64_t index = 0; index < record_block_count; ++index) {
            RecordBlock block;
            block.compressed_size = value(record_cursor);
            block.decompressed_size = value(record_cursor);
            block.compressed_offset = compressed_accumulator;
            block.decompressed_offset = decompressed_accumulator;
            compressed_accumulator = checked_add(compressed_accumulator, block.compressed_size);
            decompressed_accumulator = checked_add(decompressed_accumulator, block.decompressed_size);
            record_blocks.push_back(block);
        }
        if (compressed_accumulator > record_content_size) {
            fail("Dictionary record block totals are inconsistent");
        }
        record_content_offset = checked_add(offset, record_info_size);
        total_record_bytes = decompressed_accumulator;
    }

    const std::vector<KeyEntry>& key_block(std::size_t block_index) const {
        if (cached_key_block == block_index) return cached_key_entries;
        if (block_index >= key_blocks.size()) fail("Dictionary key block index is invalid");
        const auto& block = key_blocks[block_index];
        const auto compressed = read_at(
            checked_add(key_content_offset, block.compressed_offset),
            block.compressed_size,
            "Key block");
        auto bytes = decompress_block(compressed, checked_size(block.decompressed_size, "Key block"));
        Cursor cursor(std::move(bytes), "key block");
        std::vector<KeyEntry> entries;
        entries.reserve(checked_size(block.entry_count, "Key entries"));
        for (std::uint64_t index = 0; index < block.entry_count; ++index) {
            KeyEntry entry;
            entry.record_offset = value(cursor);
            std::vector<std::uint8_t> key;
            while (cursor.remaining() >= delimiter_width) {
                const auto code_unit = cursor.take(delimiter_width);
                if (std::all_of(code_unit.begin(), code_unit.end(), [](std::uint8_t byte) {
                        return byte == 0;
                    })) break;
                key.insert(key.end(), code_unit.begin(), code_unit.end());
            }
            entries.push_back({entry.record_offset, std::move(key)});
        }
        cached_key_block = block_index;
        cached_key_entries = std::move(entries);
        return cached_key_entries;
    }

    const std::vector<std::uint8_t>& record_block(std::size_t block_index) const {
        if (cached_record_block == block_index) return cached_record_bytes;
        if (block_index >= record_blocks.size()) fail("Dictionary record block index is invalid");
        const auto& block = record_blocks[block_index];
        const auto compressed = read_at(
            checked_add(record_content_offset, block.compressed_offset),
            block.compressed_size,
            "Record block");
        cached_record_bytes = decompress_block(
            compressed, checked_size(block.decompressed_size, "Record block"));
        cached_record_block = block_index;
        return cached_record_bytes;
    }

    std::pair<std::size_t, std::size_t> locate_entry(std::uint64_t position) const {
        if (position >= metadata.word_count) fail("Dictionary entry position is out of range");
        const auto found = std::upper_bound(
            key_blocks.begin(), key_blocks.end(), position,
            [](std::uint64_t value, const KeyBlock& block) { return value < block.entry_offset; });
        const auto block_index = found == key_blocks.begin()
            ? 0U
            : static_cast<std::size_t>(std::distance(key_blocks.begin(), found) - 1);
        const auto local = checked_size(position - key_blocks[block_index].entry_offset, "Entry position");
        return {block_index, local};
    }

    Metadata metadata;
    mutable std::ifstream file;
    std::uint64_t file_size = 0;
    std::uint64_t key_content_offset = 0;
    std::uint64_t record_content_offset = 0;
    std::uint64_t total_record_bytes = 0;
    int encrypted = 0;
    bool resource_archive = false;
    std::size_t number_width = 8;
    std::size_t delimiter_width = 1;
    std::map<std::string, std::string> header_tags;
    std::vector<KeyBlock> key_blocks;
    std::vector<RecordBlock> record_blocks;
    mutable std::size_t cached_key_block = std::numeric_limits<std::size_t>::max();
    mutable std::vector<KeyEntry> cached_key_entries;
    mutable std::size_t cached_record_block = std::numeric_limits<std::size_t>::max();
    mutable std::vector<std::uint8_t> cached_record_bytes;
    mutable std::mutex mutex;
};

Mdict::Mdict(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
Mdict::~Mdict() = default;
Mdict::Mdict(Mdict&&) noexcept = default;
Mdict& Mdict::operator=(Mdict&&) noexcept = default;

std::unique_ptr<Mdict> Mdict::open(const std::filesystem::path& path, std::string* error) {
    try {
        auto impl = std::make_unique<Impl>(path);
        impl->parse();
        return std::unique_ptr<Mdict>(new Mdict(std::move(impl)));
    } catch (const std::exception& exception) {
        if (error) *error = exception.what();
        return nullptr;
    }
}

const Metadata& Mdict::metadata() const noexcept {
    return impl_->metadata;
}

std::int64_t Mdict::lookup(
    std::span<const std::uint8_t> encoded_keyword,
    const std::string& utf8_keyword,
    bool strict,
    std::string* error) const {
    try {
        std::scoped_lock lock(impl_->mutex);
        if (impl_->key_blocks.empty()) return -1;
        std::size_t block_index = impl_->key_blocks.size();
        for (std::size_t index = 0; index < impl_->key_blocks.size(); ++index) {
            if (impl_->compare_key(
                    impl_->key_blocks[index].last,
                    encoded_keyword,
                    utf8_keyword,
                    true) >= 0) {
                block_index = index;
                break;
            }
        }
        if (block_index == impl_->key_blocks.size() ||
            impl_->compare_key(
                impl_->key_blocks.front().first,
                encoded_keyword,
                utf8_keyword,
                true) > 0) {
            return -1;
        }
        const auto& entries = impl_->key_block(block_index);
        std::size_t low = 0;
        std::size_t high = entries.size();
        while (low < high) {
            const auto middle = low + (high - low) / 2U;
            if (impl_->compare_key(entries[middle].key, encoded_keyword, utf8_keyword, true) < 0) {
                low = middle + 1U;
            } else {
                high = middle;
            }
        }
        if (low >= entries.size()) return -1;
        if (strict && impl_->compare_key(entries[low].key, encoded_keyword, utf8_keyword, true) != 0) return -1;
        return static_cast<std::int64_t>(impl_->key_blocks[block_index].entry_offset +
            static_cast<std::uint64_t>(low));
    } catch (const std::exception& exception) {
        if (error) *error = exception.what();
        return -1;
    }
}

bool Mdict::key_bytes_at(
    std::uint64_t position,
    std::vector<std::uint8_t>& bytes,
    std::string* error) const {
    try {
        std::scoped_lock lock(impl_->mutex);
        const auto [block_index, local] = impl_->locate_entry(position);
        bytes = impl_->key_block(block_index).at(local).key;
        return true;
    } catch (const std::exception& exception) {
        if (error) *error = exception.what();
        return false;
    }
}

bool Mdict::record_at(
    std::uint64_t position,
    std::vector<std::uint8_t>& bytes,
    std::string* error) const {
    try {
        std::scoped_lock lock(impl_->mutex);
        const auto [block_index, local] = impl_->locate_entry(position);
        const auto& entries = impl_->key_block(block_index);
        const auto start = entries.at(local).record_offset;
        std::uint64_t end = impl_->total_record_bytes;
        if (local + 1U < entries.size()) {
            end = entries[local + 1U].record_offset;
        } else if (block_index + 1U < impl_->key_blocks.size()) {
            const auto& next = impl_->key_block(block_index + 1U);
            if (!next.empty()) end = next.front().record_offset;
        }
        if (end < start || end > impl_->total_record_bytes) fail("Dictionary record range is invalid");
        bytes.clear();
        bytes.reserve(checked_size(end - start, "Dictionary record"));
        for (std::size_t index = 0; index < impl_->record_blocks.size(); ++index) {
            const auto& block = impl_->record_blocks[index];
            const auto block_end = checked_add(block.decompressed_offset, block.decompressed_size);
            if (block_end <= start) continue;
            if (block.decompressed_offset >= end) break;
            const auto& decoded = impl_->record_block(index);
            const auto slice_start = static_cast<std::size_t>(
                std::max(start, block.decompressed_offset) - block.decompressed_offset);
            const auto slice_end = static_cast<std::size_t>(
                std::min(end, block_end) - block.decompressed_offset);
            bytes.insert(bytes.end(), decoded.begin() + static_cast<std::ptrdiff_t>(slice_start),
                decoded.begin() + static_cast<std::ptrdiff_t>(slice_end));
        }
        if (!impl_->resource_archive && bytes.size() >= kRecordDelimiter.size() &&
            std::equal(kRecordDelimiter.rbegin(), kRecordDelimiter.rend(), bytes.rbegin())) {
            bytes.resize(bytes.size() - kRecordDelimiter.size());
        }
        return true;
    } catch (const std::exception& exception) {
        if (error) *error = exception.what();
        return false;
    }
}

}  // namespace dictionary::core
