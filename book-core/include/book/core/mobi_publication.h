#pragma once

#if defined(BOOKCORE_ENABLE_MOBI) && !BOOKCORE_ENABLE_MOBI
#error "MOBI extraction is disabled. Guard this include and its callers with #if BOOKCORE_ENABLE_MOBI."
#else

#include <cstddef>
#include <cstdint>
#include <string>

namespace bookcore::mobi {

enum class ExtractionStatus : std::uint32_t {
    Success = 0,
    InvalidArgument = 1,
    SourceNotFound = 2,
    TargetAlreadyExists = 3,
    Encrypted = 4,
    Unsupported = 5,
    Corrupt = 6,
    LimitExceeded = 7,
    IoError = 8,
    OutOfMemory = 9,
    InternalError = 10,
};

struct ExtractionLimits {
    std::size_t maximum_parts = 20'000;
    std::uint64_t maximum_part_bytes = 256ULL * 1024ULL * 1024ULL;
    std::uint64_t maximum_total_bytes = 2ULL * 1024ULL * 1024ULL * 1024ULL;
};

struct ExtractionResult {
    ExtractionStatus status = ExtractionStatus::InternalError;
    std::string message;
    std::size_t parts_written = 0;
    std::uint64_t bytes_written = 0;

    [[nodiscard]] bool ok() const { return status == ExtractionStatus::Success; }
};

/**
 * Reconstructs a MOBI/AZW/AZW3 publication directly into BookCore's stable
 * HTML package directory. The target must not already exist. On failure a
 * target created by this call is removed, so callers never observe a partial
 * publication.
 *
 * The generated hrefs intentionally match the historical EPUB conversion
 * (`OEBPS/partNNNNN.*`, `flowNNNNN.*`, `resourceNNNNN.*`). Reader progress and
 * text selectors can therefore keep using the same stable spine/resource IDs
 * without materializing an intermediate EPUB ZIP file.
 */
[[nodiscard]] ExtractionResult extract_publication_directory(
    const std::string& source_path,
    const std::string& target_directory,
    const ExtractionLimits& limits = {});

}  // namespace bookcore::mobi

#endif
