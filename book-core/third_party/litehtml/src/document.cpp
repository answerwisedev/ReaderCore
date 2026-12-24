#include "html.h"
#include "document.h"
#include "stylesheet.h"
#include "html_tag.h"
#include "el_before_after.h"
#include "el_text.h"
#include "el_para.h"
#include "el_space.h"
#include "el_body.h"
#include "el_image.h"
#include "el_table.h"
#include "el_td.h"
#include "el_link.h"
#include "el_title.h"
#include "el_style.h"
#include "el_script.h"
#include "el_comment.h"
#include "el_cdata.h"
#include "el_base.h"
#include "el_anchor.h"
#include "el_break.h"
#include "el_div.h"
#include "el_font.h"
#include "el_tr.h"
#include "gumbo.h"
#include "document_container.h"
#include "types.h"

namespace litehtml
{

namespace
{
// These text nodes participate in parsing and still occupy their original
// DOM ids. They are never part of a chapter's selectable reading text.
bool reading_text(const GumboNode* node)
{
    const auto* parent = node->parent;
    if (!parent || parent->type != GUMBO_NODE_ELEMENT) return true;
    switch (parent->v.element.tag)
    {
    case GUMBO_TAG_HEAD:
    case GUMBO_TAG_TITLE:
    case GUMBO_TAG_STYLE:
    case GUMBO_TAG_SCRIPT:
        return false;
    default:
        return true;
    }
}

bool gumbo_should_cancel(void* userdata)
{
	auto* container = static_cast<document_container*>(userdata);
	return container && container->cancellation_requested();
}
}

document::document(document_container* container)
{
	m_container	= container;
}

document::~document()
{
	m_over_element = m_active_element = nullptr;
	if(m_container)
	{
		for(auto& font : m_fonts)
		{
			m_container->delete_font(font.second.font);
		}
	}
}

document::ptr document::createFromString(
	const estring& str,
	document_container* container,
	const string& master_styles,
	const string& user_styles )
{
	auto check_cancelled = [container]() {
		if (container) container->check_cancelled();
	};
	check_cancelled();
	// Create litehtml::document
	document::ptr doc = make_shared<document>(container);

	// Parse document into GumboOutput
	GumboOutput* output = doc->parse_html(str);
	if (!output) return nullptr;
	struct gumbo_output_deleter
	{
		void operator()(GumboOutput* value) const
		{
			if (value) gumbo_destroy_output(&kGumboDefaultOptions, value);
		}
	};
	std::unique_ptr<GumboOutput, gumbo_output_deleter> owned_output(output);
	if (container) container->report_layout_stage("html_parsed");
	check_cancelled();

	// mode must be set before doc->create_node because it is used in html_tag::set_attr
	switch (output->document->v.document.doc_type_quirks_mode)
	{
	case GUMBO_DOCTYPE_NO_QUIRKS:      doc->m_mode = no_quirks_mode;      break;
	case GUMBO_DOCTYPE_QUIRKS:         doc->m_mode = quirks_mode;         break;
	case GUMBO_DOCTYPE_LIMITED_QUIRKS: doc->m_mode = limited_quirks_mode; break;
	}

	// Create litehtml::elements.
	elements_list root_elements;
	doc->create_node(output->root, root_elements);
	check_cancelled();
	if (!root_elements.empty())
	{
		doc->m_root = root_elements.back();
	}

	// Destroy GumboOutput
	owned_output.reset();
	if (container) container->report_layout_stage("dom_created");
	check_cancelled();

	if (master_styles != "")
	{
		doc->m_master_css.parse_css_stylesheet(master_styles, "", doc);
		doc->m_master_css.sort_selectors();
		check_cancelled();
	}
	if (user_styles != "")
	{
		doc->m_user_css.parse_css_stylesheet(user_styles, "", doc);
		doc->m_user_css.sort_selectors();
		check_cancelled();
	}

	// Let's process created elements tree
	if (doc->m_root)
	{
		doc->container()->get_media_features(doc->m_media);

		doc->m_root->set_pseudo_class(_root_, true);

		// apply master CSS
		doc->m_root->apply_stylesheet(doc->m_master_css);
		check_cancelled();
		container->report_layout_stage("master_styles_applied");

		// parse elements attributes
		doc->m_root->parse_attributes();
		check_cancelled();
		container->report_layout_stage("attributes_parsed");

		// parse style sheets linked in document
		for (const auto& css : doc->m_css)
		{
			check_cancelled();
			media_query_list_list::ptr media;
			if (css.media != "")
			{
				auto mq_list = parse_media_query_list(css.media, doc);
				media = make_shared<media_query_list_list>();
				media->add(mq_list);
			}
			doc->m_styles.parse_css_stylesheet(css.text, css.baseurl, doc, media);
		}
		check_cancelled();
		// Sort css selectors using CSS rules.
		doc->m_styles.sort_selectors();
		check_cancelled();

		// Apply media features.
		doc->update_media_lists(doc->m_media);
		check_cancelled();
		container->report_layout_stage("author_styles_parsed");

		// Apply parsed styles.
		doc->m_root->apply_stylesheet(doc->m_styles);
		check_cancelled();
		container->report_layout_stage("author_styles_applied");

		// Apply user styles if any
		doc->m_root->apply_stylesheet(doc->m_user_css);
		check_cancelled();
		container->report_layout_stage("reader_styles_applied");

		content_state content;
		doc->m_root->generate_content(content);
		check_cancelled();

		// Initialize element::m_css
		doc->m_root->compute_styles();
		check_cancelled();
		container->report_layout_stage("computed_values_resolved");
		container->report_layout_stage("styles_computed");
	}

	return doc;
}

// https://html.spec.whatwg.org/multipage/parsing.html#change-the-encoding
encoding adjust_meta_encoding(encoding meta_encoding, encoding current_encoding)
{
	// 1.
	if (current_encoding == encoding::utf_16le || current_encoding == encoding::utf_16be)
		return current_encoding;

	// 2.
	if (meta_encoding == encoding::utf_16le || meta_encoding == encoding::utf_16be)
		return encoding::utf_8;

	// 3.
	if (meta_encoding == encoding::x_user_defined)
		return encoding::windows_1252;

	// 4,5,6.
	return meta_encoding;
}

// https://html.spec.whatwg.org/multipage/parsing.html#parsing-main-inhead:change-the-encoding
encoding get_meta_encoding(GumboNode* root)
{
	// find <head>
	GumboNode* head = nullptr;
	for (size_t i = 0; i < root->v.element.children.length; i++)
	{
		GumboNode* node = (GumboNode*)root->v.element.children.data[i];
		if (node->type == GUMBO_NODE_ELEMENT && node->v.element.tag == GUMBO_TAG_HEAD)
		{
			head = node;
			break;
		}
	}
	if (!head) return encoding::null;

	// go through <meta> tags in <head>
	for (size_t i = 0; i < head->v.element.children.length; i++)
	{
		GumboNode* node = (GumboNode*)head->v.element.children.data[i];
		if (node->type != GUMBO_NODE_ELEMENT || node->v.element.tag != GUMBO_TAG_META)
			continue;

		auto charset    = gumbo_get_attribute(&node->v.element.attributes, "charset");
		auto http_equiv = gumbo_get_attribute(&node->v.element.attributes, "http-equiv");
		auto content    = gumbo_get_attribute(&node->v.element.attributes, "content");
		// 1. If the element has a charset attribute...
		if (charset)
		{
			auto encoding = get_encoding(charset->value);
			if (encoding != encoding::null)
				return encoding;
		}
		// 2. Otherwise, if the element has an http-equiv attribute...
		else if (http_equiv && t_strcasecmp(http_equiv->value, "content-type") == 0 && content)
		{
			auto encoding = extract_encoding_from_meta_element(content->value);
			if (encoding != encoding::null)
				return encoding;
		}
	}

	return encoding::null;
}

// substitute for gumbo_parse that handles encodings
GumboOutput* document::parse_html(estring str)
{
	if (m_container) m_container->check_cancelled();
	// https://html.spec.whatwg.org/multipage/parsing.html#the-input-byte-stream
	encoding_sniffing_algorithm(str);
	// cannot store output in local variable because gumbo keeps pointers into it,
	// which will be accessed later in gumbo_tag_from_original_text
	if (str.encoding == encoding::utf_8)
		m_text = str;
	else
		decode(str, str.encoding, m_text);

	// Gumbo does not support callbacks on node creation, so we cannot change encoding while parsing.
	// Instead, we parse entire file and then handle <meta> tags.

	// Using gumbo_parse_with_options to pass string length (m_text may contain NUL chars).
	GumboOptions options = kGumboDefaultOptions;
	options.userdata = m_container;
	options.should_cancel = gumbo_should_cancel;
	auto parse = [&]() -> GumboOutput* {
		auto* output = gumbo_parse_with_options(&options, m_text.data(), m_text.size());
		if (output && output->cancelled)
		{
			gumbo_destroy_output(&options, output);
			if (m_container) m_container->check_cancelled();
			return nullptr;
		}
		return output;
	};
	GumboOutput* output = parse();
	if (!output) return nullptr;

	if (str.confidence == confidence::certain)
		return output;

	// Otherwise: confidence is tentative.

	// If valid HTML encoding is specified in <meta> tag...
	encoding meta_encoding = get_meta_encoding(output->root);
	if (meta_encoding != encoding::null)
	{
		// ...and it is different from currently used encoding...
		encoding new_encoding = adjust_meta_encoding(meta_encoding, str.encoding);
		if (new_encoding != str.encoding)
		{
			// ...reparse with the new encoding.
			gumbo_destroy_output(&options, output);
			m_text.clear();

			if (new_encoding == encoding::utf_8)
				m_text = str;
			else
				decode(str, new_encoding, m_text);
			output = parse();
		}
	}

	return output;
}

void document::create_node(void* gnode, elements_list& elements,
	std::shared_ptr<const string> language)
{
	if (m_container) m_container->check_cancelled();
	auto* node = (GumboNode*)gnode;
	switch (node->type)
	{
	case GUMBO_NODE_ELEMENT:
	{
		string_map attrs;
		GumboAttribute* attr;
		for (unsigned int i = 0; i < node->v.element.attributes.length; i++)
		{
			attr = (GumboAttribute*)node->v.element.attributes.data[i];
			attrs[attr->name] = attr->value;
		}

		// Children are tokenized before they are attached to their parent.
		// Resolve locale here so segmentation and later layout see the same tag.
		auto lang = attrs.find("lang");
		if (lang == attrs.end()) lang = attrs.find("xml:lang");
		if (lang != attrs.end())
			language = std::make_shared<const string>(m_container->normalize_language(lang->second));
		else if (!language)
		{
			string fallback, culture;
			m_container->get_language(fallback, culture);
			language = std::make_shared<const string>(m_container->normalize_language(fallback));
		}

		element::ptr ret;
		const char* tag = gumbo_normalized_tagname(node->v.element.tag);
		if (!strcmp(tag, "svg") && m_container)
		{
			const auto& begin = node->v.element.original_tag;
			const auto& end = node->v.element.original_end_tag;
			if (begin.data && end.data && end.data >= begin.data)
			{
				auto svg = m_container->create_svg(string(begin.data, end.data + end.length - begin.data), attrs, shared_from_this());
				if (svg)
				{
					svg->m_language = language;
					svg->set_tagName(tag);
					for (const auto& attribute : attrs) svg->set_attr(attribute.first.c_str(), attribute.second.c_str());
					elements.push_back(svg);
					break;
				}
			}
		}
		if (tag[0])
		{
			ret = create_element(tag, attrs);
		}
		else
		{
			if (node->v.element.original_tag.data && node->v.element.original_tag.length)
			{
				string str;
				gumbo_tag_from_original_text(&node->v.element.original_tag);
				str.append(node->v.element.original_tag.data, node->v.element.original_tag.length);
				ret = create_element(str.c_str(), attrs);
			}
		}
		if (ret)
		{
			ret->m_language = language;
			if (node->v.element.original_tag.data && node->v.element.original_tag.length)
			{
				ret->m_source_begin = static_cast<std::uint32_t>(node->v.element.start_pos.offset);
				ret->m_source_end = ret->m_source_begin +
					static_cast<std::uint32_t>(node->v.element.original_tag.length);
			}
			elements_list child;
			for (unsigned int i = 0; i < node->v.element.children.length; i++)
			{
				child.clear();
				create_node(static_cast<GumboNode*> (node->v.element.children.data[i]), child, language);
				std::for_each(child.begin(), child.end(),
					[&ret](element::ptr& el)
					{
						ret->appendChild(el);
					}
				);
			}
			elements.push_back(ret);
		}
	}
	break;
	case GUMBO_NODE_TEXT:
	{
		const auto source_node = m_next_text_node_id++;
		const string source = node->v.text.text;
		const auto html_begin = static_cast<std::uint32_t>(node->v.text.start_pos.offset);
		const auto html_end = html_begin + static_cast<std::uint32_t>(node->v.text.original_text.length);
		if (reading_text(node)) m_container->register_text_node(source_node, source, html_begin, html_end);
		elements.push_back(std::make_shared<el_text>(source.c_str(), shared_from_this(),
			source_node, 0, static_cast<std::uint32_t>(source.size())));
	}
	break;
	case GUMBO_NODE_CDATA:
	{
		element::ptr ret = std::make_shared<el_cdata>(shared_from_this());
		ret->set_data(node->v.text.text);
		elements.push_back(ret);
	}
	break;
	case GUMBO_NODE_COMMENT:
	{
		element::ptr ret = std::make_shared<el_comment>(shared_from_this());
		ret->set_data(node->v.text.text);
		elements.push_back(ret);
	}
	break;
	case GUMBO_NODE_WHITESPACE:
	{
		string str = node->v.text.text;
		const auto source_node = m_next_text_node_id++;
		const auto html_begin = static_cast<std::uint32_t>(node->v.text.start_pos.offset);
		const auto html_end = html_begin + static_cast<std::uint32_t>(node->v.text.original_text.length);
		if (reading_text(node)) m_container->register_text_node(source_node, str, html_begin, html_end);
		elements.push_back(std::make_shared<el_space>(str.c_str(), shared_from_this(),
			source_node, 0, static_cast<std::uint32_t>(str.size())));
	}
	break;
	default:
		break;
	}
}

element::ptr document::create_element(const char* tag_name, const string_map& attributes)
{
	element::ptr newTag;
	document::ptr this_doc = shared_from_this();
	if (m_container)
	{
		newTag = m_container->create_element(tag_name, attributes, this_doc);
	}
	if (!newTag)
	{
		if (!strcmp(tag_name, "br"))
		{
			newTag = std::make_shared<el_break>(this_doc);
		}
		else if (!strcmp(tag_name, "p"))
		{
			newTag = std::make_shared<el_para>(this_doc);
		}
		else if (!strcmp(tag_name, "img"))
		{
			newTag = std::make_shared<el_image>(this_doc);
		}
		else if (!strcmp(tag_name, "table"))
		{
			newTag = std::make_shared<el_table>(this_doc);
		}
		else if (!strcmp(tag_name, "td") || !strcmp(tag_name, "th"))
		{
			newTag = std::make_shared<el_td>(this_doc);
		}
		else if (!strcmp(tag_name, "link"))
		{
			newTag = std::make_shared<el_link>(this_doc);
		}
		else if (!strcmp(tag_name, "title"))
		{
			newTag = std::make_shared<el_title>(this_doc);
		}
		else if (!strcmp(tag_name, "a"))
		{
			newTag = std::make_shared<el_anchor>(this_doc);
		}
		else if (!strcmp(tag_name, "tr"))
		{
			newTag = std::make_shared<el_tr>(this_doc);
		}
		else if (!strcmp(tag_name, "style"))
		{
			newTag = std::make_shared<el_style>(this_doc);
		}
		else if (!strcmp(tag_name, "base"))
		{
			newTag = std::make_shared<el_base>(this_doc);
		}
		else if (!strcmp(tag_name, "body"))
		{
			newTag = std::make_shared<el_body>(this_doc);
		}
		else if (!strcmp(tag_name, "div"))
		{
			newTag = std::make_shared<el_div>(this_doc);
		}
		else if (!strcmp(tag_name, "script"))
		{
			newTag = std::make_shared<el_script>(this_doc);
		}
		else if (!strcmp(tag_name, "font"))
		{
			newTag = std::make_shared<el_font>(this_doc);
		}
		else
		{
			newTag = std::make_shared<html_tag>(this_doc);
		}
	}

	if (newTag)
	{
		newTag->set_tagName(tag_name);
		for (const auto& attribute : attributes)
		{
			newTag->set_attr(attribute.first.c_str(), attribute.second.c_str());
		}
	}

	return newTag;
}

uint_ptr document::add_font( const font_description& descr, font_metrics* fm )
{
	uint_ptr ret = 0;

	std::string key = descr.hash();

	if(m_fonts.find(key) == m_fonts.end())
	{
		font_item fi = {0, {}};

		fi.font = m_container->create_font(descr, this, &fi.metrics);
		m_fonts[key] = fi;
		ret = fi.font;
		if(fm)
		{
			*fm = fi.metrics;
		}
	}
	return ret;
}

uint_ptr document::get_font( const font_description& descr, font_metrics* fm )
{
	if(descr.size == 0)
	{
		return 0;
	}
	auto key = descr.hash();

	auto el = m_fonts.find(key);

	if(el != m_fonts.end())
	{
		if(fm)
		{
			*fm = el->second.metrics;
		}
		return el->second.font;
	}
	return add_font(descr, fm);
}

pixel_t document::to_pixels( const css_length& val, const font_metrics& metrics, pixel_t size ) const
{
	if(val.is_predefined())
	{
		return 0;
	}
	if(val.is_formula())
	{
		css_length resolved = val;
		resolved.resolve_formula([&](float value, css_units units) {
			return (float) to_pixels(css_length(value, units), metrics, size); });
		return resolved.calc_percent(size);
	}
	pixel_t ret;
	switch(val.units())
	{
	case css_units_percentage:
		ret = val.calc_percent(size);
		break;
	case css_units_em:
		ret = val.val() * metrics.font_size;
		break;

	// https://drafts.csswg.org/css-values-4/#absolute-lengths
	case css_units_pt:
		ret = m_container->pt_to_px(val.val());
		break;
	case css_units_in:
		ret = m_container->pt_to_px(val.val() * 72); // 1in = 72pt
		break;
	case css_units_pc:
		ret = m_container->pt_to_px(val.val() * 12); // 1pc = (1/6)in = 12pt
		break;
	case css_units_cm:
		ret = m_container->pt_to_px(val.val() * 72 / 2.54f); // 1cm = (1/2.54)in = (72/2.54)pt
		break;
	case css_units_mm:
		ret = m_container->pt_to_px(val.val() * 72 / 2.54f / 10);
		break;

	case css_units_vw:
		ret = (pixel_t) (m_media.width * val.val() / 100.0);
		break;
	case css_units_vh:
		ret = (pixel_t) (m_media.height * val.val() / 100.0);
		break;
	case css_units_vmin:
		ret = (pixel_t) (std::min(m_media.height, m_media.width) * val.val() / 100.0);
		break;
	case css_units_vmax:
		ret = (pixel_t) (std::max(m_media.height, m_media.width) * val.val() / 100.0);
		break;
	case css_units_rem:
		ret = (pixel_t) (m_root->css().get_font_size() * val.val());
		break;
	case css_units_ex:
		ret = (pixel_t) (metrics.x_height * val.val());
		break;
	case css_units_ch:
		ret = (pixel_t) (metrics.ch_width * val.val());
		break;
	default:
		ret = (pixel_t) val.val();
		break;
	}
	return ret;
}

void document::cvt_units( css_length& val, const font_metrics& metrics, pixel_t size ) const
{
	if(val.is_predefined())
	{
		return;
	}
	if(val.is_formula())
	{
		val.resolve_formula([&](float value, css_units units) {
			return (float) to_pixels(css_length(value, units), metrics, size); });
		return;
	}
	if(val.units() != css_units_percentage)
	{
		val.set_value((float)to_pixels(val, metrics, size), css_units_px);
	}
}

void document::add_stylesheet( const char* str, const char* baseurl, const char* media )
{
	if(str && str[0])
	{
		m_css.emplace_back(str, baseurl, media);
	}
}

// Apply media features (determine which selectors are active).
bool document::update_media_lists(const media_features& features)
{
	bool update_styles = false;
	for (auto& media_list : m_media_lists)
	{
		if (media_list->apply_media_features(features))
		{
			update_styles = true;
		}
	}
	return update_styles;
}

void document::add_media_list(media_query_list_list::ptr list)
{
	if (list && !contains(m_media_lists, list))
		m_media_lists.push_back(list);
}

void document::dump(dumper& cout)
{
	if(m_root) m_root->dump(cout);
}

} // namespace litehtml
