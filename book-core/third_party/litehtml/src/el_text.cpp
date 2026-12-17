#include "html.h"
#include "el_text.h"
#include "render_item.h"
#include "document_container.h"

litehtml::el_text::el_text(const char* text, const document::ptr& doc, std::uint32_t source_node,
	std::uint32_t source_begin, std::uint32_t source_end) : element(doc),
	m_source_node(source_node), m_source_begin(source_begin), m_source_end(source_end)
{
	if(text)
	{
		m_text = text;
	}
	m_use_transformed	= false;
	m_draw_spaces		= true;
	css_w().set_display(display_inline_text);
}

void litehtml::el_text::get_content_size( size& sz, pixel_t /*max_width*/ )
{
	ensure_layout_width();
	sz = m_size;
}

void litehtml::el_text::ensure_layout_width() const
{
	if (!m_width_pending && !m_spacing_pending) return;
	const auto font = css().get_font();
	auto container = get_document()->container();
	text_language_scope scope(container, language());
	if (m_width_pending)
	{
		m_size.width = font ? container->text_width(
			painted_text().c_str(), font, css().get_direction()) : 0;
		m_isolated_width = m_size.width;
		m_isolated_width_valid = true;
		m_width_pending = false;
	}
	if (m_spacing_pending)
	{
		// prepare_text_layout visits pairs in source order: the opening-side
		// adjustment on this node precedes its closing-side adjustment. Apply
		// exactly that order when geometry is first requested, not during CSS.
		const auto text = layout_text();
		if (!m_spacing_before.empty())
			m_size.width = std::max(pixel_t(0), container->text_spacing_trim_start(
				m_spacing_before, text, font, m_size.width));
		if (!m_spacing_after.empty())
			m_size.width = std::max(pixel_t(0), container->text_spacing_trim(
				text, font, m_spacing_after, m_size.width));
		m_spacing_pending = false;
	}
}

void litehtml::el_text::get_text( string& text ) const
{
	text += m_text;
}

void litehtml::el_text::set_layout_text(const string& text)
{
	m_width_pending = false;
	m_isolated_width_valid = false;
	m_conditional_hyphen_visible = false;
	m_conditional_hyphen_text.clear();
	m_transformed_text = text;
	m_use_transformed = true;
	auto el_parent = parent();
	if (!el_parent || is_break()) { m_size = {}; return; }
	const auto font = get_document()->container()->text_font(el_parent->css().get_font());
	m_size.height = el_parent->css().get_font_metrics().height;
	m_size.width = 0;
	m_width_pending = font != 0;
}

void litehtml::el_text::set_shape_context(const string& before, const string& after)
{
	m_shape_context.reset();
	m_shape_begin = m_shape_end = 0;
	m_shape_before = before;
	m_shape_after = after;
	// An empty pair is also used to clear stale context before a new layout
	// pass. Keep the contextual cluster width prepared by document::split_text.
	// A non-empty pair is stronger: it includes adjacent paint-only DOM runs,
	// which that earlier per-node measurement could not see.
	if ((before.empty() && after.empty()) || is_break()) return;
	auto el_parent = parent();
	const auto font = el_parent ? get_document()->container()->text_font(el_parent->css().get_font()) : 0;
	if (!font) return;
	text_language_scope scope(get_document()->container(), language());
	ensure_layout_width();
	m_size.width = get_document()->container()->text_width_context(
		painted_text().c_str(), font, m_shape_before, m_shape_after, m_size.width,
		m_isolated_width_valid ? m_isolated_width : pixel_t(-1),
		css().get_direction());
}

void litehtml::el_text::set_shape_context(std::shared_ptr<const string> context,
	std::uint32_t begin, std::uint32_t end)
{
	if (!context || begin > end || end > context->size() ||
		context->compare(begin, end - begin, painted_text()) != 0)
	{
		set_shape_context({}, {});
		return;
	}
	m_shape_before.clear();
	m_shape_after.clear();
	m_shape_context = std::move(context);
	m_shape_begin = begin;
	m_shape_end = end;
	if (begin == 0 && end == m_shape_context->size()) return;
	if (is_break()) return;
	auto el_parent = parent();
	const auto font = el_parent ? get_document()->container()->text_font(el_parent->css().get_font()) : 0;
	if (!font) return;
	text_language_scope scope(get_document()->container(), language());
	ensure_layout_width();
	m_size.width = get_document()->container()->text_width_context_range(
		painted_text().c_str(), m_shape_context, m_shape_begin, m_shape_end,
		font, m_size.width,
		m_isolated_width_valid ? m_isolated_width : pixel_t(-1), css().get_direction());
}

const litehtml::string& litehtml::el_text::painted_text() const
{
	return m_conditional_hyphen_visible ? m_conditional_hyphen_text :
		(m_use_transformed ? m_transformed_text : m_text);
}

bool litehtml::el_text::has_conditional_hyphen() const
{
	const auto& text = m_use_transformed ? m_transformed_text : m_text;
	return text.size() >= 2 &&
		static_cast<unsigned char>(text[text.size() - 2]) == 0xc2 &&
		static_cast<unsigned char>(text[text.size() - 1]) == 0xad;
}

litehtml::pixel_t litehtml::el_text::conditional_hyphen_delta(bool automatic) const
{
	if (!automatic && !has_conditional_hyphen()) return 0;
	text_language_scope scope(get_document()->container(), language());
	ensure_layout_width();
	const auto& base = m_use_transformed ? m_transformed_text : m_text;
	const auto painted = automatic ? base + "\xE2\x80\x90" :
		base.substr(0, base.size() - 2) + "\xE2\x80\x90";
	const auto font = css().get_font();
	if (!font) return 0;
	return std::max(pixel_t(0), get_document()->container()->text_width(
		painted.c_str(), font, css().get_direction()) - m_size.width);
}

bool litehtml::el_text::set_conditional_hyphen_visible(bool visible, bool automatic)
{
	if (!visible)
	{
		if (!m_conditional_hyphen_visible) return false;
		m_size.width = m_conditional_hyphen_original_width;
		m_isolated_width_valid = false;
		m_conditional_hyphen_visible = false;
		m_conditional_hyphen_text.clear();
		return true;
	}
	if (m_conditional_hyphen_visible || (!automatic && !has_conditional_hyphen())) return false;
	text_language_scope scope(get_document()->container(), language());
	ensure_layout_width();
	const auto& base = m_use_transformed ? m_transformed_text : m_text;
	m_conditional_hyphen_text = automatic ? base + "\xE2\x80\x90" :
		base.substr(0, base.size() - 2) + "\xE2\x80\x90"; // U+2010
	m_conditional_hyphen_original_width = m_size.width;
	const auto font = css().get_font();
	m_size.width = font ? get_document()->container()->text_width(
		m_conditional_hyphen_text.c_str(), font, css().get_direction()) : 0;
	m_isolated_width_valid = false;
	m_conditional_hyphen_visible = true;
	return true;
}

void litehtml::el_text::compute_styles(bool /*recursive*/)
{
	text_language_scope scope(get_document()->container(), language());
	m_width_pending = false;
	m_isolated_width_valid = false;
	m_spacing_pending = false;
	m_spacing_before.clear();
	m_spacing_after.clear();
	m_contextual_layout_width = false;
	m_shape_before.clear();
	m_shape_after.clear();
	m_shape_context.reset();
	m_shape_begin = m_shape_end = 0;
	m_conditional_hyphen_visible = false;
	m_conditional_hyphen_text.clear();
	element::ptr el_parent = parent();
	if (el_parent)
	{
		css_w().line_height_w() = el_parent->css().line_height();
	css_w().set_font(get_document()->container()->text_font(el_parent->css().get_font()));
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

	if(m_css.get_text_transform() != text_transform_none)
	{
		m_transformed_text	= m_text;
		m_use_transformed = true;
		get_document()->container()->transform_text(m_transformed_text, m_css.get_text_transform());
	} else
	{
		m_use_transformed = false;
	}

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

	if(is_white_space())
	{
		m_transformed_text = " ";
		m_use_transformed = true;
	} else
	{
		if(m_text == "\t")
		{
			m_transformed_text = "    ";
			m_use_transformed = true;
		}
		if(m_text == "\n" || m_text == "\r")
		{
			m_transformed_text = "";
			m_use_transformed = true;
		}
	}

	font_metrics fm;
	uint_ptr font = 0;
	if (el_parent)
	{
		font = el_parent->css().get_font();
		fm = el_parent->css().get_font_metrics();
	}
	if(is_break() || !font)
	{
		m_size.height	= 0;
		m_size.width	= 0;
	} else
	{
		m_size.height	= fm.height;
		m_size.width	= 0;
		// CSS inheritance and text transformation do not require glyph widths.
		// Formatting contexts request the exact width when they consume this
		// node; an explicit contextual advance can replace this pending work.
		m_width_pending = true;
	}
	m_draw_spaces = fm.draw_spaces;
}

void litehtml::el_text::draw(uint_ptr hdc, pixel_t x, pixel_t y, const position *clip, const std::shared_ptr<render_item> &ri)
{
	if(is_white_space() && !m_draw_spaces)
	{
		return;
	}

	position pos = ri->pos();
	pos.x	+= x;
	pos.y	+= y;
	// Layout may center ruby (and ordinary text) at fractional CSS coordinates.
	// Keep those coordinates through painting; the raster backend owns snapping.

	if(pos.does_intersect(clip))
	{
		element::ptr el_parent = parent();
		if (el_parent)
		{
			document::ptr doc = get_document();

			text_language_scope scope(doc->container(), language());
			const auto paint_font = el_parent->css().get_font();
			uint_ptr font = doc->container()->text_font(paint_font);
			if(font)
			{
				web_color color = el_parent->css().get_color();
				doc->container()->set_text_source(m_source_node, m_source_begin, m_source_end);
				if (m_conditional_hyphen_visible)
					doc->container()->set_conditional_hyphen(has_conditional_hyphen());
				else if (m_shape_context)
					doc->container()->set_text_context_range(
						m_shape_context, m_shape_begin, m_shape_end);
				else doc->container()->set_text_context(m_shape_before, m_shape_after);
				doc->container()->set_text_spacing_before(m_spacing_before);
				doc->container()->set_text_decorations(ri->text_decorations());
					doc->container()->draw_shadowed_text(hdc, painted_text().c_str(), font,
											color, pos, el_parent->css().get_text_shadows(),
											css().get_direction());
				doc->container()->clear_text_source();
				doc->container()->draw_text_emphasis(hdc,
					painted_text().c_str(), paint_font, pos,
					css().get_direction());
			}
		}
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
