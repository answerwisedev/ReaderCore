#include "table.h"
#include "render_item.h"
#include "element.h"
#include <algorithm>
#include <map>

namespace litehtml {
namespace {
int style_rank(border_style style) {
    switch(style) {
        case border_style_hidden: return 9;
        case border_style_double: return 8;
        case border_style_solid: return 7;
        case border_style_dashed: return 6;
        case border_style_dotted: return 5;
        case border_style_ridge: return 4;
        case border_style_outset: return 3;
        case border_style_groove: return 2;
        case border_style_inset: return 1;
        default: return 0;
    }
}
}
bool collapsed_border::wins_over(const collapsed_border& other) const {
    if(edge.style == border_style_hidden || other.edge.style == border_style_hidden)
        return edge.style == border_style_hidden && other.edge.style != border_style_hidden;
    if(edge.style == border_style_none || other.edge.style == border_style_none)
        return edge.style != border_style_none && other.edge.style == border_style_none;
    if(edge.width != other.edge.width) return edge.width > other.edge.width;
    if(edge.style != other.edge.style) return style_rank(edge.style) > style_rank(other.edge.style);
    if(priority != other.priority) return priority > other.priority;
    // The current layout is horizontal LTR. RTL grid ordering is a separate
    // missing capability, not a reason to choose the last-painted cell here.
    if(row != other.row) return row < other.row;
    return column < other.column;
}

void table_grid::resolve_collapsed_borders(const std::shared_ptr<render_item>& table) {
    const int rows = m_rows_count, cols = m_cols_count;
    if(!rows || !cols) return;
    m_horizontal_borders.assign((rows + 1) * cols, {});
    m_vertical_borders.assign(rows * (cols + 1), {});
    auto horizontal = [&](int r, int c) -> collapsed_border& { return m_horizontal_borders[r * cols + c]; };
    auto vertical = [&](int r, int c) -> collapsed_border& { return m_vertical_borders[r * (cols + 1) + c]; };
    auto merge = [](collapsed_border& target, const css_border& edge, int priority, int r, int c) {
        collapsed_border candidate{edge, priority, r, c};
        if(candidate.wins_over(target)) target = candidate;
    };
    auto perimeter = [&](const element::ptr& source, int r0, int r1, int c0, int c1, int priority) {
        if(r0 >= r1 || c0 >= c1) return;
        const auto& edges = source->css().get_borders();
        for(int c = c0; c < c1; ++c) {
            merge(horizontal(r0,c),edges.top,priority,r0,c0);
            merge(horizontal(r1,c),edges.bottom,priority,r0,c0);
        }
        for(int r = r0; r < r1; ++r) {
            merge(vertical(r,c0),edges.left,priority,r0,c0);
            merge(vertical(r,c1),edges.right,priority,r0,c0);
        }
    };
    perimeter(table->src_el(),0,rows,0,cols,0);

    // Column elements have no render boxes, but their original computed CSS
    // still participates. Stop at direct table/column-group children so nested
    // tables cannot donate border candidates to an ancestor.
    int next_col = 0;
    auto column_span = [cols](const element::ptr& el) {
        return bounded_table_span(el->get_attr("span","1"),std::min(1000,cols));
    };
    for(const auto& child : table->src_el()->children()) {
        const auto display = child->css().get_display();
        if(display == display_table_column) {
            const int end = std::min(cols,next_col + column_span(child));
            perimeter(child,0,rows,next_col,end,2); next_col = end;
        } else if(display == display_table_column_group) {
            const int start = next_col;
            for(const auto& column : child->children()) if(column->css().get_display() == display_table_column) {
                const int end = std::min(cols,next_col + column_span(column));
                perimeter(column,0,rows,next_col,end,2); next_col = end;
            }
            if(start == next_col) next_col = std::min(cols,start + column_span(child));
            perimeter(child,0,rows,start,next_col,1);
        }
    }
    std::map<element::ptr,std::pair<int,int>> groups;
    for(int r = 0; r < rows; ++r) {
        auto row = m_rows[r].el_row;
        perimeter(row->src_el(),r,r+1,0,cols,4);
        row->collapsed_borders({}); // Painted once by the table grid, not per cell.
        auto parent = row->src_el()->parent();
        if(parent && parent != table->src_el()) {
            const auto d = parent->css().get_display();
            if(d == display_table_row_group || d == display_table_header_group || d == display_table_footer_group) {
                auto inserted = groups.emplace(parent,std::make_pair(r,r+1));
                if(!inserted.second) inserted.first->second.second = r+1;
            }
        }
        for(int c = 0; c < cols; ++c) if(auto& cell = m_cells[r][c]; cell.el)
            perimeter(cell.el->src_el(),r,std::min(rows,r+cell.rowspan),c,std::min(cols,c+cell.colspan),5);
    }
    for(const auto& group : groups) perimeter(group.first,group.second.first,group.second.second,0,cols,3);

    // A spanning cell has no internal edges, including row/column borders.
    for(int r = 0; r < rows; ++r) for(int c = 0; c < cols; ++c) if(auto& cell = m_cells[r][c]; cell.el) {
        const int r1 = std::min(rows,r+cell.rowspan), c1 = std::min(cols,c+cell.colspan);
        for(int y = r+1; y < r1; ++y) for(int x = c; x < c1; ++x) horizontal(y,x) = {};
        for(int y = r; y < r1; ++y) for(int x = c+1; x < c1; ++x) vertical(y,x) = {};
    }
    for(int r = 0; r < rows; ++r) for(int c = 0; c < cols; ++c) if(auto& cell = m_cells[r][c]; cell.el) {
        const int r1 = std::min(rows,r+cell.rowspan), c1 = std::min(cols,c+cell.colspan);
        margins half;
        for(int x = c; x < c1; ++x) {
            half.top = std::max(half.top,horizontal(r,x).width()/2);
            half.bottom = std::max(half.bottom,horizontal(r1,x).width()/2);
        }
        for(int y = r; y < r1; ++y) {
            half.left = std::max(half.left,vertical(y,c).width()/2);
            half.right = std::max(half.right,vertical(y,c1).width()/2);
        }
        cell.borders = half;
        cell.el->collapsed_borders(half);
    }
    margins outer;
    outer.left = vertical(0,0).width()/2;
    outer.right = vertical(0,cols).width()/2;
    for(int c = 0; c < cols; ++c) {
        outer.top = std::max(outer.top,horizontal(0,c).width()/2);
        outer.bottom = std::max(outer.bottom,horizontal(rows,c).width()/2);
        m_columns[c].border_left = m_columns[c].border_right = 0;
    }
    for(auto& row : m_rows) row.border_top = row.border_bottom = 0;
    table->collapsed_borders(outer);
    table->set_paddings({});
}
}
