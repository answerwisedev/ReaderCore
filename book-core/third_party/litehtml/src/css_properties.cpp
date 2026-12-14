#include "html.h"
#include "css_properties.h"
#include <cmath>
#include <algorithm>
#include "document.h"
#include "html_tag.h"
#include "document_container.h"
#include "types.h"

#define offset(member) ((uint_ptr)&this->member - (uint_ptr)this)
//#define offset(func)	[](const css_properties& css) { return css.func; }

int litehtml::css_properties::used_column_count(pixel_t available_width) const
{
	const auto gap = std::max(0.f, m_column_gap.val());
	int by_width = 64;
	if (!m_column_width.is_predefined())
	{
		const auto requested = std::max(1.f, m_column_width.val());
		by_width = std::clamp((int) std::floor((std::max(0.f, available_width) + gap) /
			(requested + gap)), 1, 64);
	}
	if (m_column_count == 0) return by_width == 64 ? 1 : by_width;
	return std::min(m_column_count, by_width);
}

void litehtml::css_properties::compute(const html_tag* el, const document::ptr& doc)
{
	m_color = el->get_property<web_color>(_color_, true, web_color::black, offset(m_color));
	m_ruby_align = el->get_property<int>(_ruby_align_, true, 3, offset(m_ruby_align));
	m_ruby_position = el->get_property<int>(_ruby_position_, true, 0, offset(m_ruby_position));
	m_ruby_overhang = el->get_property<int>(_ruby_overhang_, true, 0, offset(m_ruby_overhang));

	m_el_position	 = (element_position)	el->get_property<int>( _position_,		false,	element_position_static,	 offset(m_el_position));
	m_display		 = (style_display)		el->get_property<int>( _display_,			false,	display_inline,			 offset(m_display));
	m_visibility	 = (visibility)			el->get_property<int>( _visibility_,		true,	visibility_visible,		 offset(m_visibility));
	m_opacity       = std::clamp(el->get_property<float>(_opacity_, false, 1, offset(m_opacity)), 0.f, 1.f);
	m_float			 = (element_float)		el->get_property<int>( _float_,			false,	float_none,				 offset(m_float));
	m_clear			 = (element_clear)		el->get_property<int>( _clear_,			false,	clear_none,				 offset(m_clear));
	m_break_before = (css_fragmentation_break) el->get_property<int>(_break_before_, false,
		fragmentation_break_auto, offset(m_break_before));
	m_break_after = (css_fragmentation_break) el->get_property<int>(_break_after_, false,
		fragmentation_break_auto, offset(m_break_after));
	m_break_inside = (css_fragmentation_break) el->get_property<int>(_break_inside_, false,
		fragmentation_break_auto, offset(m_break_inside));
	m_widows = std::clamp(el->get_property<int>(_widows_, true, 2, offset(m_widows)), 1, 1000);
	m_orphans = std::clamp(el->get_property<int>(_orphans_, true, 2, offset(m_orphans)), 1, 1000);
	m_appearance	 = (appearance)			el->get_property<int>( _appearance_,		false,	appearance_none,			 offset(m_appearance));
	m_box_sizing	 = (box_sizing)			el->get_property<int>( _box_sizing_,		false,	box_sizing_content_box,	 offset(m_box_sizing));
	m_overflow_x = (overflow) el->get_property<int>(_overflow_x_, false, overflow_visible, offset(m_overflow_x));
	m_overflow_y = (overflow) el->get_property<int>(_overflow_y_, false, overflow_visible, offset(m_overflow_y));
	// Visible computes to auto when the other axis establishes a scroll container.
	if (m_overflow_x == overflow_visible && m_overflow_y != overflow_visible) m_overflow_x = overflow_auto;
	if (m_overflow_y == overflow_visible && m_overflow_x != overflow_visible) m_overflow_y = overflow_auto;
	m_overflow = std::max(m_overflow_x, m_overflow_y);
	m_text_align	 = (text_align)			el->get_property<int>( _text_align_,		true,	text_align_start,			offset(m_text_align));
	// HTML's conditional UA default: headers center only when their parent's
	// computed alignment is the initial 'start' and no cascaded declaration
	// exists on the header. Do not force center over inherit/unset/initial,
	// presentational hints or a non-initial parent alignment.
	if (el->tag() == _th_ && !el->has_property(_text_align_) && m_text_align == text_align_start)
		m_text_align = text_align_center;
	m_text_justify = (text_justify)		el->get_property<int>( _text_justify_,	true,	text_justify_auto,			offset(m_text_justify));
	m_direction = (css_direction)		el->get_property<int>( _direction_,		true,	direction_ltr,			offset(m_direction));
	m_direction_auto = el->get_property<int>(_bookcore_direction_auto_, false, 0, offset(m_direction_auto));
	if (m_direction_auto)
	{
		string text;
		el->get_text(text);
		const auto inherited = el->parent() ? el->parent()->css().get_direction() : direction_ltr;
		m_direction = doc->container()->resolve_text_direction(text, inherited);
	}
	m_unicode_bidi = (unicode_bidi)	el->get_property<int>( _unicode_bidi_,	false,	unicode_bidi_normal,	offset(m_unicode_bidi));
	m_text_transform = (text_transform)		el->get_property<int>( _text_transform_,	true,	text_transform_none,		 offset(m_text_transform));
	m_white_space	 = (white_space)		el->get_property<int>( _white_space_,		true,	white_space_normal,		 offset(m_white_space));
	m_word_break	 = (word_break)		el->get_property<int>( _word_break_,		true,	word_break_normal,		 offset(m_word_break));
	m_line_break	 = (line_break)		el->get_property<int>( _line_break_,		true,	line_break_auto,		 offset(m_line_break));
	m_hyphens	 = (hyphens)		el->get_property<int>( _hyphens_,		true,	hyphens_manual,		 offset(m_hyphens));
	m_overflow_wrap = (overflow_wrap)	el->get_property<int>( _overflow_wrap_,	true,	overflow_wrap_normal,	 offset(m_overflow_wrap));
	m_caption_side	 = (caption_side)		el->get_property<int>( _caption_side_,	true,	caption_side_top,		 offset(m_caption_side));
	m_table_layout = (table_layout) el->get_property<int>(_table_layout_, false,
		table_layout_auto, offset(m_table_layout));

	// https://www.w3.org/TR/CSS22/visuren.html#dis-pos-flo
	if (m_display == display_none)
	{
		// 1. If 'display' has the value 'none', then 'position' and 'float' do not apply. In this case, the element
		//    generates no box.
		m_float = float_none;
	} else
	{
		// 2. Otherwise, if 'position' has the value 'absolute' or 'fixed', the box is absolutely positioned,
		//    the computed value of 'float' is 'none', and display is set according to the table below.
		//    The position of the box will be determined by the 'top', 'right', 'bottom' and 'left' properties
		//    and the box's containing block.
		if (m_el_position == element_position_absolute || m_el_position == element_position_fixed)
		{
			m_float = float_none;

			if (m_display == display_inline_table)
			{
				m_display = display_table;
			} else if (m_display == display_inline ||
					   m_display == display_table_row_group ||
					   m_display == display_table_column ||
					   m_display == display_table_column_group ||
					   m_display == display_table_header_group ||
					   m_display == display_table_footer_group ||
					   m_display == display_table_row ||
					   m_display == display_table_cell ||
					   m_display == display_table_caption ||
					   m_display == display_inline_block)
			{
				m_display = display_block;
			}
		} else if (m_float != float_none)
		{
			// 3. Otherwise, if 'float' has a value other than 'none', the box is floated and 'display' is set
			//    according to the table below.
			if (m_display == display_inline_table)
			{
				m_display = display_table;
			} else if (m_display == display_inline ||
					   m_display == display_table_row_group ||
					   m_display == display_table_column ||
					   m_display == display_table_column_group ||
					   m_display == display_table_header_group ||
					   m_display == display_table_footer_group ||
					   m_display == display_table_row ||
					   m_display == display_table_cell ||
					   m_display == display_table_caption ||
					   m_display == display_inline_block)
			{
				m_display = display_block;
			}
		} else if(el->is_root())
		{
			// 4. Otherwise, if the element is the root element, 'display' is set according to the table below,
			//    except that it is undefined in CSS 2.2 whether a specified value of 'list-item' becomes a
			//    computed value of 'block' or 'list-item'.
			if (m_display == display_inline_table)
			{
				m_display = display_table;
			} else if (m_display == display_inline ||
				m_display == display_table_row_group ||
				m_display == display_table_column ||
				m_display == display_table_column_group ||
				m_display == display_table_header_group ||
				m_display == display_table_footer_group ||
				m_display == display_table_row ||
				m_display == display_table_cell ||
				m_display == display_table_caption ||
				m_display == display_inline_block ||
				m_display == display_list_item)
			{
				m_display = display_block;
			}
		} else if(el->is_replaced() && m_display == display_inline)
		{
			m_display = display_inline_block;
		}
	}
	// 5. Otherwise, the remaining 'display' property values apply as specified.

	compute_font(el, doc);
	pixel_t font_size = get_font_size();
	m_text_shadows = el->get_property<text_shadow_list>(_text_shadow_, true, {}, offset(m_text_shadows));
	for (auto& shadow : m_text_shadows) {
		doc->cvt_units(shadow.x, m_font_metrics, 0);
		doc->cvt_units(shadow.y, m_font_metrics, 0);
		doc->cvt_units(shadow.blur, m_font_metrics, 0);
	}
	m_box_shadows = el->get_property<box_shadow_list>(_box_shadow_, false, {}, offset(m_box_shadows));
	for (auto& shadow : m_box_shadows) {
		doc->cvt_units(shadow.x, m_font_metrics, 0);
		doc->cvt_units(shadow.y, m_font_metrics, 0);
		doc->cvt_units(shadow.blur, m_font_metrics, 0);
		doc->cvt_units(shadow.spread, m_font_metrics, 0);
	}

	const css_length _auto = css_length::predef_value(0);
	const css_length none = _auto, normal = _auto;

	m_column_count = std::clamp(el->get_property<int>(_column_count_, false, 0, offset(m_column_count)), 0, 64);
	m_column_width = el->get_property<css_length>(_column_width_, false, _auto, offset(m_column_width));
	if (!m_column_width.is_predefined()) doc->cvt_units(m_column_width, m_font_metrics, 0);
	m_column_gap = el->get_property<css_length>(_column_gap_, false, normal, offset(m_column_gap));
	if (m_column_gap.is_predefined()) m_column_gap.set_value(font_size, css_units_px);
	else doc->cvt_units(m_column_gap, m_font_metrics, 0);
	m_column_rule.color = get_color_property(el, _column_rule_color_, false, m_color, offset(m_column_rule.color));
	m_column_rule.style = (border_style) el->get_property<int>(_column_rule_style_, false, border_style_none, offset(m_column_rule.style));
	m_column_rule.width = el->get_property<css_length>(_column_rule_width_, false, border_width_medium_value, offset(m_column_rule.width));
	if (m_column_rule.style == border_style_none || m_column_rule.style == border_style_hidden) m_column_rule.width = 0;
	snap_border_width(m_column_rule.width, doc);

	m_css_width      = el->get_property<css_length>(_width_,      false, _auto, offset(m_css_width));
	m_css_height     = el->get_property<css_length>(_height_,     false, _auto, offset(m_css_height));

	m_css_min_width  = el->get_property<css_length>(_min_width_,  false, _auto, offset(m_css_min_width));
	m_css_min_height = el->get_property<css_length>(_min_height_, false, _auto, offset(m_css_min_height));

	m_css_max_width  = el->get_property<css_length>(_max_width_,  false, none, offset(m_css_max_width));
	m_css_max_height = el->get_property<css_length>(_max_height_, false, none, offset(m_css_max_height));

	doc->cvt_units(m_css_width, m_font_metrics, 0);
	doc->cvt_units(m_css_height, m_font_metrics, 0);

	doc->cvt_units(m_css_min_width, m_font_metrics, 0);
	doc->cvt_units(m_css_min_height, m_font_metrics, 0);

	doc->cvt_units(m_css_max_width, m_font_metrics, 0);
	doc->cvt_units(m_css_max_height, m_font_metrics, 0);

	m_css_margins.left   = el->get_property<css_length>(_margin_left_,   false, 0, offset(m_css_margins.left));
	m_css_margins.right  = el->get_property<css_length>(_margin_right_,  false, 0, offset(m_css_margins.right));
	m_css_margins.top    = el->get_property<css_length>(_margin_top_,    false, 0, offset(m_css_margins.top));
	m_css_margins.bottom = el->get_property<css_length>(_margin_bottom_, false, 0, offset(m_css_margins.bottom));
	if (el->has_property(_margin_inline_start_))
	{
		auto& side = m_direction == direction_rtl ? m_css_margins.right : m_css_margins.left;
		const auto side_offset = m_direction == direction_rtl
			? offset(m_css_margins.right) : offset(m_css_margins.left);
		side = el->get_property<css_length>(_margin_inline_start_, false, 0, side_offset);
	}
	if (el->has_property(_margin_inline_end_))
	{
		auto& side = m_direction == direction_rtl ? m_css_margins.left : m_css_margins.right;
		const auto side_offset = m_direction == direction_rtl
			? offset(m_css_margins.left) : offset(m_css_margins.right);
		side = el->get_property<css_length>(_margin_inline_end_, false, 0, side_offset);
	}

	doc->cvt_units(m_css_margins.left,	 m_font_metrics, 0);
	doc->cvt_units(m_css_margins.right,	 m_font_metrics, 0);
	doc->cvt_units(m_css_margins.top,	 m_font_metrics, 0);
	doc->cvt_units(m_css_margins.bottom, m_font_metrics, 0);

	m_css_padding.left   = el->get_property<css_length>(_padding_left_,   false, 0, offset(m_css_padding.left));
	m_css_padding.right  = el->get_property<css_length>(_padding_right_,  false, 0, offset(m_css_padding.right));
	m_css_padding.top    = el->get_property<css_length>(_padding_top_,    false, 0, offset(m_css_padding.top));
	m_css_padding.bottom = el->get_property<css_length>(_padding_bottom_, false, 0, offset(m_css_padding.bottom));
	if (el->has_property(_padding_inline_start_))
	{
		auto& side = m_direction == direction_rtl ? m_css_padding.right : m_css_padding.left;
		const auto side_offset = m_direction == direction_rtl
			? offset(m_css_padding.right) : offset(m_css_padding.left);
		side = el->get_property<css_length>(_padding_inline_start_, false, 0, side_offset);
	}
	if (el->has_property(_padding_inline_end_))
	{
		auto& side = m_direction == direction_rtl ? m_css_padding.left : m_css_padding.right;
		const auto side_offset = m_direction == direction_rtl
			? offset(m_css_padding.left) : offset(m_css_padding.right);
		side = el->get_property<css_length>(_padding_inline_end_, false, 0, side_offset);
	}

	doc->cvt_units(m_css_padding.left,	 m_font_metrics, 0);
	doc->cvt_units(m_css_padding.right,	 m_font_metrics, 0);
	doc->cvt_units(m_css_padding.top,	 m_font_metrics, 0);
	doc->cvt_units(m_css_padding.bottom, m_font_metrics, 0);

	m_css_borders.left.color   = get_color_property(el, _border_left_color_,   false, m_color, offset(m_css_borders.left.color));
	m_css_borders.right.color  = get_color_property(el, _border_right_color_,  false, m_color, offset(m_css_borders.right.color));
	m_css_borders.top.color    = get_color_property(el, _border_top_color_,    false, m_color, offset(m_css_borders.top.color));
	m_css_borders.bottom.color = get_color_property(el, _border_bottom_color_, false, m_color, offset(m_css_borders.bottom.color));

	m_css_borders.left.style   = (border_style) el->get_property<int>(_border_left_style_,   false, border_style_none, offset(m_css_borders.left.style));
	m_css_borders.right.style  = (border_style) el->get_property<int>(_border_right_style_,  false, border_style_none, offset(m_css_borders.right.style));
	m_css_borders.top.style    = (border_style) el->get_property<int>(_border_top_style_,    false, border_style_none, offset(m_css_borders.top.style));
	m_css_borders.bottom.style = (border_style) el->get_property<int>(_border_bottom_style_, false, border_style_none, offset(m_css_borders.bottom.style));

	m_css_borders.left.width   = el->get_property<css_length>(_border_left_width_,   false, border_width_medium_value, offset(m_css_borders.left.width));
	m_css_borders.right.width  = el->get_property<css_length>(_border_right_width_,  false, border_width_medium_value, offset(m_css_borders.right.width));
	m_css_borders.top.width    = el->get_property<css_length>(_border_top_width_,    false, border_width_medium_value, offset(m_css_borders.top.width));
	m_css_borders.bottom.width = el->get_property<css_length>(_border_bottom_width_, false, border_width_medium_value, offset(m_css_borders.bottom.width));

	if (m_css_borders.left.style == border_style_none || m_css_borders.left.style == border_style_hidden)
		m_css_borders.left.width = 0;
	if (m_css_borders.right.style == border_style_none || m_css_borders.right.style == border_style_hidden)
		m_css_borders.right.width = 0;
	if (m_css_borders.top.style == border_style_none || m_css_borders.top.style == border_style_hidden)
		m_css_borders.top.width = 0;
	if (m_css_borders.bottom.style == border_style_none || m_css_borders.bottom.style == border_style_hidden)
		m_css_borders.bottom.width = 0;

	snap_border_width(m_css_borders.left.width,		doc);
	snap_border_width(m_css_borders.right.width,	doc);
	snap_border_width(m_css_borders.top.width,		doc);
	snap_border_width(m_css_borders.bottom.width,	doc);

	m_border_image.source = el->get_property<string>(_border_image_source_, false, "", offset(m_border_image.source));
	m_border_image.baseurl = el->get_property<string>(_border_image_source_baseurl_, false, "", offset(m_border_image.baseurl));
	const length_vector default_slices(4, css_length(100, css_units_percentage));
	const auto& slices = el->get_property<length_vector>(_border_image_slice_, false, default_slices, offset(m_border_image.slice));
	if (slices.size() == 4)
		for (int i = 0; i < 4; ++i) m_border_image.slice[i] = slices[i];
	const length_vector default_image_widths(4, css_length(1, css_units_none));
	const auto& image_widths = el->get_property<length_vector>(_border_image_width_, false,
		default_image_widths, offset(m_border_image.width));
	if (image_widths.size() == 4) for (int i = 0; i < 4; ++i) {
		m_border_image.width[i] = image_widths[i];
		if (!m_border_image.width[i].is_predefined() &&
			m_border_image.width[i].units() != css_units_none &&
			m_border_image.width[i].units() != css_units_percentage)
			doc->cvt_units(m_border_image.width[i], m_font_metrics, 0);
	}
	const length_vector default_image_outsets(4, css_length(0, css_units_none));
	const auto& image_outsets = el->get_property<length_vector>(_border_image_outset_, false,
		default_image_outsets, offset(m_border_image.outset));
	if (image_outsets.size() == 4) for (int i = 0; i < 4; ++i) {
		m_border_image.outset[i] = image_outsets[i];
		if (m_border_image.outset[i].units() != css_units_none)
			doc->cvt_units(m_border_image.outset[i], m_font_metrics, 0);
	}
	const int_vector default_repeat {border_image_stretch, border_image_stretch};
	const auto& repeat = el->get_property<int_vector>(_border_image_repeat_, false, default_repeat, offset(m_border_image.repeat_x));
	if (repeat.size() == 2) {
		m_border_image.repeat_x = (border_image_repeat) repeat[0];
		m_border_image.repeat_y = (border_image_repeat) repeat[1];
	}
	m_border_image.fill = el->get_property<int>(__litehtml_border_image_fill_, false, 0, offset(m_border_image.fill)) != 0;
	if (!m_border_image.source.empty())
		doc->container()->load_image(m_border_image.source.c_str(), m_border_image.baseurl.c_str(), true);

	m_outline.color = get_color_property(el, _outline_color_, false, m_color, offset(m_outline.color));
	m_outline.style = (border_style) el->get_property<int>(_outline_style_, false, border_style_none, offset(m_outline.style));
	m_outline.width = el->get_property<css_length>(_outline_width_, false, border_width_medium_value, offset(m_outline.width));
	m_outline_offset = el->get_property<css_length>(_outline_offset_, false, 0, offset(m_outline_offset));
	if (m_outline.style == border_style_none) m_outline.width = 0;
	snap_border_width(m_outline.width, doc);
	doc->cvt_units(m_outline_offset, m_font_metrics, 0);
	if (m_outline.width.val() > 0 && m_outline.color.alpha) doc->note_outline();

	m_css_borders.radius.top_left_x = el->get_property<css_length>(_border_top_left_radius_x_, false, 0, offset(m_css_borders.radius.top_left_x));
	m_css_borders.radius.top_left_y = el->get_property<css_length>(_border_top_left_radius_y_, false, 0, offset(m_css_borders.radius.top_left_y));

	m_css_borders.radius.top_right_x = el->get_property<css_length>(_border_top_right_radius_x_, false, 0, offset(m_css_borders.radius.top_right_x));
	m_css_borders.radius.top_right_y = el->get_property<css_length>(_border_top_right_radius_y_, false, 0, offset(m_css_borders.radius.top_right_y));

	m_css_borders.radius.bottom_left_x = el->get_property<css_length>(_border_bottom_left_radius_x_, false, 0, offset(m_css_borders.radius.bottom_left_x));
	m_css_borders.radius.bottom_left_y = el->get_property<css_length>(_border_bottom_left_radius_y_, false, 0, offset(m_css_borders.radius.bottom_left_y));

	m_css_borders.radius.bottom_right_x = el->get_property<css_length>(_border_bottom_right_radius_x_, false, 0, offset(m_css_borders.radius.bottom_right_x));
	m_css_borders.radius.bottom_right_y = el->get_property<css_length>(_border_bottom_right_radius_y_, false, 0, offset(m_css_borders.radius.bottom_right_y));

	doc->cvt_units( m_css_borders.radius.top_left_x,			m_font_metrics, 0);
	doc->cvt_units( m_css_borders.radius.top_left_y,			m_font_metrics, 0);
	doc->cvt_units( m_css_borders.radius.top_right_x,			m_font_metrics, 0);
	doc->cvt_units( m_css_borders.radius.top_right_y,			m_font_metrics, 0);
	doc->cvt_units( m_css_borders.radius.bottom_left_x,		m_font_metrics, 0);
	doc->cvt_units( m_css_borders.radius.bottom_left_y,		m_font_metrics, 0);
	doc->cvt_units( m_css_borders.radius.bottom_right_x,		m_font_metrics, 0);
	doc->cvt_units( m_css_borders.radius.bottom_right_y,		m_font_metrics, 0);

	m_border_collapse = (border_collapse) el->get_property<int>(_border_collapse_, true, border_collapse_separate, offset(m_border_collapse));

	m_css_border_spacing_x = el->get_property<css_length>(__litehtml_border_spacing_x_, true, 0, offset(m_css_border_spacing_x));
	m_css_border_spacing_y = el->get_property<css_length>(__litehtml_border_spacing_y_, true, 0, offset(m_css_border_spacing_y));

	doc->cvt_units(m_css_border_spacing_x, m_font_metrics, 0);
	doc->cvt_units(m_css_border_spacing_y, m_font_metrics, 0);

	m_css_offsets.left	 = el->get_property<css_length>(_left_,	 false, _auto, offset(m_css_offsets.left));
	m_css_offsets.right  = el->get_property<css_length>(_right_, false, _auto, offset(m_css_offsets.right));
	m_css_offsets.top	 = el->get_property<css_length>(_top_,	 false, _auto, offset(m_css_offsets.top));
	m_css_offsets.bottom = el->get_property<css_length>(_bottom_,false, _auto, offset(m_css_offsets.bottom));

	doc->cvt_units(m_css_offsets.left,   m_font_metrics, 0);
	doc->cvt_units(m_css_offsets.right,  m_font_metrics, 0);
	doc->cvt_units(m_css_offsets.top,    m_font_metrics, 0);
	doc->cvt_units(m_css_offsets.bottom, m_font_metrics, 0);

	m_z_index = el->get_property<css_length>(_z_index_, false, _auto, offset(m_z_index));
	m_content = el->get_property<string>(_content_, false, "", offset(m_content));
	m_cursor = el->get_property<string>(_cursor_, true, "auto", offset(m_cursor));

	m_css_text_indent = el->get_property<css_length>(_text_indent_, true, 0, offset(m_css_text_indent));
	doc->cvt_units(m_css_text_indent, m_font_metrics, 0);

	m_line_height.css_value = el->get_property<css_length>(_line_height_, true, normal, offset(m_line_height.css_value));
	if(m_line_height.css_value.is_predefined())
	{
		m_line_height.computed_value = m_font_metrics.height;
	} else if(m_line_height.css_value.units() == css_units_none)
	{
		m_line_height.computed_value = (pixel_t) (m_line_height.css_value.val() * font_size);
	} else
	{
		m_line_height.computed_value = doc->to_pixels(m_line_height.css_value, m_font_metrics, m_font_metrics.font_size);
		m_line_height.css_value = (float) m_line_height.computed_value;
	}

	// Resolve percentages against this element's computed line-height, before a
	// replaced element's layout can substitute its image height. Explicit inherit
	// must copy the parent's absolute computed shift, not re-resolve its em/%.
	m_vertical_align = el->get_property<css_length>(_vertical_align_, false,
		css_length::predef_value(va_baseline), offset(m_vertical_align));
	if (!m_vertical_align.is_predefined())
		m_vertical_align = (float)doc->to_pixels(m_vertical_align, m_font_metrics, m_line_height.computed_value);

	m_list_style_type     = (list_style_type)     el->get_property<int>(_list_style_type_,     true, list_style_type_disc,        offset(m_list_style_type));
	m_list_style_position = (list_style_position) el->get_property<int>(_list_style_position_, true, list_style_position_outside, offset(m_list_style_position));

	m_list_style_image = el->get_property<string>(_list_style_image_, true, "", offset(m_list_style_image));
	if (!m_list_style_image.empty())
	{
		m_list_style_image_baseurl = el->get_property<string>(_list_style_image_baseurl_, true, "", offset(m_list_style_image_baseurl));
		doc->container()->load_image(m_list_style_image.c_str(), m_list_style_image_baseurl.c_str(), true);
	}

	m_order = el->get_property<int>(_order_, false, 0, offset(m_order));

	compute_background(el, doc);
	compute_flex(el, doc);
}

// used for all color properties except `color` (color:currentcolor is converted to color:inherit during parsing)
litehtml::web_color litehtml::css_properties::get_color_property(const html_tag* el, string_id name, bool inherited, web_color default_value, uint_ptr member_offset) const
{
	web_color color = el->get_property<web_color>(name, inherited, default_value, member_offset);
	if (color.is_current_color) color = m_color;
	return color;
}

static const litehtml::pixel_t font_size_table[8][7] =
{
		{ 9,    9,     9,     9,    11,    14,    18},
		{ 9,    9,     9,    10,    12,    15,    20},
		{ 9,    9,     9,    11,    13,    17,    22},
		{ 9,    9,    10,    12,    14,    18,    24},
		{ 9,    9,    10,    13,    16,    20,    26},
		{ 9,    9,    11,    14,    17,    21,    28},
		{ 9,   10,    12,    15,    17,    23,    30},
		{ 9,   10,    13,    16,    18,    24,    32}
};

namespace {
std::uint32_t font_tag(const char* value)
{
	return (std::uint32_t(std::uint8_t(value[0])) << 24) |
		(std::uint32_t(std::uint8_t(value[1])) << 16) |
		(std::uint32_t(std::uint8_t(value[2])) << 8) |
		 std::uint32_t(std::uint8_t(value[3]));
}

void add_font_feature(std::vector<litehtml::font_feature>& features,
	const char* tag, std::uint32_t value)
{
	features.push_back({font_tag(tag), value});
}

void add_ligature_features(const litehtml::string& value,
	std::vector<litehtml::font_feature>& features)
{
	if (value == "normal") return;
	if (value == "none") {
		add_font_feature(features, "liga", 0);
		add_font_feature(features, "clig", 0);
		add_font_feature(features, "dlig", 0);
		add_font_feature(features, "hlig", 0);
		add_font_feature(features, "calt", 0);
		return;
	}
	for (const auto& token : litehtml::split_string(value)) {
		if (token == "common-ligatures") {
			add_font_feature(features, "liga", 1);
			add_font_feature(features, "clig", 1);
		} else if (token == "no-common-ligatures") {
			add_font_feature(features, "liga", 0);
			add_font_feature(features, "clig", 0);
		} else if (token == "discretionary-ligatures") {
			add_font_feature(features, "dlig", 1);
		} else if (token == "no-discretionary-ligatures") {
			add_font_feature(features, "dlig", 0);
		} else if (token == "historical-ligatures") {
			add_font_feature(features, "hlig", 1);
		} else if (token == "no-historical-ligatures") {
			add_font_feature(features, "hlig", 0);
		} else if (token == "contextual") {
			add_font_feature(features, "calt", 1);
		} else if (token == "no-contextual") {
			add_font_feature(features, "calt", 0);
		}
	}
}

void add_low_level_features(const litehtml::string& value,
	std::vector<litehtml::font_feature>& features)
{
	if (value == "normal") return;
	std::size_t index = 0;
	while (index + 6 <= value.size()) {
		const auto tag = font_tag(value.data() + index);
		index += 4;
		if (value[index++] != ':') return;
		std::uint64_t setting = 0;
		bool has_digit = false;
		while (index < value.size() && value[index] >= '0' && value[index] <= '9') {
			has_digit = true;
			setting = setting * 10 + std::uint64_t(value[index++] - '0');
			if (setting > 0xffffffffULL) return;
		}
		if (!has_digit || index >= value.size() || value[index++] != ';') return;
		features.push_back({tag, static_cast<std::uint32_t>(setting)});
	}
}
}

void litehtml::css_properties::compute_font(const html_tag* el, const document::ptr& doc)
{
	// initialize font size
	css_length sz = el->get_property<css_length>(_font_size_, true, css_length::predef_value(font_size_medium), offset(m_font_size));

	pixel_t parent_sz = 0;
	pixel_t doc_font_size = doc->container()->get_default_font_size();
	element::ptr el_parent = el->parent();
	if (el_parent)
	{
		parent_sz = el_parent->css().get_font_size();
	} else
	{
		parent_sz = doc_font_size;
	}

	pixel_t font_size = parent_sz;

	if(sz.is_predefined())
	{
		int idx_in_table = round_f(doc_font_size - 9);
		if(idx_in_table >= 0 && idx_in_table <= 7)
		{
			if(sz.predef() >= font_size_xx_small && sz.predef() <= font_size_xx_large)
			{
				font_size = font_size_table[idx_in_table][sz.predef()];
			} else if(sz.predef() == font_size_smaller)
			{
				font_size = parent_sz / (pixel_t) 1.2;
			}  else if(sz.predef() == font_size_larger)
			{
				font_size = parent_sz * (pixel_t) 1.2;
			} else
			{
				font_size = parent_sz;
			}
		} else
		{
			switch(sz.predef())
			{
				case font_size_xx_small:
					font_size = doc_font_size * 3 / 5;
					break;
				case font_size_x_small:
					font_size = doc_font_size * 3 / 4;
					break;
				case font_size_small:
					font_size = doc_font_size * 8 / 9;
					break;
				case font_size_large:
					font_size = doc_font_size * 6 / 5;
					break;
				case font_size_x_large:
					font_size = doc_font_size * 3 / 2;
					break;
				case font_size_xx_large:
					font_size = doc_font_size * 2;
					break;
				case font_size_smaller:
					font_size = parent_sz / (pixel_t) 1.2;
					break;
				case font_size_larger:
					font_size = parent_sz * (pixel_t) 1.2;
					break;
				default:
					font_size = parent_sz;
					break;
			}
		}
	} else
	{
		if(sz.units() == css_units_percentage)
		{
			font_size = sz.calc_percent(parent_sz);
		} else
		{
			font_metrics fm;
			fm.x_height = fm.font_size = parent_sz;
			font_size = doc->to_pixels(sz, fm, 0);
		}
	}

	m_font_size = (float)font_size;

	// initialize font
	m_font_family		=              el->get_property<string>(    _font_family_,		true, doc->container()->get_default_font_name(),	offset(m_font_family));
	m_font_weight		=              el->get_property<css_length>(_font_weight_,		true, css_length::predef_value(font_weight_normal), offset(m_font_weight));
	m_font_style = el->get_property<font_style_value>(_font_style_, true,
		font_style_value{}, offset(m_font_style));
	m_font_synthesis_weight = el->get_property<int>(_font_synthesis_weight_, true, 0, offset(m_font_synthesis_weight));
	m_font_synthesis_style = el->get_property<int>(_font_synthesis_style_, true, 0, offset(m_font_synthesis_style));
	m_font_synthesis_small_caps = el->get_property<int>(_font_synthesis_small_caps_, true, 0, offset(m_font_synthesis_small_caps));
	m_font_synthesis_position = el->get_property<int>(_font_synthesis_position_, true, 0, offset(m_font_synthesis_position));
	m_font_variant		=              el->get_property<int>(       _font_variant_,		true, font_variant_normal,						offset(m_font_variant));
	m_font_kerning		=              el->get_property<int>(       _font_kerning_,		true, font_kerning_auto,						offset(m_font_kerning));
	m_font_variant_ligatures = el->get_property<string>(_font_variant_ligatures_, true, "normal", offset(m_font_variant_ligatures));
	m_font_feature_settings = el->get_property<string>(_font_feature_settings_, true, "normal", offset(m_font_feature_settings));
	bool propagate_decoration = !is_one_of(m_display, display_inline_block, display_inline_table, display_inline_flex) &&
								m_float == float_none && !is_one_of(m_el_position, element_position_absolute, element_position_fixed);

	// CSS decoration properties are not inherited. Applied ancestor lines are
	// independent decorating boxes, including when a child declares `none`.
	m_text_decoration_line = el->get_property<int>(_text_decoration_line_, false, text_decoration_line_none, offset(m_text_decoration_line));
	m_text_decoration_skip_ink = el->get_property<int>(_text_decoration_skip_ink_, true,
		text_decoration_skip_ink_auto, offset(m_text_decoration_skip_ink));
	m_text_underline_position = el->get_property<int>(_text_underline_position_, true,
		text_underline_position_auto, offset(m_text_underline_position));
	m_text_underline_offset = el->get_property<css_length>(_text_underline_offset_, true,
		css_length::predef_value(), offset(m_text_underline_offset));

	m_decoration_origins.clear();
	if (propagate_decoration && el->parent())
		m_decoration_origins = el->parent()->css().decoration_origins();
	// Ruby annotations are not the base text; display:none has no box.
	if (std::strcmp(el->get_tagName(), "rt") == 0 || std::strcmp(el->get_tagName(), "rtc") == 0)
		m_decoration_origins.clear();
	if (m_text_decoration_line && m_display != display_none)
	{
		if (m_decoration_origins.size() < 64) m_decoration_origins.push_back(this);
		else doc->container()->report_layout_warning("Text decoration origin budget exceeded");
	}

	// Retain computed longhands even without a local line: a descendant may
	// explicitly request `inherit`. Ordinary descendants keep initial values.
	m_text_decoration_thickness = el->get_property<css_length>(_text_decoration_thickness_, false, css_length::predef_value(text_decoration_thickness_auto), offset(m_text_decoration_thickness));
	m_text_decoration_style = (text_decoration_style) el->get_property<int>(_text_decoration_style_, false, text_decoration_style_solid, offset(m_text_decoration_style));
	m_text_decoration_color = get_color_property(el, _text_decoration_color_, false, web_color::current_color, offset(m_text_decoration_color));

	// text-emphasis
	m_text_emphasis_style = el->get_property<string>(_text_emphasis_style_, true, "none", offset(m_text_emphasis_style));
	m_text_emphasis_position = el->get_property<int>(_text_emphasis_position_, true, text_emphasis_position_over, offset(m_text_emphasis_position));
	m_text_emphasis_color = get_color_property(el, _text_emphasis_color_, true, web_color::current_color, offset(m_text_emphasis_color));

	if(m_font_weight.is_predefined())
	{
		switch(m_font_weight.predef())
		{
			case font_weight_bold:
				m_font_weight = 700;
				break;
			case font_weight_bolder:
				{
					const int inherited = (int) el->parent()->css().m_font_weight.val();
					if(inherited < 400) m_font_weight = 400;
					else if(inherited >= 400 && inherited < 600) m_font_weight = 700;
					else m_font_weight = 900;
				}
				break;
			case font_weight_lighter:
				{
					const int inherited = (int) el->parent()->css().m_font_weight.val();
					if(inherited < 600) m_font_weight = 100;
					else if(inherited >= 600 && inherited < 800) m_font_weight = 400;
					else m_font_weight = 700;
				}
				break;
			default:
				m_font_weight = 400;
				break;
		}
	}

	font_description descr;
	descr.family 				= m_font_family;
	// Keep the computed CSS size for shaping and font-relative lengths alike.
	// Rounding here aliases distinct fonts and even turns positive subpixel
	// sizes into document::get_font's zero-size/no-font sentinel.
	descr.size					= font_size;
	descr.style = m_font_style.style;
	descr.oblique_angle = m_font_style.angle;
	descr.synthesis = (m_font_synthesis_weight == 0 ? 1U : 0U) |
		(m_font_synthesis_style == 0 ? 6U : m_font_synthesis_style == 2 ? 4U : 0U) |
		(m_font_synthesis_small_caps == 0 ? 8U : 0U) |
		(m_font_synthesis_position == 0 ? 16U : 0U);
	descr.weight				= (int) m_font_weight.val();
	descr.decoration_line		= m_text_decoration_line;
	descr.decoration_thickness	= m_text_decoration_thickness;
	descr.decoration_style		= m_text_decoration_style;
	descr.decoration_color		= m_text_decoration_color;
	descr.decoration_skip_ink	= m_text_decoration_skip_ink;
	descr.underline_position	= m_text_underline_position;
	descr.underline_offset		= m_text_underline_offset;
	if (!m_text_decoration_line)
	{
		// Computed longhands still exist for explicit inheritance, but with no
		// local line they are not part of this font's paint identity. In
		// particular, resolved currentColor must not turn a paint-only color
		// span into a shaping boundary (breaking ffi/Arabic joining). Applied
		// ancestor lines and descendant skip-ink live in origin fragments.
		descr.decoration_thickness = css_length::predef_value(text_decoration_thickness_auto);
		descr.decoration_style = text_decoration_style_solid;
		descr.decoration_color = web_color::current_color;
		descr.decoration_skip_ink = text_decoration_skip_ink_auto;
		descr.underline_position = text_underline_position_auto;
		descr.underline_offset = css_length::predef_value();
	}
	descr.emphasis_style		= m_text_emphasis_style;
	descr.emphasis_color		= m_text_emphasis_color;
	descr.emphasis_position		= m_text_emphasis_position;

	m_font = doc->get_font(descr, &m_font_metrics);
	// text-underline-offset inherits its computed length. Resolve relative units
	// after this element's font metrics exist so a child changing font-size does
	// not re-evaluate the parent's em/ex/ch declaration against the child font.
	if (!m_text_underline_offset.is_predefined())
		doc->cvt_units(m_text_underline_offset, m_font_metrics, font_size);
	if (!m_text_decoration_thickness.is_predefined())
		doc->cvt_units(m_text_decoration_thickness, m_font_metrics, font_size);
	// Resolve font-relative spacing using this element's unspaced metrics.
	// Store absolute computed lengths so a child changing font-size inherits
	// the parent's length, rather than re-evaluating its em value.
	m_letter_spacing = el->get_property<css_length>(_letter_spacing_, true, 0, offset(m_letter_spacing));
	m_word_spacing = el->get_property<css_length>(_word_spacing_, true, 0, offset(m_word_spacing));
	doc->cvt_units(m_letter_spacing, m_font_metrics, 0);
	doc->cvt_units(m_word_spacing, m_font_metrics, 0);
	descr.letter_spacing = m_letter_spacing.is_predefined() ? 0 : m_letter_spacing.val();
	descr.word_spacing = m_word_spacing.is_predefined() ? 0 : m_word_spacing.val();
	// CSS Fonts resolves high-level controls first, then applies the CSS Text
	// letter-spacing ligature suppression, and finally font-feature-settings.
	// Keeping duplicate tags in that order lets HarfBuzz's last value win.
	if (m_font_kerning == font_kerning_normal) add_font_feature(descr.features, "kern", 1);
	else if (m_font_kerning == font_kerning_none) add_font_feature(descr.features, "kern", 0);
	if (m_font_variant == font_variant_small_caps) add_font_feature(descr.features, "smcp", 1);
	add_ligature_features(m_font_variant_ligatures, descr.features);
	if (descr.letter_spacing != 0) {
		add_font_feature(descr.features, "liga", 0);
		add_font_feature(descr.features, "clig", 0);
	}
	add_low_level_features(m_font_feature_settings, descr.features);
	if (descr.letter_spacing != 0 || descr.word_spacing != 0 || !descr.features.empty())
		m_font = doc->get_font(descr, &m_font_metrics);
}

void litehtml::css_properties::compute_background(const html_tag* el, const document::ptr& doc)
{
	m_bg.m_color		= get_color_property(el, _background_color_, false, web_color::transparent, offset(m_bg.m_color));

	const css_size auto_auto(css_length::predef_value(background_size_auto), css_length::predef_value(background_size_auto));
	m_bg.m_position_x	= el->get_property<length_vector>(_background_position_x_, false, { css_length(0, css_units_percentage) }, offset(m_bg.m_position_x));
	m_bg.m_position_y	= el->get_property<length_vector>(_background_position_y_, false, { css_length(0, css_units_percentage) }, offset(m_bg.m_position_y));
	m_bg.m_size			= el->get_property<size_vector>  (_background_size_,       false, { auto_auto }, offset(m_bg.m_size));

	for (auto& x : m_bg.m_position_x) doc->cvt_units(x, m_font_metrics, 0);
	for (auto& y : m_bg.m_position_y) doc->cvt_units(y, m_font_metrics, 0);
	for (auto& size : m_bg.m_size)
	{
		doc->cvt_units(size.width,  m_font_metrics, 0);
		doc->cvt_units(size.height, m_font_metrics, 0);
	}

	m_bg.m_attachment = el->get_property<int_vector>(_background_attachment_, false, { background_attachment_scroll }, offset(m_bg.m_attachment));
	m_bg.m_repeat     = el->get_property<int_vector>(_background_repeat_,     false, { background_repeat_repeat },     offset(m_bg.m_repeat));
	m_bg.m_clip       = el->get_property<int_vector>(_background_clip_,       false, { background_box_border },        offset(m_bg.m_clip));
	m_bg.m_origin     = el->get_property<int_vector>(_background_origin_,     false, { background_box_padding },       offset(m_bg.m_origin));

	m_bg.m_image   = el->get_property<vector<image>>(_background_image_,  false, {{}}, offset(m_bg.m_image));
	m_bg.m_baseurl = el->get_property<string>(_background_image_baseurl_, false, "",   offset(m_bg.m_baseurl));

	for (auto& image : m_bg.m_image)
	{
		switch (image.type)
		{

			case image::type_none:
				break;
			case image::type_url:
				if (!image.url.empty())
				{
					doc->container()->load_image(image.url.c_str(), m_bg.m_baseurl.c_str(), true);
				}
				break;
			case image::type_gradient:
				doc->cvt_units(image.m_gradient.position_x, m_font_metrics, 0);
				doc->cvt_units(image.m_gradient.position_y, m_font_metrics, 0);
				doc->cvt_units(image.m_gradient.radial_radius_x, m_font_metrics, 0);
				doc->cvt_units(image.m_gradient.radial_radius_y, m_font_metrics, 0);
				for(auto& item : image.m_gradient.m_colors)
				{
					if (item.color.is_current_color) item.color = m_color;
					if (item.length)
						doc->cvt_units(*item.length, m_font_metrics, 0);
				}
				break;
		}
	}
}

void litehtml::css_properties::compute_flex(const html_tag* el, const document::ptr& doc)
{
	if (m_display == display_flex || m_display == display_inline_flex)
	{
		m_flex_direction = (flex_direction) el->get_property<int>(_flex_direction_, false, flex_direction_row, offset(m_flex_direction));
		m_flex_wrap = (flex_wrap) el->get_property<int>(_flex_wrap_, false, flex_wrap_nowrap, offset(m_flex_wrap));

		m_flex_justify_content = (flex_justify_content) el->get_property<int>(_justify_content_, false, flex_justify_content_flex_start, offset(m_flex_justify_content));
		m_flex_align_items = (flex_align_items) el->get_property<int>(_align_items_, false, flex_align_items_normal, offset(m_flex_align_items));
		m_flex_align_content = (flex_align_content) el->get_property<int>(_align_content_, false, flex_align_content_stretch, offset(m_flex_align_content));
	}
	m_flex_align_self = (flex_align_items) el->get_property<int>(_align_self_, false, flex_align_items_auto, offset(m_flex_align_self));
	auto parent = el->parent();
	if (parent && (parent->css().m_display == display_flex || parent->css().m_display == display_inline_flex))
	{
		m_flex_grow = el->get_property<float>(_flex_grow_, false, 0, offset(m_flex_grow));
		m_flex_shrink = el->get_property<float>(_flex_shrink_, false, 1, offset(m_flex_shrink));
		m_flex_basis = el->get_property<css_length>(_flex_basis_, false, css_length::predef_value(flex_basis_auto), offset(m_flex_basis));
		if(!m_flex_basis.is_predefined() && m_flex_basis.units() == css_units_none && m_flex_basis.val() != 0)
		{
			// flex-basis property must contain units
			m_flex_basis.predef(flex_basis_auto);
		}
		doc->cvt_units(m_flex_basis, m_font_metrics, 0);
		if(m_display == display_inline || m_display == display_inline_block)
		{
			m_display = display_block;
		} else if(m_display == display_inline_table)
		{
			m_display = display_table;
		} else if(m_display == display_inline_flex)
		{
			m_display = display_flex;
		}
	}
}

// https://www.w3.org/TR/css-values-4/#snap-a-length-as-a-border-width
void litehtml::css_properties::snap_border_width(css_length& width, const std::shared_ptr<document>& doc)
{
	if (width.is_predefined() || width.units() == css_units_percentage)
	{
		return;
	}

	const pixel_t scale = doc->container()->device_pixel_ratio();
	pixel_t px = doc->to_pixels(width, m_font_metrics, 0) * scale;

	if (px > 0 && px < 1)
	{
		px = 1;
	} else
	{
		px = std::floor(px);
	}

	width.set_value(px / scale, css_units_px);
}

std::vector<std::tuple<litehtml::string, litehtml::string>> litehtml::css_properties::dump_get_attrs()
{
	std::vector<std::tuple<string, string>> ret;

	ret.emplace_back("display", index_value(m_display, style_display_strings));
	ret.emplace_back("el_position", index_value(m_el_position, element_position_strings));
	ret.emplace_back("text_align", index_value(m_text_align, text_align_strings));
	ret.emplace_back("text_justify", index_value(m_text_justify, text_justify_strings));
	ret.emplace_back("direction", index_value(m_direction, css_direction_strings));
	ret.emplace_back("unicode_bidi", index_value(m_unicode_bidi, unicode_bidi_strings));
	ret.emplace_back("font_size", m_font_size.to_string());
	ret.emplace_back("overflow-x", index_value(m_overflow_x, overflow_strings));
	ret.emplace_back("overflow-y", index_value(m_overflow_y, overflow_strings));
	ret.emplace_back("white_space", index_value(m_white_space, white_space_strings));
	ret.emplace_back("visibility", index_value(m_visibility, visibility_strings));
	ret.emplace_back("opacity", std::to_string(m_opacity));
	ret.emplace_back("appearance", index_value(m_appearance, appearance_strings));
	ret.emplace_back("box_sizing", index_value(m_box_sizing, box_sizing_strings));
	ret.emplace_back("z_index", m_z_index.to_string());
	ret.emplace_back("vertical_align", m_vertical_align.is_predefined()
		? index_value(m_vertical_align.predef(), vertical_align_strings) : m_vertical_align.to_string());
	ret.emplace_back("float", index_value(m_float, element_float_strings));
	ret.emplace_back("clear", index_value(m_clear, element_clear_strings));
	ret.emplace_back("margins", m_css_margins.to_string());
	ret.emplace_back("padding", m_css_padding.to_string());
	ret.emplace_back("borders", m_css_borders.to_string());
	ret.emplace_back("width", m_css_width.to_string());
	ret.emplace_back("height", m_css_height.to_string());
	ret.emplace_back("min_width", m_css_min_width.to_string());
	ret.emplace_back("min_height", m_css_min_width.to_string());
	ret.emplace_back("max_width", m_css_max_width.to_string());
	ret.emplace_back("max_height", m_css_max_width.to_string());
	ret.emplace_back("offsets", m_css_offsets.to_string());
	ret.emplace_back("text_indent", m_css_text_indent.to_string());
	ret.emplace_back("line_height", std::to_string(m_line_height.computed_value));
	ret.emplace_back("list_style_type", index_value(m_list_style_type, list_style_type_strings));
	ret.emplace_back("list_style_position", index_value(m_list_style_position, list_style_position_strings));
	ret.emplace_back("border_spacing_x", m_css_border_spacing_x.to_string());
	ret.emplace_back("border_spacing_y", m_css_border_spacing_y.to_string());

	return ret;
}
