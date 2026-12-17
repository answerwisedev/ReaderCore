#pragma once

#include "html_flow_input.h"
#include "html_flow_model.h"
#include "html_fragmentation.h"
#include <litehtml/el_text.h>
#include <litehtml/html_tag.h>
#include <litehtml/utf8_strings.h>
#include <algorithm>
#include <cmath>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

namespace bookcore::html::flow::dom {

using Element = std::shared_ptr<litehtml::element>;
using detail::FlowInsets;
using detail::FlowRule;
using detail::FlowImage;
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

inline std::uint32_t flow_color(litehtml::web_color c) {
    return (std::uint32_t(c.alpha) << 24) | (std::uint32_t(c.red) << 16) |
           (std::uint32_t(c.green) << 8) | c.blue;
}

inline float flow_length(const litehtml::css_length& length, float basis, float fallback = 0) {
    if (length.is_predefined()) return fallback;
    const auto value = length.calc_percent(basis);
    if (!std::isfinite(value)) throw std::invalid_argument("Invalid CSS dimension");
    return std::max(0.f, value);
}

inline FlowInsets flow_insets(const auto& edges, float width) {
    return {flow_length(edges.left, width), flow_length(edges.top, width),
            flow_length(edges.right, width), flow_length(edges.bottom, width)};
}

inline FlowRule flow_rule(const litehtml::css_border& border) {
    if (border.style != litehtml::border_style_solid) return {};
    return {flow_length(border.width, 0), flow_color(border.color)};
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
        if (link.footnote && !has_marker(text.painted_text())) return;
        bytes += link.href.size() + link.id.size();
        if (bytes > 8 * 1024 * 1024 || nodes.size() >= 65536)
            throw std::length_error("Too many Flow link targets");
        nodes.emplace(text.source_node(), link);
    }
};

struct Combine {
    int limit = 0; // 0 none, 1 all, 2..4 maximal ASCII digit runs
    const litehtml::element* owner = nullptr;
};

struct InlineRuns {
    bool vertical = false;
    Combine body;
    const litehtml::element* previous_owner = nullptr;
    std::uint32_t previous_node = 0;
    std::size_t previous_span = 0, expanded_bytes = 0;
    std::size_t math_nodes = 0;
    std::unordered_set<std::uint32_t> fallback, hidden_nodes;
    detail::PrintPageMarkers<std::string> page_markers;
    std::size_t marker_count = 0, marker_bytes = 0;

    void remember_marker(const Element& marker) {
        if (marker->css().get_visibility() != litehtml::visibility_visible) return;
        const std::string_view id = marker->get_attr("id", "");
        if (id.empty()) return;
        marker_bytes += id.size();
        if (id.size() > 65536 || ++marker_count > 65536 || marker_bytes > 8 * 1024 * 1024)
            throw std::length_error("Too many Flow page markers");
        page_markers.pending.emplace_back(id);
    }
};

struct FlowMediaContext {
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

    FlowInsets media_insets(const auto& edges, float basis) const {
        const auto m = flow_insets(edges, basis);
        if (axes.mode == WritingMode::VerticalRl) return {m.top, m.right, m.bottom, m.left};
        if (axes.mode == WritingMode::VerticalLr) return {m.top, m.left, m.bottom, m.right};
        return m;
    }

    FlowImage image(const litehtml::element& e, float basis) const {
        if (e.css().get_visibility() != litehtml::visibility_visible)
            throw FlowUnsupported("Flow does not support hidden images");
        FlowImage out;
        out.id = e.get_attr("id", "");
        if (detail::inline_svg_info(e, out.path, out.intrinsic)) {
            out.is_svg = true;
        } else {
            const std::string src = e.get_attr("src", "");
            if (src.empty()) throw std::invalid_argument("Missing image source");
            out.path = platform.resolve(src, path);
            if (out.path.empty()) throw std::invalid_argument("Unresolved image: " + src);
        }
        const auto& css = e.css();
        const bool vertical = axes.vertical();
        out.vertical = vertical;
        out.width = flow_length(vertical ? css.get_height() : css.get_width(), basis, -1);
        out.height = flow_length(vertical ? css.get_width() : css.get_height(), height, -1);
        out.max_width = flow_length(vertical ? css.get_max_height() : css.get_max_width(), basis, -1);
        out.max_height = flow_length(vertical ? css.get_max_width() : css.get_max_height(), height, -1);
        const auto& margins = css.get_margins();
        out.margin = media_insets(margins, basis);
        out.auto_left = (vertical ? margins.top : margins.left).is_predefined();
        out.auto_right = (vertical ? margins.bottom : margins.right).is_predefined();
        switch (css.get_vertical_align()) {
        case litehtml::va_baseline: out.align = ImageAlign::Baseline; break;
        case litehtml::va_middle: out.align = ImageAlign::Middle; break;
        case litehtml::va_text_top: out.align = ImageAlign::TextTop; break;
        case litehtml::va_text_bottom: out.align = ImageAlign::TextBottom; break;
        case litehtml::va_top: out.align = ImageAlign::Top; break;
        case litehtml::va_bottom: out.align = ImageAlign::Bottom; break;
        case litehtml::va_super: out.align = ImageAlign::Super; break;
        case litehtml::va_sub: out.align = ImageAlign::Sub; break;
        default: out.align = ImageAlign::Unsupported; break;
        }
        return out;
    }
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
std::string tag_name(const Element& element);
ForcedBreak forced_break(litehtml::css_fragmentation_break rule);
void fragment_style(Block& b, const litehtml::css_properties& css, bool columns);
void take_before(Block& first, Block& parent);
Style style_of(const Element& e, const Style& parent, bool inline_bg = false);
void check_supported(const Element& e, WritingMode mode, bool allow_float = false);
Combine combination(const Element& element, Combine inherited);
void block_style(Block& b, const Element& child, const Style& style, float width);
void skip_reading_text(const Element& e, InlineRuns& runs, int depth = 0);
void collect_inline(const Element& element, const Style& inherited, WritingMode mode,
                    const FlowMediaContext& media, Block& b);
Block text_block(const Element& child, const Style& parent, const Axes& axes,
                 const FlowMediaContext& media);

} // namespace bookcore::html::flow::dom
