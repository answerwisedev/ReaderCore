#include "render_multicol.h"
#include "document.h"
#include "document_container.h"
#include <algorithm>
#include <cmath>

litehtml::rendered_width litehtml::render_item_multicol::_render_content(
	pixel_t x, pixel_t y, bool second_pass, const containing_block_context& self_size,
	formatting_context* fmt_ctx)
{
	m_used_columns = css().used_column_count(self_size.render_width.value);
	m_column_gap = std::max(0.f, css().get_column_gap());
	while (m_used_columns > 1 && m_column_gap * (m_used_columns - 1) >= self_size.render_width)
		--m_used_columns;
	m_column_width = std::max(0.f,
		(self_size.render_width - m_column_gap * (m_used_columns - 1)) / m_used_columns);

	auto result = render_item_block_context::_render_content(
		x, y, second_pass, self_size.new_width(m_column_width), fmt_ctx);
	m_source_height = std::max(0.f, m_pos.height);
	m_column_starts.assign(m_used_columns, 0);
	m_column_ends.assign(m_used_columns, m_source_height);
	if (m_used_columns > 1 && m_source_height > 0)
	{
		std::vector<pixel_t> candidates{0, m_source_height};
		// Internal source-flow balancing still needs line/block boundaries. The
		// public virtual override intentionally keeps the redistributed result
		// atomic for a later outer page map.
		std::vector<fragmentation_boundary> boundaries;
		render_item_block_context::get_fragmentation_breaks(boundaries);
		for (const auto& boundary : boundaries) candidates.push_back(boundary.position);
		for (auto& value : candidates) value = std::clamp(value, 0.f, m_source_height);
		std::sort(candidates.begin(), candidates.end());
		candidates.erase(std::unique(candidates.begin(), candidates.end(),
			[](pixel_t a, pixel_t b) { return std::abs(a - b) < .01f; }), candidates.end());

		pixel_t previous = 0;
		for (int column = 1; column < m_used_columns; ++column)
		{
			const pixel_t target = m_source_height * column / m_used_columns;
			auto hi = std::lower_bound(candidates.begin(), candidates.end(), target);
			auto chosen = hi;
			if (hi == candidates.end()) chosen = std::prev(candidates.end());
			else if (hi != candidates.begin())
			{
				auto lo = std::prev(hi);
				if (target - *lo <= *hi - target) chosen = lo;
			}
			while (chosen != candidates.end() && *chosen <= previous + .01f) ++chosen;
			if (chosen == candidates.end() || *chosen >= m_source_height - .01f)
				previous = m_source_height * column / m_used_columns;
			else previous = *chosen;
			m_column_ends[column - 1] = previous;
			m_column_starts[column] = previous;
		}
	}
	m_column_height = 0;
	for (int column = 0; column < m_used_columns; ++column)
		m_column_height = std::max(m_column_height,
			m_column_ends[column] - m_column_starts[column]);
	m_pos.height = m_column_height;
	m_content_height = m_column_height;
	result.natural_width = std::max(result.natural_width, self_size.render_width.value);
	return result;
}

void litehtml::render_item_multicol::draw_children(uint_ptr hdc, pixel_t x, pixel_t y,
	const position* clip, draw_flag flag, int zindex)
{
	if (m_used_columns <= 1 || m_column_height <= 0) {
		render_item_block_context::draw_children(hdc, x, y, clip, flag, zindex);
		return;
	}
	auto container = src_el()->get_document()->container();
	const pixel_t stride = m_column_width + m_column_gap;
	for (int column = 0; column < m_used_columns; ++column)
	{
		position destination(x + m_pos.x + column * stride, y + m_pos.y,
			m_column_width, m_column_ends[column] - m_column_starts[column]);
		container->set_clip(destination, {});
		render_item_block_context::draw_children(hdc, x + column * stride,
			y - m_column_starts[column], clip, flag, zindex);
		container->del_clip();
	}
}

void litehtml::render_item_multicol::calc_document_size(size& sz, pixel_t x, pixel_t y)
{
	if (!is_visible()) return;
	if (src_el()->css().get_position() != element_position_fixed) {
		sz.width = std::max(sz.width, x + right());
		sz.height = std::max(sz.height, y + bottom());
	}
}

void litehtml::render_item_multicol::get_fragmentation_breaks(
	std::vector<fragmentation_boundary>& breaks, pixel_t content_offset,
	bool avoid_inside) const
{
	if (m_used_columns <= 1 || m_column_height <= 0 ||
		m_column_starts.size() != static_cast<std::size_t>(m_used_columns) ||
		m_column_ends.size() != static_cast<std::size_t>(m_used_columns))
	{
		render_item_block_context::get_fragmentation_breaks(
			breaks, content_offset, avoid_inside);
		return;
	}

	// The base traversal reports boundaries in the original one-column source
	// flow. Convert each one to a visual y in every column, then retain only y
	// positions shared by all columns which still have ink below that cut. A
	// shorter final column is already empty and therefore imposes no constraint.
	std::vector<fragmentation_boundary> source;
	render_item_block_context::get_fragmentation_breaks(source, 0, avoid_inside);
	std::vector<float_fragmentation_region> source_floats;
	render_item_block_context::get_float_fragmentation_regions(source_floats, 0);
	std::stable_sort(source.begin(), source.end(), [](const auto& left, const auto& right) {
		return left.position < right.position;
	});
	std::vector<fragmentation_boundary> merged;
	merged.reserve(source.size());
	for (const auto& value : source)
	{
		if (!merged.empty() && std::abs(merged.back().position - value.position) < .01f)
		{
			merged.back().rule = combine_fragmentation_break(
				merged.back().rule, value.rule);
		}
		else merged.push_back(value);
	}
	// A source-flow edge inside a float is usable only when that float's own
	// contents certify the same edge. Range additions make overlapping/nested
	// floats an intersection without scanning all floats for every boundary.
	std::vector<int> float_cover_delta(merged.size() + 1);
	std::vector<int> float_safe_matches(merged.size());
	for (const auto& region : source_floats)
	{
		if (region.bottom <= region.top + .01f) continue;
		auto first = std::upper_bound(merged.begin(), merged.end(), region.top + .01f,
			[](pixel_t position, const fragmentation_boundary& value) {
				return position < value.position;
			});
		auto last = std::lower_bound(first, merged.end(), region.bottom - .01f,
			[](const fragmentation_boundary& value, pixel_t position) {
				return value.position < position;
			});
		const auto first_index = static_cast<std::size_t>(first - merged.begin());
		const auto last_index = static_cast<std::size_t>(last - merged.begin());
		if (first_index == last_index) continue;
		++float_cover_delta[first_index];
		--float_cover_delta[last_index];
		for (const auto position : region.continuation_positions)
		{
			auto found = std::lower_bound(first, last, position - .01f,
				[](const fragmentation_boundary& value, pixel_t target) {
					return value.position < target;
				});
			if (found != last && std::abs(found->position - position) < .01f)
				++float_safe_matches[static_cast<std::size_t>(found - merged.begin())];
		}
	}
	std::vector<bool> source_boundary_float_safe(merged.size(), true);
	int active_floats = 0;
	for (std::size_t index = 0; index < merged.size(); ++index)
	{
		active_floats += float_cover_delta[index];
		source_boundary_float_safe[index] = active_floats == float_safe_matches[index];
	}

	std::vector<pixel_t> candidates;
	candidates.reserve(merged.size() + m_column_ends.size());
	for (int column = 0; column < m_used_columns; ++column)
	{
		const pixel_t start = m_column_starts[column];
		const pixel_t end = m_column_ends[column];
		auto first = std::upper_bound(merged.begin(), merged.end(), start + .01f,
			[](pixel_t position, const fragmentation_boundary& value) {
				return position < value.position;
			});
		auto last = std::lower_bound(first, merged.end(), end - .01f,
			[](const fragmentation_boundary& value, pixel_t position) {
				return value.position < position;
			});
		for (; first != last; ++first)
			candidates.push_back(first->position - start);
		candidates.push_back(end - start);
	}
	std::sort(candidates.begin(), candidates.end());
	candidates.erase(std::unique(candidates.begin(), candidates.end(),
		[](pixel_t left, pixel_t right) { return std::abs(left - right) < .01f; }),
		candidates.end());

	const auto has_safe_source_boundary = [&](pixel_t target) {
		auto found = std::lower_bound(merged.begin(), merged.end(), target - .01f,
			[](const fragmentation_boundary& value, pixel_t position) {
				return value.position < position;
			});
		return found != merged.end() && std::abs(found->position - target) < .01f &&
			source_boundary_float_safe[static_cast<std::size_t>(found - merged.begin())];
	};
	for (const pixel_t visual_y : candidates)
	{
		if (visual_y <= .01f || visual_y >= m_column_height - .01f) continue;
		bool safe = true;
		for (int column = 0; column < m_used_columns && safe; ++column)
		{
			const pixel_t height = m_column_ends[column] - m_column_starts[column];
			if (visual_y >= height - .01f) continue;
			const pixel_t source_y = m_column_starts[column] + visual_y;
			safe = has_safe_source_boundary(source_y);
		}
		// A source-flow forced break was already consumed while balancing the
		// columns. It must not become an unrelated forced outer page break. Like
		// an oversized table row, a certified internal continuation is Avoid so a
		// multicol block which fits a fresh page remains intact.
		if (safe) breaks.push_back({content_offset + visual_y,
			fragmentation_break_avoid});
	}
}

void litehtml::render_item_multicol::get_float_fragmentation_regions(
	std::vector<float_fragmentation_region>& regions, pixel_t content_offset) const
{
	if (m_used_columns <= 1 || m_column_starts.size() !=
		static_cast<std::size_t>(m_used_columns) || m_column_ends.size() !=
		static_cast<std::size_t>(m_used_columns))
	{
		render_item_block_context::get_float_fragmentation_regions(
			regions, content_offset);
		return;
	}
	std::vector<float_fragmentation_region> source;
	render_item_block_context::get_float_fragmentation_regions(source, 0);
	std::sort(source.begin(), source.end(), [](const auto& left, const auto& right) {
		if (left.top != right.top) return left.top < right.top;
		return left.bottom < right.bottom;
	});
	for (const auto& region : source)
	{
		int first_column = 0;
		while (first_column < m_used_columns &&
			m_column_ends[first_column] <= region.top + .01f) ++first_column;
		for (int column = first_column; column < m_used_columns &&
			m_column_starts[column] < region.bottom - .01f; ++column)
		{
			const pixel_t source_top = std::max(region.top, m_column_starts[column]);
			const pixel_t source_bottom = std::min(region.bottom, m_column_ends[column]);
			if (source_bottom <= source_top + .01f) continue;
			float_fragmentation_region projected{
				content_offset + source_top - m_column_starts[column],
				content_offset + source_bottom - m_column_starts[column],
				{},
			};
			for (const auto position : region.continuation_positions)
				if (position > source_top + .01f && position < source_bottom - .01f)
					projected.continuation_positions.push_back(
						content_offset + position - m_column_starts[column]);
			regions.push_back(std::move(projected));
		}
	}
}

void litehtml::render_item_multicol::get_flex_fragmentation_regions(
	std::vector<flex_fragmentation_region>& regions, pixel_t content_offset) const
{
	if (m_used_columns <= 1 || m_column_starts.size() !=
		static_cast<std::size_t>(m_used_columns) || m_column_ends.size() !=
		static_cast<std::size_t>(m_used_columns))
	{
		render_item_block_context::get_flex_fragmentation_regions(
			regions, content_offset);
		return;
	}
	std::vector<flex_fragmentation_region> source;
	render_item_block_context::get_flex_fragmentation_regions(source, 0);
	std::sort(source.begin(), source.end(), [](const auto& left, const auto& right) {
		if (left.top != right.top) return left.top < right.top;
		return left.bottom < right.bottom;
	});
	for (const auto& region : source)
	{
		int first_column = 0;
		while (first_column < m_used_columns &&
			m_column_ends[first_column] <= region.top + .01f) ++first_column;
		for (int column = first_column; column < m_used_columns &&
			m_column_starts[column] < region.bottom - .01f; ++column)
		{
			const pixel_t source_top = std::max(region.top, m_column_starts[column]);
			const pixel_t source_bottom = std::min(region.bottom, m_column_ends[column]);
			if (source_bottom <= source_top + .01f) continue;
			flex_fragmentation_region projected{
				content_offset + source_top - m_column_starts[column],
				content_offset + source_bottom - m_column_starts[column],
				{},
			};
			for (const auto position : region.continuation_positions)
				if (position > source_top + .01f && position < source_bottom - .01f)
					projected.continuation_positions.push_back(
						content_offset + position - m_column_starts[column]);
			regions.push_back(std::move(projected));
		}
	}
}

void litehtml::render_item_multicol::get_table_fragmentation_contexts(
	std::vector<table_fragmentation_context>& contexts,
	pixel_t content_x, pixel_t content_y) const
{
	if (m_used_columns <= 1 || m_column_starts.size() !=
		static_cast<std::size_t>(m_used_columns) || m_column_ends.size() !=
		static_cast<std::size_t>(m_used_columns))
	{
		render_item_block_context::get_table_fragmentation_contexts(
			contexts, content_x, content_y);
		return;
	}
	std::vector<table_fragmentation_context> source;
	render_item_block_context::get_table_fragmentation_contexts(source, 0, 0);
	const pixel_t stride = m_column_width + m_column_gap;
	for (auto table : source)
	{
		int owner = -1;
		for (int column = 0; column < m_used_columns; ++column)
			if (table.table_top >= m_column_starts[column] - .01f &&
				table.table_bottom <= m_column_ends[column] + .01f)
			{
				owner = column;
				break;
			}
		// A source table crossing a column split is painted through two clips.
		// Publishing one unsplit repeated-band context would target neither visual
		// fragment correctly, so keep only its already-intersected safe page edges.
		if (owner < 0) continue;
		const pixel_t source_y = m_column_starts[owner];
		const auto map_y = [&](pixel_t value) {
			return content_y + value - source_y;
		};
		table.table_left += content_x + owner * stride;
		table.table_right += content_x + owner * stride;
		table.table_top = map_y(table.table_top);
		table.table_bottom = map_y(table.table_bottom);
		if (table.header_bottom > table.header_top)
		{
			table.header_top = map_y(table.header_top);
			table.header_bottom = map_y(table.header_bottom);
		}
		if (table.footer_bottom > table.footer_top)
		{
			table.footer_top = map_y(table.footer_top);
			table.footer_bottom = map_y(table.footer_bottom);
		}
		for (auto& value : table.continuation_positions) value = map_y(value);
		contexts.push_back(std::move(table));
	}
}

void litehtml::render_item_multicol::get_redraw_box(position& redraw, pixel_t x, pixel_t y)
{
	if (!is_visible()) return;
	const pixel_t left = x + m_pos.left() - m_padding.left - m_borders.left;
	const pixel_t right = x + m_pos.right() + m_padding.right + m_borders.right;
	const pixel_t top = y + m_pos.top() - m_padding.top - m_borders.top;
	const pixel_t bottom = y + m_pos.bottom() + m_padding.bottom + m_borders.bottom;
	const pixel_t x0 = std::min(redraw.left(), left), y0 = std::min(redraw.top(), top);
	const pixel_t x1 = std::max(redraw.right(), right), y1 = std::max(redraw.bottom(), bottom);
	redraw = position(x0, y0, x1 - x0, y1 - y0);
}
