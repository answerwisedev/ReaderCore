#include "html.h"
#include "el_text.h"
#include "document_container.h"

litehtml::el_text::el_text(const char* text, const document::ptr& doc, std::uint32_t source_node,
	std::uint32_t source_begin, std::uint32_t source_end) : element(doc),
	m_source_node(source_node), m_source_begin(source_begin), m_source_end(source_end)
{
	if(text)
	{
		m_text = text;
	}
	css_w().set_display(display_inline_text);
}

void litehtml::el_text::get_text( string& text ) const
{
	text += m_text;
}

void litehtml::el_text::compute_styles(bool /*recursive*/)
{
	element::ptr el_parent = parent();
	if (el_parent)
	{
		css_w().line_height_w() = el_parent->css().line_height();
		css_w().set_font(el_parent->css().get_font());
		css_w().set_font_metrics(el_parent->css().get_font_metrics());
		css_w().set_white_space(el_parent->css().get_white_space());
		css_w().set_word_break(el_parent->css().get_word_break());
		css_w().set_line_break(el_parent->css().get_line_break());
		css_w().set_hyphens(el_parent->css().get_hyphens());
		css_w().set_overflow_wrap(el_parent->css().get_overflow_wrap());
		css_w().set_text_transform(el_parent->css().get_text_transform());
		// `direction` on an inline with unicode-bidi:normal does not establish a
		// bidi scope. Resolve text against the nearest block/atomic scope instead.
		auto direction_owner = el_parent;
		while (direction_owner && direction_owner->css().get_display() == display_inline &&
			direction_owner->css().get_unicode_bidi() == unicode_bidi_normal &&
			direction_owner->parent())
		{
			direction_owner = direction_owner->parent();
		}
		css_w().set_direction(direction_owner ? direction_owner->css().get_direction() : direction_ltr);
	}
	css_w().set_display(display_inline_text);
	css_w().set_float(float_none);

	element::ptr p = parent();
	while(p && p->css().get_display() == display_inline)
	{
		if(p->css().get_position() == element_position_relative)
		{
			css_w().set_offsets(p->css().get_offsets());
			css_w().set_position(element_position_relative);
			break;
		}
		p = p->parent();
	}
	if(p)
	{
		css_w().set_position(element_position_static);
	}
}

litehtml::string litehtml::el_text::dump_get_name()
{
	return "text: \"" + get_escaped_string(m_text) + "\"";
}

std::vector<std::tuple<litehtml::string, litehtml::string>> litehtml::el_text::dump_get_attrs()
{
	return {};
}
