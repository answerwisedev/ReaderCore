#ifndef LITEHTML_RENDER_INLINE_CONTEXT_H
#define LITEHTML_RENDER_INLINE_CONTEXT_H

#include "render_block.h"

namespace litehtml
{
	/**
	 * An inline formatting context is established by a block container box that contains no block-level boxes.
	 * https://www.w3.org/TR/CSS22/visuren.html#inline-formatting
	 */
	class render_item_inline_context : public render_item_block
	{
		/**
		 *	Structure contains elements with display: inline
		 *	members:
		 *	- element: 		render_item with display: inline
		 *	- boxes: 		rectangles represented inline element content. There are can be many boxes if content
		 *			 is split into some lines
		 *	- start_box:	the start position of currently calculated box
		 */
	struct inlines_item
	{
			std::shared_ptr<render_item> element;
			position::vector boxes;
			position	start_box;

		explicit inlines_item(const std::shared_ptr<render_item>& el) : element(el) {}
	};
	struct inline_item_metadata
	{
		bool break_before = false;
		bool emergency_break_before = false;
		bool collapsed_space = false;
		int justify_weight_before = 0;
		int conditional_hyphen_before = 0; // 1 replaces SHY, 2 appends automatic hyphen.
		pixel_t conditional_hyphen_after_width = 0;
		pixel_t unbreakable_width = 0;
		pixel_t unbreakable_end_trim = 0;
		pixel_t line_end_trim = 0;
	};
	protected:
		std::vector<std::unique_ptr<litehtml::line_box>> m_line_boxes;
		pixel_t m_vertical_shift = 0;
		rendered_width									 m_rendered_width;
		// This vector follows the same iterator order as m_bidi_tokens. Initial
		// placement can therefore consume all break/hyphen/width facts by index;
		// no pointer-keyed trees or per-fragment lookup/allocation are required.
		std::vector<inline_item_metadata> m_inline_item_metadata;
		uint_ptr m_bidi_paragraph = 0;
		std::vector<std::pair<std::uint32_t, std::uint32_t>> m_bidi_tokens;
		std::size_t m_bidi_token_index = 0;

		rendered_width _render_content(pixel_t x, pixel_t y, bool second_pass,
									   const containing_block_context& self_size, formatting_context* fmt_ctx) override;
		void fix_line_width(element_float flt,
							const containing_block_context &self_size, formatting_context* fmt_ctx) override;

		std::list<std::unique_ptr<line_box_item> > finish_last_box(bool end_of_render, const containing_block_context &self_size);
		void place_inline(std::unique_ptr<line_box_item> item, const containing_block_context &self_size, formatting_context* fmt_ctx);
		pixel_t new_box(const std::unique_ptr<line_box_item>& el, const containing_block_context& self_size,
						formatting_context* fmt_ctx);
		void apply_vertical_align(pixel_t baseline_shift = 0) override;

	  public:
		explicit render_item_inline_context(std::shared_ptr<element> src_el) :
			render_item_block(std::move(src_el))
		{
		}

		std::shared_ptr<render_item> clone() override
		{
			return std::make_shared<render_item_inline_context>(src_el());
		}

		pixel_t get_first_baseline() override;
		std::optional<pixel_t> get_in_flow_baseline() override;
		pixel_t get_last_baseline() override;
		void get_fragmentation_breaks(std::vector<fragmentation_boundary>& breaks,
			pixel_t content_offset = 0, bool avoid_inside = false) const override;
	};
}

#endif //LITEHTML_RENDER_INLINE_CONTEXT_H
