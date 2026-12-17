#pragma once

#include "book/core/epub_media_overlay.h"
#include "book/core/html_reading.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string_view>
#include <vector>

namespace bookcore::epub {

// Bind SMIL text targets to the reading order of one rendered resource.
// Supply its decoded book-root path. The immutable Scene must outlive this
// index and have a reading order. The overlay and path are only used during
// construction. Build a fresh index for each reflow or projected window.
class OverlayTextIndex final {
public:
    OverlayTextIndex(const MediaOverlay& overlay, std::string_view document_href,
                     const html::Scene& scene);
    ~OverlayTextIndex();

    // Cue numbers are zero-based. A bad index throws std::out_of_range.
    // Reading nodes are one-based. An empty fragment selects the document
    // root. Missing IDs and cues in other documents have no match.
    [[nodiscard]] std::optional<std::uint32_t> node(std::size_t cue) const;

    // Number of semantic nodes in the target subtree, including its root.
    // Bulk exporters can charge this before expanding a target and reuse
    // the result for cues with the same node. Unmatched targets cost zero.
    [[nodiscard]] std::size_t target_size(std::size_t cue) const;

    // Unmatched targets produce empty results. Source ranges are chapter-wide.
    // Highlights cover the current scene's ink, including images, in scene
    // coordinates. Fixed pages still need the host's placement transform.
    [[nodiscard]] std::vector<html::TextRange> ranges(std::size_t cue) const;
    [[nodiscard]] std::vector<html::TextGeometry> highlights(std::size_t cue) const;

    // Return all matching cues in overlay order, including ancestor targets
    // and repetitions. Positions use half-open source ranges and UTF-8 bytes.
    [[nodiscard]] std::vector<std::size_t> cues_at(html::TextAnchor position) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace bookcore::epub
