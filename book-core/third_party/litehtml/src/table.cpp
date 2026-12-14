#include "html.h"
#include "table.h"
#include "element.h"
#include "render_item.h"
#include "types.h"

int litehtml::bounded_table_span(const char* text, int maximum, bool allow_zero)
{
	while(*text == ' ' || *text == '\t' || *text == '\n' || *text == '\r' || *text == '\f') ++text;
	if(*text == '+') ++text;
	if(*text < '0' || *text > '9') return 1;
	int value = 0;
	while(*text >= '0' && *text <= '9') value = std::min(maximum, value * 10 + (*text++ - '0'));
	return value == 0 && !allow_zero ? 1 : value;
}

litehtml::table_grid::table_grid(int source_rows, int slot_budget) :
	m_rows_count(0),
	m_cols_count(0),
	m_slot_budget(std::max(0, std::min(slot_budget, maximum_grid_slots))),
	m_row_budget(std::min(maximum_grid_rows, m_slot_budget)),
	m_column_budget(0),
	m_document_budget_constrained(slot_budget < maximum_grid_slots),
	m_resource_budget_exceeded(false),
	m_top_captions_height(0),
	m_bottom_captions_height(0)
{
	const int retained_rows = std::max(0, std::min(source_rows, m_row_budget));
	if(source_rows > m_row_budget) m_resource_budget_exceeded = true;
	if(retained_rows > 0)
		m_column_budget = std::min(maximum_grid_columns, m_slot_budget / retained_rows);
	else if(source_rows <= 0)
		m_column_budget = std::min(maximum_grid_columns, m_slot_budget);
	m_cells.reserve(retained_rows);
	m_rows.reserve(retained_rows);
	m_rowspan_ends.reserve(m_column_budget);
}

bool litehtml::table_grid::can_add_cell() const
{
	if(m_cells.empty()) return false;
	const int row = int(m_cells.size()) - 1;
	int column = int(m_cells.back().size());
	while(column < m_column_budget && is_rowspanned(row, column)) ++column;
	return column < m_column_budget;
}

bool litehtml::table_grid::add_cell(const std::shared_ptr<render_item>& el, int remaining_group_rows)
{
	if(!can_add_cell())
	{
		m_resource_budget_exceeded = true;
		return false;
	}

	table_cell cell;
	cell.el = el;
	cell.colspan = bounded_table_span(el->src_el()->get_attr("colspan", "1"),1000);
	const int rows = bounded_table_span(el->src_el()->get_attr("rowspan", "1"),65534,true);
	cell.rowspan = rows == 0 ? remaining_group_rows : std::min(rows,remaining_group_rows);
	cell.borders	= el->get_borders();

	while(int(m_cells.back().size()) < m_column_budget &&
		is_rowspanned(int(m_cells.size()) - 1, int(m_cells.back().size())))
	{
		m_cells.back().emplace_back();
	}
	const int available_columns = m_column_budget - int(m_cells.back().size());
	if(cell.colspan > available_columns)
	{
		cell.colspan = available_columns;
		m_resource_budget_exceeded = true;
	}
	const int end_col = int(m_cells.back().size()) + cell.colspan;
	if(int(m_rowspan_ends.size()) < end_col) m_rowspan_ends.resize(end_col);
	for(int c = int(m_cells.back().size()); c < end_col; ++c)
		m_rowspan_ends[c] = int(m_cells.size()) - 1 + cell.rowspan;

	m_cells.back().push_back(cell);
	for(int i = 1; i < cell.colspan; i++)
	{
		table_cell empty_cell;
		m_cells.back().push_back(empty_cell);
	}
	return true;
}


bool litehtml::table_grid::begin_row(const std::shared_ptr<render_item>& row)
{
	if(int(m_cells.size()) >= m_row_budget)
	{
		m_resource_budget_exceeded = true;
		return false;
	}
	std::vector<table_cell> r;
	m_cells.push_back(r);
	
	m_rows.emplace_back(0, row);
	return true;
}


bool litehtml::table_grid::is_rowspanned( int r, int c ) const
{
	return c < int(m_rowspan_ends.size()) && m_rowspan_ends[c] > r;
}

void litehtml::table_grid::finish(const std::vector<css_length>& columns, bool fixed)
{
	m_rows_count	= (int) m_cells.size();
	m_cols_count	= std::min(int(columns.size()), m_column_budget);
	if(int(columns.size()) > m_column_budget) m_resource_budget_exceeded = true;
	for(auto& cell : m_cells)
	{
		m_cols_count = std::max(m_cols_count, (int) cell.size());
	}
	for(auto& cell : m_cells)
	{
		cell.resize(m_cols_count);
	}

	m_columns.clear();
	for(int i = 0; i < m_cols_count; i++)
	{
		m_columns.emplace_back(0, 0);
		if(i < int(columns.size())) m_columns.back().css_width = columns[i];
	}

	for(int col = 0; col < m_cols_count; col++)
	{
		for(int row = 0; row < m_rows_count; row++)
		{
			if(cell(col, row)->el)
			{
				// find minimum left border width
				if(m_columns[col].border_left != 0)
				{
					m_columns[col].border_left = std::min(m_columns[col].border_left, cell(col, row)->borders.left);
				} else
				{
					m_columns[col].border_left = cell(col, row)->borders.left;
				}
				// find minimum right border width
				if(m_columns[col].border_right != 0)
				{
					m_columns[col].border_right = std::min(m_columns[col].border_right, cell(col, row)->borders.right);
				} else
				{
					m_columns[col].border_right = cell(col, row)->borders.right;
				}
				// find minimum top border width
				if(m_rows[row].border_top != 0)
				{
					m_rows[row].border_top = std::min(m_rows[row].border_top, cell(col, row)->borders.top);
				} else
				{
					m_rows[row].border_top = cell(col, row)->borders.top;
				}
				// find minimum bottom border width
				if(m_rows[row].border_bottom != 0)
				{
					m_rows[row].border_bottom = std::min(m_rows[row].border_bottom, cell(col, row)->borders.bottom);
				} else
				{
					m_rows[row].border_bottom = cell(col, row)->borders.bottom;
				}
			}

			if(!fixed && cell(col, row)->el && cell(col, row)->colspan <= 1)
			{
				if (!cell(col, row)->el->src_el()->css().get_width().is_predefined() && m_columns[col].css_width.is_predefined())
				{
					m_columns[col].css_width = cell(col, row)->el->src_el()->css().get_width();
				}
			}
		}
	}

	if(fixed) return; // Preserve every cell's original author width for first-row sizing.
	for(int col = 0; col < m_cols_count; col++)
	{
		for(int row = 0; row < m_rows_count; row++)
		{
			if(cell(col, row)->el && cell(col, row)->colspan == 1)
			{
				cell(col, row)->el->src_el()->css_w().set_width(m_columns[col].css_width);
			}
		}
	}
}

litehtml::table_cell* litehtml::table_grid::cell( int t_col, int t_row )
{
	if(t_col >= 0 && t_col < m_cols_count && t_row >= 0 && t_row < m_rows_count)
	{
		return &m_cells[t_row][t_col];
	}
	return nullptr;
}

void litehtml::table_grid::distribute_max_width( pixel_t width, int start, int end )
{
	table_column_accessor_max_width selector;
	distribute_width(width, start, end, &selector);
}

void litehtml::table_grid::distribute_min_width( pixel_t width, int start, int end )
{
	table_column_accessor_min_width selector;
	distribute_width(width, start, end, &selector);
}

void litehtml::table_grid::distribute_width( pixel_t width, int start, int end, table_column_accessor* acc )
{
	if(!(start >= 0 && start < m_cols_count && end >= 0 && end < m_cols_count))
	{
		return;
	}

	pixel_t cols_width = 0;
	for(int col = start; col <= end; col++)
	{
		cols_width += m_columns[col].max_width;
	}

	pixel_t add = width / (end - start + 1);
	pixel_t added_width = 0;
	for(int col = start; col <= end; col++)
	{
		if(cols_width != 0)
		{
			add = width * (m_columns[col].max_width / cols_width);
		}
		added_width += add;
		acc->get(m_columns[col]) += add;
	}
	if(added_width < width)
	{
		acc->get(m_columns[start]) += width - added_width;
	}
}

void litehtml::table_grid::distribute_width( pixel_t width, int start, int end )
{
	if(!(start >= 0 && start < m_cols_count && end >= 0 && end < m_cols_count))
	{
		return;
	}

	std::vector<table_column*> distribute_columns;

	for(int step = 0; step < 3; step++)
	{
		distribute_columns.clear();

		switch(step)
		{
		case 0:
			{
				// distribute between the columns with width == auto
				for(int col = start; col <= end; col++)
				{
					if(m_columns[col].css_width.is_predefined())
					{
						distribute_columns.push_back(&m_columns[col]);
					}
				}
			}
			break;
		case 1:
			{
				// distribute between the columns with percents
				for(int col = start; col <= end; col++)
				{
					if(!m_columns[col].css_width.is_predefined() && m_columns[col].css_width.units() == css_units_percentage)
					{
						distribute_columns.push_back(&m_columns[col]);
					}
				}
			}
			break;
		case 2:
			{
				//well distribute between all columns
				for(int col = start; col <= end; col++)
				{
					distribute_columns.push_back(&m_columns[col]);
				}
			}
			break;
		}

		pixel_t added_width = 0;

		if(!distribute_columns.empty() || step == 2)
		{
			pixel_t cols_width = 0;
			for(const auto& column : distribute_columns)
			{
				cols_width += column->max_width - column->min_width;
			}

			if(cols_width != 0)
			{
				pixel_t add = width / (pixel_t) distribute_columns.size();
				for(const auto& column : distribute_columns)
				{
					add = width * ((column->max_width - column->min_width) / cols_width);
					if(column->width + add >= column->min_width)
					{
						column->width	+= add;
						added_width		+= add;
					} else
					{
						added_width	+= (column->width - column->min_width) * (add / abs(add));
						column->width = column->min_width;
					}
				}
				if(added_width < width && step)
				{
					distribute_columns.front()->width += width - added_width;
					added_width = width;
				}
			} else
			{
				// With no min-to-max flexibility, grow in proportion to the
				// intrinsic widths. If all are zero, share equally. The old
				// last-column-only fallback collapsed empty sibling columns.
				pixel_t total = 0;
				for(const auto* column : distribute_columns) total += column->max_width;
				for(size_t i = 0; i < distribute_columns.size(); ++i)
				{
					const pixel_t share = total > 0 ? width * (distribute_columns[i]->max_width / total) :
						width / pixel_t(distribute_columns.size());
					const pixel_t add = i + 1 == distribute_columns.size() ? width - added_width : share;
					distribute_columns[i]->width += add;
					added_width += add;
				}
			}
		}

		if(added_width == width)
		{
			break;
		} else
		{
			width -= added_width;
		}
	}
}

litehtml::pixel_t litehtml::table_grid::calc_table_width(pixel_t block_width, bool is_auto, pixel_t& min_table_width, pixel_t& max_table_width)
{
	//pixel_t table_width = 0;

	min_table_width = 0; // MIN
	max_table_width = 0; // MAX

	pixel_t cur_width = 0;
	pixel_t max_w = 0;
	pixel_t min_w = 0;

	for(int col = 0; col < m_cols_count; col++)
	{
		min_table_width += m_columns[col].min_width;
		max_table_width += m_columns[col].max_width;

		if(!m_columns[col].css_width.is_predefined())
		{
			m_columns[col].width = m_columns[col].css_width.calc_percent(block_width);
			m_columns[col].width = std::max(m_columns[col].width, m_columns[col].min_width);
		} else
		{
			m_columns[col].width = m_columns[col].min_width;
			max_w += m_columns[col].max_width;
			min_w += m_columns[col].min_width;
		}

		cur_width += m_columns[col].width;
	}

	if(cur_width == block_width)
	{
		return cur_width;
	}

	if(cur_width < block_width)
	{
		if(cur_width - min_w + max_w <= block_width)
		{
			cur_width = 0;
			for(int col = 0; col < m_cols_count; col++)
			{
				if(m_columns[col].css_width.is_predefined())
				{
					m_columns[col].width = m_columns[col].max_width;
				}
				cur_width += m_columns[col].width;
			}
			if(cur_width == block_width || is_auto)
			{
				return cur_width;
			}
		}
		distribute_width(block_width - cur_width, 0, m_cols_count - 1);
		cur_width = 0;
		for(int col = 0; col < m_cols_count; col++)
		{
			cur_width += m_columns[col].width;
		}
	} else
	{
		pixel_t fixed_width = 0;
		float percent = 0;
		for(int col = 0; col < m_cols_count; col++)
		{
			if(!m_columns[col].css_width.is_predefined() && m_columns[col].css_width.units() == css_units_percentage)
			{
				percent += m_columns[col].css_width.val();
			} else
			{
				fixed_width += m_columns[col].width;
			}
		}
		auto scale = (float) (100.0 / percent);
		cur_width = 0;
		for(int col = 0; col < m_cols_count; col++)
		{
			if(!m_columns[col].css_width.is_predefined() && m_columns[col].css_width.units() == css_units_percentage)
			{
				css_length w;
				w.set_value(m_columns[col].css_width.val() * scale, css_units_percentage);
				m_columns[col].width = w.calc_percent(block_width - fixed_width);
				if(m_columns[col].width < m_columns[col].min_width)
				{
					m_columns[col].width = m_columns[col].min_width;
				}
			}
			cur_width += m_columns[col].width;
		}
		// If the table is still too wide shrink columns with % widths
		if(cur_width > block_width)
		{
			while(true)
			{
				bool shrunk = false;
				for(int col = 0; col < m_cols_count; col++)
				{
					if(!m_columns[col].css_width.is_predefined() && m_columns[col].css_width.units() == css_units_percentage)
					{
						if(m_columns[col].width > m_columns[col].min_width)
						{
							m_columns[col].width--;
							cur_width--;
							shrunk = true;
							if(cur_width == block_width)
							{
								break;
							}
						}
					}
				}
				if(cur_width == block_width || !shrunk)
				{
					break;
				}
			}
		}
	}
	return cur_width;
}

void litehtml::table_grid::clear()
{
	m_rowspan_ends.clear();
	m_horizontal_borders.clear();
	m_vertical_borders.clear();
	m_rows_count	= 0;
	m_cols_count	= 0;
	m_resource_budget_exceeded = false;
	m_cells.clear();
	m_columns.clear();
	m_rows.clear();
}

void litehtml::table_grid::calc_horizontal_positions( const margins& table_borders, border_collapse bc, pixel_t bdr_space_x)
{
	if(bc == border_collapse_separate)
	{
		pixel_t left = bdr_space_x;
		for(int i = 0; i < m_cols_count; i++)
		{
			m_columns[i].left	= left;
			m_columns[i].right	= m_columns[i].left + m_columns[i].width;
			left = m_columns[i].right + bdr_space_x;
		}
	} else
	{
		pixel_t left = 0;
		if(m_cols_count)
		{
			left -= std::min(table_borders.left, m_columns[0].border_left);
		}
		for(int i = 0; i < m_cols_count; i++)
		{
			if(i > 0)
			{
				left -= std::min(m_columns[i - 1].border_right, m_columns[i].border_left);
			}

			m_columns[i].left	= left;
			m_columns[i].right	= m_columns[i].left + m_columns[i].width;
			left = m_columns[i].right;
		}
	}
}

void litehtml::table_grid::calc_vertical_positions( const margins& table_borders, border_collapse bc, pixel_t bdr_space_y )
{
	if(bc == border_collapse_separate)
	{
		pixel_t top = bdr_space_y;
		for(int i = 0; i < m_rows_count; i++)
		{
			m_rows[i].top		= top;
			m_rows[i].bottom	= m_rows[i].top + m_rows[i].height;
			top = m_rows[i].bottom + bdr_space_y;
		}
	} else
	{
		pixel_t top = 0;
		if(m_rows_count)
		{
			top -= std::min(table_borders.top, m_rows[0].border_top);
		}
		for(int i = 0; i < m_rows_count; i++)
		{
			if(i > 0)
			{
				top -= std::min(m_rows[i - 1].border_bottom, m_rows[i].border_top);
			}

			m_rows[i].top		= top;
			m_rows[i].bottom	= m_rows[i].top + m_rows[i].height;
			top = m_rows[i].bottom;
		}
	}
}

void litehtml::table_grid::calc_rows_height(pixel_t blockHeight, pixel_t /*borderSpacingY*/)
{
	pixel_t min_table_height = 0;

	// compute vertical size inferred by cells
	for (auto& row : m_rows)
	{
		if (!row.css_height.is_predefined())
		{
			if (row.css_height.units() != css_units_percentage)
			{
				if (row.height < (pixel_t)row.css_height.val())
				{
					row.height = (pixel_t)row.css_height.val();
				}
			}
		}
		row.min_height = row.height;
		min_table_height += row.height;
	}

	//min_table_height += borderSpacingY * ((int) m_rows.size() + 1);

	if (blockHeight > min_table_height)
	{
		pixel_t extra_height = blockHeight - min_table_height;
		int auto_count = 0; // number of rows with height=auto
		for (auto& row : m_rows)
		{
			if (!row.css_height.is_predefined() && row.css_height.units() == css_units_percentage)
			{
				row.height = row.css_height.calc_percent(blockHeight);
				if (row.height < row.min_height)
				{
					row.height = row.min_height;
				}

				extra_height -= row.height - row.min_height;

				if (extra_height <= 0) break;
			}
			else if (row.css_height.is_predefined())
			{
				auto_count++;
			}
		}
		if (extra_height > 0)
		{
			if (auto_count)
			{
				// distribute height to the rows with height=auto
				pixel_t extra_row_height = extra_height / (pixel_t) auto_count;
				for (auto& row : m_rows)
				{
					if (row.css_height.is_predefined())
					{
						row.height += extra_row_height;
					}
				}
			}
			else
			{
				// We don't have rows with height=auto, so distribute height to all rows
				if (!m_rows.empty())
				{
					pixel_t extra_row_height = extra_height / (pixel_t) m_rows.size();
					for (auto& row : m_rows)
					{
						row.height += extra_row_height;
					}
				}
			}
		}
		else if (extra_height < 0)
		{
			extra_height = -extra_height;
			for (auto row = m_rows.rbegin(); row < m_rows.rend() && extra_height > 0; row++)
			{
				if (row->height > row->min_height)
				{
					if (row->height - extra_height >= row->min_height)
					{
						row->height -= extra_height;
						extra_height = 0;
					}
					else
					{
						extra_height -= row->height - row->min_height;
						row->height = row->min_height;
					}
				}
			}
		}
	}
}

//////////////////////////////////////////////////////////////////////////

litehtml::pixel_t& litehtml::table_column_accessor_max_width::get( table_column& col )
{
	return col.max_width;
}

litehtml::pixel_t& litehtml::table_column_accessor_min_width::get( table_column& col )
{
	return col.min_width;
}

litehtml::pixel_t& litehtml::table_column_accessor_width::get( table_column& col )
{
	return col.width;
}

litehtml::table_row::table_row(pixel_t h, const std::shared_ptr<render_item>& row)
{
	min_height		= 0;
	height			= h;
	el_row			= row;
	border_bottom	= 0;
	border_top		= 0;
	top				= 0;
	bottom			= 0;
	if (row)
	{
		css_height = row->src_el()->css().get_height();
	}
}
