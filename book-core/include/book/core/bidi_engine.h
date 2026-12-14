#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string_view>
#include <vector>

namespace bookcore::text {

enum class BaseDirection {
    AutoLeftToRight,
    AutoRightToLeft,
    LeftToRight,
    RightToLeft,
};

struct BidiParagraphInfo {
    std::uint32_t source_begin = 0;
    std::uint32_t source_end = 0;       // Includes the paragraph separator.
    std::uint32_t content_end = 0;      // Excludes CR/LF/paragraph separator.
    std::uint8_t base_level = 0;
};

struct BidiRun {
    std::uint32_t source_begin = 0;
    std::uint32_t source_end = 0;
    std::uint8_t embedding_level = 0;

    [[nodiscard]] bool right_to_left() const noexcept {
        return (embedding_level & 1U) != 0;
    }
};

struct BidiMirror {
    std::uint32_t source_offset = 0;
    char32_t original = 0;
    char32_t mirrored = 0;
};

struct BidiLine {
    std::uint32_t source_begin = 0;
    std::uint32_t source_end = 0;
    std::uint8_t base_level = 0;
    // Visual order, while every range remains an absolute UTF-8 source range.
    std::vector<BidiRun> visual_runs;
    std::vector<BidiMirror> mirrors;
};

struct ScriptRun {
    std::uint32_t source_begin = 0;
    std::uint32_t source_end = 0;
    // ISO 15924 tag packed big-endian, e.g. 'Latn' == 0x4c61746e.
    std::uint32_t script_tag = 0;
};

/** Immutable UTF-8 paragraph/script analysis. Line reordering is requested
 * only after the line breaker has chosen a source range, as required by UAX #9
 * rules L1-L2. No platform string indexes enter this API. */
class BidiAnalysis {
public:
    static BidiAnalysis analyze(std::string_view utf8,
                                BaseDirection base = BaseDirection::AutoLeftToRight);

    [[nodiscard]] std::uint32_t source_size() const noexcept;
    [[nodiscard]] const std::vector<BidiParagraphInfo>& paragraphs() const noexcept;
    [[nodiscard]] const std::vector<ScriptRun>& scripts() const noexcept;
    [[nodiscard]] BidiLine line(std::size_t paragraph_index,
                                std::uint32_t source_begin,
                                std::uint32_t source_end) const;

private:
    struct Impl;
    explicit BidiAnalysis(std::shared_ptr<Impl> impl);
    std::shared_ptr<Impl> impl_;
};

} // namespace bookcore::text
