#include <algorithm>

#include "html.h"
#include "html_tag.h"
#include "document.h"
#include "html_microsyntaxes.h"
#include "iterators.h"
#include "stylesheet.h"
#include "table.h"
#include "num_cvt.h"
#include "line_box.h"
#include "render_item.h"
#include "internal.h"
#include "document_container.h"
#include "el_text.h"
#include "utf8_strings.h"

namespace litehtml
{

litehtml::html_tag::html_tag(const std::shared_ptr<document>& doc) : element(doc)
{
	m_tag = empty_id;
	m_id = empty_id;
}

litehtml::html_tag::html_tag(const element::ptr& parent, const string& style) : element(parent->get_document()),
	m_tag(empty_id),
	m_id(empty_id)
{
	litehtml::style st;
	st.add(style);
	add_style(st);
	this->parent(parent);
	compute_styles();
}

bool litehtml::html_tag::appendChild(const element::ptr &el)
{
	if(el)
	{
		el->parent(shared_from_this());
		m_children.push_back(el);
		return true;
	}
	return false;
}

bool litehtml::html_tag::removeChild(const element::ptr &el)
{
	if(el && el->parent() == shared_from_this())
	{
		el->parent(nullptr);
		m_children.erase(std::remove(m_children.begin(), m_children.end(), el), m_children.end());
		return true;
	}
	return false;
}

void litehtml::html_tag::clearRecursive()
{
	for(auto& el : m_children)
	{
		el->clearRecursive();
		el->parent(nullptr);
	}
	m_children.clear();
}

string_id html_tag::id() const
{
	return m_id;
}

string_id html_tag::tag() const
{
	return m_tag;
}

const char* html_tag::get_tagName() const
{
	return _s(m_tag).c_str();
}

void html_tag::set_tagName( const char* tag )
{
	m_tag = _id(lowcase(tag));
}

void html_tag::set_attr( const char* _name, const char* _val )
{
	if (_name && _val)
	{
		// attribute names in attribute selector are matched ASCII case-insensitively regardless of document mode
		string name = lowcase(_name);
		// m_attrs has all attribute values, including class and id, in their original case
		// because in attribute selector values are matched case-sensitively even in quirks mode
		m_attrs[name] = _val;

		if (name == "class")
		{
			string val = _val;
			// class names in class selector (.xxx) are matched ASCII case-insensitively in quirks mode
			if (get_document()->mode() == quirks_mode) lcase(val);
			m_str_classes = split_string(val, whitespace, "", "");
			m_classes.clear();
			for (auto cls : m_str_classes) m_classes.push_back(_id(cls));
		}
		else if (name == "id")
		{
			string val = _val;
			// ids in id selector (#xxx) are matched ASCII case-insensitively in quirks mode
			if (get_document()->mode() == quirks_mode) lcase(val);
			m_id = _id(val);
		}
	}
}

const char* html_tag::get_attr( const char* name, const char* def ) const
{
	auto attr = m_attrs.find(name);
	if(attr != m_attrs.end())
	{
		return attr->second.c_str();
	}
	return def;
}

litehtml::elements_list litehtml::html_tag::select_all(const string& selector )
{
	css_selector sel;
	sel.parse(selector, get_document()->mode());

	return select_all(sel);
}

litehtml::elements_list litehtml::html_tag::select_all(const css_selector& selector )
{
	litehtml::elements_list res;
	select_all(selector, res);
	return res;
}

void litehtml::html_tag::select_all(const css_selector& selector, elements_list& res)
{
	if(select(selector))
	{
		res.push_back(shared_from_this());
	}

	for(auto& el : m_children)
	{
		el->select_all(selector, res);
	}
}


litehtml::element::ptr litehtml::html_tag::select_one( const string& selector )
{
	css_selector sel;
	sel.parse(selector, get_document()->mode());

	return select_one(sel);
}

litehtml::element::ptr litehtml::html_tag::select_one( const css_selector& selector )
{
	if(select(selector))
	{
		return shared_from_this();
	}

	for(auto& el : m_children)
	{
		element::ptr res = el->select_one(selector);
		if(res)
		{
			return res;
		}
	}
	return nullptr;
}

void litehtml::html_tag::apply_local_stylesheet(const litehtml::css& stylesheet)
{
	std::vector<std::size_t> offsets;
	const bool indexed = stylesheet.candidates(m_tag, m_id, m_classes, offsets);
	const auto& selectors = stylesheet.selectors();
	const auto count = indexed ? offsets.size() : selectors.size();
	for (std::size_t i = 0; i < count; ++i)
	{
		const auto& sel = selectors[indexed ? offsets[i] : i];
		// optimization
		{
			const auto& r = sel->m_right;
			if (r.m_tag != star_id && r.m_tag != m_tag)
				continue;

			if (!r.m_attrs.empty())
			{
				const auto& attr = r.m_attrs[0];
				if (attr.type == select_class && !(attr.name in m_classes))
					continue;
			}
		}

		int apply = select(*sel, false);

		if(apply != select_no_match)
		{
			used_selector::ptr us = std::make_unique<used_selector>(sel, false);

			if(sel->is_media_valid())
			{
				auto apply_before_after = [&]()
					{
						const auto& content_property = sel->m_style->get_property(_content_);
						bool content_none = content_property.is<string>() && content_property.get<string>() == "none";
						bool create = !content_none && (sel->m_right.m_attrs.size() > 1 || sel->m_right.m_tag != star_id);

						element::ptr el;
						if(apply & select_match_with_after)
						{
							el = get_element_after(*sel->m_style, create);
						} else if(apply & select_match_with_before)
						{
							el = get_element_before(*sel->m_style, create);
						} else
						{
							return;
						}
						if(el)
						{
							if(!content_none)
							{
								el->add_style(*sel->m_style);
							} else
							{
								el->parent()->removeChild(el);
							}
						} else
						{
							if(!content_none)
							{
								add_style(*sel->m_style);
							}
						}
						us->m_used = true;
					};


				if(apply & select_match_pseudo_class)
				{
					if(select(*sel, true))
					{
						if((apply & (select_match_with_after | select_match_with_before)))
						{
							apply_before_after();
						} else if(apply & select_match_with_first_letter)
						{
							add_first_letter_style(*sel->m_style);
							us->m_used = true;
						} else if(apply & select_match_with_first_line)
						{
							add_first_line_style(*sel->m_style);
							us->m_used = true;
						} else
						{
							add_style(*sel->m_style);
							us->m_used = true;
						}
					}
				} else if((apply & (select_match_with_after | select_match_with_before)))
				{
					apply_before_after();
				} else if(apply & select_match_with_first_letter)
				{
					add_first_letter_style(*sel->m_style);
					us->m_used = true;
				} else if(apply & select_match_with_first_line)
				{
					add_first_line_style(*sel->m_style);
					us->m_used = true;
				} else
				{
					add_style(*sel->m_style);
					us->m_used = true;
				}
			}
			m_used_styles.push_back(std::move(us));
		}
	}
}

void litehtml::html_tag::apply_stylesheet(const litehtml::css& stylesheet)
{
	// Release candidate scratch before descending into nested markup.
	apply_local_stylesheet(stylesheet);
	for(auto& el : m_children)
	{
		if(el->css().get_display() != display_inline_text)
		{
			el->apply_stylesheet(stylesheet);
		}
	}
}

void litehtml::html_tag::get_content_size( size& sz, pixel_t max_width )
{
	sz.height	= 0;
	if(m_css.get_display() == display_block)
	{
		sz.width	= max_width;
	} else
	{
		sz.width	= 0;
	}
}

void litehtml::html_tag::draw(uint_ptr hdc, pixel_t x, pixel_t y, const position *clip, const std::shared_ptr<render_item> &ri)
{
	position pos = ri->pos();
	pos.x	+= x;
	pos.y	+= y;

    // Inline fragment boxes are in the containing flow's coordinates. Their
    // shared m_pos stores only the relative translation, unlike block boxes.
    const bool relative_inline = m_css.get_display() == display_inline &&
        m_css.get_position() == element_position_relative;
    draw_background(hdc, x + (relative_inline ? ri->pos().x : 0),
        y + (relative_inline ? ri->pos().y : 0), clip, ri);

    // These are descendant margin/border/padding intervals, not text. Keep
    // their visibility, shadows and opacity in this box's own paint context.
    for (const auto& span : ri->decoration_spans())
    {
        auto box = span.box;
        box.x += x;
        box.y += y;
        if (m_css.get_position() == element_position_relative)
        {
            box.x += ri->pos().x;
            box.y += ri->pos().y;
        }
        get_document()->container()->draw_decoration_span(hdc, m_css.get_font(),
            m_css.get_color(), box, span.fragments, m_css.get_text_shadows(), m_css.get_direction());
    }

	if(m_css.get_display() == display_list_item &&
		(m_css.get_list_style_type() != list_style_type_none || m_css.get_list_style_image() != ""))
	{
		if(m_css.get_overflow() > overflow_visible)
		{
			position border_box = pos;
			border_box += ri->get_paddings();
			border_box += ri->get_borders();

			border_radiuses bdr_radius = m_css.get_borders().radius.calc_percents(border_box.width, border_box.height);

			bdr_radius -= ri->get_borders();
			bdr_radius -= ri->get_paddings();

			get_document()->container()->set_clip(pos, bdr_radius);
		}

		draw_list_marker(hdc, pos, ri);

		if(m_css.get_overflow() > overflow_visible)
		{
			get_document()->container()->del_clip();
		}
	}
}

bool html_tag::get_custom_property(string_id name, css_token_vector& result) const
{
	const property_value& value = m_style.get_property(name);

	if (value.is<css_token_vector>())
	{
		result = value.get<css_token_vector>();
		return true;
	}
	else if (auto _parent = dynamic_cast<html_tag*>(parent().get()))
	{
		return _parent->get_custom_property(name, result);
	}
	return false;
}

void litehtml::html_tag::compute_styles(bool recursive)
{
	const char* style = get_attr("style");
	document::ptr doc = get_document();
	text_language_scope scope(doc->container(), language());

	if (style)
	{
		m_style.add(style, "", doc->container());
	}

	m_style.subst_vars(this);

	m_css.compute(this, doc);

	if (recursive)
	{
		for (const auto& el : m_children)
		{
			el->compute_styles();
		}
	}
}

bool litehtml::html_tag::is_white_space() const
{
	return false;
}

int	html_tag::select(const css_selector::vector& selector_list, bool apply_pseudo)
{
	for (auto sel : selector_list)
	{
		if (int result = select(*sel, apply_pseudo))
			return result;
	}
	return select_no_match;
}

int litehtml::html_tag::select(const string& selector)
{
	css_selector sel;
	sel.parse(selector, get_document()->mode());
	return select(sel, true);
}

int litehtml::html_tag::select(const css_selector& selector, bool apply_pseudo)
{
	int right_res = select(selector.m_right, apply_pseudo);
	if(right_res == select_no_match)
	{
		return select_no_match;
	}
	element::ptr el_parent = parent();
	if(selector.m_left)
	{
		if (!el_parent)
		{
			return select_no_match;
		}
		switch(selector.m_combinator)
		{
		case combinator_descendant:
			{
				bool is_pseudo = false;
				element::ptr res = find_ancestor(*selector.m_left, apply_pseudo, &is_pseudo);
				if(!res)
				{
					return select_no_match;
				} else
				{
					if(is_pseudo)
					{
						right_res |= select_match_pseudo_class;
					}
				}
			}
			break;
		case combinator_child:
			{
				int res = el_parent->select(*selector.m_left, apply_pseudo);
				if(res == select_no_match)
				{
					return select_no_match;
				} else
				{
					if(right_res != select_match_pseudo_class)
					{
						right_res |= res;
					}
				}
			}
			break;
		case combinator_adjacent_sibling:
			{
				bool is_pseudo = false;
				element::ptr res = el_parent->find_adjacent_sibling(shared_from_this(), *selector.m_left, apply_pseudo, &is_pseudo);
				if(!res)
				{
					return select_no_match;
				} else
				{
					if(is_pseudo)
					{
						right_res |= select_match_pseudo_class;
					}
				}
			}
			break;
		case combinator_general_sibling:
			{
				bool is_pseudo = false;
				element::ptr res =  el_parent->find_sibling(shared_from_this(), *selector.m_left, apply_pseudo, &is_pseudo);
				if(!res)
				{
					return select_no_match;
				} else
				{
					if(is_pseudo)
					{
						right_res |= select_match_pseudo_class;
					}
				}
			}
			break;
		default:
			right_res = select_no_match;
		}
	}
	return right_res;
}

int litehtml::html_tag::select(const css_element_selector& selector, bool apply_pseudo)
{
	if(selector.m_tag != star_id && selector.m_tag != m_tag)
	{
		return select_no_match;
	}

	int res = select_match;

	for(const auto& attr : selector.m_attrs)
	{
		switch(attr.type)
		{
		case select_class:
			if (!(attr.name in m_classes))
			{
				return select_no_match;
			}
			break;
		case select_id:
			if (attr.name != m_id)
			{
				return select_no_match;
			}
			break;
		case select_pseudo_element:
			if(attr.name == _after_)
			{
				if(selector.m_attrs.size() == 1 && selector.m_tag == star_id && m_tag != __tag_after_)
				{
					return select_no_match;
				}
				res |= select_match_with_after;
			} else if(attr.name == _before_)
			{
				if(selector.m_attrs.size() == 1 && selector.m_tag == star_id && m_tag != __tag_before_)
				{
					return select_no_match;
				}
				res |= select_match_with_before;
			} else if(attr.name == _id("first-letter"))
			{
				res |= select_match_with_first_letter;
			} else if(attr.name == _id("first-line"))
			{
				res |= select_match_with_first_line;
			} else
			{
				return select_no_match;
			}
			break;
		case select_pseudo_class:
			if(apply_pseudo)
			{
				if (select_pseudoclass(attr) == select_no_match)
				{
					return select_no_match;
				}
			} else
			{
				res |= select_match_pseudo_class;
			}
			break;
		default:
			if (select_attribute(attr) == select_no_match)
			{
				return select_no_match;
			}
		}
	}
	return res;
}

void html_tag::add_first_letter_style(const style& value)
{
	m_first_letter_style.combine(value);
	m_has_first_letter_style = true;
}

void html_tag::add_first_line_style(const style& value)
{
	m_first_line_style.combine(value);
	m_has_first_line_style = true;
}

bool html_tag::has_first_line_styles() const
{
	if(m_has_first_line_style) return true;
	for(const auto& child : m_children)
		if(auto tag = std::dynamic_pointer_cast<html_tag>(child); tag && tag->has_first_line_styles())
			return true;
	return false;
}

namespace
{
struct first_letter_target
{
	std::shared_ptr<html_tag> owner;
	std::shared_ptr<el_text> text;
};

first_letter_target find_first_letter_text(const element::ptr& node)
{
	auto owner = std::dynamic_pointer_cast<html_tag>(node);
	if(!owner) return {};
	for(const auto& child : owner->children())
	{
		if(child->css().get_display() == display_none || child->is_comment()) continue;
		if(auto text = std::dynamic_pointer_cast<el_text>(child))
		{
			string value;
			text->get_text(value);
			if(!text->is_space() && !value.empty()) return {owner, text};
			continue;
		}
		if(auto found = find_first_letter_text(child); found.text) return found;
	}
	return {};
}

bool is_first_letter_punctuation(const string& cluster)
{
	std::u32string codepoints = (const char32_t*) utf8_to_utf32(cluster);
	if(codepoints.empty()) return false;
	const auto cp = static_cast<std::uint32_t>(codepoints.front());
	if(cp < 0x80)
		return string("!\"#%&'()*,-./:;?@[\\]_{}").find(static_cast<char>(cp)) != string::npos;
	return cp == 0x00AB || cp == 0x00BB ||
		(cp >= 0x2000 && cp <= 0x206F) || (cp >= 0x2E00 && cp <= 0x2E7F) ||
		(cp >= 0x3001 && cp <= 0x303F) || (cp >= 0xFE10 && cp <= 0xFE1F) ||
		(cp >= 0xFE30 && cp <= 0xFE6F) ||
		(cp >= 0xFF01 && cp <= 0xFF0F) || (cp >= 0xFF1A && cp <= 0xFF20) ||
		(cp >= 0xFF3B && cp <= 0xFF40) || (cp >= 0xFF5B && cp <= 0xFF65);
}

std::size_t first_letter_cluster_count(const std::vector<string>& clusters)
{
	std::size_t count = 0;
	while(count < clusters.size() && is_first_letter_punctuation(clusters[count])) ++count;
	if(count < clusters.size()) ++count;
	while(count < clusters.size() && is_first_letter_punctuation(clusters[count])) ++count;
	return count;
}
}

void html_tag::materialize_first_letters()
{
	if(m_has_first_letter_style)
	{
		auto target = find_first_letter_text(shared_from_this());
		if(target.text)
		{
			string source;
			target.text->get_text(source);
			auto source_clusters = get_document()->container()->grapheme_clusters(source);
			if(!source_clusters.empty())
			{
				const auto first_count = first_letter_cluster_count(source_clusters);
				const auto painted_clusters = get_document()->container()->grapheme_clusters(target.text->layout_text());
				const bool preserve_transform = painted_clusters.size() == source_clusters.size();
				auto& siblings = target.owner->children();
				auto original = std::find(siblings.begin(), siblings.end(), target.text);
				if(original != siblings.end())
				{
					auto insertion = siblings.erase(original);
					auto line_wrapper = m_has_first_line_style ?
						std::make_shared<html_tag>(target.owner, "display:inline") : nullptr;
					if(line_wrapper)
					{
						line_wrapper->set_attr("data-litehtml-first-letter", "");
						line_wrapper->add_style(m_first_line_style);
					}
					auto letter_parent = line_wrapper ? line_wrapper : target.owner;
					auto wrapper = std::make_shared<html_tag>(letter_parent, "display:inline");
					wrapper->set_attr("data-litehtml-first-letter", "");
					wrapper->add_style(m_first_letter_style);
					string first_source;
					string first_painted;
					for(std::size_t i = 0; i < first_count; ++i)
					{
						first_source += source_clusters[i];
						if(preserve_transform) first_painted += painted_clusters[i];
					}
					const auto first_end = target.text->source_begin() +
						static_cast<std::uint32_t>(first_source.size());
					auto first = std::make_shared<el_text>(first_source.c_str(), get_document(),
						target.text->source_node(), target.text->source_begin(), first_end);
					wrapper->appendChild(first);
					if(line_wrapper)
					{
						line_wrapper->appendChild(wrapper);
						line_wrapper->compute_styles();
						line_wrapper->css_w().set_display(display_inline);
					} else
					{
						wrapper->compute_styles();
					}
					wrapper->css_w().set_display(display_inline);
					if(preserve_transform) first->set_layout_text(first_painted);
					siblings.insert(insertion, line_wrapper ? line_wrapper : wrapper);

					if(source_clusters.size() > first_count)
					{
						string rest;
						string painted_rest;
						for(std::size_t i = first_count; i < source_clusters.size(); ++i)
						{
							rest += source_clusters[i];
							if(preserve_transform) painted_rest += painted_clusters[i];
						}
						auto remainder = std::make_shared<el_text>(rest.c_str(), get_document(),
							target.text->source_node(), first_end, target.text->source_end());
						remainder->parent(target.owner);
						remainder->compute_styles(false);
						if(preserve_transform) remainder->set_layout_text(painted_rest);
						siblings.insert(insertion, remainder);
					}
				}
			}
		}
	}

	// Copy the list because this pass can insert an anonymous inline wrapper.
	const auto descendants = m_children;
	for(const auto& child : descendants)
		if(auto tag = std::dynamic_pointer_cast<html_tag>(child)) tag->materialize_first_letters();
}

namespace
{
void collect_rendered_text(const std::shared_ptr<render_item>& item,
	std::vector<std::pair<std::shared_ptr<el_text>, position>>& output)
{
	if(!item || item->skip() || item->css().get_display() == display_none) return;
	if(auto text = std::dynamic_pointer_cast<el_text>(item->src_el()))
	{
		output.emplace_back(text, item->get_placement());
		return;
	}
	for(const auto& child : item->children()) collect_rendered_text(child, output);
}

bool inside_first_letter(const element::ptr& node)
{
	for(auto parent = node->parent(); parent; parent = parent->parent())
		if(parent->get_attr("data-litehtml-first-letter") != nullptr) return true;
	return false;
}
}

bool html_tag::materialize_first_lines()
{
	bool changed = false;
	if(m_has_first_line_style)
	{
		std::vector<std::pair<std::shared_ptr<el_text>, position>> rendered;
		collect_rendered_text(get_render_item(), rendered);
		auto first = std::find_if(rendered.begin(), rendered.end(), [](const auto& entry) {
			string text;
			entry.first->get_text(text);
			return !entry.first->is_space() && !text.empty();
		});
		if(first != rendered.end())
		{
			const auto first_center = first->second.y + first->second.height / 2;
			const auto tolerance = std::max<pixel_t>(2, css().get_font_size() * .6f);
			std::vector<std::shared_ptr<el_text>> targets;
			for(const auto& entry : rendered)
			{
				const auto center = entry.second.y + entry.second.height / 2;
				if(std::abs(center - first_center) <= tolerance && !inside_first_letter(entry.first) &&
					std::find(targets.begin(), targets.end(), entry.first) == targets.end())
					targets.push_back(entry.first);
			}
			for(const auto& text : targets)
			{
				auto owner = std::dynamic_pointer_cast<html_tag>(text->parent());
				if(!owner) continue;
				auto& siblings = owner->children();
				auto original = std::find(siblings.begin(), siblings.end(), text);
				if(original == siblings.end()) continue;
				auto insertion = siblings.erase(original);
				auto wrapper = std::make_shared<html_tag>(owner, "display:inline");
				wrapper->set_attr("data-litehtml-first-line", "");
				wrapper->add_style(m_first_line_style);
				wrapper->appendChild(text);
				wrapper->compute_styles();
				wrapper->css_w().set_display(display_inline);
				siblings.insert(insertion, wrapper);
				changed = true;
			}
		}
	}

	const auto descendants = m_children;
	for(const auto& child : descendants)
		if(auto tag = std::dynamic_pointer_cast<html_tag>(child)) changed = tag->materialize_first_lines() || changed;
	return changed;
}

int html_tag::select_pseudoclass(const css_attribute_selector& sel)
{
	element::ptr el_parent = parent();

	switch (sel.name)
	{
	case _only_child_:
		if (!el_parent || !el_parent->is_only_child(shared_from_this(), false))
		{
			return select_no_match;
		}
		break;
	case _only_of_type_:
		if (!el_parent || !el_parent->is_only_child(shared_from_this(), true))
		{
			return select_no_match;
		}
		break;
	case _first_child_:
		if (!el_parent || !el_parent->is_nth_child(shared_from_this(), 0, 1, false))
		{
			return select_no_match;
		}
		break;
	case _first_of_type_:
		if (!el_parent || !el_parent->is_nth_child(shared_from_this(), 0, 1, true))
		{
			return select_no_match;
		}
		break;
	case _last_child_:
		if (!el_parent || !el_parent->is_nth_last_child(shared_from_this(), 0, 1, false))
		{
			return select_no_match;
		}
		break;
	case _last_of_type_:
		if (!el_parent || !el_parent->is_nth_last_child(shared_from_this(), 0, 1, true))
		{
			return select_no_match;
		}
		break;
	case _nth_child_:
	case _nth_of_type_:
	case _nth_last_child_:
	case _nth_last_of_type_:
	{
		if (!el_parent) return select_no_match;

		int num = sel.a;
		int off = sel.b;
		if (!num && !off) return select_no_match;

		switch (sel.name)
		{
		case _nth_child_:
			if (!el_parent->is_nth_child(shared_from_this(), num, off, false, sel.selector_list))
			{
				return select_no_match;
			}
			break;
		case _nth_of_type_:
			if (!el_parent->is_nth_child(shared_from_this(), num, off, true))
			{
				return select_no_match;
			}
			break;
		case _nth_last_child_:
			if (!el_parent->is_nth_last_child(shared_from_this(), num, off, false, sel.selector_list))
			{
				return select_no_match;
			}
			break;
		case _nth_last_of_type_:
			if (!el_parent->is_nth_last_child(shared_from_this(), num, off, true))
			{
				return select_no_match;
			}
			break;
		default:
			break;
		}

	}
	break;
	case _is_:
		if (!select(sel.selector_list, true))
		{
			return select_no_match;
		}
		break;
	case _not_:
		if (select(sel.selector_list, true))
		{
			return select_no_match;
		}
		break;
	case _lang_:
	{
		const auto tag = lowcase(sel.value);
		const auto& actual = language();
		if (actual != tag && (actual.size() <= tag.size() ||
			actual.compare(0, tag.size(), tag) != 0 || actual[tag.size()] != '-'))
			return select_no_match;
		break;
	}
	default:
		if (!(sel.name in m_pseudo_classes))
		{
			return select_no_match;
		}
		break;
	}
	return select_match;
}

// https://www.w3.org/TR/selectors-4/#attribute-selectors
int html_tag::select_attribute(const css_attribute_selector& sel)
{
	const char* sz_attr_value = get_attr(_s(sel.name).c_str());

	if (!sz_attr_value) return select_no_match;

	string attr_value = sel.caseless_match ? lowcase(sz_attr_value) : sz_attr_value;

	switch (sel.matcher)
	{
	case attribute_exists:
		return select_match;

	case attribute_equals:
		if (attr_value == sel.value)
		{
			return select_match;
		}
		break;

	case attribute_contains_string: // *=
		if (sel.value != "" && contains(attr_value, sel.value))
		{
			return select_match;
		}
		break;

	// Attribute value is a whitespace-separated list of words, one of which is exactly sel.value
	case attribute_contains_word: // ~=
		if (sel.value != "" && contains(split_string(attr_value), sel.value))
		{
			return select_match;
		}
		break;

	case attribute_starts_with_string: // ^=
		if (sel.value != "" && match(attr_value, 0, sel.value))
		{
			return select_match;
		}
		break;

	// Attribute value is either equals sel.value or begins with sel.value immediately followed by "-".
	case attribute_starts_with_string_hyphen: // |=
		// Note: no special treatment for sel.value == ""
		if (attr_value == sel.value || match(attr_value, 0, sel.value + '-'))
		{
			return select_match;
		}
		break;

	case attribute_ends_with_string: // $=
		if (sel.value != "" && match(attr_value, -(int)sel.value.size(), sel.value))
		{
			return select_match;
		}
		break;
	}
	return select_no_match;
}

element::ptr html_tag::find_ancestor(const css_selector& selector, bool apply_pseudo, bool* is_pseudo)
{
	element::ptr el_parent = parent();
	if (!el_parent)
	{
		return nullptr;
	}
	int res = el_parent->select(selector, apply_pseudo);
	if(res != select_no_match)
	{
		if(is_pseudo)
		{
			if(res & select_match_pseudo_class)
			{
				*is_pseudo = true;
			} else
			{
				*is_pseudo = false;
			}
		}
		return el_parent;
	}
	return el_parent->find_ancestor(selector, apply_pseudo, is_pseudo);
}

void litehtml::html_tag::parse_attributes()
{
	// In the Flow profile, common presentation MathML hints precede author
	// CSS. The legacy fraction renderer keeps its original UA stylesheet.
	if (!m_attrs.empty() && get_document()->container()->flow_columns)
	{
		const auto& name = _s(m_tag);
		if (name == "math" && lowcase(get_attr("display", "")) == "block")
			m_style.add_property(_display_, "block");
		if ((!name.empty() && name.front() == 'm') || name == "semantics")
		{
			if (const auto* color = get_attr("mathcolor")) m_style.add_property(_color_, color);
			if (const auto* size = get_attr("mathsize")) m_style.add_property(_font_size_, size);
		}
	}
	// Legacy list type is a presentational hint: it follows the UA rules,
	// and author CSS applied later still takes precedence.
	if(m_tag == _ul_ || m_tag == _ol_ || m_tag == _li_)
	{
		const char* type = get_attr("type");
		if(type)
		{
			string marker;
			if(m_tag != _ol_)
			{
				const string value = lowcase(type);
				if(value == "disc" || value == "circle" || value == "square") marker = value;
			}
			if(marker.empty() && m_tag != _ul_)
			{
				const string value = type;
				if(value == "1") marker = "decimal";
				else if(value == "a") marker = "lower-alpha";
				else if(value == "A") marker = "upper-alpha";
				else if(value == "i") marker = "lower-roman";
				else if(value == "I") marker = "upper-roman";
			}
			if(!marker.empty()) m_style.add_property(_list_style_type_, marker);
		}
	}
	for(auto& el : m_children)
	{
		el->parse_attributes();
	}
}

void litehtml::html_tag::get_text( string& text ) const
{
	for (auto& el : m_children)
	{
		el->get_text(text);
	}
}

bool litehtml::html_tag::is_body()  const
{
	return false;
}

void litehtml::html_tag::set_data( const char* /*data*/ )
{

}

bool litehtml::html_tag::on_mouse_over()
{
	bool ret = false;

	element::ptr el = shared_from_this();
	while(el)
	{
		if(el->set_pseudo_class(_hover_, true))
		{
			ret = true;
		}
		el = el->parent();
	}

	return ret;
}

bool litehtml::html_tag::on_mouse_leave()
{
	bool ret = false;

	element::ptr el = shared_from_this();
	while(el)
	{
		if(el->set_pseudo_class(_hover_, false))
		{
			ret = true;
		}
		if(el->set_pseudo_class(_active_, false))
		{
			ret = true;
		}
		el = el->parent();
	}

	return ret;
}

bool litehtml::html_tag::on_lbutton_down()
{
	bool ret = false;

	element::ptr el = shared_from_this();
	while (el)
	{
		if (el->set_pseudo_class(_active_, true))
		{
			ret = true;
		}
		el = el->parent();
	}

	return ret;
}

bool litehtml::html_tag::on_lbutton_up(bool is_click)
{
	bool ret = false;

	element::ptr el = shared_from_this();
	while (el)
	{
		if (el->set_pseudo_class(_active_, false))
		{
			ret = true;
		}
		el = el->parent();
	}

	if (is_click) on_click();

	return ret;
}

void litehtml::html_tag::on_click()
{
	if (!is_root())
	{
		if(!get_document()->container()->on_element_click(shared_from_this()))
		{
			element::ptr el_parent = parent();
			if (el_parent)
			{
				el_parent->on_click();
			}
		}
	}
}

bool litehtml::html_tag::is_break() const
{
	return false;
}

void litehtml::html_tag::draw_background(uint_ptr hdc, pixel_t x, pixel_t y, const position *clip,
										 const std::shared_ptr<render_item> &ri)
{
	const auto& shadows = m_css.get_box_shadows();
	// Internal collapsed-table boxes have no outer shadow. Use the nearest
	// table, not an unrelated nested/ancestor table's border model.
	bool collapsed_internal = false;
	if(!shadows.empty() && (m_css.get_display() == display_table_cell || m_css.get_display() == display_table_row ||
	   m_css.get_display() == display_table_row_group || m_css.get_display() == display_table_header_group ||
	   m_css.get_display() == display_table_footer_group || m_css.get_display() == display_table_column ||
	   m_css.get_display() == display_table_column_group))
	{
		for(auto parent = this->parent(); parent; parent = parent->parent()) {
			if(parent->css().get_display() == display_table || parent->css().get_display() == display_inline_table) {
				collapsed_internal = parent->css().get_border_collapse() == border_collapse_collapse;
				break;
			}
		}
	}
	auto paint_shadows = [&](const position& bounds, const borders& edges, bool inset) {
		if(!shadows.empty() && (inset || !collapsed_internal))
			get_document()->container()->draw_box_shadows(hdc, bounds, edges, shadows, m_css.get_color(), inset);
	};
	if(m_css.get_display() != display_inline && m_css.get_display() != display_table_row)
	{
		position pos = ri->get_draw_content_box();
		pos.x	+= x;
		pos.y	+= y;

		position border_box = pos;
		border_box += ri->get_paddings();
		border_box += ri->get_borders();

		if(border_box.does_intersect(clip) || is_root() || !shadows.empty())
		{
			borders shadow_edges = m_css.get_borders();
			if(!shadows.empty()) shadow_edges.radius = m_css.get_borders().radius.calc_percents(border_box.width, border_box.height);
			paint_shadows(border_box, shadow_edges, false);
			const background* bg = get_background();
			if(bg)
			{
				int num_layers = bg->get_layers_number();
				for(int i = num_layers - 1; i >= 0; i--)
				{
					background_layer layer;

					if(!bg->get_layer(i, pos, this, ri, layer)) continue;

					if(is_root() && (clip != nullptr))
					{
						layer.clip_box = *clip;
						layer.border_box = *clip;
					}

					// Keep CSS-space geometry; the host applies device density.
					// Independent integer rounding of origin and size creates
					// gaps/overlaps between adjacent fractional table cells.
					bg->draw_layer(hdc, i, layer, get_document()->container());
				}
			}

			paint_shadows(border_box, shadow_edges, true);
			const auto& column_rule = m_css.get_column_rule();
			const int columns = m_css.used_column_count(pos.width);
			if (columns > 1 && column_rule.width.val() > 0 && column_rule.color.alpha &&
				column_rule.style != border_style_none && column_rule.style != border_style_hidden)
			{
				const pixel_t gap = m_css.get_column_gap();
				const pixel_t column_width = std::max(0.f, (pos.width - gap * (columns - 1)) / columns);
				for (int i = 1; i < columns; ++i) {
					const pixel_t center = pos.x + i * column_width + (i - .5f) * gap;
					borders rule; rule.left = column_rule;
					get_document()->container()->draw_borders(hdc, rule,
						position(center - column_rule.width.val() / 2, pos.y,
							column_rule.width.val(), pos.height), false);
				}
			}
			borders bdr = m_css.get_borders();
			if(bdr.is_visible() && !ri->has_collapsed_borders())
			{
				bdr.radius = m_css.get_borders().radius.calc_percents(border_box.width, border_box.height);
				if (m_css.get_border_image().empty())
					get_document()->container()->draw_borders(hdc, bdr, border_box, is_root());
				else
					get_document()->container()->draw_border_image(hdc, m_css.get_border_image(), bdr, border_box);
			}
		}
	} else if(m_css.get_display() == display_inline)
	{
		const auto* bg = get_background();
		if(!bg && shadows.empty() && !m_css.get_borders().is_visible()) return;
		// CSS box-decoration-break's initial value is slice: paint the joined
		// horizontal inline box and cut it at line boundaries, not a fresh
		// background/rounded shadow on each line. Table rows are NOT fragments.
		position::vector boxes;
		ri->get_inline_boxes(boxes);
		pixel_t joined_width = 0;
		for(const auto& box : boxes) joined_width += box.width;
		pixel_t offset = 0;
		pixel_t shadow_pad = 2;
		for(const auto& shadow : shadows)
		{
			if(!shadow.inset)
				shadow_pad = std::max(shadow_pad, std::min(pixel_t(1000000),
					std::abs(shadow.x.val()) + std::abs(shadow.y.val()) +
					std::max(pixel_t(0), shadow.spread.val()) + shadow.blur.val() * 1.5f + 2));
		}
		auto* container = get_document()->container();
		for(size_t n = 0; n < boxes.size(); ++n)
		{
			const auto& fragment = boxes[n];
			position joined(fragment.x + x - offset, fragment.y + y, joined_width, fragment.height);
			offset += fragment.width;
			if(fragment.width <= 0) continue;
			position window(fragment.x + x, fragment.y + y - shadow_pad,
				fragment.width, fragment.height + 2 * shadow_pad);
			if(n == 0) { window.x -= shadow_pad; window.width += shadow_pad; }
			if(n + 1 == boxes.size()) window.width += shadow_pad;
			if(!window.does_intersect(clip)) continue;
			const bool sliced = boxes.size() > 1;
			if(sliced) container->set_clip(window, border_radiuses{});
			borders edges = m_css.get_borders();
			edges.radius = m_css.get_borders().radius.calc_percents(joined.width, joined.height);
			paint_shadows(joined, edges, false);
			if(bg)
			{
				position content = joined;
				content -= ri->get_borders();
				content -= ri->get_paddings();
				for(int i = bg->get_layers_number() - 1; i >= 0; --i)
				{
					background_layer layer;
					if(!bg->get_layer(i, content, this, ri, layer)) continue;
					if(sliced) layer.paint_window = window;
					bg->draw_layer(hdc, i, layer, container);
				}
			}
			paint_shadows(joined, edges, true);
			if(edges.is_visible()) container->draw_borders(hdc, edges, joined, false);
			if(sliced) container->del_clip();
		}
	} else
	{
		const background* bg = get_background();

		position::vector boxes;
		ri->get_inline_boxes(boxes);

		position content_box;

		for(auto box = boxes.begin(); box != boxes.end(); box++)
		{
			box->x	+= x;
			box->y	+= y;

			if(box->does_intersect(clip) || !shadows.empty())
			{
				content_box = *box;
				content_box -= ri->get_borders();
				content_box -= ri->get_paddings();

				css_borders bdr;

				// set left borders radius for the first box
				if(box == boxes.begin())
				{
					bdr.radius.bottom_left_x	= m_css.get_borders().radius.bottom_left_x;
					bdr.radius.bottom_left_y	= m_css.get_borders().radius.bottom_left_y;
					bdr.radius.top_left_x		= m_css.get_borders().radius.top_left_x;
					bdr.radius.top_left_y		= m_css.get_borders().radius.top_left_y;
				}

				// set right borders radius for the last box
				if(box == boxes.end() - 1)
				{
					bdr.radius.bottom_right_x	= m_css.get_borders().radius.bottom_right_x;
					bdr.radius.bottom_right_y	= m_css.get_borders().radius.bottom_right_y;
					bdr.radius.top_right_x		= m_css.get_borders().radius.top_right_x;
					bdr.radius.top_right_y		= m_css.get_borders().radius.top_right_y;
				}


				bdr.top		= m_css.get_borders().top;
				bdr.bottom	= m_css.get_borders().bottom;
				if(box == boxes.begin())
				{
					bdr.left	= m_css.get_borders().left;
				}
				if(box == boxes.end() - 1)
				{
					bdr.right	= m_css.get_borders().right;
				}

				borders shadow_edges = bdr;
				if(!shadows.empty()) shadow_edges.radius = bdr.radius.calc_percents(box->width, box->height);
				paint_shadows(*box, shadow_edges, false);
				if(bg)
				{
					int num_layers = bg->get_layers_number();
					for(int i = num_layers - 1; i >= 0; i--)
					{
						background_layer layer;

						if(!bg->get_layer(i, content_box, this, ri, layer)) continue;

						layer.border_radius = bdr.radius.calc_percents(box->width, box->height);

						bg->draw_layer(hdc, i, layer, get_document()->container());
					}
				}
				paint_shadows(*box, shadow_edges, true);
				if(bdr.is_visible() && !ri->has_collapsed_borders())
				{
					borders b = bdr;
					b.radius = bdr.radius.calc_percents(box->width, box->height);
					get_document()->container()->draw_borders(hdc, b, *box, false);
				}
			}
		}
	}
}

bool litehtml::html_tag::set_pseudo_class( string_id cls, bool add )
{
	bool ret = false;
	if(add)
	{
		if(std::find(m_pseudo_classes.begin(), m_pseudo_classes.end(), cls) == m_pseudo_classes.end())
		{
			m_pseudo_classes.push_back(cls);
			ret = true;
		}
	} else
	{
		auto pi = std::find(m_pseudo_classes.begin(), m_pseudo_classes.end(), cls);
		if(pi != m_pseudo_classes.end())
		{
			m_pseudo_classes.erase(pi);
			ret = true;
		}
	}
	return ret;
}

bool litehtml::html_tag::set_class( const char* pclass, bool add )
{
	string_vector classes;
	bool changed = false;

	split_string( pclass, classes, " " );

	if(add)
	{
		for( auto & _class : classes )
		{
			if(std::find(m_str_classes.begin(), m_str_classes.end(), _class) == m_str_classes.end())
			{
				m_str_classes.push_back( std::move( _class ) );
				changed = true;
			}
		}
	} else
	{
		for( const auto & _class : classes )
		{
			auto end = std::remove(m_str_classes.begin(), m_str_classes.end(), _class);

			if(end != m_str_classes.end())
			{
				m_str_classes.erase(end, m_str_classes.end());
				changed = true;
			}
		}
	}

	if( changed )
	{
		string class_string;
		join_string(class_string, m_str_classes, " ");
		set_attr("class", class_string.c_str());

		return true;
	}
	else
	{
		return false;
	}

}

bool litehtml::html_tag::is_replaced() const
{
	return false;
}

void litehtml::html_tag::draw_list_marker( uint_ptr hdc, const position& pos, const std::shared_ptr<render_item> &ri )
{
	text_language_scope scope(get_document()->container(), language());
	list_marker lm;

	size img_size;
	if (css().get_list_style_image() != "")
	{
		lm.image   = css().get_list_style_image();
		lm.baseurl = css().get_list_style_image_baseurl().c_str();
		get_document()->container()->get_image_size(lm.image.c_str(), lm.baseurl, img_size);
	} else
	{
		lm.baseurl = nullptr;
	}

	pixel_t ln_height	= css().line_height().computed_value;
	pixel_t sz_font		= css().get_font_size();
	lm.pos.x		= pos.x;
	lm.pos.width    = sz_font / 3;
	lm.color        = css().get_color();
	lm.marker_type  = css().get_list_style_type();
	lm.font         = css().get_font();
	const auto li_baseline = pos.y + ri->get_first_baseline() - ri->content_offset_top();

	if (css().get_list_style_type() >= list_style_type_armenian)
	{
		lm.pos.y = li_baseline - css().get_font_metrics().ascent;
		lm.pos.height = css().get_font_metrics().height;

		lm.index = atoi(get_attr("list_index", "0"));
	}
	else
	{
		lm.pos.height = sz_font / 3;
		lm.pos.y = pos.y + ln_height / 2 - lm.pos.height / 2;
		lm.index = -1;
	}

	if(img_size.width != 0 && img_size.height != 0)
	{
		lm.pos.width	= img_size.width;
		lm.pos.height	= img_size.height;
		// An image marker is an inline-level replaced marker. Its bottom edge
		// participates in the first line baseline; centering it in line-height
		// puts small EPUB marker icons visibly below the adjacent text.
		lm.pos.y = std::max(pos.y, li_baseline - img_size.height);
	}

	if (m_css.get_list_style_position() == list_style_position_outside)
	{
		// `pos` is the principal block's content box. An outside marker is
		// positioned from its border edge, so author padding (the real EPUB
		// guide uses .5em on every code-list item) must not drag the marker
		// into the content box.
		const auto outside_anchor = pos.x - ri->padding_left() - ri->border_left();
		if(img_size.width != 0 && img_size.height != 0)
		{
			// CSS Lists defines an image marker as an inline replaced element
			// followed by U+0020. Use that font's actual space advance instead
			// of a screenshot-derived fraction of an em.
			const auto gap = lm.font
				? get_document()->container()->text_width(" ", lm.font, m_css.get_direction())
				: sz_font / 4;
			lm.pos.x = outside_anchor - img_size.width - gap;
		}
		else if (m_css.get_list_style_type() >= list_style_type_armenian)
		{
			if(lm.font)
			{
				auto tw_space = get_document()->container()->text_width(" ", lm.font, m_css.get_direction());
				lm.pos.x = outside_anchor - tw_space * 2;
				lm.pos.width = tw_space;
			} else
			{
				lm.pos.width = 0;
			}
		}
		else
		{
			lm.pos.x = outside_anchor - sz_font;
		}
	}

	if (m_css.get_list_style_type() >= list_style_type_armenian)
	{
		auto marker_text = get_list_marker_text(lm.index);
		if (marker_text.empty())
		{
			get_document()->container()->draw_list_marker(hdc, lm);
		}
		else
		{
			if(lm.font)
			{
				marker_text += m_css.get_list_style_type() == list_style_type_cjk_ideographic ? "\u3001" : ".";
				auto tw = get_document()->container()->text_width(marker_text.c_str(), lm.font, m_css.get_direction());
				auto text_pos = lm.pos;
				text_pos.move_to(text_pos.right() - tw, text_pos.y);
				text_pos.width = tw;
				text_pos.round();
				get_document()->container()->draw_shadowed_text(hdc, marker_text.c_str(), lm.font,
					lm.color, text_pos, m_css.get_text_shadows(), m_css.get_direction());
			}
		}
	}
	else
	{
		get_document()->container()->draw_list_marker(hdc, lm);
	}
}

litehtml::string litehtml::html_tag::get_list_marker_text(int index)
{
	switch (m_css.get_list_style_type())
	{
	case litehtml::list_style_type_decimal:
		return std::to_string(index);
	case litehtml::list_style_type_decimal_leading_zero:
		{
			const bool negative = index < 0;
			auto txt = std::to_string(negative ? -static_cast<long long>(index) : index);
			if (txt.length() < 2) txt = "0" + txt;
			return negative ? "-" + txt : txt;
		}
	case litehtml::list_style_type_cjk_ideographic:
		{
			auto value = num_cvt::to_cjk_ideographic(index);
			return value.empty() ? std::to_string(index) : value;
		}
	case litehtml::list_style_type_armenian:
		{
			auto value = num_cvt::to_armenian(index);
			return value.empty() ? std::to_string(index) : value;
		}
	case litehtml::list_style_type_georgian:
		{
			auto value = num_cvt::to_georgian(index);
			return value.empty() ? std::to_string(index) : value;
		}
	case litehtml::list_style_type_hebrew:
		{
			auto value = num_cvt::to_hebrew(index);
			return value.empty() ? std::to_string(index) : value;
		}
	case litehtml::list_style_type_hiragana:
		return index > 0 ? num_cvt::to_hiragana(index) : std::to_string(index);
	case litehtml::list_style_type_hiragana_iroha:
		return index > 0 ? num_cvt::to_hiragana_iroha(index) : std::to_string(index);
	case litehtml::list_style_type_katakana:
		return index > 0 ? num_cvt::to_katakana(index) : std::to_string(index);
	case litehtml::list_style_type_katakana_iroha:
		return index > 0 ? num_cvt::to_katakana_iroha(index) : std::to_string(index);
	case litehtml::list_style_type_lower_latin:
	case litehtml::list_style_type_lower_alpha:
		return index > 0 ? num_cvt::to_latin_lower(index) : std::to_string(index);
	case litehtml::list_style_type_lower_greek:
		return index > 0 ? num_cvt::to_greek_lower(index) : std::to_string(index);
	case litehtml::list_style_type_upper_alpha:
	case litehtml::list_style_type_upper_latin:
		return index > 0 ? num_cvt::to_latin_upper(index) : std::to_string(index);
	case litehtml::list_style_type_lower_roman:
		return index > 0 && index <= 3999 ? num_cvt::to_roman_lower(index) : std::to_string(index);
	case litehtml::list_style_type_upper_roman:
		return index > 0 && index <= 3999 ? num_cvt::to_roman_upper(index) : std::to_string(index);
	default:
		return "";
//  case litehtml::list_style_type_none:
//  case litehtml::list_style_type_circle:
//  case litehtml::list_style_type_disc:
//  case litehtml::list_style_type_square:
//      break;
	}
}

bool html_tag::is_nth_child(const element::ptr& el, int num, int off, bool of_type, const css_selector::vector& selector_list) const
{
	int idx = 1;
	for(const auto& child : m_children)
	{
		if(child->css().get_display() != display_inline_text)
		{
			if( (!of_type && selector_list.empty()) ||
				(of_type && child->tag() == el->tag()) || child->select(selector_list) )
			{
				if(el == child)
				{
					if(num != 0)
					{
						if((idx - off) * num >= 0 && (idx - off) % num == 0)
						{
							return true;
						}

					} else if(idx == off)
					{
						return true;
					}
					return false;
				}
				idx++;
			}
			if(el == child) break;
		}
	}
	return false;
}

bool html_tag::is_nth_last_child(const element::ptr& el, int num, int off, bool of_type, const css_selector::vector& selector_list) const
{
	int idx = 1;
	for(auto child = m_children.rbegin(); child != m_children.rend(); child++)
	{
		if((*child)->css().get_display() != display_inline_text)
		{
			if( (!of_type && selector_list.empty()) ||
				(of_type && (*child)->tag() == el->tag()) || (*child)->select(selector_list) )
			{
				if(el == (*child))
				{
					if(num != 0)
					{
						if((idx - off) * num >= 0 && (idx - off) % num == 0)
						{
							return true;
						}

					} else if(idx == off)
					{
						return true;
					}
					return false;
				}
				idx++;
			}
			if(el == (*child)) break;
		}
	}
	return false;
}

litehtml::element::ptr litehtml::html_tag::find_adjacent_sibling( const element::ptr& el, const css_selector& selector, bool apply_pseudo /*= true*/, bool* is_pseudo /*= 0*/ )
{
	element::ptr ret;
	for(auto& e : m_children)
	{
		if(e->css().get_display() != display_inline_text)
		{
			if(e == el)
			{
				if(ret)
				{
					int res = ret->select(selector, apply_pseudo);
					if(res != select_no_match)
					{
						if(is_pseudo)
						{
							if(res & select_match_pseudo_class)
							{
								*is_pseudo = true;
							} else
							{
								*is_pseudo = false;
							}
						}
						return ret;
					}
				}
				return nullptr;
			} else
			{
				ret = e;
			}
		}
	}
	return nullptr;
}

litehtml::element::ptr litehtml::html_tag::find_sibling(const element::ptr& el, const css_selector& selector, bool apply_pseudo /*= true*/, bool* is_pseudo /*= 0*/)
{
	element::ptr ret = nullptr;
	for(auto& e : m_children)
	{
		if(e->css().get_display() != display_inline_text)
		{
			if(e == el)
			{
				return ret;
			} else if(!ret)
			{
				int res = e->select(selector, apply_pseudo);
				if(res != select_no_match)
				{
					if(is_pseudo)
					{
						if(res & select_match_pseudo_class)
						{
							*is_pseudo = true;
						} else
						{
							*is_pseudo = false;
						}
					}
					ret = e;
				}
			}
		}
	}
	return nullptr;
}

bool litehtml::html_tag::is_only_child(const element::ptr& el, bool of_type) const
{
	int child_count = 0;
	for(const auto& child : m_children)
	{
		if(child->css().get_display() != display_inline_text)
		{
			if( !of_type || (of_type && el->tag() == child->tag()) )
			{
				child_count++;
			}
			if(child_count > 1) break;
		}
	}
	if(child_count > 1)
	{
		return false;
	}
	return true;
}

litehtml::element::ptr litehtml::html_tag::get_element_before(const style& style, bool create)
{
	if(!m_children.empty())
	{
		if( m_children.front()->tag() == __tag_before_ )
		{
			return m_children.front();
		}
	}
	if(create)
	{
		return add_pseudo_before(style);
	}
	return nullptr;
}

litehtml::element::ptr litehtml::html_tag::get_element_after(const style& style, bool create)
{
	if(!m_children.empty())
	{
		if( m_children.back()->tag() == __tag_after_ )
		{
			return m_children.back();
		}
	}
	if(create)
	{
		return add_pseudo_after(style);
	}
	return nullptr;
}


void litehtml::html_tag::handle_counter_properties()
{
	const auto& reset_property = m_style.get_property(_counter_reset_);
	if (reset_property.is<string_vector>()) {
		auto reset_function = [&](const string_id&name_id, const int value) {
			reset_counter(name_id, value);
		};
		parse_counter_tokens(reset_property.get<string_vector>(), 0, reset_function);
		return;
	}

	const auto& inc_property = m_style.get_property(_counter_increment_);
	if (inc_property.is<string_vector>()) {
		auto inc_function = [&](const string_id&name_id, const int value) {
			increment_counter(name_id, value);
		};
		parse_counter_tokens(inc_property.get<string_vector>(), 1, inc_function);
		return;
	}
}


void litehtml::html_tag::add_style(const style& style)
{
	m_style.combine(style);
	handle_counter_properties();
}

void litehtml::html_tag::refresh_styles()
{
	for (auto& el : m_children)
	{
		if(el->css().get_display() != display_inline_text)
		{
			el->refresh_styles();
		}
	}

	m_style.clear();

	for (auto& usel : m_used_styles)
	{
		usel->m_used = false;

		if(usel->m_selector->is_media_valid())
		{
			int apply = select(*usel->m_selector, false);

			if(apply != select_no_match)
			{
				if(apply & select_match_pseudo_class)
				{
					if(select(*usel->m_selector, true))
					{
						if(apply & select_match_with_after)
						{
							element::ptr el = get_element_after(*usel->m_selector->m_style, false);
							if(el)
							{
								el->add_style(*usel->m_selector->m_style);
							}
						} else if(apply & select_match_with_before)
						{
							element::ptr el = get_element_before(*usel->m_selector->m_style, false);
							if(el)
							{
								el->add_style(*usel->m_selector->m_style);
							}
						}
						else
						{
							add_style(*usel->m_selector->m_style);
							usel->m_used = true;
						}
					}
				} else if(apply & select_match_with_after)
				{
					element::ptr el = get_element_after(*usel->m_selector->m_style, false);
					if(el)
					{
						el->add_style(*usel->m_selector->m_style);
					}
				} else if(apply & select_match_with_before)
				{
					element::ptr el = get_element_before(*usel->m_selector->m_style, false);
					if(el)
					{
						el->add_style(*usel->m_selector->m_style);
					}
				} else
				{
					add_style(*usel->m_selector->m_style);
					usel->m_used = true;
				}
			}
		}
	}
}

const litehtml::background* litehtml::html_tag::get_background(bool own_only)
{
	if(own_only)
	{
		// return own background with check for empty one
		if(m_css.get_bg().is_empty())
		{
			return nullptr;
		}
		return &m_css.get_bg();
	}

	if(m_css.get_bg().is_empty())
	{
		// if this is root element (<html>) try to get background from body
		if (is_root())
		{
			for (const auto& el : m_children)
			{
				if( el->is_body() )
				{
					// return own body background
					return el->get_background(true);
				}
			}
		}
		return nullptr;
	}

	if(is_body())
	{
		element::ptr el_parent = parent();
		if (el_parent)
		{
			if (!el_parent->get_background(true))
			{
				// parent of body will draw background for body
				return nullptr;
			}
		}
	}

	return &m_css.get_bg();
}

string html_tag::dump_get_name()
{
	if(m_tag == empty_id)
	{
		return "anon [html_tag]";
	}
	return _s(m_tag) + " [html_tag]";
}

// https://html.spec.whatwg.org/multipage/rendering.html#maps-to-the-pixel-length-property
void html_tag::map_to_pixel_length_property(string_id prop_name, string attr_value)
{
	int n;
	if (html_parse_non_negative_integer(attr_value, n))
	{
		css_token tok(DIMENSION, (float)n, css_number_integer, "px");
		m_style.add_property(prop_name, {tok});
	}
}

// https://html.spec.whatwg.org/multipage/rendering.html#tables-2:attr-table-border
void html_tag::map_to_pixel_length_property_with_default_value(string_id prop_name, string attr_value, int default_value)
{
	int n = default_value;
	html_parse_non_negative_integer(attr_value, n);
	css_token tok(DIMENSION, (float)n, css_number_integer, "px");
	m_style.add_property(prop_name, {tok});
}

// https://html.spec.whatwg.org/multipage/rendering.html#maps-to-the-dimension-property
void html_tag::map_to_dimension_property(string_id prop_name, string attr_value)
{
	float x = 0;
	html_dimension_type type = html_length;
	if (!html_parse_dimension_value(attr_value, x, type))
		return;

	css_token tok;
	if (type == html_length)
		tok = {DIMENSION,  x, css_number_number, "px"};
	else
		tok = {PERCENTAGE, x, css_number_number};

	m_style.add_property(prop_name, {tok});
}

// https://html.spec.whatwg.org/multipage/rendering.html#maps-to-the-dimension-property-(ignoring-zero)
void html_tag::map_to_dimension_property_ignoring_zero(string_id prop_name, string attr_value)
{
	float x = 0;
	html_dimension_type type = html_length;
	if (!html_parse_nonzero_dimension_value(attr_value, x, type))
		return;

	css_token tok;
	if (type == html_length)
		tok = {DIMENSION,  x, css_number_number, "px"};
	else
		tok = {PERCENTAGE, x, css_number_number};

	m_style.add_property(prop_name, {tok});
}

} // namespace litehtml
