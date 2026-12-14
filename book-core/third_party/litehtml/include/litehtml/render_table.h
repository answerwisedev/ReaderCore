#ifndef LITEHTML_RENDER_TABLE_H
#define LITEHTML_RENDER_TABLE_H

#include "render_item.h"
#include <optional>

namespace litehtml
{
	class render_item_table : public render_item
	{
	protected:
		// data for table rendering
		std::unique_ptr<table_grid>	m_grid;
		pixel_t						m_border_spacing_x;
		pixel_t						m_border_spacing_y;
		std::optional<pixel_t> m_caption_min_outer_width;
		std::optional<pixel_t> m_first_row_baseline;
		pixel_t m_horizontal_viewport_width = 0;
		void draw_collapsed_borders(uint_ptr hdc, pixel_t x, pixel_t y, const position* clip);
		// Per row edge: 0 means no rowspan crosses it, 1 means every crossing
		// rowspan has an internal safe edge there, and -1 means at least one does
		// not. The absolute content offset is the same one used by fragmentation
		// collection, so nested tables retain document coordinates.
		std::vector<int> rowspan_boundary_states(pixel_t content_offset) const;
		// Common internal boundaries for every cell covering each row band,
		// including cells which originated in an earlier row and span into it.
		std::vector<fragmentation_boundary> cell_fragmentation_boundaries(
			pixel_t content_offset) const;

		rendered_width _render(pixel_t x, pixel_t y, const containing_block_context& containing_block_size,
							   formatting_context* fmt_ctx, bool second_pass) override;

	public:
		explicit render_item_table(std::shared_ptr<element>  src_el);

		std::shared_ptr<render_item> clone() override
		{
			return std::make_shared<render_item_table>(src_el());
		}
		void draw_children(uint_ptr hdc, pixel_t x, pixel_t y, const position* clip, draw_flag flag, int zindex) override;
		position get_draw_content_box() const override;
		std::optional<pixel_t> get_in_flow_baseline() override { return m_first_row_baseline; }
		std::shared_ptr<render_item> init() override;
		// Rows stay atomic. A boundary crossed by rowspan is exposed only when
		// every crossing cell certifies that same internal edge. Non-spanning
		// cells additionally export the intersection of their internal edges as
		// Avoid so an oversized row can continue only where every column is
		// text-safe. Fragment-edge border repair remains presentation work.
		void get_fragmentation_breaks(std::vector<fragmentation_boundary>& breaks,
			pixel_t content_offset = 0, bool avoid_inside = false) const override;
		void get_table_fragmentation_contexts(
			std::vector<table_fragmentation_context>& contexts,
			pixel_t content_x = 0, pixel_t content_y = 0) const override;
	};

	class render_item_table_part : public render_item
	{
	public:
		explicit render_item_table_part(std::shared_ptr<element>  src_el) : render_item(std::move(src_el))
		{}

		std::shared_ptr<render_item> clone() override
		{
			return std::make_shared<render_item_table_part>(src_el());
		}
	};

	class render_item_table_row : public render_item
	{
	public:
		explicit render_item_table_row(std::shared_ptr<element>  src_el) : render_item(std::move(src_el))
		{}

		std::shared_ptr<render_item> clone() override
		{
			return std::make_shared<render_item_table_row>(src_el());
		}
		void get_inline_boxes( position::vector& boxes ) const override;
	};
}

#endif //LITEHTML_RENDER_TABLE_H
