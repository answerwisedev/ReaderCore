#pragma once

#include "book/core/bidi_engine.h"
#include "book/core/text_engine.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace bookcore::text {

struct LineShapeRequest {
    std::size_t paragraph_index = 0;
    std::uint32_t source_begin = 0;
    std::uint32_t source_end = 0;
    float font_size = 16.0F;
    std::string language;
    // Feature ranges use absolute UTF-8 byte offsets in the analyzed source.
    std::vector<Feature> features;
};

struct FontSelectionRun {
    // Absolute UTF-8 range already resolved by the platform/book/user font
    // registry. Runs must be sorted, non-overlapping and cover the shaped line.
    std::uint32_t source_begin = 0;
    std::uint32_t source_end = 0;
    std::uint32_t font_index = 0;
};

struct ShapedItemRun {
    std::uint32_t font_index = 0;
    std::uint32_t source_begin = 0;
    std::uint32_t source_end = 0;
    std::uint32_t script_tag = 0;
    std::uint8_t embedding_level = 0;
    // Glyphs are in paint order inside this run. Unlike FontFace::shape(),
    // their source ranges and source_size refer to the full analyzed source.
    GlyphRun glyphs;

    [[nodiscard]] bool right_to_left() const noexcept {
        return (embedding_level & 1U) != 0;
    }
};

struct ShapedLine {
    std::uint32_t source_begin = 0;
    std::uint32_t source_end = 0;
    std::uint8_t base_level = 0;
    float x_advance = 0;
    float y_advance = 0;
    // Runs are in visual paint order; every source anchor stays logical and
    // absolute, so selection/highlight data never depends on visual order.
    std::vector<ShapedItemRun> visual_runs;
    std::vector<BidiMirror> mirrors;
};

/** Immutable paragraph analysis shared by line breaking and shaping.
 *
 * The source is owned by this object. UAX #9 line reordering is deliberately
 * delayed until shape_line(), after the layout engine has selected a line.
 * A run boundary is the intersection of bidi level, resolved script and a
 * grapheme-safe font fallback choice.
 */
class TextItemizer {
public:
    static TextItemizer analyze(
        std::string_view utf8,
        BaseDirection base = BaseDirection::AutoLeftToRight);

    [[nodiscard]] std::uint32_t source_size() const noexcept;
    [[nodiscard]] const std::vector<BidiParagraphInfo>& paragraphs() const noexcept;
    [[nodiscard]] const std::vector<ScriptRun>& scripts() const noexcept;
    [[nodiscard]] ShapedLine shape_line(
        std::span<const FontFace> cascade,
        const LineShapeRequest& request) const;
    // Uses an authoritative platform/EPUB font match instead of re-running
    // coverage-order fallback. This preserves OEM locale/style fallback while
    // keeping shaping, bidi, scripts and source anchors in BookCore.
    [[nodiscard]] ShapedLine shape_line(
        std::span<const FontFace> fonts,
        std::span<const FontSelectionRun> selections,
        const LineShapeRequest& request) const;

private:
    struct Impl;
    explicit TextItemizer(std::shared_ptr<Impl> impl);
    std::shared_ptr<Impl> impl_;
};

// Some books hide their text behind a font whose letters are drawn as other
// characters (FontFace::has_substituted_cjk). This is the text for analysis
// only, with the class of what the reader sees and every byte offset kept.
// Null when it is the source. Without selections the first font that covers
// a cluster has it.
[[nodiscard]] std::optional<std::string> encoded_text(
    std::string_view source, std::span<const FontFace> fonts,
    std::span<const FontSelectionRun> selections = {}, const std::string& language = {});

} // namespace bookcore::text
