#ifndef LH_EL_TEXT_H
#define LH_EL_TEXT_H

#include "element.h"
#include "document.h"

namespace litehtml
{
	class el_text : public element
	{
	protected:
		string			m_text;
		string			m_transformed_text;
		mutable size	m_size;
		mutable bool	m_width_pending = false;
		mutable pixel_t m_isolated_width = 0;
		mutable bool	m_isolated_width_valid = false;
		mutable bool	m_spacing_pending = false;
		string			m_spacing_before;
		string			m_spacing_after;
		bool			m_use_transformed;
		bool			m_draw_spaces;
		bool			m_contextual_layout_width = false;
		bool			m_conditional_hyphen_visible = false;
		pixel_t		m_conditional_hyphen_original_width = 0;
		string			m_conditional_hyphen_text;
		string			m_shape_before;
		string			m_shape_after;
		std::shared_ptr<const string> m_shape_context;
		std::uint32_t m_shape_begin = 0;
		std::uint32_t m_shape_end = 0;
		std::uint32_t m_source_node = 0;
		std::uint32_t m_source_begin = 0;
		std::uint32_t m_source_end = 0;
	public:
		el_text(const char* text, const document::ptr& doc, std::uint32_t source_node = 0,
			std::uint32_t source_begin = 0, std::uint32_t source_end = 0);

		void				get_text(string& text) const override;
		string				layout_text() const { return m_use_transformed ? m_transformed_text : m_text; }
		const string&		painted_text() const;
		pixel_t			layout_width() const { ensure_layout_width(); return m_size.width; }
		void				set_layout_text(const string& text);
		void				set_layout_width(pixel_t width) {
			m_size.width = width; m_width_pending = false; m_isolated_width_valid = false;
		}
		void				set_spacing_before(const string& before) {
			if (m_spacing_before == before) return;
			m_spacing_before = before; m_spacing_pending = true;
		}
		void				set_spacing_after(const string& after) {
			if (m_spacing_after == after) return;
			m_spacing_after = after; m_spacing_pending = true;
		}
		void				set_shape_context(const string& before, const string& after);
		void				set_shape_context(std::shared_ptr<const string> context,
			std::uint32_t begin, std::uint32_t end);
		void				set_contextual_layout_width(pixel_t width) {
			set_layout_width(width); m_contextual_layout_width = true;
		}
		bool				has_contextual_layout_width() const { return m_contextual_layout_width; }
		bool				has_conditional_hyphen() const;
		bool				set_conditional_hyphen_visible(bool visible, bool automatic = false);
		pixel_t			conditional_hyphen_delta(bool automatic) const;
		std::uint32_t source_node() const { return m_source_node; }
		std::uint32_t source_begin() const { return m_source_begin; }
		std::uint32_t source_end() const { return m_source_end; }
		void				compute_styles(bool recursive) override;
		bool				is_text() const override { return true; }

		void draw(uint_ptr hdc, pixel_t x, pixel_t y, const position *clip, const std::shared_ptr<render_item> &ri) override;
		string				dump_get_name() override;
		std::vector<std::tuple<string, string>> dump_get_attrs() override;
	protected:
		void				ensure_layout_width() const;
		void				get_content_size(size& sz, pixel_t max_width) override;
	};
}

#endif  // LH_EL_TEXT_H
