#include "html_page_table_dom.h"

#include <algorithm>
#include <cmath>

namespace bookcore::html::typeset::dom {

bool flex_row(const Element& e) {
    const auto& css = e->css();
    return css.get_display() == litehtml::display_flex &&
           (css.get_flex_direction() == litehtml::flex_direction_row ||
            css.get_flex_direction() == litehtml::flex_direction_row_reverse);
}

namespace {
using Children = litehtml::elements_list::const_iterator;

struct Item {
    Children child;
    bool text = false;
    int order = 0;
};

bool out_of_line(const Element& e) {
    const auto position = e->css().get_position();
    return position == litehtml::element_position_absolute || position == litehtml::element_position_fixed;
}

std::vector<Item> flex_items(const Element& container) {
    std::vector<Item> items;
    const auto& children = container->children();
    for (auto it = children.begin(); it != children.end(); ++it) {
        if (const auto text = std::dynamic_pointer_cast<litehtml::el_text>(*it)) {
            if (!text->is_space()) items.push_back({it, true, 0});
        } else if ((*it)->css().get_display() != litehtml::display_none && !out_of_line(*it)) {
            items.push_back({it, false, (*it)->css().get_order()});
        }
    }
    std::ranges::stable_sort(items, {}, &Item::order);
    return items;
}

bool replaced(const std::string& name) {
    return name == "img" || name == "svg" || name == "audio" || name == "video" || name == "math";
}

CellAlign cell_align(litehtml::flex_align_items a) {
    switch (a) {
    case litehtml::flex_align_items_center: return CellAlign::Middle;
    case litehtml::flex_align_items_end: case litehtml::flex_align_items_flex_end:
    case litehtml::flex_align_items_self_end: return CellAlign::Bottom;
    case litehtml::flex_align_items_baseline: return CellAlign::Baseline;
    default: return CellAlign::Top;
    }
}

// How the free space of the line is shared: before, between and after items.
struct Justify { float before = 0, between = 0, after = 0; };

Justify justify(litehtml::flex_justify_content value, std::size_t items, bool reversed) {
    switch (value) {
    case litehtml::flex_justify_content_center: return {1, 0, 1};
    case litehtml::flex_justify_content_flex_end: return reversed ? Justify{0, 0, 1} : Justify{1, 0, 0};
    case litehtml::flex_justify_content_end: case litehtml::flex_justify_content_right: return {1, 0, 0};
    case litehtml::flex_justify_content_start: case litehtml::flex_justify_content_left: return {0, 0, 1};
    case litehtml::flex_justify_content_space_between: return items > 1 ? Justify{0, 1, 0} : Justify{0, 0, 1};
    case litehtml::flex_justify_content_space_around: return {1, 2, 1};
    case litehtml::flex_justify_content_space_evenly: return {1, 1, 1};
    default: return reversed ? Justify{1, 0, 0} : Justify{0, 0, 1};
    }
}
} // namespace

namespace {
// The widest an author asks a descendant to be, in px; 0 without a request.
float asked_width(const Element& e, float height, int depth) {
    float width = 0;
    if (depth > 32) return width;
    for (const auto& child : e->children()) {
        if (std::dynamic_pointer_cast<litehtml::el_text>(child)) continue;
        const auto& css = child->css();
        if (css.get_display() == litehtml::display_none || out_of_line(child)) continue;
        const auto& own = css.get_width();
        if (!own.is_predefined() && own.units() != litehtml::css_units_percentage)
            width = std::max(width, own.calc_percent(0) +
                (css.get_box_sizing() == litehtml::box_sizing_border_box ? 0.f :
                 resolved_insets(css.get_padding(), 0).horizontal() +
                 border_rule(css.get_borders().left, detail::RuleSide::Left).size +
                 border_rule(css.get_borders().right, detail::RuleSide::Right).size));
        else if (tag_name(child) != "table") width = std::max(width, asked_width(child, height, depth + 1));
    }
    return width;
}

// Text that keeps its line however long it gets.
bool keeps_lines(const Element& e, int depth) {
    if (const auto space = e->css().get_white_space();
        space == litehtml::white_space_nowrap || space == litehtml::white_space_pre) {
        for (const auto& child : e->children())
            if (std::dynamic_pointer_cast<litehtml::el_text>(child) && !child->is_white_space()) return true;
    }
    if (depth > 32) return false;
    return std::ranges::any_of(e->children(), [&](const auto& child) {
        return !std::dynamic_pointer_cast<litehtml::el_text>(child) &&
               child->css().get_display() != litehtml::display_none && keeps_lines(child, depth + 1);
    });
}
} // namespace

bool scroll_box(const Element& e, const MediaContext& media) {
    if (media.axes.vertical() || media.panned == e.get()) return false;
    const auto& css = e->css();
    const auto overflow = css.get_overflow_x();
    if ((overflow != litehtml::overflow_auto && overflow != litehtml::overflow_scroll) ||
        css.get_display() == litehtml::display_inline)
        return false;
    return keeps_lines(e, 0) || asked_width(e, media.height, 0) > media.width;
}

// overflow-x: auto or scroll around content that may be wider: a cell as
// wide as the content needs, which the host pans within the box.
bool scroll_content(std::vector<Block>& blocks, const Element& container, const Style& style,
                    const MediaContext& media, std::size_t& cells) {
    if (!scroll_box(container, media)) return false;
    auto inside = media;
    inside.allow_noteref = false;
    inside.main_story = false;
    inside.multicolumn = false;
    inside.panned = container.get();
    inside.width = std::max(media.width, asked_width(container, media.height, 0));
    Block b;
    b.table = std::make_shared<Table>();
    auto& table = *b.table;
    table.width = table.room = table.planned = media.width;
    table.requested_width = inside.width > media.width ? inside.width : 0;
    table.scrolls = true;
    table.columns = 1;
    table.widths = {-1};
    table.shares = {-1};
    auto& cell = table.rows.emplace_back().cells.emplace_back();
    inline_block_content(cell.content, container, style, inside, inside.width, cells);
    blocks.push_back(std::move(b));
    return true;
}

// The items of a display:flex row, inside the container's own box. One line
// is a one-row table whose tracks follow the flexbox sizing rules; space
// between items (margins, justify-content) has tracks of its own. A wrapping
// container is a paragraph of atomic boxes, which break onto new lines.
bool flex_content(std::vector<Block>& blocks, const Element& container, const Style& style,
                  const MediaContext& media, std::size_t& cells) {
    if (!flex_row(container) || media.axes.vertical()) return false;
    auto items = flex_items(container);
    if (items.empty() || items.size() > 256) return false;
    const auto& css = container->css();
    media.runs.flex_rows.insert(container.get());
    const bool rtl = css.get_direction() == litehtml::direction_rtl;
    const bool reversed = (css.get_flex_direction() == litehtml::flex_direction_row_reverse) != rtl;

    auto inside = media;
    inside.allow_noteref = false;
    inside.main_story = false;
    inside.multicolumn = false;
    inside.cell = true;

    if (css.get_flex_wrap() != litehtml::flex_wrap_nowrap) {
        Block b;
        block_style(b, container, style, media.width);
        b.indent = 0;
        b.justify = false;
        switch (css.get_flex_justify_content()) {
        case litehtml::flex_justify_content_center: case litehtml::flex_justify_content_space_around:
        case litehtml::flex_justify_content_space_evenly: b.align = Alignment::Center; break;
        case litehtml::flex_justify_content_flex_end: b.align = reversed ? Alignment::Left : Alignment::Right; break;
        case litehtml::flex_justify_content_end: case litehtml::flex_justify_content_right:
            b.align = Alignment::Right; break;
        default: b.align = reversed ? Alignment::Right : Alignment::Left; break;
        }
        for (const auto& item : items) {
            if (item.text || replaced(tag_name(*item.child))) {
                collect_child(container, style, inside, b, item.child);
                continue;
            }
            b.pieces.emplace_back().inline_block = inline_block_box(*item.child, style, inside);
        }
        blocks.push_back(std::move(b));
        return true;
    }

    if (reversed) std::ranges::reverse(items);
    Block b;
    b.table = std::make_shared<Table>();
    auto& table = *b.table;
    table.width = media.width;
    auto& row = table.rows.emplace_back();
    // The items are aligned in the height of the container.
    const auto tall = [&](const litehtml::css_length& length) {
        if (length.is_predefined()) return 0.f;
        if (length.units() == litehtml::css_units_percentage)  // already resolved, or automatic
            return &length == &css.get_height() ? std::max(0.f, media.definite) : 0.f;
        const float value = resolved_length(length, 0);
        if (css.get_box_sizing() != litehtml::box_sizing_border_box) return value;
        const auto padding = media.media_insets(css.get_padding(), media.width);
        const auto& borders = css.get_borders();
        return std::max(0.f, value - padding.vertical() - border_rule(borders.top).size - border_rule(borders.bottom).size);
    };
    row.height = std::max(tall(css.get_height()), tall(css.get_min_height()));
    // Automatic margins take the free space before justify-content does, and
    // growing items before either.
    bool grows = false, automatic = false;
    for (const auto& item : items) {
        if (item.text) continue;
        const auto& ic = (*item.child)->css();
        grows |= ic.get_flex_grow() > 0;
        automatic |= ic.get_margins().left.is_predefined() || ic.get_margins().right.is_predefined();
    }
    const auto share = grows || automatic ? Justify{0, 0, 0}
                                          : justify(css.get_flex_justify_content(), items.size(), reversed);
    const auto space = [&](float size, float grow) {
        if (!(size > 0) && !(grow > 0)) return;
        if (!table.flex.empty() && table.flex.back().space) {
            table.flex.back().basis += std::max(0.f, size);
            table.flex.back().grow += grow;
            return;
        }
        auto& track = table.flex.emplace_back();
        track.space = true;
        track.basis = std::max(0.f, size);
        track.grow = grow;
        track.shrink = 0;
    };
    auto boxes = media;
    boxes.main_story = true;  // the pager paints items whole, wherever they are
    space(0, share.before);
    for (std::size_t n = 0; n < items.size(); ++n) {
        const auto& item = items[n];
        const auto& child = *item.child;
        const auto name = item.text ? std::string{} : tag_name(child);
        if (n) space(0, share.between);
        const bool boxed = !item.text && !replaced(name);
        detail::PageInsets margin;
        const auto* ic = item.text ? nullptr : &child->css();
        const auto auto_margin = [&](const litehtml::css_length& m) {
            return ic && m.is_predefined() && !grows ? 1.f : 0.f;
        };
        if (boxed) margin = media.media_insets(ic->get_margins(), media.width);
        if (ic) space(margin.left, auto_margin(ic->get_margins().left));
        auto& cell = row.cells.emplace_back();
        cell.column = table.flex.size();
        FlexTrack track;
        if (ic) {
            track.grow = std::max(0.f, float(ic->get_flex_grow()));
            track.shrink = std::max(0.f, float(ic->get_flex_shrink()));
        }
        if (!boxed) {
            block_style(cell.content, container, style, media.width);
            cell.content.indent = 0;
            collect_child(container, style, inside, cell.content, item.child);
            cell.align = cell_align(css.get_flex_align_items());
        } else {
            cell.padding = media.media_insets(ic->get_padding(), media.width);
            const auto& borders = ic->get_borders();
            cell.left = border_rule(borders.left, detail::RuleSide::Left);
            cell.right = border_rule(borders.right, detail::RuleSide::Right);
            cell.top = border_rule(borders.top, detail::RuleSide::Top);
            cell.bottom = border_rule(borders.bottom, detail::RuleSide::Bottom);
            cell.background = css_color(ic->get_bg().m_color);
            if (!inside.axes.vertical()) decorate_box(cell, child, boxes);
            const float frame = cell.padding.horizontal() + cell.left.size + cell.right.size;
            const float own = ic->get_box_sizing() == litehtml::box_sizing_border_box ? frame : 0;
            const auto length = [&](const litehtml::css_length& l) {
                return l.is_predefined() ? -1.f : std::max(0.f, resolved_length(l, media.width, -1) - own);
            };
            const float width = length(ic->get_width());
            track.basis = ic->get_flex_basis().is_predefined() ? width : length(ic->get_flex_basis());
            track.least = length(ic->get_min_width());
            track.most = length(ic->get_max_width());
            // Content may be squeezed as far as an author's width asks.
            if (track.least < 0 && width >= 0) track.content = width;
            const float height = resolved_length(ic->get_height(), media.height, -1);
            const float tall = cell.padding.vertical() + cell.top.size + cell.bottom.size;
            const bool border_box = ic->get_box_sizing() == litehtml::box_sizing_border_box;
            if (height > 0) cell.height = std::max(0.f, border_box ? height - tall : height);
            const auto self = ic->get_flex_align_self();
            const auto align = self == litehtml::flex_align_items_auto ? css.get_flex_align_items() : self;
            cell.align = cell_align(align);
            cell.fitted = !inside.axes.vertical() &&
                          (height > 0 || (align != litehtml::flex_align_items_stretch &&
                                          align != litehtml::flex_align_items_normal && align != litehtml::flex_align_items_auto));
            // Margins across the line stand inside the cell of a plain item.
            if (!(cell.background >> 24) && !cell.top.size && !cell.bottom.size && !cell.left.size && !cell.right.size) {
                cell.padding.top += std::max(0.f, margin.top);
                cell.padding.bottom += std::max(0.f, margin.bottom);
            }
            if (name == "table") {
                table_blocks(cell.content.child_blocks, child, style, inside, cells);
                for (auto& part : cell.content.child_blocks) {
                    if (part.table) part.table->margin_start = part.table->margin_end = part.table->align = 0;  // tracks beside it
                    fit_cell_child(part, inside);
                }
            } else {
                inline_block_content(cell.content, child, style, inside,
                                     std::max(1.f, (width >= 0 ? width : media.width - frame)), cells);
            }
        }
        table.flex.push_back(track);
        if (ic) space(margin.right, auto_margin(ic->get_margins().right));
    }
    space(0, share.after);
    table.columns = table.flex.size();
    blocks.push_back(std::move(b));
    return true;
}

} // namespace bookcore::html::typeset::dom
