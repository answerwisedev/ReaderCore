#include <algorithm>

#include "html.h"
#include "html_tag.h"
#include "document.h"
#include "html_microsyntaxes.h"
#include "stylesheet.h"
#include "num_cvt.h"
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

// Text and generated boxes are no elements to selectors.
static bool is_element(const litehtml::element::ptr& el)
{
	return el->css().get_display() != litehtml::display_inline_text &&
		el->tag() != litehtml::__tag_before_ && el->tag() != litehtml::__tag_after_;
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
						// A box without content is dropped again by generate_content().
						if(apply & select_match_with_after)
						{
							get_element_after(*sel->m_style, true)->add_style(*sel->m_style);
						} else if(apply & select_match_with_before)
						{
							get_element_before(*sel->m_style, true)->add_style(*sel->m_style);
						} else
						{
							return;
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
		// ::before and ::after have rules of their own, matched above.
		if(is_element(el))
		{
			el->apply_stylesheet(stylesheet);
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

void html_tag::with_first_line_style(const std::function<void()>& fn)
{
	// Computing styles anew would undo the display that boxes were given
	// after the cascade, such as first letters.
	std::vector<std::pair<element::ptr, style_display>> displays;
	const std::function<void(const element::ptr&)> visit = [&](const element::ptr& e)
	{
		displays.emplace_back(e, e->css().get_display());
		for(const auto& child : e->children()) visit(child);
	};
	visit(shared_from_this());
	const auto apply = [&]
	{
		compute_styles(true);
		for(const auto& [e, display] : displays) e->css_w().set_display(display);
	};
	const auto own = m_style;
	m_style.combine(m_first_line_style);
	apply();
	fn();
	m_style = own;
	apply();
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
					for(std::size_t i = 0; i < first_count; ++i)
						first_source += source_clusters[i];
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
					// A floated letter (a drop cap) is blockified like any
					// float; forcing it inline would drop the float.
					wrapper->css_w().set_display(wrapper->css().get_float() != float_none ?
						display_block : display_inline);
					siblings.insert(insertion, line_wrapper ? line_wrapper : wrapper);

					if(source_clusters.size() > first_count)
					{
						string rest;
						for(std::size_t i = first_count; i < source_clusters.size(); ++i)
							rest += source_clusters[i];
						auto remainder = std::make_shared<el_text>(rest.c_str(), get_document(),
							target.text->source_node(), first_end, target.text->source_end());
						remainder->parent(target.owner);
						remainder->compute_styles(false);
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
	case _where_:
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

// align of blocks, rows and cells, in either case of letters
void litehtml::html_tag::map_align()
{
	auto align = lowcase(get_attr("align", ""));
	trim(align);
	if(align == "middle" || align == "absmiddle") align = "center";
	if(is_one_of(align, "left", "right", "center", "justify")) m_style.add_property(_text_align_, align);
}

// https://html.spec.whatwg.org/multipage/rendering.html, and the lengths MOBI
// gives to paragraphs.
void litehtml::html_tag::map_legacy_attributes()
{
	auto* container = get_document()->container();
	const auto color = [&](string_id property, const char* attribute) {
		if(const auto* value = get_attr(attribute)) m_style.add_property(property, value, "", false, container);
	};
	switch(m_tag)
	{
	case _h1_: case _h2_: case _h3_: case _h4_: case _h5_: case _h6_:
	case _thead_: case _tbody_: case _tfoot_:
		map_align();
		break;
	case _body_:
		color(_background_color_, "bgcolor");
		color(_color_, "text");
		break;
	case _hr_:
	{
		const auto align = lowcase(get_attr("align", ""));
		if(align == "left" || align == "right")
			m_style.add_property(align == "left" ? _margin_left_ : _margin_right_, "0");
		if(const auto* width = get_attr("width")) map_to_dimension_property_ignoring_zero(_width_, width);
		const bool solid = get_attr("color") || get_attr("noshade");
		color(_color_, "color");
		if(solid) m_style.add_property(_border_style_, "solid");
		int size = 0;
		if(!html_parse_non_negative_integer(get_attr("size", ""), size) || !size) break;
		size = std::min(size, 100);
		if(solid || size == 1)
		{
			m_style.add_property(_border_width_, "0");
			m_style.add_property(_border_top_width_, std::to_string(size) + "px");
		}
		else m_style.add_property(_height_, std::to_string(size - 2) + "px");
		break;
	}
	default: break;
	}
	if(is_one_of(m_tag, _p_, _div_, _blockquote_, _h1_, _h2_, _h3_, _h4_, _h5_, _h6_))
		for(const auto& [name, property] : {std::pair{"width", _text_indent_}, std::pair{"height", _margin_top_}})
		{
			const auto value = lowcase(get_attr(name, ""));
			const auto unit = value.size() > 2 ? value.substr(value.size() - 2) : string();
			if(unit == "em" || unit == "pt") m_style.add_property(property, value);
		}
}

void litehtml::html_tag::parse_attributes()
{
	if(!m_attrs.empty()) map_legacy_attributes();
	// Common presentation MathML hints precede author
	// CSS.
	if (!m_attrs.empty())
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






bool litehtml::html_tag::is_break() const
{
	return false;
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

bool html_tag::is_nth_child(const element::ptr& el, int num, int off, bool of_type, const css_selector::vector& selector_list) const
{
	int idx = 1;
	for(const auto& child : m_children)
	{
		if(is_element(child))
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
		if(is_element(e))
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
		if(is_element(e))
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
		if(is_element(child))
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

void litehtml::html_tag::add_style(const style& style)
{
	m_style.combine(style);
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
