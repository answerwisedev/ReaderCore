#pragma once

#include "book/core/book_core.h"
#include "book/core/html_document.h"
#include "book/core/text_engine.h"

#include <functional>
#include <optional>
#include <stdexcept>

namespace bookcore::html {

// A supported input shape that Flow cannot lay out. Other invalid_argument
// and length_error exceptions must propagate without retrying another engine.
class FlowUnsupported : public std::invalid_argument {
public:
    explicit FlowUnsupported(const std::string& reason, bool horizontal = false)
        : std::invalid_argument(reason), rich_eligible(horizontal) {}
    const bool rich_eligible;
};

// Experimental finite pages for text, illustrations, tables and local notes.
// Handles correspond to the font ids returned by Platform during CSS
// resolution. Paint descriptors use the same order as the cascade, including
// unicode-range restrictions.
struct FlowFonts {
    std::vector<text::FontFace> faces;
    std::vector<GlyphFont> descriptors;
};
using FlowFontResolver = std::function<FlowFonts(std::uint32_t)>;

enum class ParagraphStrategy { Greedy, Optimized };
enum class ParagraphFallback { None, BreakpointLimit, CandidateLimit, NoPath };

struct ParagraphStats {
    std::uint32_t lines = 0, hyphens = 0, candidates = 0;
    ParagraphFallback fallback = ParagraphFallback::None;
};

// Auto fills the available space in source order. Balance distributes
// the final or explicitly terminated page. BalanceAll also distributes
// earlier pages, subject to the same break and continuation constraints.
enum class ColumnFill { Auto, Balance, BalanceAll };

struct FlowColumns {
    // Zero means automatic. A width acts as a preferred minimum. With
    // both set the number of tracks cannot exceed count.
    std::size_t count = 0;
    float width = 0;
    std::optional<float> gap;
    std::optional<ColumnFill> fill;
};

struct FlowColumnLayout {
    std::size_t count;
    float width, gap;
    ColumnFill fill;
    bool reverse;
};

struct FlowOptions {
    // Missing means resolve the document's writing-mode through the cascade.
    std::optional<WritingMode> writing_mode;
    bool continuous = false;
    LayoutStageCallback stage_ready;
    ParagraphStrategy paragraph = ParagraphStrategy::Greedy;
    // Preparation may repeat after a float changes the available width,
    // after cancellation or after restoring a saved cursor.
    // Diagnostics use zero-based block order. Each table contributes its
    // cells in source order. Repeated headers have no new source blocks.
    std::function<void(std::size_t, const ParagraphStats&)> paragraph_ready;
    // Override publisher count and width as a pair. Unspecified gap and
    // fill keep their CSS values. Continuous reading uses a single track.
    std::optional<FlowColumns> columns;
    // Per-cursor shaped token payload budget. Zero disables reuse. Entry
    // count is capped separately. Live paint commands own their glyph data.
    std::size_t shape_cache_bytes = 1024 * 1024;
};

// Parse and resolve styles once. next() appends one confirmed content page,
// or the whole surface in continuous mode. Paged scenes store consecutive
// viewport-height slots. Pass their side requests to PaginationCursor with
// the host's binding and opening side. A blank physical page has no slot,
// commands or source range. Repeated table headings are generated paint
// with text_node zero. Original cell text retains DOM order and UTF-8 ranges.
// A floating figure may be painted on a later page than the prose that
// follows it. Use text-node ranges for source order when selecting or copying.
// Horizontal pages reserve space for local text footnotes. Their first
// fragments have semantic anchors, and all fragments keep their sources.
// In continuous mode notes remain in document order. Use scene.links to
// follow citations or return links, including after checkpoint restore.
// Platform and resources referenced by resolve must outlive this object.
// Unsupported chapter structures fail explicitly. Use layout() for rich HTML.
class FlowCursor {
public:
    FlowCursor(const std::string& source, const std::string& path, float width, float height,
               Platform& platform, FlowFontResolver resolve, FlowOptions options = {},
               const std::string& reader_styles = {}, const std::string& language = {});
    ~FlowCursor();
    FlowCursor(FlowCursor&&) noexcept;
    FlowCursor& operator=(FlowCursor&&) noexcept;
    [[nodiscard]] WritingMode writing_mode() const;
    // Width and gap are along the logical inline axis (vertical in vertical text).
    [[nodiscard]] FlowColumnLayout columns() const;
    [[nodiscard]] const Scene& scene() const;
    [[nodiscard]] bool done() const;
    // Counts confirmed content slots. Use PaginationCursor for physical page counts.
    [[nodiscard]] std::size_t pages_emitted() const;
    // Exceptions including cancellation leave the last confirmed page intact.
    // A retry starts from the same source position.
    bool next();
    // After a confirmed non-final page, persist the scene prefix and the
    // paragraph, float, table and note continuations. Restore into a fresh
    // cursor with the same input. The host key identifies external inputs (CSS,
    // fonts, fallback order, image bytes and intrinsic sizes). Change the key
    // whenever those resources change.
    // Text restoration prepares the interrupted paragraph. A table can also
    // require intrinsic measurements, headers and a connected row group.
    // Pending notes are typeset again to verify their saved line boundaries.
    // This is a local cache, never a portable reading position.
    [[nodiscard]] std::vector<std::uint8_t> checkpoint(std::string_view resource_revision) const;
    void restore(std::span<const std::uint8_t> data, std::string_view resource_revision);
    // Consume this cursor without composing any more pages. The returned
    // scene has only confirmed slots and retains chapter-wide source data.
    // Check done() before moving to distinguish a prefix from a full scene.
    Scene take_prefix() &&;
    Scene finish();
private:
    friend class FlowPageStream;
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Sequential reading with one committed content slot. Construct from a
// fresh paginated cursor. The chapter model, text nodes, reading tree and
// source identities persist. Only the current page owns paint and hit boxes.
// A failed next() preserves the last page. On success, discard all borrowed
// views/indices and query page() again. A slot starts at y=0 with local
// fragment page 0. Its opening boundary carries the requested physical side.
// The host tracks physical parity and inserts any required blank sheets.
class FlowPageStream {
public:
    explicit FlowPageStream(FlowCursor cursor);
    bool next();
    [[nodiscard]] bool done() const { return cursor_.done(); }
    [[nodiscard]] std::size_t pages_emitted() const { return cursor_.pages_emitted(); }
    [[nodiscard]] const Scene& page() const;
    [[nodiscard]] WritingMode writing_mode() const { return cursor_.writing_mode(); }
    [[nodiscard]] FlowColumnLayout columns() const { return cursor_.columns(); }
private:
    FlowCursor cursor_;
};

} // namespace bookcore::html
