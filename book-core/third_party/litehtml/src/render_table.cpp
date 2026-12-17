#include "render_table.h"
#include "document.h"
#include "document_container.h"
#include "iterators.h"
#include <algorithm>
#include <array>
#include <cmath>


litehtml::render_item_table::render_item_table(std::shared_ptr<element> _src_el) :
        render_item(std::move(_src_el)),
        m_border_spacing_x(0),
        m_border_spacing_y(0)
{
}

litehtml::rendered_width litehtml::render_item_table::_render(pixel_t x, pixel_t y,
															  const containing_block_context& containing_block_size,
															  formatting_context* fmt_ctx, bool /*second_pass*/)
{
	if(!m_grid)
		return {0, 0};
	const auto available_outer_width = containing_block_size.float_available_width.value_or(
		static_cast<pixel_t>(containing_block_size.render_width));
	m_horizontal_viewport_width = std::max(0.f,
		available_outer_width - m_margins.left - m_margins.right);

	containing_block_context self_size = calculate_containing_block_context(containing_block_size);
	const bool fixed = css().get_table_layout() == table_layout_fixed &&
		self_size.width.type != containing_block_context::cbc_value_type_auto;

    // Calculate table spacing
    pixel_t table_width_spacing = 0;
    if (src_el()->css().get_border_collapse() == border_collapse_separate)
    {
        table_width_spacing = m_border_spacing_x * (m_grid->cols_count() + 1);
    }
    else
    {
        table_width_spacing = 0;

        if (m_grid->cols_count())
        {
            table_width_spacing -= std::min(border_left(), m_grid->column(0).border_left);
            table_width_spacing -= std::min(border_right(), m_grid->column(m_grid->cols_count() - 1).border_right);
        }

        for (int col = 1; col < m_grid->cols_count(); col++)
        {
            table_width_spacing -= std::min(m_grid->column(col).border_left, m_grid->column(col - 1).border_right);
        }
    }


    if(!fixed)
    {
    // Calculate the minimum content width (MCW) of each cell: the formatted content may span any number of lines but may not overflow the cell box.
    // If the specified 'width' (W) of the cell is greater than MCW, W is the minimum cell width. A value of 'auto' means that MCW is the minimum
    // cell width.
    //
    // Also, calculate the "maximum" cell width of each cell: formatting the content without breaking lines other than where explicit line breaks occur.

    if (m_grid->cols_count() == 1 && self_size.width.type != containing_block_context::cbc_value_type_auto)
    {
        for (int row = 0; row < m_grid->rows_count(); row++)
        {
            table_cell* cell = m_grid->cell(0, row);
            if (cell && cell->el)
            {
				auto rw =
					cell->el->render(0, 0, self_size.new_width(self_size.render_width - table_width_spacing), fmt_ctx);
				cell->min_width = rw.min_width;
				cell->max_width = rw.natural_width;
			}
		}
	} else
	{
		for(int row = 0; row < m_grid->rows_count(); row++)
		{
			for(int col = 0; col < m_grid->cols_count(); col++)
			{
				table_cell* cell = m_grid->cell(col, row);
				if(cell && cell->el)
				{
					if(!m_grid->column(col).css_width.is_predefined() &&
					   m_grid->column(col).css_width.units() != css_units_percentage)
					{
						pixel_t css_w = m_grid->column(col).css_width.calc_percent(self_size.width);
						// Column slots hold the cell border box; author width is
						// content-box unless box-sizing explicitly says otherwise.
						css_w += cell->el->content_offset_width() - cell->el->box_sizing_width();
						pixel_t el_w	= cell->el->render(0, 0, self_size.new_width(css_w), fmt_ctx).natural_width;
						cell->min_width = cell->max_width = std::max(css_w, el_w);
						cell->el->pos().width =
							cell->min_width - cell->el->content_offset_left() - cell->el->content_offset_right();
					} else
					{
						// calculate minimum content width
						cell->min_width =
							cell->el->render(0, 0, self_size.new_width(cell->el->content_offset_width()), fmt_ctx)
								.natural_width;
						// calculate maximum content width
						// A spanning cell owns its internal spacing (or collapsed
						// overlaps). Only the gaps outside that cell reduce its
						// available width. This also applies on shrink-to-fit's
						// second pass, which otherwise wraps one extra character.
						pixel_t available = self_size.render_width - table_width_spacing;
						for(int c = col + 1; c < std::min(col + cell->colspan, m_grid->cols_count()); ++c)
							available += src_el()->css().get_border_collapse() == border_collapse_separate ?
								m_border_spacing_x : -std::min(m_grid->column(c - 1).border_right, m_grid->column(c).border_left);
						cell->max_width =
							cell->el
								->render(0, 0, self_size.new_width(available),
										 fmt_ctx)
								.natural_width;
					}
				}
			}
		}
	}

	// For each column, determine a maximum and minimum column width from the cells that span only that column.
	// The minimum is that required by the cell with the largest minimum cell width (or the column 'width', whichever is
	// larger).
	// The maximum is that required by the cell with the largest maximum cell width (or the column 'width', whichever is
	// larger).

	for(int col = 0; col < m_grid->cols_count(); col++)
	{
		m_grid->column(col).max_width = 0;
		m_grid->column(col).min_width = 0;
		for(int row = 0; row < m_grid->rows_count(); row++)
		{
			if(m_grid->cell(col, row)->colspan <= 1)
			{
				m_grid->column(col).max_width =
					std::max(m_grid->column(col).max_width, m_grid->cell(col, row)->max_width);
				m_grid->column(col).min_width =
					std::max(m_grid->column(col).min_width, m_grid->cell(col, row)->min_width);
			}
		}
	}

	// For each cell that spans more than one column, increase the minimum widths of the columns it spans so that
	// together,
	// they are at least as wide as the cell. Do the same for the maximum widths.
	// If possible, widen all spanned columns by approximately the same amount.

	for(int col = 0; col < m_grid->cols_count(); col++)
	{
		for(int row = 0; row < m_grid->rows_count(); row++)
		{
			if(m_grid->cell(col, row)->colspan > 1)
            {
                pixel_t max_total_width = m_grid->column(col).max_width;
                pixel_t min_total_width = m_grid->column(col).min_width;
                for (int col2 = col + 1; col2 < col + m_grid->cell(col, row)->colspan; col2++)
                {
                    max_total_width += m_grid->column(col2).max_width;
                    min_total_width += m_grid->column(col2).min_width;
                    // The same internal gap/overlap used during final layout
                    // must enter colspan intrinsic constraints as well.
                    const pixel_t gap = src_el()->css().get_border_collapse() == border_collapse_separate ?
                        m_border_spacing_x : -std::min(m_grid->column(col2 - 1).border_right, m_grid->column(col2).border_left);
                    max_total_width += gap;
                    min_total_width += gap;
                }
                if (min_total_width < m_grid->cell(col, row)->min_width)
                {
                    m_grid->distribute_min_width(m_grid->cell(col, row)->min_width - min_total_width, col, col + m_grid->cell(col, row)->colspan - 1);
                }
                if (max_total_width < m_grid->cell(col, row)->max_width)
                {
                    m_grid->distribute_max_width(m_grid->cell(col, row)->max_width - max_total_width, col, col + m_grid->cell(col, row)->colspan - 1);
                }
            }
        }
    }

    // If the 'table' or 'inline-table' element's 'width' property has a computed value (W) other than 'auto', the used width is the
    // greater of W, CAPMIN, and the minimum width required by all the columns plus cell spacing or borders (MIN).
    // If the used width is greater than MIN, the extra width should be distributed over the columns.
    //
    // If the 'table' or 'inline-table' element has 'width: auto', the used width is the greater of the table's containing block width,
    // CAPMIN, and MIN. However, if either CAPMIN or the maximum width required by the columns plus cell spacing or borders (MAX) is
    // less than that of the containing block, use max(MAX, CAPMIN).


    } // Automatic layout's intrinsic passes are unnecessary for fixed columns.

    pixel_t table_width = 0;
    pixel_t min_table_width = 0;
    pixel_t max_table_width = 0;

    // A caption belongs to the table wrapper, not a column. Measure its
    // min-content outer width in an isolated formatting context; a long word
    // must enlarge the grid, but a breakable title must not force max-content.
    // Intrinsic passes never publish a normal-flow viewport frontier.
    if (!m_caption_min_outer_width)
    {
        pixel_t outer_width = 0;
        for (auto& caption : m_grid->captions())
        {
            outer_width = std::max(outer_width,
                caption->render(0, 0, self_size.new_width(0), nullptr, true).natural_width);
        }
        // A render tree belongs to one immutable document/style snapshot.
        // Cell/nested-table shrink-to-fit passes reuse this width; it depends
        // on neither the eventual grid width nor its current table insets.
        m_caption_min_outer_width = outer_width;
    }
    // CAPMIN measures the caption margin box against the table border box.
    // Column widths and table_width below are table content-box dimensions.
    const pixel_t table_frame_width = m_padding.width() + m_borders.width();
    const pixel_t caption_min_width =
        std::max(pixel_t(0), *m_caption_min_outer_width - table_frame_width);
    const pixel_t available_grid_width =
        std::max(pixel_t(self_size.render_width), caption_min_width) - table_width_spacing;

    if(fixed)
    {
        const int count = m_grid->cols_count();
        std::vector<std::optional<pixel_t>> widths(count);
        std::vector<bool> percentages(count, false);
        const auto available = std::max(0.f, available_grid_width);
        for(int col = 0; col < count; ++col)
        {
            const auto& width = m_grid->column(col).css_width;
            if(!width.is_predefined())
            {
                widths[col] = std::max(0.f, width.calc_percent(available));
                percentages[col] = width.units() == css_units_percentage;
            }
        }
        // Only the first row supplies cell constraints; later rows never enter
        // intrinsic sizing. A spanning border box also owns its internal gaps.
        for(int col = 0; col < count; ++col)
        {
            const auto* cell = m_grid->cell(col, 0);
            if(!cell || !cell->el || cell->el->css().get_width().is_predefined()) continue;
            const int end = std::min(count, col + cell->colspan);
            const auto& width = cell->el->css().get_width();
            auto remaining = width.calc_percent(available) +
                cell->el->content_offset_width() - cell->el->box_sizing_width();
            for(int c = col; c < end; ++c)
            {
                if(c > col) remaining -= css().get_border_collapse() == border_collapse_separate ?
                    m_border_spacing_x : -std::min(m_grid->column(c - 1).border_right, m_grid->column(c).border_left);
            }
            // Divide across the complete span first. Explicit col widths win
            // over their share; do not give that share to another column.
            for(int c = col; c < end; ++c)
                if(!widths[c])
                {
                    widths[c] = std::max(0.f, remaining / (end - col));
                    percentages[c] = width.units() == css_units_percentage;
                }
        }
        // Pixel constraints can enlarge a fixed table; percentage constraints
        // divide its remaining grid space rather than recursively enlarging it.
        // Keep these groups separate so a mixed px/% table does not scale the
        // author's absolute columns when percentages are over-constrained.
        pixel_t absolute_total = 0, percentage_total = 0;
        int unspecified = 0;
        int percentage_count = 0;
        for(int col = 0; col < count; ++col)
        {
            if(!widths[col]) ++unspecified;
            else if(percentages[col]) { percentage_total += *widths[col]; ++percentage_count; }
            else if(*widths[col] > 0) absolute_total += *widths[col];
        }
        const auto grid_width = std::max(absolute_total, available);
        const auto absolute_room = std::max(0.f, grid_width - percentage_total);
        const auto absolute_scale = absolute_total > 0 && !unspecified ?
            std::max(1.f, absolute_room / absolute_total) : 1.f;
        const auto percentage_room = std::max(0.f, grid_width - absolute_total * absolute_scale);
        const auto percentage_scale = percentage_total > 0 &&
            (percentage_total > percentage_room || !unspecified) ? percentage_room / percentage_total : 1.f;
        const auto auto_width = unspecified ?
            std::max(0.f, percentage_room - percentage_total * percentage_scale) / unspecified : 0.f;
        for(int col = 0; col < count; ++col)
        {
            const auto used = !widths[col] ? auto_width : percentages[col] ?
                (percentage_total > 0 ? *widths[col] * percentage_scale :
                    (!unspecified ? percentage_room / std::max(1, percentage_count) : 0.f)) :
                (absolute_total > 0 ? *widths[col] * absolute_scale :
                    (!unspecified && !percentage_count ? grid_width / std::max(1, count) : 0.f));
            auto& column = m_grid->column(col);
            column.width = column.min_width = column.max_width = used;
        }
        table_width = min_table_width = max_table_width = grid_width;
    }
    else if (self_size.width.type == containing_block_context::cbc_value_type_absolute)
    {
        table_width = m_grid->calc_table_width(available_grid_width, false, min_table_width, max_table_width);
    }
    else
    {
        table_width = m_grid->calc_table_width(available_grid_width, self_size.width.type == containing_block_context::cbc_value_type_auto, min_table_width, max_table_width);
    }

    min_table_width += table_width_spacing;
    max_table_width += table_width_spacing;
    table_width += table_width_spacing;
    if (table_width < caption_min_width)
    {
        m_grid->distribute_width(caption_min_width - table_width, 0, m_grid->cols_count() - 1);
        table_width = caption_min_width;
    }
    min_table_width = std::max(min_table_width, caption_min_width);
    max_table_width = std::max(max_table_width, caption_min_width);
    m_grid->calc_horizontal_positions(m_borders, src_el()->css().get_border_collapse(), m_border_spacing_x);

    bool row_span_found = false;
    m_first_row_baseline.reset();
    std::vector<std::optional<pixel_t>> row_baselines(m_grid->rows_count());
    const auto baseline_aligned = [](const std::shared_ptr<render_item>& cell) {
        const auto align = cell->css().get_vertical_align();
        // CSS2 table cells treat sub/super/text-top/text-bottom and lengths
        // as baseline, rather than applying inline vertical-align offsets.
        return align != va_top && align != va_middle && align != va_bottom;
    };
    const auto cell_baseline = [](const std::shared_ptr<render_item>& cell) {
        const auto baseline = cell->get_in_flow_baseline();
        return baseline.value_or(cell->content_offset_top() + cell->pos().height);
    };

    // render cells with computed width
    for (int row = 0; row < m_grid->rows_count(); row++)
    {
        m_grid->row(row).height = 0;
        // Cell boxes are table-relative; the row is a style container, not an
        // additional translated coordinate system. Reset transient row state
        // on every intrinsic/final pass so DOM anchors match painted cells.
        m_grid->row(row).el_row->pos().y = 0;
        for (int col = 0; col < m_grid->cols_count(); col++)
        {
            table_cell* cell = m_grid->cell(col, row);
            if (cell->el)
            {
                int span_col = col + cell->colspan - 1;
                if (span_col >= m_grid->cols_count())
                {
                    span_col = m_grid->cols_count() - 1;
                }
                // Reconstruct from local sizes, not two accumulated positions:
                // right-left loses low bits in later columns and can make a
                // max-content cell narrower than the text measured for it.
                pixel_t cell_width = m_grid->column(col).width;
                for(int c = col + 1; c <= span_col; ++c)
                {
                    cell_width += m_grid->column(c).width;
                    if(src_el()->css().get_border_collapse() == border_collapse_separate)
                        cell_width += m_border_spacing_x;
                    else
                        cell_width -= std::min(m_grid->column(c - 1).border_right, m_grid->column(c).border_left);
                }

                //if (cell->el->pos().width != cell_width - cell->el->content_offset_left() -
				//									 cell->el->content_offset_right())
                {
                    cell->el->render(m_grid->column(col).left, 0, self_size.new_width(cell_width), fmt_ctx, true);
                    cell->el->pos().width = cell_width - cell->el->content_offset_left() -
							cell->el->content_offset_right();
                }
                /*else
                {
                    cell->el->pos().x = m_grid->column(col).left + cell->el->content_offset_left();
                }*/

                // Cells are initially rendered with auto height so content can
                // grow. Their author height is still a minimum for row sizing;
                // otherwise even height:40px on an empty cell collapses to zero.
                const auto& css_height = cell->el->css().get_height();
                if (!css_height.is_predefined() && css_height.units() != css_units_percentage)
                    cell->el->pos().height = std::max(cell->el->pos().height,
                        css_height.val() - cell->el->box_sizing_height());

                if (cell->rowspan <= 1)
                {
                    m_grid->row(row).height = std::max(m_grid->row(row).height, cell->el->height());
                }
                else
                {
                    row_span_found = true;
                }

            }
        }
    }

    // First align baseline cells and derive the row's minimum from both sides
    // of that baseline. max(cell height) alone loses the extra extent when one
    // cell has the largest ascent/top padding and another the largest descent.
    for(int row = 0; row < m_grid->rows_count(); ++row)
    {
        auto& baseline = row_baselines[row];
        for(int col = 0; col < m_grid->cols_count(); ++col)
        {
            const auto cell = m_grid->cell(col, row);
            if(cell->el && baseline_aligned(cell->el))
                baseline = std::max(baseline.value_or(0.f), cell_baseline(cell->el));
        }
        if(!baseline) continue;
        m_grid->row(row).height = std::max(m_grid->row(row).height, *baseline);
        for(int col = 0; col < m_grid->cols_count(); ++col)
        {
            const auto cell = m_grid->cell(col, row);
            if(cell->el && cell->rowspan <= 1 && baseline_aligned(cell->el))
                m_grid->row(row).height = std::max(m_grid->row(row).height,
                    cell->el->height() + *baseline - cell_baseline(cell->el));
        }
    }

    if (row_span_found)
    {
        for (int col = 0; col < m_grid->cols_count(); col++)
        {
            for (int row = 0; row < m_grid->rows_count(); row++)
            {
                table_cell* cell = m_grid->cell(col, row);
                if (cell->el)
                {
                    int span_row = row + cell->rowspan - 1;
                    if (span_row >= m_grid->rows_count())
                    {
                        span_row = m_grid->rows_count() - 1;
                    }
                    if (span_row != row)
                    {
                        pixel_t h = 0;
                        for (int i = row; i <= span_row; i++)
                        {
                            h += m_grid->row(i).height;
                            if(i != row)
                            {
                                if(src_el()->css().get_border_collapse() == border_collapse_separate)
                                    h += m_border_spacing_y;
                                else
                                    h -= std::min(m_grid->row(i - 1).border_bottom, m_grid->row(i).border_top);
                            }
                        }
                        const pixel_t shift = baseline_aligned(cell->el) && row_baselines[row] ?
                            *row_baselines[row] - cell_baseline(cell->el) : 0;
                        const pixel_t required = cell->el->height() + shift;
                        if (h < required)
                        {
                            m_grid->row(span_row).height += required - h;
                        }
                    }
                }
            }
        }
    }

    // Calculate vertical table spacing
    pixel_t table_height_spacing = 0;
    if (src_el()->css().get_border_collapse() == border_collapse_separate)
    {
        table_height_spacing = m_border_spacing_y * (m_grid->rows_count() + 1);
    }
    else
    {
        table_height_spacing = 0;

        if (m_grid->rows_count())
        {
            table_height_spacing -= std::min(border_top(), m_grid->row(0).border_top);
            table_height_spacing -= std::min(border_bottom(), m_grid->row(m_grid->rows_count() - 1).border_bottom);
        }

        for (int row = 1; row < m_grid->rows_count(); row++)
        {
            table_height_spacing -= std::min(m_grid->row(row).border_top, m_grid->row(row - 1).border_bottom);
        }
    }


    // calculate block height
    pixel_t block_height = 0;
	if(self_size.height.type != containing_block_context::cbc_value_type_auto && self_size.height > 0)
	{
		block_height = self_size.height - (m_padding.height() + m_borders.height());
	}

    // calculate minimum height from m_css.get_min_height()
    pixel_t min_height = 0;
    if (!src_el()->css().get_min_height().is_predefined() && src_el()->css().get_min_height().units() == css_units_percentage)
    {
		min_height = src_el()->css().get_min_height().calc_percent(containing_block_size.height);
    }
    else
    {
        min_height = (pixel_t)src_el()->css().get_min_height().val();
    }

    pixel_t minimum_table_height = std::max(block_height, min_height);

    m_grid->calc_rows_height(minimum_table_height - table_height_spacing, m_border_spacing_y);
    m_grid->calc_vertical_positions(m_borders, src_el()->css().get_border_collapse(), m_border_spacing_y);

    pixel_t table_height = 0;

    // place cells vertically
    for (int col = 0; col < m_grid->cols_count(); col++)
    {
        for (int row = 0; row < m_grid->rows_count(); row++)
        {
            table_cell* cell = m_grid->cell(col, row);
            if (cell->el)
            {
                int span_row = row + cell->rowspan - 1;
                if (span_row >= m_grid->rows_count())
                {
                    span_row = m_grid->rows_count() - 1;
                }
                // Capture the intrinsic baseline before allocating the span
                // height; an empty cell's baseline is its intrinsic content edge.
                const pixel_t baseline_shift = baseline_aligned(cell->el) && row_baselines[row] ?
                    *row_baselines[row] - cell_baseline(cell->el) : 0;
                cell->el->pos().y = m_grid->row(row).top + cell->el->content_offset_top();
                cell->el->pos().height = m_grid->row(span_row).bottom - m_grid->row(row).top -
						cell->el->content_offset_top() -
										 cell->el->content_offset_bottom();
                table_height = std::max(table_height, m_grid->row(span_row).bottom);
                cell->el->apply_vertical_align(baseline_shift);
            }
        }
    }

    if (src_el()->css().get_border_collapse() == border_collapse_collapse)
    {
        if (m_grid->rows_count())
        {
            table_height -= std::min(border_bottom(), m_grid->row(m_grid->rows_count() - 1).border_bottom);
        }
    }
    else
    {
        table_height += m_border_spacing_y;
    }

    // Render table captions
    // Table border doesn't round the caption, so we have to start caption in the border position
    pixel_t top_captions = -border_top() - m_padding.top;

    for (auto& caption : m_grid->captions())
    {
		if(caption->css().get_caption_side() == caption_side_top)
		{
			caption->render(-border_left() - m_padding.left, top_captions,
                self_size.new_width(table_width + table_frame_width), fmt_ctx);
			top_captions += caption->height();
		}
    }

    // The caption's margin box sits outside the table border/padding box.
    // Restore those insets before moving the grid, even if an intermediate
    // caption extent happened to cancel the negative starting inset exactly.
    top_captions += border_top() + m_padding.top;
    m_grid->top_captions_height(top_captions);

    if (top_captions != 0)
    {
        // Move table cells to the bottom side
        for (int row = 0; row < m_grid->rows_count(); row++)
        {
            for (int col = 0; col < m_grid->cols_count(); col++)
            {
                table_cell* cell = m_grid->cell(col, row);
                if (cell->el)
                {
                    cell->el->pos().y += top_captions;
                }
            }
        }
    }

	pixel_t bottom_captions = 0;

	for (auto& caption : m_grid->captions())
	{
		if(caption->css().get_caption_side() == caption_side_bottom)
		{
			caption->render(-border_left() - m_padding.left,
                table_height + top_captions + m_padding.bottom + border_bottom() + bottom_captions,
                self_size.new_width(table_width + table_frame_width), fmt_ctx);
			bottom_captions += caption->height();
		}
	}
    m_grid->bottom_captions_height(bottom_captions);

    if(m_grid->rows_count())
    {
        pixel_t baseline = row_baselines.front().value_or(0.f);
        if(!row_baselines.front())
            for(int col = 0; col < m_grid->cols_count(); ++col)
            {
                const auto cell = m_grid->cell(col, 0);
                if(cell->el) baseline = std::max(baseline,
                    cell->el->pos().y + cell->el->pos().height - m_grid->row(0).top - top_captions);
            }
        m_first_row_baseline = content_offset_top() + top_captions + m_grid->row(0).top + baseline;
    }

	m_pos.move_to(x + content_offset_left(), y + content_offset_top());
	m_pos.width = table_width;
	m_pos.height = table_height + top_captions + bottom_captions;

	if(self_size.width.type != containing_block_context::cbc_value_type_absolute)
	{
		rendered_width ret;
		ret.natural_width = ret.min_width = std::min(table_width, max_table_width) + content_offset_width();
		return ret;
	}
	return {table_width + content_offset_width(), table_width + content_offset_width()};
}

std::shared_ptr<litehtml::render_item> litehtml::render_item_table::init()
{
    // Initialize Grid
    m_caption_min_outer_width.reset();

    go_inside_table 		table_selector;
    table_rows_selector		row_selector;
    table_cells_selector	cell_selector;

    elements_iterator row_iter(false, &table_selector, &row_selector);

    std::vector<std::shared_ptr<render_item>> row_items;
    bool rows_omitted = false;
    row_iter.process(shared_from_this(), [&](std::shared_ptr<render_item>& el, iterator_item_type) {
        if(int(row_items.size()) < table_grid::maximum_grid_rows) row_items.push_back(el);
        else rows_omitted = true;
    });
    const auto document = src_el()->get_document();
    const int reserved_grid_slots = document->reserve_table_grid_slots(table_grid::maximum_grid_slots);
    m_grid = std::make_unique<table_grid>(int(row_items.size()), reserved_grid_slots);
    if(rows_omitted) m_grid->note_resource_budget_exceeded();
    std::vector<int> group_rows(row_items.size());
    int group_end = int(row_items.size());
    for(int r = int(row_items.size()) - 1; r >= 0; --r) {
        if(r + 1 < int(row_items.size()) && row_items[r]->src_el()->parent() != row_items[r+1]->src_el()->parent()) group_end = r+1;
        group_rows[r] = group_end-r;
    }
    for(int r = 0; r < int(row_items.size()); ++r)
        {
            const auto& el = row_items[r];
            if(!m_grid->begin_row(el)) break;


            elements_iterator cell_iter(true, &table_selector, &cell_selector);
            cell_iter.process(el, [&](std::shared_ptr<render_item>& el, iterator_item_type item_type)
                {
					if(item_type != iterator_item_type_end_parent)
					{
						if(m_grid->can_add_cell())
						{
							el = el->init();
							m_grid->add_cell(el,group_rows[r]);
						} else
						{
							m_grid->note_resource_budget_exceeded();
						}
					}
                });
        }

    for (auto& el : m_children)
    {
        if (el->src_el()->css().get_display() == display_table_caption)
        {
            el = el->init();
            m_grid->captions().push_back(el);
        }
    }

    std::vector<css_length> columns;
    const bool fixed_columns = css().get_table_layout() == table_layout_fixed && !css().get_width().is_predefined();
    const auto append_columns = [&](const element::ptr& column, const css_length& inherited_width) {
        const auto& own = column->css().get_width();
        const auto width = own.is_predefined() ? inherited_width : own;
        const int span = bounded_table_span(column->get_attr("span", "1"), 1000);
        const int available = m_grid->column_budget() - int(columns.size());
        const int retained = std::max(0, std::min(span, available));
        for(int i = 0; i < retained; ++i) columns.push_back(width);
        if(retained < span) m_grid->note_resource_budget_exceeded();
    };
    for(const auto& child : src_el()->children())
    {
        if(child->css().get_display() == display_table_column)
            append_columns(child, css_length::predef_value());
        else if(child->css().get_display() == display_table_column_group)
        {
            bool has_column = false;
            for(const auto& column : child->children()) if(column->css().get_display() == display_table_column)
            {
                has_column = true;
                // A colgroup with actual col children is not an implicit
                // width:inherit declaration in fixed layout. Explicit CSS
                // inheritance has already resolved into the child's own width.
                append_columns(column, fixed_columns ? css_length::predef_value() : child->css().get_width());
            }
            if(!has_column) append_columns(child, css_length::predef_value());
        }
    }
    m_grid->finish(columns, fixed_columns);
    document->commit_table_grid_slots(reserved_grid_slots, m_grid->dense_grid_slots());
    if(m_grid->resource_budget_exceeded())
    {
        document->container()->report_layout_warning(m_grid->document_budget_constrained() ?
            "Table grid document resource budget exceeded (65536 total slots; 32768 per table, 256 columns, 4096 rows); spans were reduced or excess table content was omitted" :
            "Table grid resource budget exceeded (32768 slots, 256 columns, 4096 rows); spans were reduced or excess table content was omitted");
    }
    if(src_el()->css().get_border_collapse() == border_collapse_collapse)
    {
        m_grid->resolve_collapsed_borders(shared_from_this());
    }

	if(src_el()->css().get_border_collapse() == border_collapse_separate)
	{
		auto fm = css().get_font_metrics();
		document::ptr doc = src_el()->get_document();
		m_border_spacing_x = doc->to_pixels(src_el()->css().get_border_spacing_x(), fm, 0);
		m_border_spacing_y = doc->to_pixels(src_el()->css().get_border_spacing_y(), fm, 0);
	} else
	{
		m_border_spacing_x	= 0;
		m_border_spacing_y	= 0;
	}

    src_el()->add_render(shared_from_this());

    return shared_from_this();
}

void litehtml::render_item_table::get_fragmentation_breaks(
    std::vector<fragmentation_boundary>& breaks, pixel_t content_offset,
    bool avoid_inside) const
{
    if(!m_grid || m_grid->rows_count() < 1) return;
    const bool table_avoid = avoid_inside ||
        src_el()->css().get_break_inside() == fragmentation_break_avoid;
    const auto stronger = combine_fragmentation_break;

    const auto rowspan_boundaries = rowspan_boundary_states(content_offset);
    const auto internal_boundaries = cell_fragmentation_boundaries(content_offset);
    breaks.insert(breaks.end(), internal_boundaries.begin(), internal_boundaries.end());

    if(m_grid->rows_count() < 2) return;
    for(int boundary = 1; boundary < m_grid->rows_count(); ++boundary)
    {
        // A crossing rowspan must certify this exact edge. Keep a certified
        // crossing as Avoid so a fitting span still moves as one object; the
        // shared oversized-run policy may relax it only when necessary.
        const int rowspan_state = rowspan_boundaries[static_cast<std::size_t>(boundary)];
        if(rowspan_state < 0) continue;

        const auto& previous = m_grid->row(boundary - 1).el_row;
        const auto& next = m_grid->row(boundary).el_row;
        auto rule = table_avoid ? fragmentation_break_avoid : fragmentation_break_auto;
        if(rowspan_state > 0) rule = stronger(rule, fragmentation_break_avoid);
        rule = stronger(rule, previous->src_el()->css().get_break_after());
        rule = stronger(rule, next->src_el()->css().get_break_before());

        const auto previous_group = previous->src_el()->parent();
        const auto next_group = next->src_el()->parent();
        if(previous_group == next_group && previous_group &&
            previous_group->css().get_break_inside() == fragmentation_break_avoid)
            rule = stronger(rule, fragmentation_break_avoid);
        if(previous_group != next_group)
        {
            if(previous_group) rule = stronger(rule, previous_group->css().get_break_after());
            if(next_group) rule = stronger(rule, next_group->css().get_break_before());
        }

        breaks.push_back({content_offset + m_grid->top_captions_height() +
            m_grid->row(boundary - 1).bottom, rule});
    }
}

std::vector<litehtml::fragmentation_boundary>
litehtml::render_item_table::cell_fragmentation_boundaries(
    pixel_t content_offset) const
{
    if(!m_grid || m_grid->rows_count() < 1) return {};
    const auto stronger = combine_fragmentation_break;
    struct cell_boundaries
    {
        std::vector<fragmentation_boundary> values;
    };
    std::vector<cell_boundaries> cells;
    std::vector<std::vector<std::size_t>> active(
        static_cast<std::size_t>(m_grid->rows_count()));

    // The table grid is already bounded. Build one boundary list per originating
    // cell, then reference it from every row band covered by rowspan. This avoids
    // recomputing a long spanning cell once per row.
    for(int row = 0; row < m_grid->rows_count(); ++row)
        for(int column = 0; column < m_grid->cols_count(); ++column)
        {
            const auto* cell = m_grid->cell(column, row);
            if(!cell || !cell->el) continue;
            cell_boundaries entry;
            cell->el->get_fragmentation_breaks(
                entry.values, content_offset + cell->el->pos().y, true);
            std::stable_sort(entry.values.begin(), entry.values.end(),
                [](const auto& left, const auto& right) {
                    return left.position < right.position;
                });
            const std::size_t index = cells.size();
            cells.push_back(std::move(entry));
            const int end = std::min(m_grid->rows_count(), row + cell->rowspan);
            for(int covered = row; covered < end; ++covered)
                active[static_cast<std::size_t>(covered)].push_back(index);
        }

    std::vector<fragmentation_boundary> result;
    const pixel_t row_origin = content_offset + m_grid->top_captions_height();
    for(int row = 0; row < m_grid->rows_count(); ++row)
    {
        const auto& row_item = m_grid->row(row).el_row;
        const auto group = row_item ? row_item->src_el()->parent() : nullptr;
        const auto display = group ? group->css().get_display() : display_none;
        if(group && (display == display_table_header_group ||
            display == display_table_footer_group || group->tag() == _thead_ ||
            group->tag() == _tfoot_)) continue;
        const pixel_t row_top = row_origin + m_grid->row(row).top;
        const pixel_t row_bottom = row_origin + m_grid->row(row).bottom;
        std::vector<fragmentation_boundary> common;
        bool first_cell = true;
        for(const auto index : active[static_cast<std::size_t>(row)])
        {
            std::vector<fragmentation_boundary> safe;
            for(auto boundary : cells[index].values)
            {
                if(boundary.position <= row_top + .01f ||
                    boundary.position >= row_bottom - .01f) continue;
				if(!is_forced_fragmentation_break(boundary.rule))
                    boundary.rule = fragmentation_break_avoid;
                if(!safe.empty() &&
                    std::abs(safe.back().position - boundary.position) < .01f)
                    safe.back().rule = stronger(safe.back().rule, boundary.rule);
                else safe.push_back(boundary);
            }
            if(safe.empty()) { common.clear(); first_cell = false; break; }
            if(first_cell)
            {
                common = std::move(safe);
                first_cell = false;
                continue;
            }
            std::vector<fragmentation_boundary> intersection;
            intersection.reserve(std::min(common.size(), safe.size()));
            std::size_t left = 0, right = 0;
            while(left < common.size() && right < safe.size())
            {
                const float delta = common[left].position - safe[right].position;
                if(std::abs(delta) < .01f)
                {
                    intersection.push_back({common[left].position,
                        stronger(common[left].rule, safe[right].rule)});
                    ++left;
                    ++right;
                }
                else if(delta < 0) ++left;
                else ++right;
            }
            common = std::move(intersection);
            if(common.empty()) break;
        }
        if(!first_cell) result.insert(result.end(), common.begin(), common.end());
    }
    return result;
}

std::vector<int> litehtml::render_item_table::rowspan_boundary_states(
    pixel_t content_offset) const
{
    if(!m_grid) return {};
    std::vector<int> states(static_cast<std::size_t>(m_grid->rows_count() + 1));
    const pixel_t row_origin = content_offset + m_grid->top_captions_height();
    for(int row = 0; row < m_grid->rows_count(); ++row)
        for(int column = 0; column < m_grid->cols_count(); ++column)
        {
            const auto* cell = m_grid->cell(column, row);
            if(!cell || !cell->el || cell->rowspan <= 1) continue;
            const int end = std::min(m_grid->rows_count(), row + cell->rowspan);
            std::vector<fragmentation_boundary> internal;
            cell->el->get_fragmentation_breaks(
                internal, content_offset + cell->el->pos().y, true);
            std::sort(internal.begin(), internal.end(), [](const auto& left, const auto& right) {
                return left.position < right.position;
            });
            for(int boundary = row + 1; boundary < end; ++boundary)
            {
                auto& state = states[static_cast<std::size_t>(boundary)];
                if(state < 0) continue;
                const pixel_t edge = row_origin + m_grid->row(boundary - 1).bottom;
                const auto found = std::lower_bound(
                    internal.begin(), internal.end(), edge - .01f,
                    [](const fragmentation_boundary& value, pixel_t target) {
                        return value.position < target;
                    });
                if(found == internal.end() || std::abs(found->position - edge) >= .01f)
                    state = -1;
                else state = 1;
            }
        }
    return states;
}

void litehtml::render_item_table::get_table_fragmentation_contexts(
    std::vector<table_fragmentation_context>& contexts,
    pixel_t content_x, pixel_t content_y) const
{
    if(m_grid && m_grid->rows_count() >= 2)
    {
        std::shared_ptr<element> header_group;
        std::shared_ptr<element> footer_group;
        int header_first = -1, header_last = -1;
        int footer_first = -1, footer_last = -1;
        for(int row = 0; row < m_grid->rows_count(); ++row)
        {
            const auto& row_item = m_grid->row(row).el_row;
            const auto group = row_item ? row_item->src_el()->parent() : nullptr;
            const auto display = group ? group->css().get_display() : display_none;
            // Preserve the source table-section semantic as well as the
            // computed display. Table fix-up may wrap/move render items, but
            // an authored THEAD/TFOOT remains the authoritative EPUB intent.
            const bool is_header = group &&
                (display == display_table_header_group || group->tag() == _thead_);
            const bool is_footer = group &&
                (display == display_table_footer_group || group->tag() == _tfoot_);
            if(is_header && !header_group)
            {
                header_group = group;
                header_first = header_last = row;
            }
            else if(group == header_group) header_last = row;
            if(is_footer && !footer_group)
            {
                footer_group = group;
                footer_first = footer_last = row;
            }
            else if(group == footer_group) footer_last = row;
        }

		const bool has_header = header_first >= 0 && header_last >= header_first;
		const bool has_footer = footer_first >= 0 && footer_last >= footer_first;
		{
			const pixel_t row_origin = content_y + m_grid->top_captions_height();
			const auto rowspan_boundaries = rowspan_boundary_states(content_y);
			table_fragmentation_context context;
			context.key = reinterpret_cast<uint_ptr>(this);
			const pixel_t border_box_width =
				m_pos.width + m_padding.width() + m_borders.width();
			context.table_left = content_x - m_padding.left - m_borders.left;
			context.table_right = context.table_left + border_box_width;
			context.table_top = row_origin + m_grid->row(0).top;
			context.table_bottom = row_origin +
				m_grid->row(m_grid->rows_count() - 1).bottom;
			if(has_header)
			{
				context.header_top = row_origin + m_grid->row(header_first).top;
				context.header_bottom = row_origin + m_grid->row(header_last).bottom;
			}
			if(has_footer)
			{
				context.footer_top = row_origin + m_grid->row(footer_first).top;
				context.footer_bottom = row_origin + m_grid->row(footer_last).bottom;
			}
			const int continuation_begin = has_header ? header_last + 1 : 1;
			const int continuation_end = has_footer ? footer_first : m_grid->rows_count();
			for(int boundary = continuation_begin; boundary < continuation_end; ++boundary)
			{
				if(boundary <= 0 ||
					rowspan_boundaries[static_cast<std::size_t>(boundary)] < 0) continue;
				context.continuation_positions.push_back(
					row_origin + m_grid->row(boundary - 1).bottom);
			}
			const pixel_t continuation_start = has_header ?
				context.header_bottom : context.table_top;
			const pixel_t continuation_limit = has_footer ?
				context.footer_top : context.table_bottom;
			for(const auto& boundary : cell_fragmentation_boundaries(content_y))
			{
				if(boundary.position < continuation_start - .01f ||
					boundary.position >= continuation_limit - .01f) continue;
				context.continuation_positions.push_back(boundary.position);
			}
            std::sort(context.continuation_positions.begin(),
                context.continuation_positions.end());
            context.continuation_positions.erase(std::unique(
                context.continuation_positions.begin(),
                context.continuation_positions.end(), [](pixel_t left, pixel_t right) {
                    return std::abs(left - right) < .01f;
                }), context.continuation_positions.end());
            if(!context.continuation_positions.empty())
                contexts.push_back(std::move(context));
        }
    }

    // A cell may itself contain another table. Keep those contexts independent
    // so a future fragment compositor can choose the exact active continuation.
    render_item::get_table_fragmentation_contexts(contexts, content_x, content_y);
}

void litehtml::render_item_table::draw_children(uint_ptr hdc, pixel_t x, pixel_t y, const position* clip, draw_flag flag, int zindex)
{
    if (!m_grid) return;
	const pixel_t border_box_width = m_pos.width + m_padding.width() + m_borders.width();
	const bool horizontally_scrollable = m_horizontal_viewport_width > 0 &&
		border_box_width > m_horizontal_viewport_width + .5f;
	if(horizontally_scrollable)
	{
		const position viewport(
			x + m_pos.x - m_padding.left - m_borders.left,
			y + m_pos.y - m_padding.top - m_borders.top,
			m_horizontal_viewport_width,
			m_pos.height + m_padding.height() + m_borders.height());
		src_el()->get_document()->container()->begin_horizontal_scroll_region(
			reinterpret_cast<uint_ptr>(this), viewport, border_box_width);
	}

    position pos = m_pos;
    pos.x += x;
    pos.y += y;
    for (auto& caption : m_grid->captions())
    {
        if (flag == draw_block)
        {
            caption->src_el()->draw(hdc, pos.x, pos.y, clip, caption);
        }
        caption->draw_children(hdc, pos.x, pos.y, clip, flag, zindex);
        if (flag == draw_outlines) caption->draw_outline(hdc, pos.x, pos.y, clip);
    }
    // The grid draws rows directly, bypassing the normal render-tree walk
    // through thead/tbody/tfoot. Paint the group below its rows, with a single
    // positioning area even when a background crosses multiple rows.
    if (flag == draw_block && m_grid->cols_count() > 0)
    {
        for (int first = 0, end; first < m_grid->rows_count(); first = end)
        {
            const auto group = m_grid->row(first).el_row->src_el()->parent();
            end = first + 1;
            while (end < m_grid->rows_count() &&
                   m_grid->row(end).el_row->src_el()->parent() == group) ++end;
            if (!group) continue;
            const auto display = group->css().get_display();
            if (display != display_table_header_group && display != display_table_row_group &&
                display != display_table_footer_group) continue;
            const auto* bg = group->get_background(true);
            const auto item = m_grid->row(first).el_row->parent();
            if (!bg || !item || group->css().get_visibility() != visibility_visible) continue;
            const pixel_t left = m_grid->column(0).left;
            const pixel_t top = m_grid->row(first).top;
            const position bounds(pos.x + left, pos.y + m_grid->top_captions_height() + top,
                m_grid->column(m_grid->cols_count() - 1).right - left,
                m_grid->row(end - 1).bottom - top);
            if (!bounds.does_intersect(clip)) continue;
            auto* container = group->get_document()->container();
            for (int i = bg->get_layers_number() - 1; i >= 0; --i)
            {
                background_layer layer;
                if (!bg->get_layer(i, bounds, group.get(), item, layer)) continue;
                if (src_el()->css().get_border_collapse() == border_collapse_collapse ||
                    (m_border_spacing_x == 0 && m_border_spacing_y == 0))
                {
                    bg->draw_layer(hdc, i, layer, container);
                    continue;
                }
                // Only the table's own background is visible in border spacing.
                for (int row = first; row < end; ++row)
                    for (int col = 0; col < m_grid->cols_count(); ++col)
                    {
                        const auto& cell = m_grid->cell(col, row)->el;
                        if (!cell) continue;
                        auto box = cell->get_draw_content_box();
                        box += cell->get_paddings();
                        box += cell->get_borders();
                        box.x += pos.x;
                        box.y += pos.y;
                        if (!box.does_intersect(clip)) continue;
                        layer.clip_box = box;
                        bg->draw_layer(hdc, i, layer, container);
                    }
            }
        }
    }
    for (int row = 0; row < m_grid->rows_count(); row++)
    {
        if (flag == draw_block)
        {
            m_grid->row(row).el_row->src_el()->draw_background(hdc, pos.x, pos.y, clip, m_grid->row(row).el_row);
        }
        for (int col = 0; col < m_grid->cols_count(); col++)
        {
            table_cell* cell = m_grid->cell(col, row);
            if (cell->el)
            {
                if (flag == draw_block)
                {
                    cell->el->src_el()->draw(hdc, pos.x, pos.y, clip, cell->el);
                }
                cell->el->draw_children(hdc, pos.x, pos.y, clip, flag, zindex);
                if (flag == draw_outlines) cell->el->draw_outline(hdc, pos.x, pos.y, clip);
            }
        }
        if (flag == draw_outlines) m_grid->row(row).el_row->draw_outline(hdc, pos.x, pos.y, clip);
    }
    if(flag == draw_block && has_collapsed_borders()) draw_collapsed_borders(hdc,pos.x,pos.y,clip);
	if(horizontally_scrollable)
		src_el()->get_document()->container()->end_horizontal_scroll_region();
}

void litehtml::render_item_table::draw_collapsed_borders(uint_ptr hdc, pixel_t x, pixel_t y, const position* clip)
{
    const int rows = m_grid->rows_count(), cols = m_grid->cols_count();
    if(!rows || !cols) return;
    struct segment
    {
        position box;
        const collapsed_border* edge;
        int start, end;
        bool horizontal;
        pixel_t boundary;
    };
    struct vertex { std::array<int,4> edges{}; int count = 0; };
    std::vector<segment> segments;
    std::vector<vertex> vertices((rows+1)*(cols+1));
    const auto vx = [&](int c) { return x + (c < cols ? m_grid->column(c).left : m_grid->column(cols-1).right); };
    const auto vy = [&](int r) { return y + m_grid->top_captions_height() + (r < rows ? m_grid->row(r).top : m_grid->row(rows-1).bottom); };
    const auto vw = [&](int r, int c) {
        return std::max(r > 0 ? m_grid->vertical_border(r-1,c).width() : 0.f,
                        r < rows ? m_grid->vertical_border(r,c).width() : 0.f);
    };
    const auto hw = [&](int r, int c) {
        return std::max(c > 0 ? m_grid->horizontal_border(r,c-1).width() : 0.f,
                        c < cols ? m_grid->horizontal_border(r,c).width() : 0.f);
    };
    auto add = [&](position box, const collapsed_border& edge, int start, int end,
                   bool horizontal, pixel_t boundary = 0) {
        if(edge.width() <= 0) return;
        const int id = int(segments.size());
        segments.push_back({box,&edge,start,end,horizontal,boundary});
        vertices[start].edges[vertices[start].count++] = id;
        vertices[end].edges[vertices[end].count++] = id;
    };
    for(int r=0;r<=rows;++r) for(int c=0;c<cols;++c) {
        const auto& edge=m_grid->horizontal_border(r,c);
        const auto left=vx(c)-vw(r,c)/2, right=vx(c+1)+vw(r,c+1)/2;
        const auto boundary = vy(r);
        add({left,boundary-edge.width()/2,right-left,edge.width()},edge,
            r*(cols+1)+c,r*(cols+1)+c+1,true,boundary);
    }
    for(int r=0;r<rows;++r) for(int c=0;c<=cols;++c) {
        const auto& edge=m_grid->vertical_border(r,c);
        const auto top=vy(r)-hw(r,c)/2, bottom=vy(r+1)+hw(r+1,c)/2;
        add({vx(c)-edge.width()/2,top,edge.width(),bottom-top},edge,r*(cols+1)+c,(r+1)*(cols+1)+c,false);
    }
    auto container=src_el()->get_document()->container();
    // Resolve junction ownership as well as shared edges. Collinear pieces of
    // one grid line never overlap. Equal-paint perpendicular lines share the
    // junction without either edge arbitrarily winning.
    for(int id=0;id<int(segments.size());++id) {
        const auto& current=segments[id];
        if(!current.box.does_intersect(clip) || !current.edge->edge.color.alpha) continue;
        std::vector<position> pieces{current.box};
        for(int endpoint : {current.start,current.end}) for(int n=0;n<vertices[endpoint].count;++n) {
            const int other_id=vertices[endpoint].edges[n];
            if(other_id==id) continue;
            const auto& other=segments[other_id];
            if(current.horizontal != other.horizontal && current.edge->edge.width == other.edge->edge.width &&
               current.edge->edge.style == other.edge->edge.style && current.edge->edge.color == other.edge->edge.color)
                continue;
            const bool wins=other.edge->wins_over(*current.edge) ||
                (!current.edge->wins_over(*other.edge) && other_id < id);
            if(!wins) continue;
            std::vector<position> remainder;
            for(const auto& piece:pieces) {
                const auto overlap=piece.intersect(other.box);
                if(overlap.width<=0 || overlap.height<=0) { remainder.push_back(piece); continue; }
                if(overlap.y>piece.y) remainder.emplace_back(piece.x,piece.y,piece.width,overlap.y-piece.y);
                if(overlap.bottom()<piece.bottom()) remainder.emplace_back(piece.x,overlap.bottom(),piece.width,piece.bottom()-overlap.bottom());
                if(overlap.x>piece.x) remainder.emplace_back(piece.x,overlap.y,overlap.x-piece.x,overlap.height);
                if(overlap.right()<piece.right()) remainder.emplace_back(overlap.right(),overlap.y,piece.right()-overlap.right(),overlap.height);
            }
            pieces=std::move(remainder);
        }
        auto edge=current.edge->edge;
        if(edge.style==border_style_inset) edge.style=border_style_ridge;
        if(edge.style==border_style_outset) edge.style=border_style_groove;
        for(const auto& piece:pieces) {
            if(current.horizontal)
                container->begin_table_fragment_edge(
                    reinterpret_cast<uint_ptr>(this), current.boundary);
            if(edge.style==border_style_solid) {
                background_layer layer; layer.border_box=layer.clip_box=layer.origin_box=piece;
                container->draw_solid_fill(hdc,layer,edge.color);
            } else {
                borders paint;
                if(current.horizontal) paint.top=edge; else paint.left=edge;
                container->set_clip(piece,{});
                container->draw_borders(hdc,paint,current.box,false);
                container->del_clip();
            }
            if(current.horizontal) container->end_table_fragment_edge();
        }
    }
}

litehtml::position litehtml::render_item_table::get_draw_content_box() const
{
    auto bounds = m_pos;
    if(m_grid)
    {
        bounds.y += m_grid->top_captions_height();
        bounds.height -= m_grid->top_captions_height() + m_grid->bottom_captions_height();
    }
    return bounds;
}

void litehtml::render_item_table_row::get_inline_boxes( position::vector& boxes ) const
{
	position pos;
	for(auto& el : m_children)
	{
		if(el->src_el()->css().get_display() == display_table_cell)
		{
			pos.x		= el->left() + el->margin_left();
			pos.y		= el->top() - m_padding.top - m_borders.top;

			pos.width	= el->right() - pos.x - el->margin_right() - el->margin_left();
			pos.height	= el->height() + m_padding.top + m_padding.bottom + m_borders.top + m_borders.bottom;

			boxes.push_back(pos);
		}
	}
}
