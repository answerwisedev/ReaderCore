#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>
#include "book/core/math_metrics.h"
#include "book/core/unicode_range.h"

namespace bookcore::text {

enum class Direction {
    Auto,
    LeftToRight,
    RightToLeft,
    TopToBottom,
};

struct Feature {
    // OpenType tag in big-endian form, for example 'kern' == 0x6b65726e.
    std::uint32_t tag = 0;
    std::uint32_t value = 0;
    std::uint32_t source_begin = 0;
    std::uint32_t source_end = UINT32_MAX;
};

struct Variation {
    // OpenType axis tag in big-endian form, for example 'wght'.
    std::uint32_t tag = 0;
    float value = 0;
};

struct ShapeRequest {
    std::string_view utf8;
    // Optional complete shaping context. utf8 must be the byte-identical slice
    // beginning at context_begin. Glyph anchors returned by FontFace::shape()
    // remain relative to utf8, never to this surrounding context.
    std::string_view context_utf8;
    std::uint32_t context_begin = 0;
    float font_size = 16.0F;
    Direction direction = Direction::Auto;
    // ISO 15924 tag packed big-endian. Zero lets HarfBuzz infer the script;
    // the shared itemizer supplies an explicit value for production runs.
    std::uint32_t script_tag = 0;
    std::string language;
    std::vector<Feature> features;
};

struct FontMetrics {
    // BookCore coordinates grow downwards. Ascent/descent are positive
    // magnitudes; underline_position is positive below the baseline.
    float ascent = 0;
    float descent = 0;
    float line_height = 0;
    float underline_position = 0;
    float underline_thickness = 0;
    // One-em baseline split used by ruby and other inline annotations. These
    // stay normalized to the requested CSS font size even when the native
    // line box is taller. x_height is the actual unhinted `x` ink height when
    // the face supplies it, with a deterministic half-em fallback.
    float em_ascent = 0;
    float em_descent = 0;
    float x_height = 0;
};

struct InkInterval {
    float left = 0;
    float right = 0;
};

/** Exact glyph ink in baseline-relative, y-down coordinates. */
struct InkBounds {
    float left = 0;
    float top = 0;
    float right = 0;
    float bottom = 0;
};

// Backend-provided outline paint geometry, not a platform font-style policy.
// This changes only ink queries, never advances, shaping or source anchors.
struct InkTransform {
    float embolden_em = 0;
    // x' = x + skew_x * y in BookCore's baseline-relative y-down space.
    float skew_x = 0;
};

struct Glyph {
    std::uint32_t id = 0;
    // UTF-8 byte range in the source run. Multiple glyphs can share a range
    // (marks), and one glyph can cover multiple code points (a ligature).
    std::uint32_t source_begin = 0;
    std::uint32_t source_end = 0;
    float x_advance = 0;
    // All positions use BookCore's y-down coordinate space.
    float y_advance = 0;
    float x_offset = 0;
    float y_offset = 0;
};

struct GlyphRun {
    Direction direction = Direction::LeftToRight;
    std::uint32_t source_size = 0;
    float x_advance = 0;
    float y_advance = 0;
    std::vector<Glyph> glyphs;
};

struct FallbackRun {
    // Index in the caller-provided cascade. Runs remain in logical source
    // order; a bidi itemizer determines final visual run order separately.
    std::uint32_t font_index = 0;
    std::uint32_t source_begin = 0;
    std::uint32_t source_end = 0;
    GlyphRun glyphs;
};

struct FallbackShapeResult {
    std::uint32_t source_size = 0;
    std::vector<FallbackRun> runs;
};

// Small capitals of a font that has none of its own are its capitals at this size.
inline constexpr std::uint32_t small_caps_feature = 0x736d6370;  // smcp
inline constexpr std::uint32_t capitals_to_small_caps_feature = 0x63327363;  // c2sc
inline constexpr float small_caps_scale = .7f;

class FontFace {
public:
    FontFace() = default;

    [[nodiscard]] explicit operator bool() const noexcept;
    // Nominal/variation glyph coverage used by the deterministic fallback
    // resolver before shaping a grapheme cluster.
    [[nodiscard]] bool has_glyph(char32_t codepoint,
                                 char32_t variation_selector = 0) const;
    [[nodiscard]] FontFace with_unicode_ranges(std::span<const UnicodeRange> ranges) const;
    // Whole grapheme coverage; no I/O, shaping, or splitting combining sequences.
    [[nodiscard]] bool supports_cluster(std::string_view cluster) const;
    // Conservative glyph-name/cmap evidence for legacy CJK substitution fonts.
    // Original text, glyph ids and byte anchors are never rewritten.
    [[nodiscard]] bool has_substituted_cjk() const noexcept;
    [[nodiscard]] char32_t layout_codepoint(char32_t original) const noexcept;
    // Whether any script of the font substitutes glyphs under this OpenType tag.
    [[nodiscard]] bool has_substitution(std::uint32_t feature) const;
    [[nodiscard]] FontMetrics metrics(float font_size) const;
    // Actual horizontal advance, including for glyphs not in the cmap.
    // This is independent of a mathematical variant's stretch dimension.
    [[nodiscard]] float glyph_advance(std::uint32_t glyph_id, float font_size) const;
    // Read the font's OpenType MATH table at this face's variation settings.
    // A face without the table returns nullopt, an empty construction and
    // zero correction respectively. Layout owns any typographic fallbacks.
    [[nodiscard]] std::optional<MathMetrics> math_metrics(float font_size) const;
    [[nodiscard]] MathStretch math_stretch(std::uint32_t glyph_id, float font_size,
                                          MathAxis axis = MathAxis::Vertical) const;
    [[nodiscard]] float math_italic_correction(std::uint32_t glyph_id, float font_size) const;
    // Horizontal outline intersections with a baseline-relative y-down band.
    // The result can contain several disjoint stems/counters for one glyph.
    [[nodiscard]] std::vector<InkInterval> ink_intervals(
        std::uint32_t glyph_id, float font_size,
        float band_top, float band_bottom, InkTransform transform = {}) const;
    [[nodiscard]] std::optional<InkBounds> ink_bounds(
        std::uint32_t glyph_id, float font_size, InkTransform transform = {}) const;
    [[nodiscard]] GlyphRun shape(const ShapeRequest& request) const;

private:
    struct Impl;
    explicit FontFace(std::shared_ptr<Impl> impl);
    std::shared_ptr<Impl> impl_;
    std::shared_ptr<const std::vector<UnicodeRange>> unicode_ranges_;
    friend class TextEngine;
};

class TextEngine {
public:
    TextEngine();
    ~TextEngine();
    TextEngine(TextEngine&&) noexcept;
    TextEngine& operator=(TextEngine&&) noexcept;
    TextEngine(const TextEngine&) = delete;
    TextEngine& operator=(const TextEngine&) = delete;

    // The bytes are copied so platform mappings/Java arrays may be released
    // immediately. face_index selects one face from TTC/OTC collections.
    [[nodiscard]] FontFace load_font(std::span<const std::uint8_t> bytes,
                                     std::uint32_t face_index = 0,
                                     std::span<const Variation> variations = {}) const;
    // Registry/cache overload: a large TTC is retained once and may back
    // several faces or style instances without another byte copy.
    [[nodiscard]] FontFace load_font(
        std::shared_ptr<const std::vector<std::uint8_t>> bytes,
        std::uint32_t face_index = 0,
        std::span<const Variation> variations = {}) const;

private:
    struct Impl;
    std::shared_ptr<Impl> impl_;
    friend class FontFace;
};

// Resolve one complete grapheme using the same variation-selector and
// last-resort rules as shape_with_fallback, without shaping or changing text.
[[nodiscard]] std::uint32_t font_for_cluster(std::span<const FontFace> cascade,
                                            std::string_view cluster);

// Selects one face for each Unicode 17 extended grapheme cluster, merges
// adjacent clusters that chose the same face, and shapes each merged run.
// The cascade must include its last-resort face as the final entry. Direction
// should be explicit after bidi itemization; Auto is retained for probes.
[[nodiscard]] FallbackShapeResult shape_with_fallback(
    std::span<const FontFace> cascade, const ShapeRequest& request);

// Concatenates whole, unsupported grapheme clusters for lazy resource demand.
[[nodiscard]] std::string uncovered_clusters(std::span<const FontFace> cascade,
    std::string_view utf8, const std::string& language = {});

} // namespace bookcore::text
