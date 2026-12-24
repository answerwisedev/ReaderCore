#pragma once

#include "book/core/html_document.h"
#include <cstddef>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <cstdint>
#include <vector>

namespace bookcore::html {

// Stable decoded-DOM position. Offsets are UTF-8 byte boundaries in the
// corresponding Scene::text_nodes entry, never page or paint-string offsets.
struct TextAnchor {
    std::uint32_t node = 0;
    std::uint32_t offset = 0;

    friend bool operator==(const TextAnchor&, const TextAnchor&) = default;
};

struct TextClusterGeometry {
    TextAnchor begin;
    TextAnchor end;
    Box bounds;
    bool right_to_left = false;
    // Zero is the document surface. Non-zero identifies the independently
    // horizontally scrollable region whose coordinate transform owns this
    // cluster.
    std::uint32_t scroll_region = 0;
    bool vertical = false;
    // One-based index into this scene's column_fragments. Zero for unpaged text.
    std::uint32_t column_fragment = 0;
    // A horizontal combination inside vertical prose owns an independent
    // caret axis. One-based local command index, zero for ordinary text.
    std::uint32_t combined_cell = 0;
};

struct TextRange {
    TextAnchor start;
    TextAnchor end;

    friend bool operator==(const TextRange&, const TextRange&) = default;
};

// A durable logical point. The DOM address is a fast hint; prefix/suffix are
// bounded UTF-8 context from the publication text stream and survive text-node
// splitting, merging and renumbering.
struct TextPointSelector {
    TextAnchor hint;
    std::string prefix;
    std::string suffix;

    friend bool operator==(const TextPointSelector&, const TextPointSelector&) = default;
};

// Platform-neutral Web Annotation-style selector for reading positions,
// highlights and notes. [exact] is retained only while it fits the caller's
// bound. Oversized ranges remain recoverable through their two point selectors.
struct TextQuoteSelector {
    TextPointSelector start;
    TextPointSelector end;
    std::string exact;
    bool exact_complete = true;

    friend bool operator==(const TextQuoteSelector&, const TextQuoteSelector&) = default;
};

enum class TextQuoteMatch {
    // The old DOM address is still valid and its quote/context was verified.
    Hint,
    // Exact selected text was found after a DOM address or text-node change.
    Exact,
    // One or both endpoints were recovered from surrounding context.
    Context,
};

struct TextQuoteResolution {
    TextRange range;
    TextQuoteMatch match = TextQuoteMatch::Hint;
};

enum class TextQuoteStatus {
    Resolved,
    NotFound,
    Ambiguous,
};

struct TextQuoteResult {
    TextQuoteStatus status = TextQuoteStatus::NotFound;
    // Present only for Resolved. Keep the original selector on either failure.
    std::optional<TextQuoteResolution> resolution;
};

struct TextHit {
    TextAnchor anchor;
    TextAnchor cluster_begin;
    TextAnchor cluster_end;
    Box caret;
    Box cluster;
    bool right_to_left = false;
    float distance = 0;
    std::uint32_t scroll_region = 0;
    std::uint32_t column_fragment = 0;
};

struct TextGeometry {
    Box bounds;
    std::uint32_t scroll_region = 0;

    bool vertical = false;
    // One-based index into this scene's column_fragments. Zero for unpaged text.
    std::uint32_t column_fragment = 0;
    // Same local owner as TextClusterGeometry::combined_cell.
    std::uint32_t combined_cell = 0;

    friend bool operator==(const TextGeometry&, const TextGeometry&) = default;
};

/**
 * Immutable interaction index over one completed Scene.
 *
 * Glyph/source clusters and their vertical search order are built once. Hit
 * testing and viewport-bounded selection queries inspect only the nearby
 * vertical band rather than rebuilding or scanning the whole chapter. The
 * referenced Scene must outlive the index; a reflow always creates a new one.
 */
class SceneTextIndex final {
public:
    explicit SceneTextIndex(const Scene& scene);
    ~SceneTextIndex();

    SceneTextIndex(const SceneTextIndex&) = delete;
    SceneTextIndex& operator=(const SceneTextIndex&) = delete;
    SceneTextIndex(SceneTextIndex&&) = delete;
    SceneTextIndex& operator=(SceneTextIndex&&) = delete;

    [[nodiscard]] std::optional<TextHit> hit_test(
        float x, float y, float max_distance,
        std::optional<std::uint32_t> scroll_region = std::nullopt) const;
    // Interior source anchors from finer shaping snap to the containing painted
    // cluster's logical edge; the source anchor itself is never rewritten.
    [[nodiscard]] std::optional<TextGeometry> caret_geometry(
        TextAnchor anchor, bool prefer_trailing_edge = false) const;
    [[nodiscard]] std::vector<TextGeometry> selection_geometry(
        TextAnchor start, TextAnchor end,
        float vertical_top = -std::numeric_limits<float>::infinity(),
        float vertical_bottom = std::numeric_limits<float>::infinity()) const;
    [[nodiscard]] std::string selected_text(TextAnchor start, TextAnchor end) const;
    // Bounded, UTF-8-safe text near a semantic position, without exporting a full DOM.
    [[nodiscard]] std::string text_context(TextAnchor anchor, std::size_t maximum_characters = 160) const;
    // Finds non-overlapping text occurrences in decoded-DOM order. ASCII case
    // and HTML whitespace are normalized. Soft hyphens are ignored in the
    // search stream. Results preserve the exact UTF-8 publication ranges.
    [[nodiscard]] std::vector<TextRange> find_text(
        std::string_view query, std::size_t maximum_results = 256) const;
    // Scan without retaining every preceding hit. Occurrences are zero-based.
    [[nodiscard]] std::size_t count_text(std::string_view query) const;
    [[nodiscard]] std::optional<TextRange> text_occurrence(
        std::string_view query, std::size_t occurrence) const;
    [[nodiscard]] std::optional<TextRange> word_range(
        TextAnchor cluster_begin, TextAnchor cluster_end) const;
    [[nodiscard]] std::optional<TextQuoteSelector> capture_selector(
        TextRange range, std::size_t context_bytes = 64,
        std::size_t exact_bytes = 16 * 1024) const;
    [[nodiscard]] std::optional<TextQuoteResolution> resolve_selector(
        const TextQuoteSelector& selector) const;
    // Distinguishes equally plausible matches from a missing target. Reuse
    // this index to share the decoded text and node offsets across a batch.
    [[nodiscard]] TextQuoteResult resolve_selector_detailed(
        const TextQuoteSelector& selector) const;

    [[nodiscard]] std::size_t cluster_count() const noexcept;
    // Disjoint original-text intervals intersecting the clip, in DOM order.
    // Preserve whitespace gaps such as a space consumed by a line break.
    [[nodiscard]] std::vector<TextRange> painted_ranges(Box clip) const;
    // Diagnostic used by performance gates. It reports the vertically local
    // candidates visited by the same bounded search as hit_test().
    [[nodiscard]] std::size_t hit_test_candidate_count(
        float y, float max_distance,
        std::optional<std::uint32_t> scroll_region = std::nullopt) const;

private:
    template<class Emit> void visit_matches(std::string_view query, Emit emit) const;
    struct Impl;
    const Scene& scene_;
    std::unique_ptr<Impl> impl_;
};

/**
 * Immutable index for non-text document interactions.
 *
 * Fragment anchors are addressed by decoded id. Link and media hit testing is
 * partitioned into bounded vertical tiles and exact horizontal scroll-region
 * ownership, so a pointer event never scans every interactive element in a
 * long chapter. Returned values are copies and remain valid independently of
 * the query, while the referenced Scene must still outlive the index itself.
 */
class SceneInteractionIndex final {
public:
    explicit SceneInteractionIndex(const Scene& scene);
    ~SceneInteractionIndex();

    SceneInteractionIndex(const SceneInteractionIndex&) = delete;
    SceneInteractionIndex& operator=(const SceneInteractionIndex&) = delete;
    SceneInteractionIndex(SceneInteractionIndex&&) = delete;
    SceneInteractionIndex& operator=(SceneInteractionIndex&&) = delete;

    [[nodiscard]] std::optional<ElementAnchor> element_anchor(
        std::string_view id) const;
    [[nodiscard]] std::optional<LinkRegion> hit_test_link(
        float x, float y,
        std::optional<std::uint32_t> scroll_region = std::nullopt) const;
    [[nodiscard]] std::optional<MediaRegion> hit_test_media(
        float x, float y,
        std::optional<std::uint32_t> scroll_region = std::nullopt) const;

    [[nodiscard]] std::size_t link_count() const noexcept;
    [[nodiscard]] std::size_t media_count() const noexcept;
    // Diagnostics used by locality gates. Counts include entries in the point's
    // tile and oversized entries, before exact rectangle containment.
    [[nodiscard]] std::size_t link_hit_candidate_count(
        float y, std::optional<std::uint32_t> scroll_region = std::nullopt) const;
    [[nodiscard]] std::size_t media_hit_candidate_count(
        float y, std::optional<std::uint32_t> scroll_region = std::nullopt) const;

private:
    struct Impl;
    const Scene& scene_;
    std::unique_ptr<Impl> impl_;
};

// Produces logical-source clusters in physical scene coordinates. Multiple
// glyphs that represent one grapheme/ligature cluster are coalesced.
[[nodiscard]] std::vector<TextClusterGeometry> text_clusters(const Scene& scene);

// Segments one decoded DOM text node using Unicode UAX #29 word boundaries.
// Ranges address UTF-8 bytes and include punctuation/space segments so every
// selectable cluster has a deterministic containing range.
[[nodiscard]] std::vector<TextRange> word_ranges(
    const Scene& scene, std::uint32_t text_node);

// Batch exporters already holding a node avoid a repeated scene-wide lookup.
// Segmentation and UTF-8 anchor semantics are identical to the scene overload.
[[nodiscard]] std::vector<TextRange> word_ranges(const TextNode& node);

// Expands a glyph/grapheme source range to its containing UAX #29 word range.
// The range must remain inside one decoded DOM Text node.
[[nodiscard]] std::optional<TextRange> word_range(
    const Scene& scene, TextAnchor cluster_begin, TextAnchor cluster_end);

// max_distance is measured in CSS px from the nearest cluster rectangle.
// Infinity permits snapping from any point; a negative value is rejected.
[[nodiscard]] std::optional<TextHit> hit_test_text(
    const Scene& scene, float x, float y, float max_distance);

// Projects a logical DOM range back into merged physical highlight boxes.
// Text-node ids follow parse order and therefore form the cross-node order.
[[nodiscard]] std::vector<Box> selection_boxes(
    const Scene& scene, TextAnchor start, TextAnchor end);

// Captures a bounded portable selector. context_bytes and exact_bytes are
// maxima; stored strings are trimmed only at UTF-8 scalar boundaries.
// Invalid/reversed/non-UTF-8-boundary ranges are rejected.
[[nodiscard]] std::optional<TextQuoteSelector> capture_text_quote(
    const Scene& scene, TextRange range,
    std::size_t context_bytes = 64, std::size_t exact_bytes = 16 * 1024);

// Accepts a DOM hint only after checking the stored quote and both contexts.
// Fallback requires a unique best match. Missing and ambiguous targets both
// yield nullopt, so callers never have to draw an arbitrary occurrence.
[[nodiscard]] std::optional<TextQuoteResolution> resolve_text_quote(
    const Scene& scene, const TextQuoteSelector& selector);

// Use the detailed result to offer manual reattachment on ambiguity.
[[nodiscard]] TextQuoteResult resolve_text_quote_detailed(
    const Scene& scene, const TextQuoteSelector& selector);

// Versioned, bounded transport for database/sync storage and thin native-shell
// bridges. Malformed, oversized or non-UTF-8 payloads are rejected.
[[nodiscard]] std::vector<std::uint8_t> serialize_text_quote_selector(
    const TextQuoteSelector& selector);
[[nodiscard]] std::optional<TextQuoteSelector> deserialize_text_quote_selector(
    std::span<const std::uint8_t> bytes);

} // namespace bookcore::html
