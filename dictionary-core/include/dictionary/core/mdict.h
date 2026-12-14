#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace dictionary::core {

struct Metadata {
    std::string title;
    std::string encoding;
    double version = 2.0;
    std::uint64_t word_count = 0;
};

/**
 * Platform-neutral reader for MDX definitions and MDD binary resources.
 *
 * Text transcoding deliberately remains at the platform boundary. Keys and
 * records are exposed as source-encoding bytes; UTF-8 is accepted separately
 * by lookup so UTF-8/UTF-16 dictionaries can still use Unicode ordering while
 * GB dictionaries retain their byte ordering.
 */
class Mdict final {
public:
    static std::unique_ptr<Mdict> open(
        const std::filesystem::path& path,
        std::string* error = nullptr);

    ~Mdict();
    Mdict(Mdict&&) noexcept;
    Mdict& operator=(Mdict&&) noexcept;
    Mdict(const Mdict&) = delete;
    Mdict& operator=(const Mdict&) = delete;

    [[nodiscard]] const Metadata& metadata() const noexcept;

    /** Returns the entry position, or -1 when no suitable entry exists. */
    [[nodiscard]] std::int64_t lookup(
        std::span<const std::uint8_t> encoded_keyword,
        const std::string& utf8_keyword,
        bool strict,
        std::string* error = nullptr) const;

    [[nodiscard]] bool key_bytes_at(
        std::uint64_t position,
        std::vector<std::uint8_t>& bytes,
        std::string* error = nullptr) const;

    [[nodiscard]] bool record_at(
        std::uint64_t position,
        std::vector<std::uint8_t>& bytes,
        std::string* error = nullptr) const;

private:
    struct Impl;
    explicit Mdict(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

}  // namespace dictionary::core
