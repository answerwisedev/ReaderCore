#include "html_flow_table_dom.h"
#include <litehtml/html_microsyntaxes.h>
#include <litehtml/table.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace bookcore::html::flow::dom {
namespace {

constexpr std::size_t table_columns = 256, table_rows = 4096, table_cells = 65536;

bool skip_table_child(const Element& e) {
    if (const auto text = std::dynamic_pointer_cast<litehtml::el_text>(e)) {
        std::string value;
        text->get_text(value);
        if (!whitespace(value)) throw std::invalid_argument("Text outside a table cell");
        return true;
    }
    return e->css().get_display() == litehtml::display_none;
}

void check_table_style(const Element& e, litehtml::style_display expected, WritingMode mode) {
    check_supported(e, mode);
    const auto& css = e->css();
    if (css.get_display() != expected || css.get_visibility() != litehtml::visibility_visible ||
        css.get_opacity() != 1 || !css.get_border_image().source.empty() ||
        !css.get_box_shadows().empty())
        throw FlowUnsupported("Unsupported Flow table display or paint effect");
    for (const auto& image : css.get_bg().m_image)
        if (!image.is_empty()) throw FlowUnsupported("Flow tables require solid backgrounds");
    const auto& borders = css.get_borders();
    for (auto side : {&borders.left, &borders.top, &borders.right, &borders.bottom})
        if (side->style != litehtml::border_style_none && side->style != litehtml::border_style_solid)
            throw FlowUnsupported("Flow tables require solid borders");
}

// Compose the row background over its group, leaving the table background underneath.
std::uint32_t row_color(std::uint32_t row, std::uint32_t group) {
    const auto a = row >> 24, b = group >> 24;
    if (!a) return group;
    if (!b || a == 255) return row;
    const auto total = a * 255 + b * (255 - a);
    const auto channel = [&](unsigned n) {
        return (((row >> n) & 255) * a * 255 + ((group >> n) & 255) * b * (255 - a) +
                total / 2) / total;
    };
    return ((total + 127) / 255 << 24) | (channel(16) << 16) | (channel(8) << 8) | channel(0);
}

void table_text(Block& content, const Element& el, const Style& parent,
                const FlowMediaContext& media, float width) {
    content.id = el->get_attr("id", "");
    const auto style = style_of(el, parent);
    block_style(content, el, style, width);
    content.orphans = std::max(1, el->css().get_orphans());
    content.widows = std::max(1, el->css().get_widows());
    collect_inline(el, style, media.axes.mode, media, content);
    for (const auto& piece : content.pieces)
        if (piece.image) throw FlowUnsupported("Flow table text cannot contain images");
}

float column_width(const Element& column, float width, float fallback, bool vertical) {
    const auto& css = column->css();
    if (css.get_bg().m_color.alpha || css.get_borders().is_visible())
        throw FlowUnsupported("Painted table columns are unsupported");
    const auto& dimension = vertical ? css.get_height() : css.get_width();
    auto value = flow_length(dimension, width, fallback);
    if (!vertical && dimension.is_predefined()) {
        float raw = 0;
        litehtml::html_dimension_type unit;
        if (litehtml::html_parse_nonzero_dimension_value(column->get_attr("width", ""), raw, unit))
            value = unit == litehtml::html_percentage ? width * raw / 100 : raw;
    }
    if (!std::isfinite(value)) throw std::length_error("Invalid table column width");
    return value > 0 ? value : -1;
}

void table_columns_from(Table& table, const Element& group, WritingMode mode) {
    const bool vertical = mode != WritingMode::HorizontalTb;
    const auto append = [&](const Element& column, float fallback) {
        const auto span = static_cast<std::size_t>(
            litehtml::bounded_table_span(column->get_attr("span", "1"), table_columns + 1));
        if (span > table_columns - table.widths.size())
            throw std::length_error("Too many Flow table columns");
        table.widths.insert(table.widths.end(), span, column_width(column, table.width, fallback, vertical));
    };
    if (tag_name(group) == "col") {
        check_table_style(group, litehtml::display_table_column, mode);
        append(group, -1);
        return;
    }
    check_table_style(group, litehtml::display_table_column_group, mode);
    const auto inherited = column_width(group, table.width, -1, vertical);
    const auto initial = table.widths.size();
    for (const auto& column : group->children()) {
        if (skip_table_child(column)) continue;
        if (tag_name(column) != "col") throw std::invalid_argument("Expected a table column");
        check_table_style(column, litehtml::display_table_column, mode);
        append(column, table.fixed ? -1.f : inherited);
    }
    if (initial == table.widths.size()) append(group, -1);
}

void prefer_wider(FlowRule& edge, const litehtml::css_border& candidate) {
    const auto rule = flow_rule(candidate);
    if (rule.size > edge.size) edge = rule;
}

struct EdgeRun {
    std::size_t start, end;
    bool leading; // Comes from the upper or left cell.
    FlowRule* rule;
};

void collapse_edges(std::vector<EdgeRun>& runs) {
    std::sort(runs.begin(), runs.end(), [](const auto& a, const auto& b) {
        return a.start < b.start;
    });
    for (std::size_t i = 0; i < runs.size();) {
        auto end = runs[i].end, j = i;
        std::size_t leading = 0, trailing = 0;
        auto winner = i;
        for (; j < runs.size() && runs[j].start < end; ++j) {
            const auto& run = runs[j];
            end = std::max(end, run.end);
            (run.leading ? leading : trailing) += run.end - run.start;
            const auto& best = runs[winner];
            if (run.rule->size > best.rule->size ||
                (run.rule->size == best.rule->size && run.leading && !best.leading)) winner = j;
        }
        const auto rule = *runs[winner].rule;
        if (rule.size > 0 && leading && trailing) {
            const auto length = end - runs[i].start;
            if (leading != length && trailing != length)
                throw std::invalid_argument("Discontinuous collapsed table edge");
            for (auto k = i; k < j; ++k)
                *runs[k].rule = runs[k].leading == (leading == length) ? rule : FlowRule{};
        }
        i = j;
    }
}

void table_edges(Table& table, const Element& element, bool collapse, const FlowMediaContext& media) {
    const auto frame = logical_borders(element->css().get_borders(), media.axes.mode);
    const auto pad = collapse ? FlowInsets{} : media.media_insets(element->css().get_padding(), table.width);
    std::vector<std::vector<EdgeRun>> vertical(table.columns + 1), horizontal(table.rows.size() + 1);
    for (std::size_t y = 0; y < table.rows.size(); ++y) {
        for (auto& cell : table.rows[y].cells) {
            const auto x = cell.column, x2 = x + cell.colspan, y2 = y + cell.rowspan;
            const bool at_left = table.rtl ? (x2 == table.columns) : !x;
            const bool at_right = table.rtl ? !x : (x2 == table.columns);
            if (at_left) { prefer_wider(cell.left, *frame.left); cell.padding.left += pad.left; }
            if (!y) { prefer_wider(cell.top, *frame.top); cell.padding.top += pad.top; }
            if (at_right) {
                prefer_wider(cell.right, *frame.right);
                cell.padding.right += pad.right;
            }
            if (y2 == table.rows.size()) {
                prefer_wider(cell.bottom, *frame.bottom);
                cell.padding.bottom += pad.bottom;
            }
            if (!collapse) continue;
            if (table.rtl) {
                if (x) vertical[x].push_back({y, y2, false, &cell.right});
                if (x2 < table.columns) vertical[x2].push_back({y, y2, true, &cell.left});
            } else {
                if (x) vertical[x].push_back({y, y2, false, &cell.left});
                if (x2 < table.columns) vertical[x2].push_back({y, y2, true, &cell.right});
            }
            if (y) horizontal[y].push_back({x, x2, false, &cell.top});
            if (y2 < table.rows.size()) horizontal[y2].push_back({x, x2, true, &cell.bottom});
        }
    }
    for (auto& edges : horizontal) collapse_edges(edges);
    for (auto& edges : vertical) collapse_edges(edges);
}

struct RowGroup {
    Element group;
    std::vector<Element> rows;
};

void collapsed_row_sides(Table& table, const std::vector<RowGroup>& groups, WritingMode mode) {
    std::size_t y = 0;
    for (const auto& [group, rows] : groups) {
        for (std::size_t i = 0; i < rows.size(); ++i, ++y) {
            for (auto& cell : table.rows[y].cells) {
                const bool left = table.rtl ? (cell.column + cell.colspan == table.columns) : !cell.column;
                const bool right = table.rtl ? !cell.column : (cell.column + cell.colspan == table.columns);
                if (!left && !right) continue;
                for (auto r = i; r < i + cell.rowspan; ++r) {
                    const auto edges = logical_borders(rows[r]->css().get_borders(), mode);
                    if (left) prefer_wider(cell.left, *edges.left);
                    if (right) prefer_wider(cell.right, *edges.right);
                }
                if (group) {
                    const auto edges = logical_borders(group->css().get_borders(), mode);
                    if (left) prefer_wider(cell.left, *edges.left);
                    if (right) prefer_wider(cell.right, *edges.right);
                }
            }
        }
    }
}

} // namespace

void table_blocks(std::vector<Block>& blocks, const Element& element, const Style& parent,
                  const FlowMediaContext& media, std::size_t& cells) {
    const auto mode = media.axes.mode;
    const bool vertical = media.axes.vertical();
    check_table_style(element, litehtml::display_table, mode);
    const auto& css = element->css();
    if (vertical && css.get_direction() == litehtml::direction_rtl)
        throw FlowUnsupported("Vertical RTL table grids are unsupported");
    Block b;
    b.id = element->get_attr("id", "");
    b.clear = clear_side(css.get_clear());
    fragment_style(b, css, media.multicolumn);
    const auto margin = media.media_insets(css.get_margins(), media.width);
    b.before = margin.top;
    b.after = margin.bottom;
    b.table = std::make_shared<Table>();
    auto& table = *b.table;
    table.rtl = css.get_direction() == litehtml::direction_rtl;
    const auto available = media.width - margin.horizontal();
    const auto& inline_dim = vertical ? css.get_height() : css.get_width();
    const auto& min_inline = vertical ? css.get_min_height() : css.get_min_width();
    const auto& max_inline = vertical ? css.get_max_height() : css.get_max_width();
    const auto preferred = flow_length(inline_dim, media.width, available);
    const auto minimum = flow_length(min_inline, media.width);
    const auto maximum = flow_length(max_inline, media.width, available);
    table.width = std::min(available, std::max(minimum, std::min(preferred, maximum)));
    if (!(table.width > 0)) throw std::length_error("No space for Flow table");
    table.x = margin.left;
    const auto& inline_start_margin = vertical ? css.get_margins().top : css.get_margins().left;
    const auto& inline_end_margin = vertical ? css.get_margins().bottom : css.get_margins().right;
    if (inline_start_margin.is_predefined())
        table.x += (available - table.width) / (inline_end_margin.is_predefined() ? 2 : 1);
    table.fixed = css.get_table_layout() == litehtml::table_layout_fixed && !inline_dim.is_predefined();
    table.background = flow_color(css.get_bg().m_color);
    const bool collapse = css.get_border_collapse() == litehtml::border_collapse_collapse;
    if (!collapse) {
        table.spacing_x = flow_length(css.get_border_spacing_x(), table.width);
        table.spacing_y = flow_length(css.get_border_spacing_y(), table.width);
    }

    std::vector<RowGroup> groups;
    std::size_t count = 0;
    Element caption;
    const auto add_row = [&](const Element& row, const Element& group) {
        if (++count > table_rows) throw std::length_error("Too many Flow table rows");
        if (tag_name(row) != "tr") throw std::invalid_argument("Expected a table row");
        if (groups.empty() || groups.back().group != group) groups.push_back({group, {}});
        groups.back().rows.push_back(row);
    };
    for (const auto& child : element->children()) {
        media.platform.check_cancelled();
        if (skip_table_child(child)) continue;
        const auto name = tag_name(child);
        if (name == "tr") add_row(child, {});
        else if (name == "thead" || name == "tbody" || name == "tfoot") {
            check_table_style(child, name == "thead" ? litehtml::display_table_header_group :
                                     name == "tbody" ? litehtml::display_table_row_group :
                                                       litehtml::display_table_footer_group, mode);
            for (const auto& row : child->children()) if (!skip_table_child(row)) add_row(row, child);
        } else if (name == "col" || name == "colgroup") table_columns_from(table, child, mode);
        else if (name == "caption" && !caption) caption = child;
        else throw FlowUnsupported("Unsupported Flow table element: " + name);
    }

    const auto style = style_of(element, parent);
    const auto saved_combine = media.runs.body;
    struct RestoreCombine {
        InlineRuns& runs;
        Combine value;
        ~RestoreCombine() { runs.body = value; }
    } restore_combine{media.runs, saved_combine};
    const auto table_combine = vertical ? combination(element, saved_combine) : Combine{};
    std::array<std::size_t, table_columns> occupied{};
    std::vector<std::pair<std::size_t, std::size_t>> border_box_cells;
    table.rows.reserve(count);
    for (const auto& [group, rows] : groups) {
        const auto inherited = group ? style_of(group, style) : style;
        const auto group_combine = vertical && group ? combination(group, table_combine) : table_combine;
        const auto group_color = group ? flow_color(group->css().get_bg().m_color) : 0;
        if (group && tag_name(group) == "thead" && table.headers == table.rows.size())
            table.headers += rows.size();
        for (std::size_t index = 0; index < rows.size(); ++index) {
            media.platform.check_cancelled();
            const auto& row = rows[index];
            check_table_style(row, litehtml::display_table_row, mode);
            const auto row_style = style_of(row, inherited);
            media.runs.body = vertical ? combination(row, group_combine) : Combine{};
            const auto& rc = row->css();
            const auto y = table.rows.size();
            auto& out = table.rows.emplace_back();
            out.id = row->get_attr("id", "");
            out.height = flow_length(vertical ? rc.get_width() : rc.get_height(), media.height);
            out.background = row_color(flow_color(rc.get_bg().m_color), group_color);
            auto before = rc.get_break_before(), after = rc.get_break_after();
            if (group && !index)
                before = litehtml::combine_fragmentation_break(group->css().get_break_before(), before);
            if (group && index + 1 == rows.size())
                after = litehtml::combine_fragmentation_break(after, group->css().get_break_after());
            out.force_before = forced_break(before);
            out.force_after = forced_break(after);
            out.column_before = media.multicolumn && before == litehtml::fragmentation_break_column;
            out.column_after = media.multicolumn && after == litehtml::fragmentation_break_column;
            std::size_t next = 0;
            for (const auto& el : row->children()) {
                if (skip_table_child(el)) continue;
                if (++cells > table_cells) throw std::length_error("Too many Flow table cells in chapter");
                const auto tag = tag_name(el);
                if (tag != "td" && tag != "th") throw std::invalid_argument("Expected a table cell");
                check_table_style(el, litehtml::display_table_cell, mode);
                const auto& cc = el->css();
                auto& cell = out.cells.emplace_back();
                cell.colspan = litehtml::bounded_table_span(el->get_attr("colspan", "1"), table_columns + 1);
                const auto span = litehtml::bounded_table_span(el->get_attr("rowspan", "1"), 65534, true);
                cell.rowspan = std::min(rows.size() - index, span ? std::size_t(span) : rows.size());
                std::size_t free = 0;
                while (next < table_columns && free < cell.colspan)
                    free = occupied[next++] > y ? 0 : free + 1;
                if (free != cell.colspan) throw std::length_error("Too many Flow table columns");
                cell.column = next - free;
                std::fill(occupied.begin() + cell.column, occupied.begin() + next, y + cell.rowspan);
                table.columns = std::max(table.columns, next);
                cell.width = flow_length(vertical ? cc.get_height() : cc.get_width(), table.width, -1);
                if (cell.width <= 0) cell.width = -1;
                cell.height = flow_length(vertical ? cc.get_width() : cc.get_height(), media.height);
                if (cc.get_box_sizing() == litehtml::box_sizing_border_box &&
                    (cell.width > 0 || cell.height > 0))
                    border_box_cells.emplace_back(y, out.cells.size() - 1);
                cell.padding = media.media_insets(cc.get_padding(), table.width);
                cell.background = flow_color(cc.get_bg().m_color);
                const auto cb = logical_borders(cc.get_borders(), mode);
                cell.left = flow_rule(*cb.left);
                cell.right = flow_rule(*cb.right);
                cell.top = flow_rule(*cb.top);
                cell.bottom = flow_rule(*cb.bottom);
                if (collapse) {
                    const auto rb = logical_borders(rc.get_borders(), mode);
                    const auto end_rb = logical_borders(rows[index + cell.rowspan - 1]->css().get_borders(), mode);
                    prefer_wider(cell.top, *rb.top);
                    prefer_wider(cell.bottom, *end_rb.bottom);
                    if (group) {
                        const auto gb = logical_borders(group->css().get_borders(), mode);
                        if (!index) prefer_wider(cell.top, *gb.top);
                        if (index + cell.rowspan == rows.size()) prefer_wider(cell.bottom, *gb.bottom);
                    }
                }
                switch (cc.get_vertical_align()) {
                case litehtml::va_top: cell.align = CellAlign::Top; break;
                case litehtml::va_middle: cell.align = CellAlign::Middle; break;
                case litehtml::va_bottom: cell.align = CellAlign::Bottom; break;
                default: throw FlowUnsupported("Unsupported Flow cell vertical alignment");
                }
                table_text(cell.content, el, row_style, media, table.width);
            }
        }
    }
    if (!table.columns) throw std::invalid_argument("Flow table needs at least one visible cell");
    table.columns = std::max(table.columns, table.widths.size());
    table.widths.resize(table.columns, -1);
    if (table.spacing_x * (table.columns + 1) >= table.width)
        throw std::length_error("No space between Flow table columns");
    if (collapse) collapsed_row_sides(table, groups, mode);
    table_edges(table, element, collapse, media);
    for (const auto& [row, index] : border_box_cells) {
        auto& cell = table.rows[row].cells[index];
        if (cell.width > 0)
            cell.width = std::max(0.f, cell.width - cell.padding.horizontal() - cell.left.size - cell.right.size);
        cell.height = std::max(0.f, cell.height - cell.padding.vertical() - cell.top.size - cell.bottom.size);
    }

    std::optional<Block> bottom_caption;
    if (caption) {
        check_table_style(caption, litehtml::display_table_caption, mode);
        const auto& cc = caption->css();
        const bool is_bottom = cc.get_caption_side() == litehtml::caption_side_bottom;
        if (cc.get_caption_side() != litehtml::caption_side_top && !is_bottom)
            throw FlowUnsupported("Unsupported Flow table caption-side");
        media.runs.body = table_combine;
        Block label;
        const auto margins = media.media_insets(cc.get_margins(), table.width);
        const auto pad = media.media_insets(cc.get_padding(), table.width);
        const auto rules = logical_borders(cc.get_borders(), mode);
        label.inline_start_rule = flow_rule(*rules.left);
        label.inline_end_rule = flow_rule(*rules.right);
        label.top_rule = flow_rule(*rules.top);
        label.bottom_rule = flow_rule(*rules.bottom);
        label.background = flow_color(cc.get_bg().m_color);
        const auto end_gap = std::max(0.f, media.width - table.x - table.width);
        label.margins = {table.x + margins.left, end_gap + margins.right};
        label.content = {label.margins.start + pad.left + label.inline_start_rule.size,
                         label.margins.end + pad.right + label.inline_end_rule.size};
        const auto caption_width = label.content.width(media.width);
        if (!(caption_width > 0)) throw std::length_error("No inline space inside Flow table caption");
        table_text(label, caption, style, media, caption_width);
        if (!label.pieces.empty()) {
            label.pad_top = pad.top + label.top_rule.size;
            label.pad_bottom = pad.bottom + label.bottom_rule.size;
            fragment_style(label, cc, media.multicolumn);
            if (is_bottom) {
                label.before = margins.top;
                label.after = b.after + margins.bottom;
                b.after = 0;
                if (b.avoid_inside && !b.force_after && !b.column_after) b.avoid_after = true;
                bottom_caption = std::move(label);
            } else {
                label.before = b.before + margins.top;
                label.after = margins.bottom;
                label.clear = b.clear;
                take_before(label, b);
                if (b.avoid_inside && !label.force_after && !label.column_after) label.avoid_after = true;
                b.before = 0;
                b.clear = FloatSide::None;
                blocks.push_back(std::move(label));
            }
        }
    }
    blocks.push_back(std::move(b));
    if (bottom_caption) blocks.push_back(std::move(*bottom_caption));
}

} // namespace bookcore::html::flow::dom
