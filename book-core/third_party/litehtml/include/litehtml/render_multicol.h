#ifndef LITEHTML_RENDER_MULTICOL_H
#define LITEHTML_RENDER_MULTICOL_H

#include "render_block_context.h"

namespace litehtml
{
	// Balanced, continuous-height multi-column block. Content is shaped once at
	// the used column width, then painted through bounded column clips.
	class render_item_multicol final : public render_item_block_context
	{
		int m_used_columns = 1;
		pixel_t m_column_width = 0;
		pixel_t m_column_gap = 0;
		pixel_t m_column_height = 0;
		pixel_t m_source_height = 0;
		std::vector<pixel_t> m_column_starts;
		std::vector<pixel_t> m_column_ends;
	protected:
		rendered_width _render_content(pixel_t x, pixel_t y, bool second_pass,
			const containing_block_context& self_size, formatting_context* fmt_ctx) override;
	public:
		explicit render_item_multicol(std::shared_ptr<element> src) : render_item_block_context(std::move(src)) {}
		std::shared_ptr<render_item> clone() override { return std::make_shared<render_item_multicol>(src_el()); }
		void draw_children(uint_ptr hdc, pixel_t x, pixel_t y, const position* clip,
			draw_flag flag, int zindex) override;
		void get_redraw_box(position& pos, pixel_t x = 0, pixel_t y = 0) override;
		void calc_document_size(size& sz, pixel_t x = 0, pixel_t y = 0) override;
		// Source-flow child y coordinates are redistributed into columns. Export
		// only visual y positions which are legal in every column still carrying
		// content, so an oversized multicol block can continue without slicing a
		// line in a sibling column.
		void get_fragmentation_breaks(std::vector<fragmentation_boundary>& breaks,
			pixel_t content_offset = 0, bool avoid_inside = false) const override;
		void get_float_fragmentation_regions(
			std::vector<float_fragmentation_region>& regions,
			pixel_t content_offset = 0) const override;
		void get_flex_fragmentation_regions(
			std::vector<flex_fragmentation_region>& regions,
			pixel_t content_offset = 0) const override;
		void get_table_fragmentation_contexts(
			std::vector<table_fragmentation_context>& contexts,
			pixel_t content_x = 0, pixel_t content_y = 0) const override;
	};
}

#endif
