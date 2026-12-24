#pragma once

#include "book/core/html_pages.h"
#include "html_page_background.h"
#include "html_page_decoration.h"
#include "html_page_media.h"
#include "html_page_markers.h"
#include "html_text.h"
#include <array>
#include <cctype>
#include <cmath>
#include <optional>
#include <span>
#include <unordered_map>
#include <unordered_set>

namespace litehtml { class element; }

namespace bookcore::html::typeset {

// Content that no page can hold as styled. The dispatcher lays the chapter out
// again with the element at `source` shown plainly. Budgets stay length_errors.
struct Unplaceable : std::length_error {
    using std::length_error::length_error;
    std::uint32_t source = 0;  // start tag of the element, 0 when unknown
};

// Insets may leave no room at all. Content then keeps this width and
// overlaps them, which stays readable; nothing would be otherwise.
inline float usable_width(float width) { return width > 0 && std::isfinite(width) ? width : 16.f; }

// Everything needed after the CSS visitor returns. No DOM nodes, CSS
// property objects, or host render-tree pointers survive in these types.
using detail::FloatSide;
using detail::FigureContent;
// nullopt permits an automatic break. A present Any forces a new page
// and overrides an earlier, more specific side request.
using ForcedBreak = std::optional<FragmentationPageSide>;
enum class Hyphens { None, Manual, Auto };
enum class WhiteSpace { Normal, Pre, PreWrap, PreLine, Nowrap };
enum class Alignment { Left, Right, Center };
enum class RubyAlign { Start, Center, SpaceBetween, SpaceAround };
enum class WordBreak { Normal, BreakAll, KeepAll };
enum class TextJustify { Auto, InterWord, InterCharacter };

inline bool whitespace(std::string_view s) {
    return s.find_first_not_of(" \t\n\r\f") == std::string_view::npos;
}

// Use the original DOM range for every collapsed whitespace cluster. A
// fallback boundary or ligature can then map through the same byte table.
struct CollapsedSource {
    std::string text;
    std::vector<std::uint32_t> offsets;

    CollapsedSource(std::string_view raw, std::uint32_t start) {
        offsets.push_back(start);
        bool previous_space = false;
        for (char c : raw) {
            const bool space = whitespace(std::string_view(&c, 1));
            ++start;
            if (space && previous_space) offsets.back() = start;
            else {
                text.push_back(space ? ' ' : c);
                offsets.push_back(start);
            }
            previous_space = space;
        }
    }
};

enum class TextTransform : std::uint8_t { None, Uppercase, Lowercase, Capitalize };

// The other case of a letter, or the letter itself. Only pairs of the same
// UTF-8 length are known (Latin, Greek and Cyrillic), so that painted text
// keeps the byte offsets of its source.
inline char32_t other_case(char32_t c, bool upper) {
    const auto shifted = [&](char32_t low, char32_t high, char32_t distance) -> char32_t {
        return upper ? c >= low && c <= high ? c - distance : 0 :
                       c >= low - distance && c <= high - distance ? c + distance : 0;
    };
    // Neighbours: the capital comes first, at an even or an odd number.
    const auto paired = [&](char32_t first, char32_t last, unsigned capital) -> char32_t {
        if (c < first || c > last) return 0;
        return (c % 2 == capital) == upper ? c : upper ? c - 1 : c + 1;
    };
    if (c < 128) {
        const auto found = shifted(U'a', U'z', 32);
        return found ? found : c;
    }
    if (c == 0xd7 || c == 0xf7) return c;
    if (upper && c == 0xff) return 0x178;
    if (!upper && c == 0x178) return 0xff;
    if (upper && c == 0x3c2) return 0x3a3;  // final sigma
    for (const auto found : {
             shifted(0xe0, 0xfe, 32), paired(0x100, 0x12f, 0), paired(0x132, 0x137, 0), paired(0x139, 0x148, 1),
             paired(0x14a, 0x177, 0), paired(0x179, 0x17e, 1), paired(0x218, 0x21b, 0), shifted(0x3ac, 0x3ac, 38),
             shifted(0x3ad, 0x3af, 37), shifted(0x3b1, 0x3c1, 32), shifted(0x3c3, 0x3cb, 32),
             shifted(0x3cc, 0x3cc, 64), shifted(0x3cd, 0x3ce, 63), shifted(0x430, 0x44f, 32),
             shifted(0x450, 0x45f, 80), paired(0x460, 0x481, 0), paired(0x48a, 0x4bf, 0), paired(0x4d0, 0x52f, 0)})
        if (found) return found;
    return c;
}

// The scalar at `at` when UTF-8 writes it in one or two bytes, else 0.
inline char32_t short_scalar(std::string_view text, std::size_t at, std::size_t& size) {
    const auto first = static_cast<unsigned char>(text[at]);
    size = 1;
    if (first < 128) return first;
    if ((first & 0xe0) != 0xc0 || at + 1 >= text.size()) return 0;
    size = 2;
    return static_cast<char32_t>((first & 0x1fU) << 6 | (static_cast<unsigned char>(text[at + 1]) & 0x3fU));
}

// Apply text-transform to bytes of one source node. `word_start` says
// whether the byte before `text` is a word boundary (start or whitespace).
inline void apply_text_transform(std::string& text, TextTransform t, bool word_start) {
    if (t == TextTransform::None) return;
    bool first = word_start;
    for (std::size_t at = 0, size = 1; at < text.size(); at += size) {
        const auto c = short_scalar(text, at, size);
        const auto to = t == TextTransform::Uppercase || (t == TextTransform::Capitalize && first) ? other_case(c, true) :
                        t == TextTransform::Lowercase ? other_case(c, false) : c;
        if (to != c && size == 1) text[at] = static_cast<char>(to);
        else if (to != c) {
            text[at] = static_cast<char>(0xc0 | to >> 6);
            text[at + 1] = static_cast<char>(0x80 | (to & 0x3f));
        }
        first = c < 128 && c && std::isspace(static_cast<int>(c));
    }
}

// Borders and padding of the innermost bordered inline box (M3 A), in
// physical sides. The layout paints the edges along the block axis per glyph
// cell, like a text decoration; the inline-start and inline-end edges and
// inline padding are reported as approximations. Shared by pointer, so the
// spans of one element still compare equal.
// An inline box that lets what is behind it through: its parts on one line
// are painted as one group.
struct Fade {
    float opacity = 1;
    std::shared_ptr<const Fade> outer;
};
using FadeRef = std::shared_ptr<const Fade>;

struct InlineFrame {
    detail::BorderRule top, right, bottom, left;
    detail::PageInsets padding;
    // A painted border-image replaces the edges. It and any background
    // image layers are drawn once per line fragment of the box
    // (box-decoration-break: slice), beneath its text. With layers, the
    // background colour is painted there too rather than per cell.
    typeset::BackgroundRef image;
    std::uint32_t background = 0;
    // Horizontal text paints a frame once per line fragment, from its first
    // to its last cell there, around any inner frames (M3 D). Its content
    // area follows from its own font, not from the text inside.
    typeset::RoundedRef rounded;
    std::shared_ptr<const InlineFrame> outer;
    float size = 0, ascent = 0, area = 1, baseline_shift = 0, offset = 0, slide = 0;
    // Margins on the line's axis, outside the border.
    float margin_left = 0, margin_right = 0;
    std::string id;
    TextDecorationsRef around;  // the lines that cross its edges
    bool rtl = false;           // it starts on the right
    std::uint32_t link = 0;     // as of a box
    std::shared_ptr<const struct BoxDecoration> look;  // with an outline
    typeset::ShadowRef shadows, inner_shadows;
    // What is painted depends on the whole box, not only on its part on a line.
    [[nodiscard]] bool spans_lines() const { return image || rounded || shadows || inner_shadows; }
    // The box starts or ends with something other than text (a picture, or
    // nothing at all): an InlineEdge of its own takes that edge's room.
    mutable bool opened = false, closed = false;
    [[nodiscard]] float start_edge() const { return margin_left + left.size + padding.left; }
    [[nodiscard]] float end_edge() const { return margin_right + right.size + padding.right; }
};

// CSS text-shadow layers, front to back as specified (M3 A). A colour of
// zero alpha with `current` set follows the text colour.
struct TextShadowLayer {
    float x = 0, y = 0, blur = 0;
    std::uint32_t color = 0;
    bool current = false;
    bool operator==(const TextShadowLayer&) const = default;
};
using TextShadows = std::shared_ptr<const std::vector<TextShadowLayer>>;

struct Style {
    std::uint32_t font = 0, color = 0;
    float size = 0, leading = 0;
    std::string orientation, language;
    Hyphens hyphens = Hyphens::Manual;
    WhiteSpace white_space = WhiteSpace::Normal;
    bool space_all = false;
    bool hidden = false;
    std::uint32_t background = 0;
    TextDecorationsRef decorations;
    EmphasisRef emphasis;
    float baseline_shift = 0;
    // CSS text-transform, applied to painted text only. The
    // mapping is byte-preserving, so source offsets are unchanged.
    TextTransform transform = TextTransform::None;
    std::shared_ptr<const InlineFrame> frame;
    TextShadows shadows;
    // position:relative on inline boxes (M3 A): a paint-only shift, physical
    // downwards, accumulated from ancestors.
    float offset = 0;
    // Horizontal baseline below the top of the em box, per em: the box is
    // centred on the primary font's ascent and descent, as in CSS 2 10.8.1,
    // so every size and fallback face of a line shares one baseline. Zero
    // when the host gave no metrics.
    float ascent = 0;
    // The primary font's ascent plus descent, per em: the height of an
    // inline box's content area, centred on the em box.
    float area = 1;
    float word_spacing = 0;  // added to every space between words
    float slide = 0;  // position:relative to the right, like offset
    bool fits_faces = false;  // line-height: normal, at least the faces that draw the text
    FadeRef fade;
    // Small capitals: the font of reduced capitals, for faces without their own.
    std::uint32_t small_font = 0;
    bool small_capitals = false;  // capitals are reduced as well
    bool operator==(const Style&) const = default;
};

struct ListMarker {
    // Bullets are drawn from the font size, whatever the font holds.
    enum class Shape : std::uint8_t { None, Disc, Circle, Square };
    std::string text;
    Style style;
    bool outside = true;
    Shape shape = Shape::None;
    // From the item's border edge, beside which it stands, to its text.
    float inset = 0;
    // list-style-image at its natural size, replacing the text (M3 A).
    std::shared_ptr<const detail::InlineImage> image;
    bool rtl = false;  // The label's own letters run from right to left.
};

struct Span {
    std::uint32_t node, begin, end;
    Style style;
    // A complete horizontal-in-vertical cell in a single DOM text node.
    bool combine = false;
    // CSS generated content (::before/::after). It addresses a synthetic
    // node owned by the cursor and paints as nodeless, unselectable text,
    // It never counts as consumed source.
    bool generated = false;
    std::uint32_t link = 0;  // of generated text
};

// A length attribute: a multiple of the em, or of the default value.
struct MathLength {
    float value = 0;
    bool relative = false;
};

// Attributes of presentation MathML. -1 leaves the choice to the operator
// dictionary or to the surrounding formula.
struct MathLook {
    enum class Variant : std::uint8_t {
        Automatic, Normal, Bold, Italic, BoldItalic, Script, BoldScript, Fraktur, DoubleStruck,
        BoldFraktur, SansSerif, BoldSansSerif, SansSerifItalic, SansSerifBoldItalic, Monospace
    };
    enum : std::uint32_t {
        Left = 1, Right = 2, Top = 4, Bottom = 8, Rising = 16, Falling = 32, Across = 64, Down = 128
    };
    // One index of mmultiscripts: columns count outwards from the base.
    struct Script { std::uint16_t column; bool above, before; };

    // Blank space of mspace elements around a member of a row, in pixels.
    float lead = 0, trail = 0;
    std::optional<float> before, after; // lspace, rspace
    std::optional<MathLength> rule;     // linethickness
    std::optional<int> script_level;
    bool script_level_relative = false;
    std::int8_t display = -1, accent = -1, accent_under = -1, movable = -1, stretchy = -1, large = -1;
    std::int8_t align = 0;              // Of a cell: -1 left, 1 right.
    Variant variant = Variant::Automatic;
    std::uint32_t lines = 0;            // Of menclose, and the frame of mtable.
    bool has_base = true;
    std::vector<Script> scripts;
    std::string open, close;
    std::vector<std::string> separators;
    std::vector<MathLength> column_gaps, row_gaps;
    std::vector<bool> column_lines, row_lines;
};

struct MathNode {
    MathRole role = MathRole::Formula;
    Style style;
    std::vector<MathNode> children;
    // Only token nodes carry text. Each span addresses its own original
    // DOM text node, never a flattened formula or an alternate encoding.
    std::vector<Span> spans;
    std::string id;
    bool display = false;
    std::string alt_text;
    MathLook look;

    void each_span(const auto& fn) const {
        for (const auto& span : spans) fn(span);
        for (const auto& child : children) child.each_span(fn);
    }
};

struct InlineBlockBox;
struct PositionedBox;

// An edge of an inline box where its content has no text to carry it.
struct InlineEdge {
    Style style;
    bool opens = false, closes = false;
};

struct Source {
    std::vector<Span> base, annotation;
    std::vector<Span> first_line;  // base as styled on the first line, if other
    bool ruby = false, newline = false;
    std::string_view control;
    std::shared_ptr<const detail::InlineImage> image;
    bool ruby_under = false, ruby_overhang = true;
    RubyAlign ruby_align = RubyAlign::SpaceAround, annotation_align = RubyAlign::SpaceAround;
    std::shared_ptr<const MathNode> math;
    // An atomic inline-block (M3 A).
    std::shared_ptr<const InlineBlockBox> inline_block;
    std::shared_ptr<const InlineEdge> edge;
    FadeRef fade;  // around anything but text
    std::shared_ptr<const InlineFrame> frame;  // the same
    // More text can join it.
    [[nodiscard]] bool plain_text() const {
        return !ruby && !newline && control.empty() && !image && !math && !inline_block && !edge;
    }
};

struct Table;

// Ancestor decoration in track coordinates. Each fragment contributes
// only its own vertical span, including the gap from the preceding sibling.
// What a box paints behind, around and over its content.
struct BoxDecoration {
    std::uint32_t background = 0;
    typeset::BackgroundRef bg_image;  // image and gradient layers, border image
    typeset::RoundedRef rounded;
    typeset::ShadowRef shadows, inner_shadows;
    float opacity = 1;
    bool clips = false;  // overflow other than visible: cut to the padding box
    bool trims = false;  // the same, unless that would hide text
    typeset::RoundedRef ground;  // where the background color ends, if not at the border's edge
    detail::BorderRule outline;
    typeset::RoundedRef outline_shape;  // with rounded corners
    float outline_offset = 0;
    std::uint32_t link = 0;  // all of the box leads there (a key of Model::links)
    [[nodiscard]] bool paints() const {
        return link || (background >> 24) || bg_image || shadows || inner_shadows || opacity < 1 || clips || trims || outline.size > 0;
    }
};
struct BoxRules {
    detail::BorderRule top, right, bottom, left;
    [[nodiscard]] bool any() const { return top.size > 0 || right.size > 0 || bottom.size > 0 || left.size > 0; }
};
// The level of a block's own box, inside all its enclosures.
inline constexpr int own_level = -1;

struct Enclosure : BoxDecoration {
    detail::InlineInsets margins;
    detail::BorderRule left, right, top, bottom;
    float opening = 0, closing = 0;
    float shift_x = 0, shift_y = 0;  // relative position
    bool first = false, last = false;
    std::uint32_t box = 0;  // the same for every block of one box
    std::string id;
};

// A box that stands beside floats instead of behind them (CSS 2 9.5):
// one that clips its overflow. Lengths are those of its border box.
struct BesideFloats {
    detail::InlineInsets margins;  // within its parent, as it stands without floats
    float start = 0, end = 0;      // the author's margins
    bool auto_start = false, auto_end = false, sized = false;
    float width = 0, least = 0, most = 0, height = 0;
};

// Adjoining block margins. The largest positive and the most negative one
// count, so they are kept apart until the block is placed.
struct Margin {
    float positive = 0, negative = 0;
    Margin() = default;
    explicit Margin(float size) : positive(std::max(0.f, size)), negative(std::min(0.f, size)) {}
    Margin& operator=(float size) { return *this = Margin(size); }
    operator float() const { return positive + negative; }
    Margin& operator+=(float size) { return *this = Margin(positive + negative + size); }
    void join(const Margin& other) {
        positive = std::max(positive, other.positive);
        negative = std::min(negative, other.negative);
    }
    friend Margin joined(Margin a, const Margin& b) {
        a.join(b);
        return a;
    }
};

struct Block : BoxDecoration {
    std::vector<Enclosure> enclosures;
    std::size_t ordinal = 0;
    std::uint32_t source = 0;  // where its innermost element starts
    std::string id;
    // Zero-height source targets at this boundary follow the box, even
    // when the whole box is deferred to a later sheet.
    std::vector<std::string> opening_ids;
    // Only the first visible paragraph of an in-place note carries its anchor.
    // The paragraph's own id remains independently addressable.
    std::string footnote_id, footnote_text;
    std::vector<Source> pieces;
    std::optional<ListMarker> marker;
    std::shared_ptr<FigureContent> figure;
    std::shared_ptr<Table> table;
    // A caption takes its place from the table's box, known once it is laid out.
    std::shared_ptr<const Table> caption_of;
    FloatSide clear = FloatSide::None;
    detail::InlineInsets margins, content;
    // In a cell: the width it was read for, and what a box of a fixed width
    // in it asks for, with the insets around it.
    float planned_track = 0, asked_width = 0;
    detail::BorderRule top_rule, bottom_rule, inline_start_rule, inline_end_rule;
    // Physical paint offset of relatively positioned block ancestors and
    // the block itself (M3 B); layout is unchanged.
    float shift_x = 0, shift_y = 0;
    // The outermost such box around this block, its place in the column, how
    // many of the enclosures are inside it, and where floats moved it.
    std::shared_ptr<const BesideFloats> beside;
    detail::InlineInsets beside_box, beside_shift;
    std::size_t beside_level = 0;
    // An absolutely positioned or fixed box (M3 D): out of flow, it takes
    // no space and is painted above the column's content at its end.
    std::shared_ptr<const PositionedBox> positioned;
    // Positioned boxes whose containing block starts or ends with this block.
    // The lead is the decoration of outer boxes between the block's edge and
    // the containing block's.
    // At a closing edge, height is the box's least border-box height, if set,
    // and ceiling the one its content must not exceed; -1 is auto. Enclosures
    // from level on, and the block's own box (own_level), grow with it.
    struct ContainerEdge { std::uint32_t id = 0; float lead = 0, height = 0, ceiling = -1;
                           int level = 0;
                           bool cuts = false;  // the box hides what runs out of it
    };
    std::vector<ContainerEdge> anchor_ids, closing_ids;
    float static_lead = 0;  // positioned: its parents' padding above it
    // A local multi-column container's content (M3 B, M0 case 11): laid
    // out at the column width and balanced, as one atomic unit.
    int columns = 0;
    float column_gap = 0;
    detail::BorderRule column_rule{};
    // Padding or a border keeps the first or last child's margin inside.
    bool column_keep_top = false, column_keep_bottom = false;
    // The cell's vertical padding and borders, outside the columns, and
    // with the openings and closings of the boxes around it (set once
    // per layout), what a fresh page must also hold.
    float column_frame = 0, column_reserve = 0;
    float pad_top = 0, pad_bottom = 0, empty_height = 0;
    bool keeps_margins = false;  // its children's margins stay inside
    float x_height = 0, ascent = 0, descent = 0;
    // hang is the empty space before the lines, which a negative indent may use.
    float indent = 0, hang = 0, leading = 0;
    Margin before, after;
    Alignment align = Alignment::Left;
    bool justify = false, rtl = false;
    // The last line of the paragraph and of text before a forced break.
    std::optional<Alignment> last_align;
    bool justify_last = false;
    bool balance = false;  // lines of about equal length
    LineBreakMode line_break = LineBreakMode::Strict;
    WordBreak word_break = WordBreak::Normal;
    bool breaks_words = false;  // the author allows breaks inside words that do not fit
    TextJustify text_justify = TextJustify::Auto;
    bool avoid_before = false, avoid_after = false, avoid_inside = false;
    ForcedBreak force_before, force_after;
    bool column_before = false, column_after = false;
    bool heading = false;
    std::size_t orphans = 2, widows = 2;
    std::string language;
    std::optional<WritingMode> writing_mode;
    float child_inline_size = -1;
    std::vector<Block> child_blocks;

    // A writing-mode container owns either its own pieces or one level
    // of independent paragraphs. Painting and restart validation agree.
    std::span<const Block> paragraphs() const {
        return child_blocks.empty() ? std::span<const Block>(this, 1)
                                         : std::span<const Block>(child_blocks);
    }
};

// A sized inline-block (M3 A): one atomic inline whose content is laid out
// like a table cell's, at its CSS width or shrink-to-fit, with its own
// padding, borders and backgrounds. Its baseline is its last line's.
// Media painted as placeholder controls: an audio control strip, or
// a video frame with or without its control bar.
enum class InlineMedia : std::uint8_t { None, Audio, Video, VideoControls };

struct InlineBlockBox : BoxDecoration {
    Block content;
    detail::InlineAlign line;
    std::string id;
    float width = -1, height = -1;  // content box; -1 is auto
    float min_width = 0, min_height = 0;
    float max_width = std::numeric_limits<float>::infinity(), max_height = std::numeric_limits<float>::infinity();
    detail::PageInsets padding, margin;
    detail::BorderRule top, right, bottom, left;
    InlineMedia media = InlineMedia::None;
    std::shared_ptr<const MediaRegion> region;  // what the host plays, over the content box
    std::string poster;  // resolved video poster, stretched over the box
    std::shared_ptr<const detail::InlineImage> image;  // an <img> or <svg>
    bool fits = true;  // the picture shrinks to its line and page
    // Absolutely positioned descendants of a positioned box.
    std::vector<std::shared_ptr<const PositionedBox>> overlays;
};

struct PositionedOffset {
    float value = 0;  // px, or percent of the containing block
    bool set = false, percent = false;
};

// Containing block: the page (no positioned ancestor, or fixed), or the
// parent's padding box, whose top is where its first in-flow block starts.
struct PositionedBox {
    InlineBlockBox box;
    bool page = true;
    bool fixed = false;  // position:fixed: stays in view while the page scrolls
    PositionedOffset left, right, top, bottom;
    // The parent's padding box around its content box.
    float pad_left = 0, pad_right = 0, border_top = 0, border_bottom = 0;
    int level = 0;  // z-index; auto is 0
    std::uint32_t container = 0;
};


// The boxes positioned in an atomic box, and in those, innermost last.
template <class F> void for_each_overlay(const InlineBlockBox& box, const F& visit) {
    for (const auto& overlay : box.overlays) {
        visit(overlay->box);
        for_each_overlay(overlay->box, visit);
    }
}

enum class CellAlign { Top, Middle, Bottom, Baseline };

struct TableCell : BoxDecoration {
    Block content;
    std::size_t column = 0, colspan = 1, rowspan = 1;
    float width = -1, height = 0;
    float share = -1;  // the width as a part of the table's
    bool framed_share = false;  // to which its padding and borders are added
    detail::PageInsets padding;
    detail::BorderRule left, right, top, bottom;
    CellAlign align = CellAlign::Top;
    bool fitted = false;  // a flex item that is not stretched to its line
};

struct TableRow {
    std::string id;
    std::vector<TableCell> cells;
    float height = 0;
    std::uint32_t background = 0;
    ForcedBreak force_before, force_after;
    bool column_before = false, column_after = false;
};

// A track of a display:flex row, sized by the flexbox rules (content-box
// lengths; -1 is auto). `space` tracks stand between items and hold nothing.
struct FlexTrack {
    float grow = 0, shrink = 1, basis = -1, least = -1, most = -1;
    float content = -1;  // the most its content can insist on
    bool space = false;
};

struct Table : BoxDecoration {
    std::vector<TableRow> rows;
    std::vector<FlexTrack> flex;  // empty for a table
    std::size_t columns = 0, headers = 0;
    float x = 0, width = 0, spacing_x = 0, spacing_y = 0;
    // Its own border and padding, outside the cells and their spacing. With
    // collapsed borders they are the outer cells' instead.
    BoxRules frame;
    detail::PageInsets padding;
    [[nodiscard]] float frame_left() const { return frame.left.size + padding.left; }
    [[nodiscard]] float frame_right() const { return frame.right.size + padding.right; }
    [[nodiscard]] float frame_top() const { return frame.top.size + padding.top; }
    [[nodiscard]] float frame_bottom() const { return frame.bottom.size + padding.bottom; }
    // All that is not column width.
    [[nodiscard]] double around() const {
        return double(columns + 1) * spacing_x + frame_left() + frame_right();
    }
    bool fixed = false;
    bool rtl = false;
    std::vector<float> widths;
    // An author length in CSS pixels, or -1 for auto and percentages. A
    // nested table is fitted to its cell at layout time.
    float requested_width = -1;
    float requested_fraction = -1;
    float requested_frame = 0;  // to be added to that part
    // Where an automatic width that shrinks to its content sits in the
    // available width: 0 at the start, 0.5 centred by auto margins, 1 at
    // the end (M3 A). Resolved when the table is paginated.
    float align = 0;
    // Its margins on the line, and how far `align` has moved it.
    float margin_start = 0, margin_end = 0, shift = 0;
    // Collapsed borders stand on the line between two columns, but belong to
    // a cell on one side of it. For each column, the half of the border at its
    // start that counts as its own although the column before holds it.
    std::vector<float> shared;
    // The width the table may take before it has to be panned, and that of
    // the box it was planned in.
    float room = 0, planned = 0;
    float height = 0;  // the least height of its border box
    float beside = 0;  // how far floats next to it have moved it
    bool scrolls = false;  // overflow-x: its content does not widen what is around it
    // Percentages of the columns (widths holds their lengths), or -1.
    std::vector<float> shares;
    // Its longest word is the least width of the table.
    std::shared_ptr<const Block> caption;
};

// A line in local coordinates. Notes and table cells share the paragraph
// pipeline and only acquire scene positions when their page is confirmed.
// Targets that have no command of their own to find them by (images, atomic
// boxes, nested tables), in the same local coordinates as the commands.
struct LocalTargets {
    std::vector<std::pair<std::string, Box>> anchors;
    std::vector<LinkRegion> links;
    std::vector<MediaRegion> media;
    std::vector<Box> wholes;  // atomic boxes: a scrolling surface does not stop in them

    void each(const auto& box) {
        for (auto& whole : wholes) box(whole);
        for (auto& a : anchors) box(a.second);
        for (auto& link : links) box(link.bounds);
        for (auto& m : media) box(m.bounds);
    }
    void append(LocalTargets more, float dx, float dy) {
        more.each([&](Box& b) { b.x += dx; b.y += dy; });
        for (auto& a : more.anchors) anchors.push_back(std::move(a));
        for (auto& link : more.links) links.push_back(std::move(link));
        for (auto& m : more.media) media.push_back(std::move(m));
        wholes.insert(wholes.end(), more.wholes.begin(), more.wholes.end());
    }
};
using PublishTargets = std::function<void(const LocalTargets&, float dx, float dy)>;

struct LocalLine : LocalTargets {
    float height = 0;
    // The collapsed margin at the top of the line's block, inside height.
    float lead = 0;
    // Below the top of the line; none in empty space or a caption.
    float baseline = -1;
    std::vector<Command> commands;
};

// Every block of a table cell, in document order, including the cells of
// nested tables. M2a: cells hold either inline content or child blocks.
template <class F> void for_each_cell_block(const Block& content, const F& visit) {
    visit(content);
    for (const auto& child : content.child_blocks) {
        visit(child);
        if (child.table)
            for (const auto& row : child.table->rows)
                for (const auto& cell : row.cells) for_each_cell_block(cell.content, visit);
    }
}

struct Note {
    // Text is the bounded popup preview. Blocks hold the complete source.
    std::string id, text;
    std::vector<Block> blocks;
};

struct LinkInfo {
    // Preserve the decoded author href. The host resolves remote targets.
    std::string href, id;
    bool footnote = false;
    // The reference stands in body text, so its page can hold the note.
    bool in_body = false;
};

struct Axes {
    float width, height;
    WritingMode mode = WritingMode::HorizontalTb;
    float left = 0, right = 0, top = 0, bottom = 0;
    // The body's block-start margin, when no padding or border separates
    // it from the first block's: the two collapse at the chapter start.
    float collapsing_start = 0;
    float collapsing_end = 0;  // the same at the end of a continuous page
    std::size_t columns = 1;
    float column_gap = 0;
    bool reverse_columns = false;
    ColumnFill column_fill = ColumnFill::Balance;
    detail::BorderRule column_rule{};
    std::size_t column = 0;
    bool vertical() const { return mode != WritingMode::HorizontalTb; }
    float full_inline_size() const { return vertical() ? height - top - bottom : width - left - right; }
    float inline_size() const { return (full_inline_size() - (columns - 1) * column_gap) / columns; }
    float offset() const {
        return (reverse_columns ? columns - column - 1 : column) * (inline_size() + column_gap);
    }
    float block_size() const { return vertical() ? width - left - right : height - top - bottom; }
    // Local lines are shaped before their destination column is known.
    // Use the physical origin at the logical start corner of the line.
    Box relative(float u, float v, float advance, float thickness) const {
        if (!vertical()) return {u, v, advance, thickness};
        return {mode == WritingMode::VerticalRl ? -v - thickness : v, u, thickness, advance};
    }
    Box map(float u, float v, float advance, float thickness, float page_top) const {
        u += offset();
        if (!vertical()) return {left + u, page_top + top + v, advance, thickness};
        const auto x = mode == WritingMode::VerticalRl ? width - right - v - thickness : left + v;
        return {x, page_top + top + u, thickness, advance};
    }
};

struct Model {
    Axes axes;
    std::string body_id;
    std::uint32_t background = 0;
    // The root or body background image layers, painted on every page with
    // the chapter's first page as positioning area (M3 A).
    typeset::BackgroundRef background_image;
    std::vector<Block> blocks;
    std::vector<Note> notes;
    std::unordered_map<std::uint32_t, LinkInfo> links;
    detail::PrintPageMarkers<std::string> page_markers;
    // Ids of inline elements, keyed by the text node that follows them.
    detail::PrintPageMarkers<std::string> inline_ids;
    // The source stays in Scene::text_nodes for stable DOM offsets. A
    // restored page must not supply ink for one of these source nodes.
    std::unordered_set<std::uint32_t> hidden_nodes;
    // Synthetic text nodes for generated content; never in Scene::text_nodes.
    std::vector<TextNode> generated;
    // Notes nested in other content, such as endnote list items (M3 A), are
    // laid out in place. Their anchors still carry the note text.
    std::unordered_map<std::string, std::string> in_place_notes;
    // The last text node of each inline element with an id.
    std::unordered_map<std::string, std::uint32_t> inline_ends;
    // Nodes of which only a first letter, or only the rest, can be seen.
    std::unordered_set<std::uint32_t> partly_hidden;
};

// A see-through mark of the box of a link. It moves and is cut with the box.
inline Command link_mark(std::uint32_t link, const Box& box) {
    Command mark{};
    mark.kind = CommandKind::Fill;
    mark.box = box;
    mark.link = link;
    return mark;
}

// Synthetic generated-content node ids never collide with DOM text nodes.
inline constexpr std::uint32_t generated_node_base = 0x80000000u;

inline void translate_command(Command& cmd, float dx, float dy) {
    cmd.box.x += dx;
    cmd.box.y += dy;
    cmd.text_x += dx;
    cmd.text_baseline += dy;
    // Whatever it draws, a path stands at the place of its box.
    for (std::size_t i = 0; i < cmd.path.size();) {
        const float op = cmd.path[i++];
        if ((op == 0.f || op == 1.f) && i + 1 < cmd.path.size()) {
            cmd.path[i] += dx;
            cmd.path[i + 1] += dy;
            i += 2;
        } else if (op == 2.f && i + 5 < cmd.path.size()) {
            for (int k = 0; k < 6; k += 2) {
                cmd.path[i + k] += dx;
                cmd.path[i + k + 1] += dy;
            }
            i += 6;
        }
    }
}

WritingMode document_writing_mode(const std::shared_ptr<litehtml::element>& root);
Model read_model(const std::shared_ptr<litehtml::element>& root, Scene& scene,
                 Platform& platform, const std::string& path, const PageOptions& options,
                 float width, float height, const detail::PageSetup& setup);

} // namespace bookcore::html::typeset
