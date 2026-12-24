#include "html_page_table_dom.h"
#include <litehtml/html_microsyntaxes.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace bookcore::html::typeset::dom {
// A cell child is laid out by the local subtree layout: prose, list items,
// formulae and nested tables, in any number of decorated containers.
void fit_cell_child(Block& child, const MediaContext& media) {
    if (child.figure) throw UnsupportedLayout("Unsupported block inside a table cell: figure or float");
    if (child.writing_mode) throw UnsupportedLayout("Unsupported block inside a table cell: writing mode");
    if (!child.child_blocks.empty())
        throw UnsupportedLayout("Unsupported block inside a table cell: independent paragraphs");
    // The block's own decoration is painted like a container's, line by line.
    if (child.paints() || child.top_rule.size > 0 || child.bottom_rule.size > 0 ||
        child.inline_start_rule.size > 0 || child.inline_end_rule.size > 0) {
        Enclosure own;
        static_cast<BoxDecoration&>(own) = std::exchange(static_cast<BoxDecoration&>(child), {});
        own.margins = child.margins;
        own.left = std::exchange(child.inline_start_rule, {});
        own.right = std::exchange(child.inline_end_rule, {});
        own.top = std::exchange(child.top_rule, {});
        own.bottom = std::exchange(child.bottom_rule, {});
        own.first = own.last = true;
        child.enclosures.insert(child.enclosures.begin(), std::move(own));  // the innermost
        for (auto& edge : child.closing_ids) ++edge.level;
    }
    // Image layers would restart on every line.
    for (auto& frame : child.enclosures) {
        if (!frame.bg_image) continue;
        frame.bg_image = {};
        auto& notes = media.runs.background_warnings;
        static const std::string text = "Approximated style: background-image of a box inside a cell not painted";
        if (notes.size() < 16 && std::ranges::find(notes, text) == notes.end()) notes.push_back(text);
    }
    child.planned_track = media.width;
    // The row decides where pages break.
    child.force_before = child.force_after = {};
    child.column_before = child.column_after = false;
}

namespace {

constexpr std::size_t table_columns = 256, table_rows = 65536, table_cells = 262144;

int table_span(const char* text, int maximum, bool allow_zero = false) {
    while (*text == ' ' || *text == '\t' || *text == '\n' || *text == '\r' || *text == '\f') ++text;
    if (*text == '+') ++text;
    if (*text < '0' || *text > '9') return 1;
    int value = 0;
    while (*text >= '0' && *text <= '9') value = std::min(maximum, value * 10 + (*text++ - '0'));
    return value == 0 && !allow_zero ? 1 : value;
}

bool skip_table_child(const Element& e) {
    if (const auto text = std::dynamic_pointer_cast<litehtml::el_text>(e)) {
        std::string value;
        text->get_text(value);
        if (!whitespace(value)) throw std::invalid_argument("Text outside a table cell");
        return true;
    }
    if (e->css().get_display() == litehtml::display_none) return true;
    // A clearfix around rows.
    const std::string_view name = e->get_tagName();
    std::string text;
    if (name != "-tag-before" && name != "-tag-after") return false;
    e->get_text(text);
    return whitespace(text);
}

void note_table(const MediaContext& media, const char* what) {
    auto& notes = media.runs.background_warnings;
    const auto text = std::string("Approximated style: ") + what + " on a table not painted";
    if (notes.size() < 16 && std::ranges::find(notes, text) == notes.end()) notes.push_back(text);
}

void check_table_style(const Element& e, litehtml::style_display expected, WritingMode mode,
                       const MediaContext& media, bool placed = false) {
    check_supported(e, mode, placed, placed);
    // Paint effects a grid does not draw are reported; its content stays a grid.
    const auto& css = e->css();
    const auto note = [&](const char* what) { note_table(media, what); };
    if (css.get_display() != expected) note("display");
    const bool whole = (expected == litehtml::display_table || expected == litehtml::display_table_cell) &&
                       !media.axes.vertical();
    if (css.get_opacity() != 1 && !whole) note("opacity");
    if (!css.get_border_image().source.empty() && !whole) note("border-image");
    if (!css.get_box_shadows().empty() && !whole && expected != litehtml::display_table) note("box-shadow");
    if (!whole && std::ranges::any_of(css.get_bg().m_image, [](const auto& i) { return !i.is_empty(); }))
        note("background-image");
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

// M2a nesting bound for tables inside cells.
constexpr unsigned table_nesting = 4;

void table_text(Block& content, const Element& el, const Style& parent,
                const MediaContext& media, float width, std::size_t* cells = nullptr) {
    content.id = el->get_attr("id", "");
    const auto style = style_of(el, parent);
    block_style(content, el, style, width);
    content.orphans = std::max(1, el->css().get_orphans());
    content.widows = std::max(1, el->css().get_widows());
    if (cells && has_block_children(el)) {
        thread_local unsigned depth = 0;
        if (depth >= table_nesting) throw UnsupportedLayout("Table nesting is too deep");
        struct Depth { Depth() { ++depth; } ~Depth() { --depth; } } guard;
        auto sub = media;
        sub.width = width;
        sub.multicolumn = false;
        sub.allow_noteref = false;
        sub.main_story = false;
        sub.cell = true;
        build_cell_children(el, style, sub, content.child_blocks, *cells);
        if (content.child_blocks.size() > 4096)
            throw UnsupportedLayout("Table cell exceeds block limit");
        for (auto& child : content.child_blocks) fit_cell_child(child, sub);
        return;
    }
    auto sub = media;
    sub.cell = true;
    collect_inline(el, style, media.axes.mode, sub, content);
}

float column_width(const Element& column, float width, float fallback, bool vertical) {
    const auto& css = column->css();
    const auto& dimension = vertical ? css.get_height() : css.get_width();
    auto value = resolved_length(dimension, width, fallback);
    if (!vertical && dimension.is_predefined()) {
        float raw = 0;
        litehtml::html_dimension_type unit;
        if (litehtml::html_parse_nonzero_dimension_value(column->get_attr("width", ""), raw, unit))
            value = unit == litehtml::html_percentage ? width * raw / 100 : raw;
    }
    if (!std::isfinite(value)) throw UnsupportedLayout("Invalid table column width");
    return value > 0 ? value : -1;
}

bool column_share(const Element& column, bool vertical) {
    const auto& css = column->css();
    const auto& dimension = vertical ? css.get_height() : css.get_width();
    if (!dimension.is_predefined()) return dimension.units() == litehtml::css_units_percentage && dimension.calc_percent(100) > 0;
    float raw = 0;
    litehtml::html_dimension_type unit;
    return !vertical && litehtml::html_parse_nonzero_dimension_value(column->get_attr("width", ""), raw, unit) &&
           unit == litehtml::html_percentage;
}

struct ColumnBox {
    Element element;
    std::size_t begin, end;
};

void table_columns_from(Table& table, const Element& group, WritingMode mode, const MediaContext& media,
                        std::vector<ColumnBox>& boxes) {
    const bool vertical = mode != WritingMode::HorizontalTb;
    const auto append = [&](const Element& column, float fallback) {
        const auto span = static_cast<std::size_t>(
            table_span(column->get_attr("span", "1"), table_columns + 1));
        if (span > table_columns - table.widths.size())
            throw UnsupportedLayout("Too many table columns");
        const auto width = column_width(column, table.width, fallback, vertical);
        boxes.push_back({column, table.widths.size(), table.widths.size() + span});
        table.widths.insert(table.widths.end(), span, width);
        table.shares.insert(table.shares.end(), span, column_share(column, vertical) ? width / table.width : -1.f);
    };
    if (tag_name(group) == "col") {
        check_table_style(group, litehtml::display_table_column, mode, media);
        append(group, -1);
        return;
    }
    check_table_style(group, litehtml::display_table_column_group, mode, media);
    const auto inherited = column_width(group, table.width, -1, vertical);
    const auto initial = table.widths.size();
    for (const auto& column : group->children()) {
        if (skip_table_child(column)) continue;
        if (tag_name(column) != "col") throw std::invalid_argument("Expected a table column");
        check_table_style(column, litehtml::display_table_column, mode, media);
        append(column, table.fixed ? -1.f : inherited);
    }
    if (initial == table.widths.size()) append(group, -1);
    else boxes.push_back({group, initial, table.widths.size()});
}

// Which of two collapsing borders is drawn (CSS 2.1 17.6.2.1).
bool outranks(const BorderRule& a, const BorderRule& b) {
    const auto rank = [](const BorderRule& r) {
        switch (r.style) {
        case detail::RuleStyle::Hidden: return 5;
        case detail::RuleStyle::Double: return 4;
        case detail::RuleStyle::Solid: return 3;
        case detail::RuleStyle::Dashed: return 2;
        case detail::RuleStyle::Dotted: return 1;
        default: return 0;
        }
    };
    if (a.style == detail::RuleStyle::Hidden || b.style == detail::RuleStyle::Hidden) return rank(a) > rank(b);
    return a.size > b.size || (a.size == b.size && a.size > 0 && rank(a) > rank(b));
}

void prefer_wider(BorderRule& edge, const litehtml::css_border& candidate) {
    const auto rule = border_rule(candidate);
    if (outranks(rule, edge)) edge = rule;
}

// Columns come after cells, rows and row groups, and before the table. They
// show their color where neither a row nor a cell has one, and their borders
// only where borders collapse.
void decorate_columns(Table& table, const std::vector<ColumnBox>& boxes, bool collapse, const MediaContext& media) {
    for (const auto& box : boxes) {
        const auto& css = box.element->css();
        if (std::ranges::any_of(css.get_bg().m_image, [](const auto& i) { return !i.is_empty(); }))
            note_table(media, "background-image of a column");
        const auto color = css_color(css.get_bg().m_color);
        const auto edges = logical_borders(css.get_borders(), media.axes.mode);
        for (std::size_t y = 0; y < table.rows.size(); ++y) {
            auto& row = table.rows[y];
            for (auto& cell : row.cells) {
                const std::size_t x = cell.column, x2 = x + cell.colspan;
                if (color >> 24 && !(cell.background >> 24) && !(row.background >> 24) && x >= box.begin && x < box.end)
                    cell.background = color;
                if (!collapse) continue;
                if (x == box.begin) prefer_wider(table.rtl ? cell.right : cell.left, table.rtl ? *edges.right : *edges.left);
                if (x2 == box.end) prefer_wider(table.rtl ? cell.left : cell.right, table.rtl ? *edges.left : *edges.right);
                if (x < box.begin || x >= box.end) continue;
                if (!y) prefer_wider(cell.top, *edges.top);
                if (y + cell.rowspan == table.rows.size()) prefer_wider(cell.bottom, *edges.bottom);
            }
        }
    }
}

struct EdgeRun {
    std::size_t start, end;
    bool leading; // Comes from the upper or left cell.
    BorderRule* rule;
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
            if (outranks(*run.rule, *best.rule) ||
                (!outranks(*best.rule, *run.rule) && run.leading && !best.leading)) winner = j;
        }
        const auto rule = *runs[winner].rule;
        if ((rule.size > 0 || rule.style == detail::RuleStyle::Hidden) && leading && trailing) {
            const auto length = end - runs[i].start;
            if (leading != length && trailing != length)
                { i = j; continue; }  // spans end at different places: each cell keeps its edge
            for (auto k = i; k < j; ++k)
                *runs[k].rule = runs[k].leading == (leading == length) ? rule : BorderRule{};
        }
        i = j;
    }
}

void collapsed_edges(Table& table, const Element& element, const MediaContext& media) {
    const auto frame = logical_borders(element->css().get_borders(), media.axes.mode);
    std::vector<std::vector<EdgeRun>> vertical(table.columns + 1), horizontal(table.rows.size() + 1);
    for (std::size_t y = 0; y < table.rows.size(); ++y) {
        for (auto& cell : table.rows[y].cells) {
            const auto x = cell.column, x2 = x + cell.colspan, y2 = y + cell.rowspan;
            const bool at_left = table.rtl ? (x2 == table.columns) : !x;
            const bool at_right = table.rtl ? !x : (x2 == table.columns);
            if (at_left) prefer_wider(cell.left, *frame.left);
            if (!y) prefer_wider(cell.top, *frame.top);
            if (at_right) prefer_wider(cell.right, *frame.right);
            if (y2 == table.rows.size()) prefer_wider(cell.bottom, *frame.bottom);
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
    table.shared.assign(table.columns, 0);
    for (std::size_t x = 1; x < table.columns; ++x) {
        float before = 0, after = 0;
        for (const auto& run : vertical[x]) (run.leading ? before : after) = std::max(run.leading ? before : after, run.rule->size);
        table.shared[x] = (before - after) / 2;
    }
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
                  const MediaContext& around, std::size_t& cells) {
    auto media = around;
    const bool placed = std::exchange(media.placed, false);
    const auto mode = media.axes.mode;
    const bool vertical = media.axes.vertical();
    const auto& css = element->css();
    // A <table> restyled as a block (Ulysses' budget tables on small
    // screens): CSS wraps its rows in an anonymous table of auto width,
    // which inherits border-spacing and border-collapse. Equivalent when
    // the block itself paints nothing.
    const bool block_wrapper = css.get_display() == litehtml::display_block;
    if (block_wrapper) {
        const auto& p = css.get_padding();
        if (css.get_bg().m_color.alpha || css.get_borders().is_visible() || p.left.val() || p.right.val() ||
            p.top.val() || p.bottom.val() || std::ranges::any_of(css.get_bg().m_image, [](const auto& i) {
                return !i.is_empty();
            }))
            throw UnsupportedLayout("Unsupported table display or paint effect");
    }
    check_table_style(element, block_wrapper ? litehtml::display_block : litehtml::display_table, mode, media, placed);
    if (vertical && css.get_direction() == litehtml::direction_rtl)
        throw UnsupportedLayout("Vertical RTL table grids are unsupported");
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
    static const litehtml::css_length auto_length = litehtml::css_length::predef_value(0);
    const auto& inline_dim = block_wrapper ? auto_length : vertical ? css.get_height() : css.get_width();
    const auto& min_inline = vertical ? css.get_min_height() : css.get_min_width();
    const auto& max_inline = vertical ? css.get_max_height() : css.get_max_width();
    const auto preferred = resolved_length(inline_dim, media.width, available);
    const auto minimum = resolved_length(min_inline, media.width);
    const auto maximum = resolved_length(max_inline, media.width, available);
    table.width = std::max(minimum, std::min(preferred, maximum));
    if (!media.runs.exact) table.width = std::min(available, table.width);
    if (!inline_dim.is_predefined()) {
        if (inline_dim.units() == litehtml::css_units_percentage && !inline_dim.is_formula())
            table.requested_fraction = inline_dim.val() / 100.f;
        else
            table.requested_width = preferred;
    }
    // A table is never narrower than its cells ask for.
    if (!(table.width > 0) && available > 0) table.width = std::min(available, 1.f);
    if (!(table.width > 0)) throw UnsupportedLayout("No space for table");
    table.x = table.margin_start = margin.left;
    table.margin_end = margin.right;
    const auto& inline_start_margin = vertical ? css.get_margins().top : css.get_margins().left;
    const auto& inline_end_margin = vertical ? css.get_margins().bottom : css.get_margins().right;
    // From right to left a box begins at the right edge of its container.
    const auto container = element->parent();
    const bool from_right = !vertical && container && container->css().get_direction() == litehtml::direction_rtl &&
                            !inline_end_margin.is_predefined();
    if ((inline_start_margin.is_predefined() || from_right) && !block_wrapper) {
        table.align = inline_end_margin.is_predefined() ? 0.5f : 1.f;
        table.shift = std::max(0.f, available - table.width) * table.align;
        table.x += table.shift;
    }
    if (!vertical && !block_wrapper && !css.get_height().is_predefined()) {
        const auto& own = css.get_height();
        const bool percent = own.units() == litehtml::css_units_percentage;
        if (!percent || media.definite > 0)
            table.height = resolved_length(own, percent ? media.definite : media.height);
    }
    table.fixed = css.get_table_layout() == litehtml::table_layout_fixed && !inline_dim.is_predefined();
    table.background = css_color(css.get_bg().m_color);
    if (!vertical && !block_wrapper) {
        auto own = media;
        own.main_story = true;  // the pager paints the whole box, wherever the table is
        decorate_box(table, element, own);
    }
    const bool collapse = css.get_border_collapse() == litehtml::border_collapse_collapse;
    if (!collapse) {
        table.spacing_x = resolved_length(css.get_border_spacing_x(), table.width);
        table.spacing_y = resolved_length(css.get_border_spacing_y(), table.width);
        const auto edges = logical_borders(css.get_borders(), mode);
        const auto side = [&](detail::RuleSide s) { return vertical ? detail::RuleSide::Unknown : s; };
        if (!block_wrapper) {
            table.frame = {border_rule(*edges.top, side(detail::RuleSide::Top)), border_rule(*edges.right, side(detail::RuleSide::Right)),
                           border_rule(*edges.bottom, side(detail::RuleSide::Bottom)), border_rule(*edges.left, side(detail::RuleSide::Left))};
            table.padding = media.media_insets(css.get_padding(), table.width);
            if (table.bg_image && typeset::has_border_image(*table.bg_image))
                for (auto* rule : {&table.frame.top, &table.frame.right, &table.frame.bottom, &table.frame.left}) rule->color = 0;
        }
    }

    std::vector<RowGroup> groups;
    std::size_t count = 0;
    std::vector<ColumnBox> column_boxes;
    Element caption;
    const auto add_row = [&](const Element& row, const Element& group) {
        if (++count > table_rows) throw UnsupportedLayout("a table has more rows than can be laid out");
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
                                                       litehtml::display_table_footer_group, mode, media);
            for (const auto& row : child->children()) if (!skip_table_child(row)) add_row(row, child);
        } else if (name == "col" || name == "colgroup") table_columns_from(table, child, mode, media, column_boxes);
        else if (name == "caption" && !caption) caption = child;
        else throw UnsupportedLayout("Unsupported table element: " + name);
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
    auto boxes = media;
    boxes.main_story = true;  // the pager paints cells whole, wherever the table is
    for (const auto& [group, rows] : groups) {
        const auto inherited = group ? style_of(group, style) : style;
        const auto group_combine = vertical && group ? combination(group, table_combine) : table_combine;
        const auto group_color = group ? css_color(group->css().get_bg().m_color) : 0;
        if (group && tag_name(group) == "thead" && table.headers == table.rows.size())
            table.headers += rows.size();
        for (std::size_t index = 0; index < rows.size(); ++index) {
            media.platform.check_cancelled();
            const auto& row = rows[index];
            check_table_style(row, litehtml::display_table_row, mode, media);
            const auto row_style = style_of(row, inherited);
            media.runs.body = vertical ? combination(row, group_combine) : Combine{};
            const auto& rc = row->css();
            const auto y = table.rows.size();
            auto& out = table.rows.emplace_back();
            out.id = row->get_attr("id", "");
            out.height = resolved_length(vertical ? rc.get_width() : rc.get_height(), media.height);
            out.background = row_color(css_color(rc.get_bg().m_color), group_color);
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
                if (++cells > table_cells) throw UnsupportedLayout("a chapter has more table cells than can be laid out");
                const auto tag = tag_name(el);
                if (tag != "td" && tag != "th") throw std::invalid_argument("Expected a table cell");
                check_table_style(el, litehtml::display_table_cell, mode, media);
                const auto& cc = el->css();
                auto& cell = out.cells.emplace_back();
                cell.colspan = table_span(el->get_attr("colspan", "1"), table_columns + 1);
                const auto span = table_span(el->get_attr("rowspan", "1"), 65534, true);
                cell.rowspan = std::min(rows.size() - index, span ? std::size_t(span) : rows.size());
                std::size_t free = 0;
                while (next < table_columns && free < cell.colspan)
                    free = occupied[next++] > y ? 0 : free + 1;
                if (!free) throw UnsupportedLayout("Too many table columns");
                if (free != cell.colspan) {
                    // A span past the last possible column ends there.
                    cell.colspan = free;
                    auto& notes = media.runs.background_warnings;
                    static const std::string note = "Approximated layout: a table cell spans at most 256 columns";
                    if (notes.size() < 16 && std::ranges::find(notes, note) == notes.end()) notes.push_back(note);
                }
                cell.column = next - free;
                std::fill(occupied.begin() + cell.column, occupied.begin() + next, y + cell.rowspan);
                table.columns = std::max(table.columns, next);
                cell.width = resolved_length(vertical ? cc.get_height() : cc.get_width(), table.width, -1);
                if (cell.width <= 0) cell.width = -1;
                else if (const auto& own = vertical ? cc.get_height() : cc.get_width();
                         own.units() == litehtml::css_units_percentage)
                    cell.share = cell.width / table.width,
                    cell.framed_share = cc.get_box_sizing() != litehtml::box_sizing_border_box;
                cell.height = resolved_length(vertical ? cc.get_width() : cc.get_height(), media.height);
                if (cc.get_box_sizing() == litehtml::box_sizing_border_box &&
                    (cell.width > 0 || cell.height > 0))
                    border_box_cells.emplace_back(y, out.cells.size() - 1);
                cell.padding = media.media_insets(cc.get_padding(), table.width);
                cell.background = css_color(cc.get_bg().m_color);
                if (!vertical) {
                    decorate_box(cell, el, boxes);
                    // Such borders belong to the grid, and it has no corners.
                    if (collapse) cell.rounded = cell.outline_shape = nullptr, cell.shadows = nullptr;
                    if (cell.rowspan > 1 && std::exchange(cell.opacity, 1.f) < 1) note_table(media, "opacity of a spanning cell");
                }
                const auto cb = logical_borders(cc.get_borders(), mode);
                cell.left = border_rule(*cb.left, detail::RuleSide::Left);
                cell.right = border_rule(*cb.right, detail::RuleSide::Right);
                cell.top = border_rule(*cb.top, detail::RuleSide::Top);
                cell.bottom = border_rule(*cb.bottom, detail::RuleSide::Bottom);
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
                default: cell.align = vertical ? CellAlign::Top : CellAlign::Baseline; break;
                }
                table_text(cell.content, el, row_style, media, table.width, &cells);
            }
        }
    }
    if (!table.columns) throw std::invalid_argument("Table needs at least one visible cell");
    // Last columns where no cell starts are part of the ones before them.
    std::size_t last = std::max<std::size_t>(1, table.widths.size());
    for (const auto& row : table.rows)
        for (const auto& cell : row.cells) last = std::max(last, std::size_t(cell.column) + 1);
    if (last < table.columns) {
        table.columns = last;
        for (auto& row : table.rows)
            for (auto& cell : row.cells)
                cell.colspan = std::min<decltype(cell.colspan)>(cell.colspan, last - cell.column);
    }
    table.columns = std::max(table.columns, table.widths.size());
    table.widths.resize(table.columns, -1);
    table.shares.resize(table.columns, -1);
    if (!vertical) {
        table.room = media.runs.exact ? 0.f : available;  // an author's page is not panned
        table.planned = media.width;
    }
    // A table narrower than its own gaps grows to what its cells ask for.
    if (table.around() >= table.width && table.around() + 1 <= available) table.width = table.around() + 1;
    if (table.around() >= table.width)
        throw UnsupportedLayout("No space between table columns");
    if (collapse) {
        collapsed_row_sides(table, groups, mode);
        decorate_columns(table, column_boxes, true, media);
        collapsed_edges(table, element, media);
    }
    else decorate_columns(table, column_boxes, false, media);
    // The width of a content box leaves out the frame: with collapsed
    // borders, half of those at its edges.
    if (css.get_box_sizing() == litehtml::box_sizing_content_box && !inline_dim.is_predefined()) {
        float frame = table.frame_left() + table.frame_right();
        if (collapse) {
            float left = 0, right = 0;
            for (const auto& row : table.rows)
                for (const auto& cell : row.cells) {
                    if (!cell.column) left = std::max(left, table.rtl ? cell.right.size : cell.left.size);
                    if (cell.column + cell.colspan == table.columns)
                        right = std::max(right, table.rtl ? cell.left.size : cell.right.size);
                }
            frame = (left + right) / 2;
        }
        const float before = table.width;
        table.width = media.runs.exact ? table.width + frame : std::max(table.width, std::min(available, table.width + frame));
        if (table.requested_width > 0) table.requested_width += frame;
        else table.requested_frame = frame;
        const float moved = std::max(0.f, available - table.width) * table.align - table.shift;
        if (table.width != before) table.shift += moved, table.x += moved;
    }
    for (const auto& [row, index] : border_box_cells) {
        auto& cell = table.rows[row].cells[index];
        if (cell.width > 0)
            cell.width = std::max(0.f, cell.width - cell.padding.horizontal() - cell.left.size - cell.right.size);
        cell.height = std::max(0.f, cell.height - cell.padding.vertical() - cell.top.size - cell.bottom.size);
    }

    std::optional<Block> bottom_caption;
    if (caption) {
        check_table_style(caption, litehtml::display_table_caption, mode, media);
        const auto& cc = caption->css();
        const bool is_bottom = cc.get_caption_side() == litehtml::caption_side_bottom;
        if (cc.get_caption_side() != litehtml::caption_side_top && !is_bottom)
            throw UnsupportedLayout("Unsupported table caption-side");
        media.runs.body = table_combine;
        Block label;
        const auto margins = media.media_insets(cc.get_margins(), table.width);
        const auto pad = media.media_insets(cc.get_padding(), table.width);
        const auto rules = logical_borders(cc.get_borders(), mode);
        label.inline_start_rule = border_rule(*rules.left, detail::RuleSide::Left);
        label.inline_end_rule = border_rule(*rules.right, detail::RuleSide::Right);
        label.top_rule = border_rule(*rules.top, detail::RuleSide::Top);
        label.bottom_rule = border_rule(*rules.bottom, detail::RuleSide::Bottom);
        label.background = css_color(cc.get_bg().m_color);
        const auto end_gap = std::max(0.f, media.width - table.x - table.width);
        label.margins = {table.x + margins.left, end_gap + margins.right};
        label.content = {label.margins.start + pad.left + label.inline_start_rule.size,
                         label.margins.end + pad.right + label.inline_end_rule.size};
        const auto caption_width = label.content.width(media.width);
        if (!(caption_width > 0)) throw UnsupportedLayout("No inline space inside table caption");
        table_text(label, caption, style, media, caption_width);
        if (!label.pieces.empty()) {
            label.pad_top = pad.top + label.top_rule.size;
            label.pad_bottom = pad.bottom + label.bottom_rule.size;
            fragment_style(label, cc, media.multicolumn);
            if (!vertical) {
                auto measured = label;
                measured.content = {label.content.start - table.x, label.content.end - end_gap};
                table.caption = std::make_shared<const Block>(std::move(measured));
                label.caption_of = b.table;
            }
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

// A local multi-column container (M3 B, M0 case 11): one cell, with the
// container's background, borders and padding, whose content is balanced
// into columns. Elsewhere, as in floats and cells, there is one column.
bool multicol_block(std::vector<Block>& blocks, const Element& element, const Style& parent,
                    const MediaContext& media, std::size_t& cells) {
    const auto& css = element->css();
    if (css.get_column_count() <= 1 && css.get_column_width().is_predefined()) return false;
    if (media.axes.vertical() || !media.main_story || media.multicolumn ||
        css.get_direction() == litehtml::direction_rtl || css.get_float() != litehtml::float_none ||
        css.get_position() != litehtml::element_position_static ||
        css.get_display() != litehtml::display_block)
        return false;
    const auto margin = media.media_insets(css.get_margins(), media.width);
    const auto padding = media.media_insets(css.get_padding(), media.width);
    const auto& borders = css.get_borders();
    const auto left = border_rule(borders.left, detail::RuleSide::Left), right = border_rule(borders.right, detail::RuleSide::Right);
    const auto top = border_rule(borders.top, detail::RuleSide::Top), bottom = border_rule(borders.bottom, detail::RuleSide::Bottom);
    const float frame = padding.horizontal() + left.size + right.size;
    const float room = media.width - margin.horizontal();
    float width = room - frame;
    if (!css.get_width().is_predefined()) {
        width = resolved_length(css.get_width(), media.width, width);
        if (css.get_box_sizing() == litehtml::box_sizing_border_box) width -= frame;
        width = std::min(width, room - frame);
    }
    if (!(width > 0)) return false;
    // One used column (a column-width wider than half the space) is still
    // a multi-column container: laid out as stacked lines.
    const int count = std::max(1, css.used_column_count(width));
    media.runs.column_boxes.insert(element.get());
    Block b;
    b.id = element->get_attr("id", "");
    b.clear = clear_side(css.get_clear());
    fragment_style(b, css, media.multicolumn);
    b.before = margin.top;
    b.after = margin.bottom;
    b.table = std::make_shared<Table>();
    auto& table = *b.table;
    table.width = width + frame;
    table.x = margin.left;
    auto& cell = table.rows.emplace_back().cells.emplace_back();
    cell.width = width;
    cell.fitted = true;
    if (const auto& tall = css.get_height(); !tall.is_predefined()) {
        const bool percent = tall.units() == litehtml::css_units_percentage;
        if (!percent || media.definite > 0) cell.height = resolved_length(tall, percent ? media.definite : media.height);
        if (css.get_box_sizing() == litehtml::box_sizing_border_box)
            cell.height = std::max(0.f, cell.height - padding.vertical() - top.size - bottom.size);
    }
    cell.padding = padding;
    cell.left = left;
    cell.right = right;
    cell.top = top;
    cell.bottom = bottom;
    cell.background = css_color(css.get_bg().m_color);
    decorate_box(cell, element, media);
    auto cell_media = media;
    cell_media.allow_noteref = false;
    cell_media.main_story = false;
    const float gap = std::max(0.f, css.get_column_gap());
    const float column = std::max(1.f, (width - gap * float(count - 1)) / float(count));
    table_text(cell.content, element, parent, cell_media, column, &cells);
    cell.content.id.clear();
    cell.content.columns = count;
    cell.content.column_gap = gap;
    if (const auto& rule = css.get_column_rule(); css.get_visibility() == litehtml::visibility_visible)
        cell.content.column_rule = border_rule(rule);
    // Without padding or a border on that side, the first child's top
    // margin and the last child's bottom margin collapse out of the
    // container.
    cell.content.column_frame = padding.vertical() + top.size + bottom.size;
    cell.content.column_keep_top = padding.top > 0 || top.size > 0;
    cell.content.column_keep_bottom = padding.bottom > 0 || bottom.size > 0;
    if (!cell.content.child_blocks.empty()) {
        if (!cell.content.column_keep_top) b.before = std::max(b.before, cell.content.child_blocks.front().before);
        if (!cell.content.column_keep_bottom) b.after = std::max(b.after, cell.content.child_blocks.back().after);
    }
    table.columns = 1;
    table.widths.assign(1, -1);
    blocks.push_back(std::move(b));
    return true;
}

// The content of an atomic inline-block (M3 A): laid out by the same local
// subtree layout as a table cell, with the same restrictions.
void inline_block_content(Block& content, const Element& el, const Style& parent,
                          const MediaContext& media, float width, std::size_t& cells) {
    table_text(content, el, parent, media, width, &cells);
}

} // namespace bookcore::html::typeset::dom
