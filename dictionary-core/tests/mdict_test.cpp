#include "dictionary/core/mdict.h"

#include <lzokay.hpp>
#include <zlib.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <span>
#include <stdexcept>
#include <string>
#include <tuple>
#include <vector>

namespace {

using Bytes = std::vector<std::uint8_t>;

enum class Compression : std::uint8_t { none = 0, lzo = 1, zlib = 2 };

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

void append(Bytes& output, std::span<const std::uint8_t> value) {
    output.insert(output.end(), value.begin(), value.end());
}

void number(Bytes& output, std::uint64_t value, std::size_t width) {
    for (std::size_t index = 0; index < width; ++index) {
        output.push_back(static_cast<std::uint8_t>(value >> ((width - index - 1U) * 8U)));
    }
}

Bytes utf8(const std::string& value) {
    return {value.begin(), value.end()};
}

Bytes definition(const std::string& html) {
    auto output = utf8(html);
    output.insert(output.end(), {0x0d, 0x0a, 0});
    return output;
}

Bytes utf16le(const std::string& value) {
    Bytes output;
    output.reserve(value.size() * 2U);
    for (const unsigned char character : value) {
        output.push_back(character);
        output.push_back(0);
    }
    return output;
}

Bytes compressed_block(const Bytes& content, Compression compression) {
    Bytes payload;
    if (compression == Compression::none) {
        payload = content;
    } else if (compression == Compression::lzo) {
        payload.resize(lzokay::compress_worst_size(content.size()));
        std::size_t size = payload.size();
        require(lzokay::compress(
            content.data(), content.size(), payload.data(), payload.size(), size) ==
            lzokay::EResult::Success, "LZO fixture compression failed");
        payload.resize(size);
    } else {
        uLongf size = compressBound(static_cast<uLong>(content.size()));
        payload.resize(size);
        require(compress2(payload.data(), &size, content.data(), content.size(), Z_BEST_SPEED) == Z_OK,
            "Zlib fixture compression failed");
        payload.resize(size);
    }
    Bytes output{static_cast<std::uint8_t>(compression), 0, 0, 0, 0, 0, 0, 0};
    append(output, payload);
    return output;
}

void write_fixture(
    const std::filesystem::path& path,
    double version,
    Compression compression,
    const std::vector<std::string>& keys,
    const std::vector<Bytes>& records) {
    require(keys.size() == records.size() && !keys.empty(), "Invalid fixture records");
    const auto width = version < 2.0 ? 4U : 8U;
    Bytes output;
    const auto header = utf16le(
        "<Dictionary GeneratedByEngineVersion=\"" + std::to_string(version) +
        "\" Encoding=\"UTF-8\" Title=\"Fixture\"/>");
    number(output, header.size(), 4);
    append(output, header);
    number(output, 0, 4);

    Bytes key_content;
    std::uint64_t record_offset = 0;
    for (std::size_t index = 0; index < keys.size(); ++index) {
        number(key_content, record_offset, width);
        append(key_content, utf8(keys[index]));
        key_content.push_back(0);
        record_offset += records[index].size();
    }
    const auto key_block = compressed_block(key_content, compression);
    Bytes key_info_raw;
    number(key_info_raw, keys.size(), width);
    if (version < 2.0) key_info_raw.push_back(static_cast<std::uint8_t>(keys.front().size()));
    else number(key_info_raw, keys.front().size(), 2);
    append(key_info_raw, utf8(keys.front()));
    if (version >= 2.0) key_info_raw.push_back(0);
    if (version < 2.0) key_info_raw.push_back(static_cast<std::uint8_t>(keys.back().size()));
    else number(key_info_raw, keys.back().size(), 2);
    append(key_info_raw, utf8(keys.back()));
    if (version >= 2.0) key_info_raw.push_back(0);
    number(key_info_raw, key_block.size(), width);
    number(key_info_raw, key_content.size(), width);
    const auto key_info = version < 2.0
        ? key_info_raw
        : compressed_block(key_info_raw, compression);

    number(output, 1, width);
    number(output, keys.size(), width);
    if (version >= 2.0) number(output, key_info_raw.size(), width);
    number(output, key_info.size(), width);
    number(output, key_block.size(), width);
    if (version >= 2.0) number(output, 0, 4);
    append(output, key_info);
    append(output, key_block);

    Bytes record_content;
    for (const auto& record : records) append(record_content, record);
    const auto record_block = compressed_block(record_content, compression);
    number(output, 1, width);
    number(output, records.size(), width);
    number(output, width * 2U, width);
    number(output, record_block.size(), width);
    number(output, record_block.size(), width);
    number(output, record_content.size(), width);
    append(output, record_block);

    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    require(static_cast<bool>(file), "Could not create fixture");
    file.write(reinterpret_cast<const char*>(output.data()), static_cast<std::streamsize>(output.size()));
    require(static_cast<bool>(file), "Could not write fixture");
}

void verify_dictionary(const std::filesystem::path& path) {
    std::string error;
    auto dictionary = dictionary::core::Mdict::open(path, &error);
    require(dictionary != nullptr, error.c_str());
    require(dictionary->metadata().title == "Fixture", "Title mismatch");
    require(dictionary->metadata().word_count == 2, "Word count mismatch");
    const auto apple = utf8("apple");
    require(dictionary->lookup(apple, "apple", true, &error) == 0, "Strict lookup failed");
    require(dictionary->lookup(utf8("missing"), "missing", true, &error) == -1,
        "Missing strict lookup should fail");
    Bytes record;
    require(dictionary->record_at(1, record, &error), error.c_str());
    require(std::string(record.begin(), record.end()) == "<p>yellow</p>", "Record mismatch");
}

}  // namespace

int main() {
    try {
        const auto root = std::filesystem::temp_directory_path();
        const std::vector<std::string> keys{"apple", "banana"};
        const std::vector<Bytes> definitions{
            definition("<p>fruit</p>"),
            definition("<p>yellow</p>"),
        };
        for (const auto [name, version, compression] : {
                 std::tuple{"dictionary-v1.mdx", 1.2, Compression::none},
                 std::tuple{"dictionary-v2-zlib.mdx", 2.0, Compression::zlib},
                 std::tuple{"dictionary-v2-lzo.mdx", 2.0, Compression::lzo}}) {
            const auto path = root / name;
            write_fixture(path, version, compression, keys, definitions);
            verify_dictionary(path);
            std::filesystem::remove(path);
        }

        const auto mdd_path = root / "dictionary-binary.mdd";
        const std::vector<Bytes> binary{{1, 2, 0x0d, 0x0a, 0}, {3, 4}};
        write_fixture(mdd_path, 2.0, Compression::lzo,
            {"\\image.bin", "\\other.bin"}, binary);
        std::string error;
        auto resources = dictionary::core::Mdict::open(mdd_path, &error);
        require(resources != nullptr, error.c_str());
        const auto key = utf8("\\image.bin");
        const auto position = resources->lookup(key, "\\image.bin", true, &error);
        Bytes extracted;
        require(position == 0 && resources->record_at(0, extracted, &error), error.c_str());
        require(extracted == binary.front(), "MDD binary suffix was modified");
        resources.reset();
        std::filesystem::remove(mdd_path);
        std::cout << "dictionary_core_test: all checks passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "dictionary_core_test: " << error.what() << '\n';
        return 1;
    }
}
