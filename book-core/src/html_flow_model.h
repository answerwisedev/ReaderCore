#pragma once

#include "book/core/html_flow.h"
#include "html_flow_media.h"
#include "html_page_markers.h"
#include "html_text.h"
#include <optional>
#include <span>
#include <unordered_map>
#include <unordered_set>

namespace litehtml { class element; }

namespace bookcore::html::flow {

// Everything needed after the CSS visitor returns. No DOM nodes, CSS
// property objects, or host render-tree pointers survive in these types.
using detail::FloatSide;
using detail::FlowFigure;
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

enum DecorationMask : std::uint8_t {
    DecorationNone = 0,
    DecorationUnderline = 1,
    DecorationOverline = 2,
    DecorationLineThrough = 4,
};

struct Style {
    std::uint32_t font = 0, color = 0;
    float size = 0, leading = 0;
    std::string orientation, language;
    Hyphens hyphens = Hyphens::Manual;
    WhiteSpace white_space = WhiteSpace::Normal;
    bool space_all = false;
    bool hidden = false;
    std::uint32_t background = 0;
    std::uint8_t decoration = DecorationNone;
    std::uint32_t decoration_color = 0;
    float baseline_shift = 0;
    bool operator==(const Style&) const = default;
};

struct ListMarker {
    std::string text;
    Style style;
    bool outside = true;
};

struct Span {
    std::uint32_t node, begin, end;
    Style style;
    // A complete horizontal-in-vertical cell in a single DOM text node.
    bool combine = false;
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

    void each_span(const auto& fn) const {
        for (const auto& span : spans) fn(span);
        for (const auto& child : children) child.each_span(fn);
    }
};

struct Source {
    std::vector<Span> base, annotation;
    bool ruby = false, newline = false;
    std::string_view control;
    std::shared_ptr<const detail::FlowImage> image;
    bool ruby_under = false;
    RubyAlign ruby_align = RubyAlign::SpaceAround, annotation_align = RubyAlign::SpaceAround;
    std::shared_ptr<const MathNode> math;
};

struct Table;

// Ancestor decoration in track coordinates. Each fragment contributes
// only its own vertical span, including the gap from the preceding sibling.
struct Enclosure {
    detail::InlineInsets margins;
    detail::FlowRule left, right, top, bottom;
    std::uint32_t background = 0;
    float opening = 0, closing = 0;
    bool first = false;
    std::string id;
};

struct Block {
    std::vector<Enclosure> enclosures;
    std::size_t ordinal = 0;
    std::string id;
    // Zero-height source targets at this boundary follow the box, even
    // when the whole box is deferred to a later sheet.
    std::vector<std::string> opening_ids;
    // Only the first visible paragraph of an in-place note carries its anchor.
    // The paragraph's own id remains independently addressable.
    std::string footnote_id, footnote_text;
    std::vector<Source> pieces;
    std::optional<ListMarker> marker;
    std::shared_ptr<FlowFigure> figure;
    std::shared_ptr<Table> table;
    FloatSide clear = FloatSide::None;
    detail::InlineInsets margins, content;
    detail::FlowRule top_rule, bottom_rule, inline_start_rule, inline_end_rule;
    std::uint32_t background = 0;
    float pad_top = 0, pad_bottom = 0, empty_height = 0;
    float x_height = 0, ascent = 0, descent = 0;
    float indent = 0, before = 0, after = 0, leading = 0;
    Alignment align = Alignment::Left;
    bool justify = false, rtl = false;
    LineBreakMode line_break = LineBreakMode::Strict;
    WordBreak word_break = WordBreak::Normal;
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

enum class CellAlign { Top, Middle, Bottom };

struct TableCell {
    Block content;
    std::size_t column = 0, colspan = 1, rowspan = 1;
    float width = -1, height = 0;
    detail::FlowInsets padding;
    detail::FlowRule left, right, top, bottom;
    std::uint32_t background = 0;
    CellAlign align = CellAlign::Top;
};

struct TableRow {
    std::string id;
    std::vector<TableCell> cells;
    float height = 0;
    std::uint32_t background = 0;
    ForcedBreak force_before, force_after;
    bool column_before = false, column_after = false;
};

struct Table {
    std::vector<TableRow> rows;
    std::size_t columns = 0, headers = 0;
    float x = 0, width = 0, spacing_x = 0, spacing_y = 0;
    std::uint32_t background = 0;
    bool fixed = false;
    bool rtl = false;
    std::vector<float> widths;
};

// A line in local coordinates. Notes and table cells share the paragraph
// pipeline and only acquire scene positions when their page is confirmed.
struct LocalLine {
    float height = 0;
    std::vector<Command> commands;
};

struct Note {
    // Text is the bounded popup preview. Blocks hold the complete source.
    std::string id, text;
    std::vector<Block> blocks;
};

struct LinkInfo {
    // Preserve the decoded author href. The host resolves remote targets.
    std::string href, id;
    bool footnote = false;
};

struct Axes {
    float width, height;
    WritingMode mode = WritingMode::HorizontalTb;
    float left = 0, right = 0, top = 0, bottom = 0;
    std::size_t columns = 1;
    float column_gap = 0;
    bool reverse_columns = false;
    ColumnFill column_fill = ColumnFill::Balance;
    detail::FlowRule column_rule{};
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
    std::vector<Block> blocks;
    std::vector<Note> notes;
    std::unordered_map<std::uint32_t, LinkInfo> links;
    detail::PrintPageMarkers<std::string> page_markers;
    // The source stays in Scene::text_nodes for stable DOM offsets. A
    // restored page must not supply ink for one of these source nodes.
    std::unordered_set<std::uint32_t> hidden_nodes;
};

inline void translate_flow_command(Command& cmd, float dx, float dy) {
    cmd.box.x += dx;
    cmd.box.y += dy;
    cmd.text_x += dx;
    cmd.text_baseline += dy;
    if (cmd.kind == CommandKind::TextDecoration || cmd.kind == CommandKind::FillPath) {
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
}

Model read_model(const std::shared_ptr<litehtml::element>& root, Scene& scene,
                 Platform& platform, const std::string& path, const FlowOptions& options,
                 float width, float height);

} // namespace bookcore::html::flow
