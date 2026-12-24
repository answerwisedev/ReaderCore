#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace bookcore {

// Logical reading order is independent from the physical coordinate system.
// EPUB spine metadata may request right-to-left page progression (common for
// Japanese books), while writing mode controls the inline/block axes.
enum class PageProgression {
    LeftToRight,
    RightToLeft,
};

enum class WritingMode {
    HorizontalTb,
    VerticalRl,
    VerticalLr,
};

struct BookMetadata {
    std::string title;
    std::string language;
    std::string identifier;
    std::string author;
};

// Resource access is deliberately callback-based: a platform adapter can
// stream a ZIP entry, file range, or remote blob without forcing BookCore to
// know about files, sockets, or a particular archive implementation.
enum class ResourceType {
    Unknown,
    Text,
    StyleSheet,
    Image,
    Font,
    Audio,
    Video,
    Document,
};

struct ResourceId {
    std::string href;
    std::string media_type;

    friend bool operator==(const ResourceId&, const ResourceId&) = default;
};

struct ResourceInfo {
    ResourceId id;
    ResourceType type = ResourceType::Unknown;
    std::uint64_t byte_size = 0;
    bool seekable = false;
};

using ResourceChunk = std::span<const std::uint8_t>;
using ResourceReadCallback = std::function<bool(ResourceChunk)>;

class ResourceProvider {
public:
    virtual ~ResourceProvider() = default;

    [[nodiscard]] virtual std::optional<ResourceInfo> describe(
        std::string_view href) const = 0;

    // Returns false when the resource is unavailable or the callback stops
    // consumption. Implementations must not retain the callback or chunk.
    virtual bool read(std::string_view href,
                      const ResourceReadCallback& callback) = 0;
};

} // namespace bookcore
