#pragma once
#include <deque>

#include "html_page_input.h"
#include "html_page_model.h"
#include "html_fragmentation.h"
#include "html_paint.h"
#include <litehtml/el_text.h>
#include <litehtml/html_tag.h>
#include <litehtml/utf8_strings.h>
#include <algorithm>
#include <cmath>
#include <memory>
#include <stdexcept>
#include <string>
#include <exception>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

namespace bookcore::html::typeset::dom {

using Element = std::shared_ptr<litehtml::element>;
using detail::PageInsets;
using detail::BorderRule;
using detail::InlineImage;
using detail::ImageAlign;

inline FloatSide float_side(litehtml::element_float s) {
    if (s == litehtml::float_left) return FloatSide::Left;
    if (s == litehtml::float_right) return FloatSide::Right;
    return FloatSide::None;
}

inline FloatSide clear_side(litehtml::element_clear s) {
    if (s == litehtml::clear_left) return FloatSide::Left;
    if (s == litehtml::clear_right) return FloatSide::Right;
    if (s == litehtml::clear_both) return FloatSide::Both;
    return FloatSide::None;
}

inline std::uint32_t css_color(litehtml::web_color c) {
    return (std::uint32_t(c.alpha) << 24) | (std::uint32_t(c.red) << 16) |
           (std::uint32_t(c.green) << 8) | c.blue;
}

inline float resolved_length(const litehtml::css_length& length, float basis, float fallback = 0) {
    if (length.is_predefined()) return fallback;
    const auto value = length.calc_percent(basis);
    if (!std::isfinite(value)) throw std::invalid_argument("Invalid CSS dimension");
    return std::max(0.f, value);
}

inline ImageAlign image_align(litehtml::vertical_align align) {
    switch (align) {
    case litehtml::va_baseline: return ImageAlign::Baseline;
    case litehtml::va_middle: return ImageAlign::Middle;
    case litehtml::va_text_top: return ImageAlign::TextTop;
    case litehtml::va_text_bottom: return ImageAlign::TextBottom;
    case litehtml::va_top: return ImageAlign::Top;
    case litehtml::va_bottom: return ImageAlign::Bottom;
    case litehtml::va_super: return ImageAlign::Super;
    case litehtml::va_sub: return ImageAlign::Sub;
    default: return ImageAlign::Unsupported;
    }
}

inline PageInsets resolved_insets(const auto& edges, float width) {
    return {resolved_length(edges.left, width), resolved_length(edges.top, width),
            resolved_length(edges.right, width), resolved_length(edges.bottom, width)};
}

// Every visible border style keeps its width. Solid, dotted, dashed and
// double are painted per style; the 3-D styles are painted solid
// and reported (see note_approximations).
// One border edge. Its physical side shades inset, outset, groove and ridge
// with paint::shade; without one they are painted solid.
inline BorderRule border_rule(const litehtml::css_border& border, detail::RuleSide side = detail::RuleSide::Unknown) {
    using litehtml::border_style;
    if (border.style == litehtml::border_style_hidden) return {0, 0, detail::RuleStyle::Hidden};
    if (border.style == litehtml::border_style_none) return {};
    BorderRule rule;
    rule.size = resolved_length(border.width, 0);
    rule.color = css_color(border.color);
    rule.side = side;
    const bool known = side != detail::RuleSide::Unknown;
    // Right and bottom edges are the light ones of inset and groove.
    bool light = side == detail::RuleSide::Right || side == detail::RuleSide::Bottom;
    switch (border.style) {
    case litehtml::border_style_dotted: rule.style = detail::RuleStyle::Dotted; break;
    case litehtml::border_style_dashed: rule.style = detail::RuleStyle::Dashed; break;
    case litehtml::border_style_double: rule.style = detail::RuleStyle::Double; break;
    case litehtml::border_style_outset: light = !light; [[fallthrough]];
    case litehtml::border_style_inset:
        if (known) rule.color = paint::shade(rule.color, light);
        break;
    case litehtml::border_style_ridge: light = !light; [[fallthrough]];
    case litehtml::border_style_groove:
        if (known) {
            rule.style = detail::RuleStyle::Groove;
            rule.inner = paint::shade(rule.color, !light);
            rule.color = paint::shade(rule.color, light);
        }
        break;
    default: break;
    }
    return rule;
}

// What a link can point to: the id, or the name of an old-style <a name>.
inline std::string target_id(const litehtml::element& e) {
    std::string id = e.get_attr("id", "");
    if (id.empty() && litehtml::_a_ == e.tag()) id = e.get_attr("name", "");
    return id;
}

inline bool has_marker(const std::string& text) {
    int offset = 0;
    while (const auto c = litehtml::read_utf8_char(text, offset)) {
        if (c <= 0x20 || c == 0xad || c == 0xfeff || c == 0x61c ||
            (c >= 0x200b && c <= 0x200f) || (c >= 0x202a && c <= 0x202e) ||
            (c >= 0x2060 && c <= 0x206f) || (c >= 0xfe00 && c <= 0xfe0f)) continue;
        return true;
    }
    return false;
}

struct LinkIndex {
    std::unordered_map<std::uint32_t, LinkInfo>& nodes;
    std::size_t bytes = 0;

    void record(const litehtml::el_text& text, const LinkInfo& link) {
        if (!text.source_node() || text.is_space() || nodes.contains(text.source_node())) return;
        if (link.footnote) {
            std::string value;
            text.get_text(value);
            if (!has_marker(value)) return;
        }
        bytes += link.href.size() + link.id.size();
        if (bytes > 8 * 1024 * 1024 || nodes.size() >= 65536)
            throw std::length_error("Too many link targets");
        nodes.emplace(text.source_node(), link);
    }

    // The key of a box that belongs to the link, never that of a text node.
    std::uint32_t box(LinkInfo link) {
        bytes += link.href.size();
        if (bytes > 8 * 1024 * 1024 || nodes.size() >= 65536)
            throw std::length_error("Too many link targets");
        auto key = 0xc0000000u + static_cast<std::uint32_t>(nodes.size());
        while (nodes.contains(key)) ++key;
        nodes.emplace(key, std::move(link));
        return key;
    }
};

struct Combine {
    int limit = 0; // 0 none, 1 all, 2..4 maximal ASCII digit runs
    const litehtml::element* owner = nullptr;
};

// Elements read as plain content: their text, line breaks, links and images
// in document order. An element that cannot be laid out joins them, and the
// chapter is read again; if that fails too, its parent follows.
struct PlainContent {
    std::unordered_set<const litehtml::element*> elements;
    const litehtml::element* failed = nullptr;
    // Notes laid out where they stand, not at the foot of a page.
    std::unordered_set<const litehtml::element*> notes;
    bool all_notes = false;
    bool places_note(const litehtml::element* note) const { return all_notes || notes.contains(note); }
};
// Names the innermost element being read when an exception leaves it.
class Reading {
public:
    Reading(PlainContent& plain, const litehtml::element* element)
        : plain_(plain), element_(element), exceptions_(std::uncaught_exceptions()) { plain_.failed = nullptr; }
    ~Reading() { if (std::uncaught_exceptions() > exceptions_ && !plain_.failed) plain_.failed = element_; }
    Reading(const Reading&) = delete;
    Reading& operator=(const Reading&) = delete;
private:
    PlainContent& plain_;
    const litehtml::element* element_;
    int exceptions_;
};

struct InlineRuns {
    explicit InlineRuns(PlainContent& content) : plain(content) {}
    PlainContent& plain;
    bool vertical = false;
    bool exact = false;  // an author's canvas: nothing is fitted to the page
    // Boxes whose background image and gradient layers the layout paints, and the
    // warnings for layers it could not resolve.
    std::unordered_set<const litehtml::element*> first_lines, painted_backgrounds, painted_borders, atomic_boxes,
        rounded_boxes, flex_rows, column_boxes, shadowed_boxes, faded_boxes, clipped_boxes;
    std::size_t atomic_cells = 0;
    // Positioned elements whose children are being built, innermost last: the
    // containing blocks of absolute descendants. loose_anchor belongs to a
    // container that turned out to have no in-flow block of its own.
    struct PositionedContainer {
        const litehtml::element* element;
        float width;
        std::uint32_t anchor;
        // An atomic box keeps what is positioned in it.
        std::vector<std::shared_ptr<const typeset::PositionedBox>>* overlays = nullptr;
        float height = -1;
    };
    std::deque<PositionedContainer> positioned_containers;  // references stay valid
    // Boxes in a table's cells that are placed on the page, not in the cell.
    std::vector<typeset::Block>* outside = nullptr;
    std::uint32_t positioned_anchors = 0, loose_anchor = 0;
    // Tables laid out as plain blocks (M3 A): see stacked_table.
    std::unordered_set<const litehtml::element*> stacked_tables;
    std::unordered_map<std::string, std::string> in_place_notes;
    // Notes carried by the reference itself get ids the author did not use.
    std::optional<std::unordered_set<std::string>> author_ids;
    std::size_t carried_notes = 0;
    std::vector<std::string> background_warnings;
    Combine body;
    const litehtml::element* previous_owner = nullptr;
    std::uint32_t previous_node = 0;
    std::size_t previous_span = 0, expanded_bytes = 0;
    std::size_t math_nodes = 0;
    std::unordered_set<std::uint32_t> fallback, hidden_nodes;
    std::unordered_set<std::uint32_t> shown_nodes;  // a first letter shares its node with the text after it
    detail::PrintPageMarkers<std::string> page_markers;
    std::size_t marker_count = 0, marker_bytes = 0;

    // Ids of inline elements (M3 A, F6): anchored at the first painted text
    // that follows, in any story. Never dropped silently.
    detail::PrintPageMarkers<std::string> inline_ids;
    std::size_t inline_id_count = 0, inline_id_bytes = 0;
    std::unordered_map<std::string, std::uint32_t> inline_ends;  // the last text of each
    std::vector<TextNode> generated;
    std::size_t generated_bytes = 0;
    // The last visible, non-whitespace source text collected so far.
    std::uint32_t last_text_node = 0, last_text_end = 0;
    std::size_t visible_texts = 0;

    // Ids still pending when a paragraph ends name its end (no text follows
    // them inside it): anchor them on the paragraph's last source byte.
    void close_ids(std::uint32_t node, std::uint32_t end) {
        if (inline_ids.pending.empty() || !node || !end) return;
        auto [run, fresh] = inline_ids.runs.try_emplace(node, typename decltype(inline_ids)::Run{end - 1, {}});
        auto& keys = run->second.keys;
        keys.insert(keys.end(), std::make_move_iterator(inline_ids.pending.begin()),
                    std::make_move_iterator(inline_ids.pending.end()));
        inline_ids.pending.clear();
    }

    void remember_id(const Element& element) {
        const auto id = target_id(*element);
        if (id.empty()) return;
        inline_id_bytes += id.size();
        if (id.size() > 65536 || ++inline_id_count > 262144 || inline_id_bytes > 16 * 1024 * 1024)
            throw std::length_error("Too many inline ids");
        inline_ids.pending.emplace_back(id);
    }

    void remember_marker(const Element& marker) {
        if (marker->css().get_visibility() != litehtml::visibility_visible) return;
        const auto id = target_id(*marker);
        if (id.empty()) return;
        marker_bytes += id.size();
        if (id.size() > 65536 || ++marker_count > 65536 || marker_bytes > 8 * 1024 * 1024)
            throw std::length_error("Too many page markers");
        page_markers.pending.emplace_back(id);
    }
};

struct MediaContext {
    Platform& platform;
    const std::string& path;
    float width, height;
    LinkIndex& links;
    InlineRuns& runs;
    const Axes& axes;
    bool allow_noteref = true;
    std::string* note_text = nullptr;
    bool multicolumn = false;
    bool main_story = true;
    // A cell or an atomic box: one local stack of lines without floats.
    bool cell = false;
    // The blocks of a float.
    bool floated = false;
    // What the boxes around take of the page's track on either side.
    float lead = 0, trail = 0;
    // The width of the innermost box around that was given one, if not the
    // page's. Whether indents leave enough of it is judged by that.
    std::optional<float> measure{};
    // The link around everything being read, if any.
    const LinkInfo* link = nullptr;
    // The scroll box whose content is being read.
    const litehtml::element* panned = nullptr;
    // Reading a box positioned in an atomic box.
    bool overlay = false;
    // The height of the box around, if it does not depend on its content.
    float definite = -1;
    // The same for pictures. It starts from the page also where the
    // height of boxes does not follow the page.
    float picture_height = -1;

    PageInsets media_insets(const auto& edges, float basis) const {
        const auto m = resolved_insets(edges, basis);
        if (axes.mode == WritingMode::VerticalRl) return {m.top, m.right, m.bottom, m.left};
        if (axes.mode == WritingMode::VerticalLr) return {m.top, m.left, m.bottom, m.right};
        return m;
    }

    InlineImage image(const litehtml::element& e, float basis) const {
        InlineImage out;
        out.hidden = e.css().get_visibility() != litehtml::visibility_visible;
        out.id = e.get_attr("id", "");
        if (!out.hidden) out.shadows = typeset::read_shadows(e), out.shape = typeset::read_picture_shape(e, basis);
        if (link && !out.hidden) {
            out.link_href = link->href;
            out.link_id = link->id;
            out.link_footnote = link->footnote;
        }
        if (detail::inline_svg_info(e, out.path, out.intrinsic)) {
            out.is_svg = true;
        } else {
            // White space around an address does not count (HTML).
            std::string_view src = e.get_attr("src", "");
            while (!src.empty() && whitespace(src.substr(0, 1))) src.remove_prefix(1);
            while (!src.empty() && whitespace(src.substr(src.size() - 1))) src.remove_suffix(1);
            if (src.empty()) throw std::invalid_argument("Missing image source");
            out.path = platform.resolve(std::string(src), path);
            if (out.path.empty()) throw std::invalid_argument("Unresolved image: " + std::string(src.substr(0, 256)));
        }
        if (const auto* tag = dynamic_cast<const litehtml::html_tag*>(&e); tag && !out.is_svg) {
            const auto fit = tag->keyword(litehtml::_id("object-fit"));
            using enum detail::PictureFit;
            out.fit = fit == "contain" ? Contain : fit == "cover" ? Cover : fit == "none" ? None :
                      fit == "scale-down" ? ScaleDown : Fill;
            if (out.fit != Fill) out.intrinsic = platform.image_size(out.path);
        }
        const auto& css = e.css();
        const bool vertical = axes.vertical();
        out.vertical = vertical;
        const auto& border = css.get_borders();
        const bool whole = css.get_box_sizing() == litehtml::box_sizing_border_box;
        const auto frame = [&](const auto& a, const auto& z, const litehtml::css_border& c, const litehtml::css_border& d) {
            return whole ? resolved_length(a, basis) + resolved_length(z, basis) + border_rule(c).size + border_rule(d).size : 0.f;
        };
        const float beside = frame(css.get_padding().left, css.get_padding().right, border.left, border.right);
        const float above = frame(css.get_padding().top, css.get_padding().bottom, border.top, border.bottom);
        const float frame_x = vertical ? above : beside, frame_y = vertical ? beside : above;
        const auto along = [&](const litehtml::css_length& l, float automatic) {
            return l.is_predefined() ? automatic : std::max(0.f, resolved_length(l, basis) - frame_x);
        };
        // A percentage of a height that depends on the picture is no limit.
        const auto across = [&](const litehtml::css_length& l, float automatic) {
            const bool percent = l.units() == litehtml::css_units_percentage;
            if (l.is_predefined() || (percent && !vertical && picture_height < 0)) return automatic;
            return std::max(0.f, resolved_length(l, vertical ? height : picture_height) - frame_y);
        };
        constexpr auto any = std::numeric_limits<float>::infinity();
        const auto& widest = vertical ? css.get_max_height() : css.get_max_width();
        out.width = along(vertical ? css.get_height() : css.get_width(), -1);
        out.height = across(vertical ? css.get_width() : css.get_height(), -1);
        out.min_width = along(vertical ? css.get_min_height() : css.get_min_width(), 0);
        out.min_height = across(vertical ? css.get_min_width() : css.get_min_height(), 0);
        out.max_width = along(widest, any);
        out.max_height = across(vertical ? css.get_max_width() : css.get_max_height(), any);
        // Of a cover that asks for all of both sides only the one across the
        // lines is known, as it is in horizontal text. It keeps its shape.
        const auto percent = [](const litehtml::css_length& l) {
            return !l.is_predefined() && l.units() == litehtml::css_units_percentage;
        };
        if (vertical && picture_height < 0 && percent(css.get_width()) && percent(css.get_height())) out.width = -1;
        out.fits_width = !widest.is_predefined() && widest.units() == litehtml::css_units_percentage;
        const auto& margins = css.get_margins();
        out.margin = media_insets(margins, basis);
        out.auto_left = (vertical ? margins.top : margins.left).is_predefined();
        out.auto_right = (vertical ? margins.bottom : margins.right).is_predefined();
        out.align = image_align(css.get_vertical_align());
        return out;
    }
    bool placed = false;  // the element itself is out of the flow, and has its place
};

struct LogicalBorders {
    const litehtml::css_border *left, *top, *right, *bottom;
};

inline LogicalBorders logical_borders(const litehtml::css_borders& b, WritingMode mode) {
    if (mode == WritingMode::VerticalRl) return {&b.top, &b.right, &b.bottom, &b.left};
    if (mode == WritingMode::VerticalLr) return {&b.top, &b.left, &b.bottom, &b.right};
    return {&b.left, &b.top, &b.right, &b.bottom};
}

std::string keyword(const Element& element, const char* name);
std::string inherited_keyword(Element element, const char* name);
std::string tag_name(const Element& element);
// Paints its shadows as a picture or a box of its own.
bool replaced_inline(const Element& e);
ForcedBreak forced_break(litehtml::css_fragmentation_break rule);
void fragment_style(Block& b, const litehtml::css_properties& css, bool columns);
void take_before(Block& first, Block& parent);
Style style_of(const Element& e, const Style& parent, bool inline_bg = false);
void check_supported(const Element& e, WritingMode mode, bool allow_float = false, bool placed = false);
Combine combination(const Element& element, Combine inherited);
void block_style(Block& b, const Element& child, const Style& style, float width);
// M2a: a table cell or caption with block-level children. The children are
// built by the same story builder as the body and laid out by the shared
// local subtree layout; cells count towards the chapter's cell budget.
bool has_block_children(const Element& element);
void build_cell_children(const Element& element, const Style& style,
                         const MediaContext& media, std::vector<Block>& out, std::size_t& cells);
void skip_reading_text(const Element& e, InlineRuns& runs, int depth = 0);
// One child of a container, as part of a paragraph.
void collect_child(const Element& container, const Style& style, const MediaContext& media, Block& b,
                   litehtml::elements_list::const_iterator child);
using BoxContent = std::function<void(Block&, const MediaContext&)>;
std::shared_ptr<const InlineBlockBox> inline_block_box(const Element& e, const Style& inherited,
                                                       const MediaContext& media, const BoxContent& fill = {});
void collect_inline(const Element& element, const Style& inherited, WritingMode mode,
                    const MediaContext& media, Block& b);
// Background layers, border image, rounding, shadows, outline and opacity.
void decorate_box(typeset::BoxDecoration& box, const Element& element, const MediaContext& media);
Block text_block(const Element& child, const Style& parent, const Axes& axes,
                 const MediaContext& media);

} // namespace bookcore::html::typeset::dom
