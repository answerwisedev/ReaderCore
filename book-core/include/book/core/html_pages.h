#pragma once

#include "book/core/book_core.h"
#include "book/core/html_document.h"
#include "book/core/text_engine.h"
#include "book/core/unicode_range.h"

#include <functional>
#include <optional>
#include <stdexcept>

namespace bookcore::html {

// Content that cannot be laid out as styled. Other invalid_argument
// and length_error exceptions are real errors.
class UnsupportedLayout : public std::invalid_argument {
public:
    explicit UnsupportedLayout(const std::string& reason, std::uint32_t begin = 0, std::uint32_t end = 0)
        : std::invalid_argument(reason), source_begin(begin), source_end(end) {}
    // UTF-8 byte range of the start tag of that element, in the
    // chapter source; {0, 0} when unknown.
    std::uint32_t source_begin = 0;
    std::uint32_t source_end = 0;
    [[nodiscard]] bool located() const { return source_end > source_begin; }
};

// Handles correspond to the font ids returned by Platform during CSS
// resolution. Paint descriptors use the same order as the cascade, including
// unicode-range restrictions.
struct FontCascade {
    std::vector<text::FontFace> faces;
    std::vector<GlyphFont> descriptors;
};
using FontResolver = std::function<FontCascade(std::uint32_t)>;

// M1 font supply (version 1). Three separate states for one font request:
// faces available now, scalars whose fonts the host is still loading, and
// scalars the host has confirmed no font covers. Pending and missing may
// coexist. While any range is pending the layout is provisional; missing
// scalars are drawn with fallback or missing glyphs by the implementation
// the chapter requires. Ranges are sorted, disjoint, at most 256 each.
// Never report supply states by throwing UnsupportedLayout.
struct FontSupply {
    static constexpr std::uint32_t current_version = 1;
    std::uint32_t version = current_version;
    FontCascade fonts;
    std::vector<UnicodeRange> pending;
    std::vector<UnicodeRange> missing;
};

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

struct ColumnOptions {
    // Zero means automatic. A width acts as a preferred minimum. With
    // both set the number of tracks cannot exceed count.
    std::size_t count = 0;
    float width = 0;
    std::optional<float> gap;
    std::optional<ColumnFill> fill;
};

struct ColumnLayout {
    std::size_t count;
    float width, gap;
    ColumnFill fill;
    bool reverse;
};

struct PageOptions {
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
    std::optional<ColumnOptions> columns;
    // Per-cursor shaped token payload budget. Zero disables reuse. Entry
    // count is capped separately. Live paint commands own their glyph data.
    std::size_t shape_cache_bytes = 1024 * 1024;
    // With continuous: one immutable author canvas of exactly width x height
    // (pre-paginated XHTML). Overflowing content never adds a page or grows
    // the scene, and hit regions are cut to the canvas.
    bool fixed_canvas = false;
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
// Content that no page can hold fails explicitly here. reader::layout shows
// it plainly instead.
namespace detail { struct CursorAccess; struct PageSetup; }

class PageCursor {
public:
    PageCursor(const std::string& source, const std::string& path, float width, float height,
               Platform& platform, FontResolver resolve, PageOptions options = {},
               const std::string& reader_styles = {}, const std::string& language = {});
    ~PageCursor();
    PageCursor(PageCursor&&) noexcept;
    PageCursor& operator=(PageCursor&&) noexcept;
    [[nodiscard]] WritingMode writing_mode() const;
    // Width and gap are along the logical inline axis (vertical in vertical text).
    [[nodiscard]] ColumnLayout columns() const;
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
    friend class PageStream;
    friend struct detail::CursorAccess;
    PageCursor(const std::string& source, const std::string& path, float width, float height,
               Platform& platform, FontResolver resolve, PageOptions options,
               const std::string& reader_styles, const std::string& language, const detail::PageSetup& setup);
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
class PageStream {
public:
    explicit PageStream(PageCursor cursor);
    bool next();
    [[nodiscard]] bool done() const { return cursor_.done(); }
    [[nodiscard]] std::size_t pages_emitted() const { return cursor_.pages_emitted(); }
    [[nodiscard]] const Scene& page() const;
    [[nodiscard]] WritingMode writing_mode() const { return cursor_.writing_mode(); }
    [[nodiscard]] ColumnLayout columns() const { return cursor_.columns(); }
private:
    PageCursor cursor_;
};

} // namespace bookcore::html
