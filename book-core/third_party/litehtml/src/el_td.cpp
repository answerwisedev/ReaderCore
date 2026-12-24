#include "el_td.h"
#include "document.h"

namespace litehtml
{

el_td::el_td(const shared_ptr<document>& doc) : html_tag(doc)
{
}

void el_td::parse_attributes()
{
	// https://html.spec.whatwg.org/multipage/rendering.html#tables-2:attr-tdth-width
	const char* str = get_attr("width");
	if (str)
		map_to_dimension_property_ignoring_zero(_width_, str);

	// https://html.spec.whatwg.org/multipage/rendering.html#tables-2:attr-tdth-height
	str = get_attr("height");
	if (str)
		map_to_dimension_property_ignoring_zero(_height_, str);

	// https://html.spec.whatwg.org/multipage/rendering.html#tables-2:attr-background
	str = get_attr("background");
	if(str)
	{
		string url = "url('";
		url += str;
		url += "')";
		m_style.add_property(_background_image_, url);
	}

	str = get_attr("bgcolor");
	if (str)
	{
		m_style.add_property(_background_color_, str, "", false, get_document()->container());
	}

	map_align();

	str = get_attr("valign");
	if(str)
	{
		m_style.add_property(_vertical_align_, str);
	}

	auto table = parent();
	while (table && table->tag() != _table_) table = table->parent();
	if (table)
	{
		if (const auto* space = table->get_attr("cellpadding"))
			for (const auto side : {_padding_top_, _padding_right_, _padding_bottom_, _padding_left_})
				map_to_pixel_length_property(side, space);
		if (const auto* color = table->get_attr("bordercolor"))
			m_style.add_property(_border_color_, color, "", false, get_document()->container());
	}

	html_tag::parse_attributes();
}

} // namespace litehtml