#pragma once

#include <cstdint>
#include <string>
#include <vector>
#include <array>
#include <functional>
#include <memory>
#include <optional>
#include "book/core/unicode_range.h"

namespace bookcore::html {

// Generated scene-local targets for Duokan notes stored in an image's alt.
// Their ElementAnchor contains the note text; no separate source body exists.
inline constexpr const char* inline_footnote_id_prefix = "bookcore-inline-note-";

// Platform-neutral single-file boundary. No OPF, ZIP, Android, pagination or
// injected author/user styles belong here. Resource paths are resolved by the host.
struct Box {
    float x = 0, y = 0, width = 0, height = 0;
    bool operator==(const Box&) const = default;
};
struct Font {
    std::uint32_t id = 0;
    float ascent = 0, descent = 0, x_height = 0, zero_width = 0;
};
struct FontSource {
    std::string value; // Resolved book path, or exact local face name.
    bool local = false;
};
struct FontFace {
    std::string family;
    int weight = 400;
    bool italic = false;
    std::vector<FontSource> sources; // Author order; loaded only if used.
    std::vector<UnicodeRange> unicode_ranges{{0, 0x10ffff}};
};
struct FontFeature {
    std::uint32_t tag = 0;
    std::uint32_t value = 0;
    bool operator==(const FontFeature& other) const {
        return tag == other.tag && value == other.value;
    }
};
// Backend-independent author permissions, not a particular fakery algorithm.
inline constexpr std::uint8_t synthesis_weight = 1, synthesis_italic = 2,
    synthesis_oblique = 4, synthesis_small_caps = 8, synthesis_position = 16,
    synthesis_all = 31;
inline constexpr bool valid_synthesis(unsigned flags) {
    return flags <= synthesis_all && (flags & (synthesis_italic | synthesis_oblique)) != synthesis_italic;
}
struct FontDefinition {
    // [id] is scene-local. A cache loader recreates the platform font from
    // this description and remaps commands to the new process-local id.
    std::uint32_t id = 0;
    std::vector<std::string> families;
    float size = 0;
    int weight = 400;
    bool italic = false;
    int decoration = 0;
    float letter_spacing = 0;
    // Ordered resolved OpenType settings. Duplicate tags are intentional:
    // later CSS resolution stages override earlier high-level properties.
    std::vector<FontFeature> features;
    bool oblique = false;
    float oblique_angle = 0; // CSS degrees; independent of legacy face matching.
    std::uint8_t synthesis = synthesis_all;
};
enum class CommandKind { Text, Fill, Image, Clip, Restore, Ellipse, Svg, FillPath, StrokePath, ClipPath,
                         LinearGradient, RadialGradient, ConicGradient, TextShadow, BoxShadow, ImageSlice,
                         OpacityBegin, OpacityEnd, TextDecoration, TextDecorationShadow };
struct Gradient {
    // Tile-local: linear x0,y0,x1,y1; radial cx,cy,rx,ry; conic cx,cy,angle,0.
    std::array<float, 4> geometry{};
    std::vector<float> offsets; // monotonic, normalized to [0,1]; duplicates are hard stops
    std::vector<std::uint32_t> colors; // straight-alpha sRGB, preprocessed by the core
    bool repeat = false;
};
struct SvgResource { std::string key, source, base; };
struct TextNode {
    std::uint32_t id = 0;
    std::string text; // Decoded DOM Text data in UTF-8.
    std::uint32_t html_source_begin = 0;
    std::uint32_t html_source_end = 0;
};
struct ElementAnchor {
    // Decoded DOM id (or legacy <a name>) and its post-layout document box.
    // Duplicate ids follow browser getElementById behavior: the first wins.
    std::string id;
    Box bounds;
    bool footnote = false;
    std::string footnote_text;
};
struct LinkRegion {
    std::string href; // Exact author href; the publication host resolves it.
    Box bounds;
    bool footnote = false;
	// Zero is ordinary document space; nonzero identifies the authoritative
	// horizontal viewport which owns this link's geometry.
	std::uint32_t scroll_region = 0;
};
enum class MediaKind : std::uint8_t { Audio, Video };
struct MediaSource {
    std::string source;
    std::string media_type;
    bool operator==(const MediaSource&) const = default;
};
struct MediaRegion {
    // Exact author reference. The publication adapter resolves it against the
    // owning spine item and enforces its own local-resource security policy.
    std::string source;
    std::string media_type;
    Box bounds;
    MediaKind kind = MediaKind::Audio;
    bool controls = false;
    bool autoplay = false;
    bool loop = false;
    bool muted = false;
    // Zero is ordinary document space; nonzero identifies the authoritative
    // horizontal viewport which owns this replaced element.
    std::uint32_t scroll_region = 0;
    // Ordered <source> fallbacks after the primary source above. A direct
    // audio/video src is authoritative and therefore has no child fallbacks.
    std::vector<MediaSource> alternative_sources;
    bool operator==(const MediaRegion&) const = default;
};
struct GlyphAxis { std::uint32_t tag = 0; float value = 0; };
struct GlyphFont {
    // A host-resolved font resource. Android currently supplies an absolute
    // system path; EPUB/user fonts will use document-scoped resources next.
    std::string source;
    std::uint32_t collection_index = 0;
    std::uint16_t weight = 400;
    bool italic = false;
    std::vector<GlyphAxis> axes;
};
struct PositionedGlyph {
    std::uint32_t id = 0;
    std::uint32_t source_begin = 0, source_end = 0;
    float x = 0, y = 0;
    float x_advance = 0, y_advance = 0;
};
struct PositionedGlyphRun {
    GlyphFont font;
    std::uint32_t source_begin = 0, source_end = 0;
    // ISO 15924 tag, retained at layout time for script-sensitive decoration.
    // Cached decoration paths already contain the result, so scene replay does
    // not need to serialize this transient field.
    std::uint32_t script_tag = 0;
    bool right_to_left = false;
    std::vector<PositionedGlyph> glyphs;
};
struct ShapedText {
    float font_size = 0;
    float x_advance = 0, y_advance = 0;
    // Portable FreeType/HarfBuzz metrics for the actual faces that painted
    // this text. The max ascent/descent pairs preserve mixed-font line boxes;
    // em_* remain normalized for ruby placement. They are layout-time data
    // and need not be serialized after geometry has been emitted.
    float ascent = 0, descent = 0;
    float em_ascent = 0, em_descent = 0;
    float x_height = 0;
    // Positive CSS-pixel magnitudes from the first face that paints this run.
    // They are layout-time data for `text-decoration-thickness:from-font` and
    // are not serialized into the scene because the resulting stroke already is.
    float underline_position = 0, underline_thickness = 0;
    std::vector<PositionedGlyphRun> runs;
};
struct DecorationInkInterval {
    float left = 0;
    float right = 0;
    std::uint32_t script_tag = 0;
};
// Layout-only CSS paint phases. Cache replay preserves the final command order.
enum class TextPaintOrder : std::uint8_t { Underline, Overline, Text, Emphasis, LineThrough };
// For vertical cells, the host draws upright glyphs at their HarfBuzz
// origins, or rotates a sideways run clockwise around (text_x, text_baseline).
// VerticalCombined is a horizontal run within one vertical em square.
// MathStretch retains the natural width of a taller fallback delimiter.
// For both, scale glyph outlines and origins on the physical x axis about
// (text_x, text_baseline). All boxes are already in physical coordinates.
enum class TextAxis : std::uint8_t {
    Horizontal, VerticalUpright, VerticalSideways, VerticalCombined, MathStretch
};
struct Command {
    CommandKind kind;
	Box box;
	// Normalized source crop for ImageSlice; independent of decoder sampling.
	Box image_source;
    std::uint32_t color = 0;
    std::uint32_t font = 0;
    std::string text;
    // Zero means generated/non-selectable paint (markers, emphasis, pseudo content).
    // Non-zero ranges address UTF-8 bytes in Scene::text_nodes[text_node].text.
    std::uint32_t text_node = 0;
    std::uint32_t source_begin = 0;
    std::uint32_t source_end = 0;
    // Platform-neutral path stream: 0 move(x,y), 1 line(x,y),
    // 2 cubic(cx1,cy1,cx2,cy2,x,y), 3 close. Fills/clips use even-odd.
    std::vector<float> path;
    float stroke_width = 0;
    std::vector<float> dashes;
    bool round_caps = false;
    // Viewport-attached paint keeps its box in viewport coordinates. Hosts
    // translate it by the live scroll offset while preserving element clips.
    bool viewport_fixed = false;
    std::shared_ptr<const Gradient> gradient;
    float blur_radius = 0; // CSS shadow blur: Gaussian standard deviation = radius/2.
    // Layout-only layer rank (back to front). The completed command order is
    // serialized; replay neither merges nor reorders these shadow layers.
    std::uint16_t shadow_layer = 0;
    TextPaintOrder text_paint_order = TextPaintOrder::Text;
    std::uintptr_t decoration_origin = 0; // layout-only decorating-box merge identity
    // Trim the blank leading half of opening punctuation at paint time only.
    // The box remains the logical cell for layout, anchors and selection.
    float text_offset_x = 0;
    // Explicit portable paint origin. Hosts must not reconstruct the baseline
    // from their own font metrics because those metrics may select a different
    // fallback face from the one BookCore shaped.
    float text_x = 0;
    float text_baseline = 0;
    // When present, measurement and painting use this exact shared-core glyph
    // result. [text] remains for accessibility, selection and old-host fallback.
    std::shared_ptr<const ShapedText> shaped_text;
	// Zero means ordinary document paint. Non-zero identifies the innermost
	// independently horizontally scrollable region that owns this command.
	std::uint32_t scroll_region = 0;
	// Non-zero only for paint emitted by litehtml's resolved collapsed-table
	// horizontal edge grid. The y coordinate is the unsnapped layout boundary;
	// the command box/path remains the exact platform-neutral border ink.
	std::uint32_t table_fragment_edge = 0;
	float table_fragment_edge_y = 0;
    TextAxis text_axis = TextAxis::Horizontal;
    // Combined text and math stretches keep unscaled glyph positions and
    // clusters. Other types of text and non-text commands use the identity.
    float text_scale_x = 1;
};
enum class FragmentationRule : std::uint8_t {
	Allow,
	Avoid,
	Force,
	// Describes an interior edge needed to delimit a protected band, but the
	// edge itself can never be selected as a legal page boundary. If the band
	// is taller than a viewport, pagination uses an explicit geometric fallback
	// rather than pretending that this edge is content-safe.
	Prohibit,
};

enum class FragmentationPageSide : std::uint8_t {
	Any,
	Left,
	Right,
	Recto,
	Verso,
};

struct FragmentationBoundary {
	float y = 0;
	FragmentationRule rule = FragmentationRule::Allow;
	// Meaningful only for Force. Any is the ordinary page/always break.
	FragmentationPageSide page_side = FragmentationPageSide::Any;
	bool operator==(const FragmentationBoundary&) const = default;
};

/**
 * One laid-out table that may be continued by a page compositor.
 *
 * Header/footer bands are independently optional and use (0,0) when absent.
 * Geometry remains in continuous document coordinates. Only listed certified
 * boundaries are legal continuation origins; this prevents a forced cut
 * through an oversized row or rowspan from acquiring a synthetic table band.
 */
struct TableFragmentationContext {
	std::uint32_t id = 0;
	float table_left = 0;
	float table_right = 0;
	float table_top = 0;
	float table_bottom = 0;
	float header_top = 0;
	float header_bottom = 0;
	float footer_top = 0;
	float footer_bottom = 0;
	std::vector<float> continuation_boundaries;
	struct Edge {
		float y = 0;
		Box ink;
		bool operator==(const Edge&) const = default;
	};
	std::vector<Edge> edges;
	bool operator==(const TableFragmentationContext&) const = default;
};

struct HorizontalScrollRegion {
	std::uint32_t id = 0;
	std::uint32_t parent = 0;
	Box viewport;
	float content_width = 0;
	bool operator==(const HorizontalScrollRegion& other) const {
		return id == other.id && parent == other.parent &&
			viewport.x == other.viewport.x && viewport.y == other.viewport.y &&
			viewport.width == other.viewport.width && viewport.height == other.viewport.height &&
			content_width == other.content_width;
	}
};

// A confirmed column in a finite page slot. page and column are zero-based
// in reading order, independent of binding and blank physical pages. Bounds
// cover the available track. used measures occupied block extent including
// notes. Command ranges refer to this scene, including for window projections.
struct FlowFragment {
    std::uint32_t page = 0, column = 0;
    std::uint32_t command_begin = 0, command_end = 0;
    Box bounds;
    float used = 0;
    bool vertical = false;
};

// Presentation MathML in document order. Child order determines operand
// roles, independently of the physical placement of indices and radicals.
enum class MathRole : std::uint8_t {
    Formula, Row, Identifier, Number, Operator, Text, Superscript, Subscript,
    SubSup, Fraction, SquareRoot, Root, Matrix, MatrixRow, MatrixCell
};

struct MathBox {
    MathRole role = MathRole::Formula;
    // Preorder, one-based parent within this formula. Only the root has 0.
    std::uint32_t parent = 0;
    // Half-open indices in this scene. Read token commands for UTF-8
    // source anchors. Generated radicals and fraction bars have no source.
    std::uint32_t command_begin = 0, command_end = 0;
    Box bounds;
    float baseline = 0;
    std::string id;
};

struct MathExpression {
    std::string alt_text;
    bool display = false;
    bool math_font = false;
    std::vector<MathBox> nodes;
    // Ratio of the remeasured em to the author's em for a formula that
    // exceeds a fresh column. Already applied to geometry and glyphs.
    float scale = 1;
};

struct ReadingOrder;

struct Scene {
    float width = 0, height = 0;
	// Sorted unique vertical boundaries produced by completed HTML block/line
	// layout. Avoid is a relaxable CSS/widow/orphan constraint; Force is an
	// author-required page boundary; Prohibit only delimits protected content
	// and is never itself selectable. Continuous geometry remains unchanged.
	std::vector<FragmentationBoundary> fragmentation_breaks;
	// Header/footer source bands and legal row continuation origins. These are
	// pagination metadata, not cloned paint commands in the continuous scene.
	std::vector<TableFragmentationContext> table_fragmentation_contexts;
	// Wide tables retain their intrinsic readable width. Hosts clip them to the
	// viewport below and apply a per-region horizontal offset at interaction and
	// replay time; nested regions reference their parent by id.
	std::vector<HorizontalScrollRegion> horizontal_scroll_regions;
    std::vector<FontFace> font_faces;
    std::vector<FontDefinition> fonts;
    std::vector<Command> commands;
    std::vector<std::string> warnings;
    std::vector<SvgResource> svgs;
    std::vector<TextNode> text_nodes;
    std::vector<ElementAnchor> anchors;
    std::vector<LinkRegion> links;
    std::vector<MediaRegion> media_regions;
    // The finite-page typesetter has already put local notes into the
    // display list. Keep their semantic anchors and links for navigation.
    bool footnotes_in_flow = false;
    // Non-empty command ranges in increasing paint order. The page
    // background and separators between columns have no text fragment.
    std::vector<FlowFragment> flow_fragments;
    std::vector<MathExpression> math;
    // When requested, this chapter-wide tree is independent of pagination.
    // A window retains all source nodes and the same tree, with local ink only.
    std::shared_ptr<const ReadingOrder> reading_order;
};

// Observable milestones of one authoritative HTML layout. They describe
// portable semantic work rather than platform thread/UI state. A milestone
// never grants permission to publish an incomplete Scene.
enum class LayoutStage {
    HtmlParsed,
    DomCreated,
    MasterStylesApplied,
    AttributesParsed,
    AuthorStylesParsed,
    AuthorStylesApplied,
    ReaderStylesApplied,
    ComputedValuesResolved,
    FirstLettersPrepared,
    StylesComputed,
    RenderTreeCreated,
    DocumentCreated,
    PreviewDeferredFirstLine,
    PreviewDeferredPositioned,
    PreviewDeferredColumns,
    PreviewDeferredNegativeMargins,
    PreviewDeferredRootBackground,
    PreviewLayoutFrontier,
    LayoutComplete,
    InteractionsComplete,
    PreviewPaintComplete,
    FullPaintComplete,
};
using LayoutStageCallback = std::function<void(LayoutStage)>;

class Platform {
public:
    virtual ~Platform() = default;
    virtual bool wants_reading_order() const { return false; }
    // Hosts may interrupt obsolete work (for example when a reader selects a
    // different spine item). The default keeps command-line and test hosts
    // source-compatible; an interruptible host throws from this hook.
    virtual bool cancellation_requested() const { return false; }
    virtual void check_cancelled() const {}
    // Physical pixels per CSS pixel, not a font scale. Layout stays in CSS px;
    // border-width computation and box painting use the device pixel grid.
    virtual float device_scale() const { return 1; }
    virtual void set_language(const std::string&) {}
    virtual void font_face(const FontFace& face) = 0;
    // letter_spacing is additional CSS px per typographic unit. Hosts must
    // use it consistently for measure/draw, but return unspaced ch/ex metrics.
    // Word-spacing is resolved in BookCore before emitting positioned runs.
    virtual Font font(const std::vector<std::string>& families, float size, int weight,
                      bool italic, int decoration, float letter_spacing,
                      const std::vector<FontFeature>& features) = 0;
    // An adapter may map matching to its installed-face model, but must retain
    // the explicit requested slope for regular faces requiring synthetic ink.
    virtual Font font_with_style(const std::vector<std::string>& families, float size, int weight,
                      bool italic, int decoration, float letter_spacing,
                      const std::vector<FontFeature>& features, bool /*oblique*/, float /*angle*/,
                      std::uint8_t /*synthesis*/ = synthesis_all) {
        return font(families, size, weight, italic, decoration, letter_spacing, features);
    }
    virtual float measure(const std::string& text, std::uint32_t font) = 0;
    // CSS paragraph direction selects the UAX #9 base level. Width-only hosts
    // may keep the default; native glyph hosts override this so measurement,
    // painting and source anchors use one directional shaping result.
    virtual float measure_directional(const std::string& text, std::uint32_t font,
                                       bool /*right_to_left*/) {
        return measure(text, font);
    }
    virtual float measure_contextual_directional(
        const std::string& text, std::uint32_t font, const std::string&,
        const std::string&, bool right_to_left) {
        return measure_directional(text, font, right_to_left);
    }
    virtual float measure_contextual_range_directional(
        const std::string& context, std::uint32_t begin, std::uint32_t end,
        std::uint32_t font, bool right_to_left) {
        if (begin > end || end > context.size()) return 0;
        return measure_contextual_directional(
            context.substr(begin, end - begin), font,
            context.substr(0, begin), context.substr(end), right_to_left);
    }
    // Per-cluster advances shaped in the context of the complete run. The
    // fallback preserves older hosts, but production adapters should keep
    // kerning, ligatures and script-specific punctuation spacing here even
    // when layout exposes individual graphemes as line-break candidates.
    virtual std::vector<float> measure_advances(const std::string&,
                                                const std::vector<std::string>& clusters,
                                                std::uint32_t font) {
        std::vector<float> out;
        out.reserve(clusters.size());
        for (const auto& cluster : clusters) out.push_back(measure(cluster, font));
        return out;
    }
    virtual std::vector<float> measure_advances_directional(
        const std::string& text, const std::vector<std::string>& clusters,
        std::uint32_t font, bool /*right_to_left*/) {
        return measure_advances(text, clusters, font);
    }
    // Actual shaped fallback fonts' normalized em extents about the baseline.
    // Zero means unavailable; the caller can retain conservative line metrics.
    virtual std::array<float,2> text_em(const std::string&, std::uint32_t) { return {}; }
    // Actual shaped fallback fonts' native line extents about the baseline.
    // Unlike text_em these are deliberately not normalized to one em: CSS
    // line-height:normal is font-dependent and must follow the face that drew
    // the glyph, including a CJK fallback selected inside a nominal Latin face.
    virtual std::array<float,2> text_line_metrics(const std::string&, std::uint32_t) { return {}; }
    // Actual font underline metrics for this shaped fragment. A zero thickness
    // means unavailable and lets the portable renderer retain its `auto` rule.
    virtual std::array<float,2> text_decoration_metrics(
        const std::string&, std::uint32_t, bool /*right_to_left*/) { return {}; }
    // Exact glyph-outline intersections for an underline/overline band. The
    // band is baseline-relative and y-down; returned x coordinates are run-relative.
    virtual std::vector<DecorationInkInterval> text_decoration_ink(
        const std::string&, std::uint32_t, const std::string&,
        const std::string&, const std::string&, bool,
        float, float) { return {}; }
    virtual std::vector<DecorationInkInterval> text_decoration_ink_range(
        const std::string& context, std::uint32_t begin, std::uint32_t end,
        std::uint32_t font, const std::string& language, bool right_to_left,
        float band_top, float band_bottom) {
        if (begin > end || end > context.size()) return {};
        return text_decoration_ink(
            context.substr(begin, end - begin), font, language,
            context.substr(0, begin), context.substr(end), right_to_left,
            band_top, band_bottom);
    }
    // Exact union of already-shaped glyph ink in baseline-relative y-down
    // coordinates. It is used for shadow culling only, never for line layout.
    virtual std::optional<Box> text_ink_bounds(const ShapedText&,
                                               std::uint32_t) { return std::nullopt; }
    // Optional exact shaping result. Returning null keeps the legacy platform
    // text path for a font that has not migrated (for example an EPUB face).
    virtual std::shared_ptr<const ShapedText> shape(const std::string&,
                                                    std::uint32_t,
                                                    const std::string&) {
        return {};
    }
    virtual std::shared_ptr<const ShapedText> shape_directional(
        const std::string& text, std::uint32_t font, const std::string& language,
        bool /*right_to_left*/) {
        return shape(text, font, language);
    }
    virtual std::shared_ptr<const ShapedText> shape_contextual_directional(
        const std::string& text, std::uint32_t font, const std::string& language,
        const std::string&, const std::string&, bool right_to_left) {
        return shape_directional(text, font, language, right_to_left);
    }
    virtual std::shared_ptr<const ShapedText> shape_contextual_range_directional(
        const std::string& context, std::uint32_t begin, std::uint32_t end,
        std::uint32_t font, const std::string& language, bool right_to_left) {
        if (begin > end || end > context.size()) return {};
        return shape_contextual_directional(
            context.substr(begin, end - begin), font, language,
            context.substr(0, begin), context.substr(end), right_to_left);
    }
    virtual std::string resolve(const std::string& reference, const std::string& base) = 0;
    virtual std::string read_css(const std::string& path) = 0;
    virtual Box image_size(const std::string& path) = 0;
};

// Input is raw UTF-8 XHTML/HTML, not a flattened text/paragraph representation.
// reader_styles is an optional, separate user-origin stylesheet. An empty value
// keeps raw author rendering; neither the XHTML nor linked CSS is rewritten.
// document_language is the publication-level fallback. A language declared by
// the document root takes precedence; an empty or invalid fallback becomes "und".
Scene layout(const std::string& source, const std::string& source_path,
             float viewport_width, float viewport_height, Platform& platform,
             const std::string& reader_styles = {},
             const std::string& document_language = {});

// Completes authoritative DOM/CSS layout once, paints [preview_top,
// preview_bottom] and publishes it before painting the complete scene. The
// preview is therefore exact author-space geometry, not an HTML prefix or a
// second approximate layout. The document remains alive between both paints.
Scene layout_staged(const std::string& source, const std::string& source_path,
                    float viewport_width, float viewport_height, Platform& platform,
                    float preview_top, float preview_bottom,
                    const std::function<void(const Scene&)>& preview_ready,
                    const std::string& reader_styles = {},
                    const std::string& document_language = {},
                    const LayoutStageCallback& stage_ready = {});
} // namespace bookcore::html
