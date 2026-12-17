#include "html.h"
#include "document.h"
#include "stylesheet.h"
#include "html_tag.h"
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
#include "render_item.h"
#include "render_table.h"
#include "render_block.h"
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

int document::reserve_table_grid_slots(int requested)
{
	const int available = std::max(0, maximum_table_grid_slots - m_table_grid_slots_used);
	const int reserved = std::min(std::max(0, requested), available);
	m_table_grid_slots_used += reserved;
	return reserved;
}

void document::commit_table_grid_slots(int reserved, int used)
{
	const int retained = std::max(0, std::min(reserved, used));
	const int unused = std::max(0, reserved - retained);
	m_table_grid_slots_used = std::max(0, m_table_grid_slots_used - unused);
}

document::ptr document::createFromString(
	const estring& str,
	document_container* container,
	const string& master_styles,
	const string& user_styles,
	build_stage stage )
{
	auto check_cancelled = [container]() {
		if (container) container->check_cancelled();
	};
	check_cancelled();
	// Create litehtml::document
	document::ptr doc = make_shared<document>(container);
	doc->m_stage = stage;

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
	doc->create_node(output->root, root_elements, true, true);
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

		// Initialize element::m_css
		doc->m_root->compute_styles();
		check_cancelled();
		container->report_layout_stage("computed_values_resolved");
		if (stage == build_stage::styled_dom)
		{
			container->report_layout_stage("styles_computed");
			return doc;
		}
		if(auto root_tag = std::dynamic_pointer_cast<html_tag>(doc->m_root))
			root_tag->materialize_first_letters();
		check_cancelled();
		container->report_layout_stage("first_letters_prepared");
		doc->prepare_text_layout(doc->m_root);
		check_cancelled();
		container->report_layout_stage("styles_computed");

		// Create rendering tree
		doc->m_root_render = doc->m_root->create_render_item(nullptr);
		check_cancelled();

		// Now the m_tabular_elements is filled with tabular elements.
		// We have to check the tabular elements for missing table elements
		// and create the anonymous boxes in visual table layout
		doc->fix_tables_layout();
		check_cancelled();

		// Finally initialize elements
		// init() returns pointer to the render_init element because it can change its type
		if(doc->m_root_render)
		{
			doc->reset_table_grid_slots();
			doc->m_root_render = doc->m_root_render->init();
			check_cancelled();
		}
		container->report_layout_stage("render_tree_created");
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

void document::create_node(void* gnode, elements_list& elements, bool parseTextNode, bool process_root,
	std::shared_ptr<const string> language)
{
	if (m_container) m_container->check_cancelled();
	auto* node = (GumboNode*)gnode;
	switch (node->type)
	{
	case GUMBO_NODE_ELEMENT:
	{
		if(process_root)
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
			if (!strcmp(tag, "script"))
			{
				parseTextNode = false;
			}
			if (ret)
			{
				ret->m_language = language;
				elements_list child;
				for (unsigned int i = 0; i < node->v.element.children.length; i++)
				{
					child.clear();
					create_node(static_cast<GumboNode*> (node->v.element.children.data[i]), child, parseTextNode, true, language);
					std::for_each(child.begin(), child.end(),
						[&ret](element::ptr& el)
						{
							ret->appendChild(el);
						}
					);
				}
				elements.push_back(ret);
			}
		} else
		{
			for (unsigned int i = 0; i < node->v.element.children.length; i++)
			{
				create_node(static_cast<GumboNode*> (node->v.element.children.data[i]), elements, parseTextNode, true, language);
			}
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
		if (!parseTextNode || m_stage == build_stage::styled_dom)
		{
			elements.push_back(std::make_shared<el_text>(source.c_str(), shared_from_this(),
				source_node, 0, static_cast<std::uint32_t>(source.size())));
		}
		else
		{
			text_language_scope scope(m_container, language ? *language : m_container->text_language());
			std::uint32_t cursor = 0;
			m_container->split_text(source.c_str(),
				[this, &elements, source_node, &cursor](const char* text) {
					const auto size = static_cast<std::uint32_t>(std::strlen(text));
					elements.push_back(std::make_shared<el_text>(text, shared_from_this(),
						source_node, cursor, cursor + size));
					cursor += size;
				},
				[this, &elements, source_node, &cursor](const char* text) {
					const auto size = static_cast<std::uint32_t>(std::strlen(text));
					elements.push_back(std::make_shared<el_space>(text, shared_from_this(),
						source_node, cursor, cursor + size));
					cursor += size;
				});
		}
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
		if (m_stage == build_stage::styled_dom)
		{
			elements.push_back(std::make_shared<el_space>(str.c_str(), shared_from_this(),
				source_node, 0, static_cast<std::uint32_t>(str.size())));
			break;
		}
		for (size_t i = 0; i < str.length(); i++)
		{
			elements.push_back(std::make_shared<el_space>(str.substr(i, 1).c_str(), shared_from_this(),
				source_node, static_cast<std::uint32_t>(i), static_cast<std::uint32_t>(i + 1)));
		}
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

pixel_t document::render( pixel_t max_width, render_type rt )
{
	pixel_t ret = 0;
	if(m_root && m_root_render)
	{
		position viewport;
		m_container->get_viewport(viewport);
		containing_block_context cb_context;
		cb_context.width = max_width;
		cb_context.width.type = containing_block_context::cbc_value_type_absolute;
		cb_context.height = viewport.height;
		cb_context.height.type = containing_block_context::cbc_value_type_absolute;

		if(rt == render_fixed_only)
		{
			m_fixed_boxes.clear();
			m_root_render->render_positioned(rt);
		} else
		{
			ret = m_root_render->render(0, 0, cb_context, nullptr).natural_width;
			if(m_root_render->fetch_positioned())
			{
				m_fixed_boxes.clear();
				m_root_render->render_positioned(rt);
			}
			m_size.width	= 0;
			m_size.height	= 0;
			m_root_render->calc_document_size(m_size);

			if(!m_first_lines_materialized)
			{
				m_first_lines_materialized = true;
				auto root_tag = std::dynamic_pointer_cast<html_tag>(m_root);
				if(root_tag && root_tag->materialize_first_lines())
				{
					m_tabular_elements.clear();
					m_root_render = m_root->create_render_item(nullptr);
					fix_tables_layout();
					if(m_root_render)
					{
						reset_table_grid_slots();
						m_root_render = m_root_render->init();
					}
					return render(max_width, rt);
				}
			}
		}
	}
	return ret;
}

void document::draw( uint_ptr hdc, pixel_t x, pixel_t y, const position* clip )
{
	if(m_root && m_root_render)
	{
		const auto opacity = m_root->css().get_opacity();
		if (opacity < 1) m_container->begin_opacity(opacity);
		m_root->draw(hdc, x, y, clip, m_root_render);
		m_root_render->draw_stacking_context(hdc, x, y, clip, true);
		if (opacity < 1) m_container->end_opacity();
	}
}

void document::get_fragmentation_breaks(std::vector<fragmentation_boundary>& breaks) const
{
	if(m_root_render) m_root_render->get_fragmentation_breaks(breaks);
}

void document::get_float_fragmentation_regions(
	std::vector<float_fragmentation_region>& regions) const
{
	if(m_root_render) m_root_render->get_float_fragmentation_regions(regions);
}

void document::get_flex_fragmentation_regions(
	std::vector<flex_fragmentation_region>& regions) const
{
	if(m_root_render) m_root_render->get_flex_fragmentation_regions(regions);
}

void document::get_table_fragmentation_contexts(
	std::vector<table_fragmentation_context>& contexts) const
{
	if(m_root_render) m_root_render->get_table_fragmentation_contexts(contexts);
}

pixel_t document::to_pixels( const css_length& val, const font_metrics& metrics, pixel_t size ) const
{
	if(val.is_predefined())
	{
		return 0;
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
	if(val.units() != css_units_percentage)
	{
		val.set_value((float)to_pixels(val, metrics, size), css_units_px);
	}
}

pixel_t document::width() const
{
	return m_size.width;
}

pixel_t document::height() const
{
	return m_size.height;
}

void document::add_stylesheet( const char* str, const char* baseurl, const char* media )
{
	if(str && str[0])
	{
		m_css.emplace_back(str, baseurl, media);
	}
}

bool document::on_mouse_over( pixel_t x, pixel_t y, pixel_t client_x, pixel_t client_y, position::vector& redraw_boxes )
{
	if(!m_root || !m_root_render)
	{
		return false;
	}

	element::ptr over_el   = m_root_render->get_element_by_point(x, y, client_x, client_y, nullptr);

	bool state_was_changed = false;

	if(over_el != m_over_element)
	{
		if(m_over_element)
		{
			if(m_over_element->on_mouse_leave())
			{
				m_container->on_mouse_event(m_over_element, mouse_event_leave);
				state_was_changed = true;
			}
		}
		m_over_element = over_el;
	}

	string cursor;

	if(m_over_element)
	{
		if(m_over_element->on_mouse_over())
		{
			state_was_changed = true;
		}
		cursor = m_over_element->css().get_cursor();
	}

	m_container->set_cursor(cursor.c_str());

	if(state_was_changed)
	{
		m_container->on_mouse_event(m_over_element, mouse_event_enter);
		return m_root->find_styles_changes(redraw_boxes);
	}
	return false;
}

std::vector<scroll_values> document::on_scroll(pixel_t dx, pixel_t dy, pixel_t x, pixel_t y, pixel_t client_x, pixel_t client_y) const
{
	if(dy == 0 && dx == 0)
		return {};

	element::ptr vscroll_el;
	element::ptr hscroll_el;

	if(dy != 0.f)
	{
		vscroll_el = m_root_render->get_element_by_point(
			x, y, client_x, client_y,
			[dy](const shared_ptr<render_item>& el) -> bool { return el->is_v_scrollable(dy); });
	}

	if(dx != 0.f)
	{
		hscroll_el = m_root_render->get_element_by_point(
			x, y, client_x, client_y,
			[dx](const shared_ptr<render_item>& el) -> bool { return el->is_h_scrollable(dx); });
	}

	if(!vscroll_el && !hscroll_el)
		return {};

	if(vscroll_el == hscroll_el)
	{
		scroll_values sv;
		sv.dx = hscroll_el->h_scroll(dx);
		sv.dy = vscroll_el->v_scroll(dy);
		sv.scroll_box = hscroll_el->get_placement();
		return {sv};
	}

	std::vector<scroll_values> ret;
	ret.reserve(2);

	if(vscroll_el)
	{
		scroll_values sv;
		sv.dy = vscroll_el->v_scroll(dy);
		sv.scroll_box = vscroll_el->get_placement();
		ret.push_back(sv);
	}

	if(hscroll_el)
	{
		scroll_values sv;
		sv.dx = hscroll_el->h_scroll(dx);
		sv.scroll_box = hscroll_el->get_placement();
		ret.push_back(sv);
	}

	return ret;
}

bool document::on_mouse_leave( position::vector& redraw_boxes )
{
	if(!m_root || !m_root_render)
	{
		return false;
	}
	if(m_over_element)
	{
		auto el = m_over_element;
		m_over_element = nullptr;
		if(el->on_mouse_leave())
		{
			m_container->on_mouse_event(el, mouse_event_leave);
			return m_root->find_styles_changes(redraw_boxes);
		}
	}
	return false;
}

bool document::on_lbutton_down( pixel_t x, pixel_t y, pixel_t client_x, pixel_t client_y, position::vector& redraw_boxes )
{
	if(!m_root || !m_root_render)
	{
		return false;
	}

	element::ptr over_el = m_root_render->get_element_by_point(x, y, client_x, client_y, nullptr);
    m_active_element = over_el;

	bool state_was_changed = false;

	if(over_el != m_over_element)
	{
		if(m_over_element)
		{
			if(m_over_element->on_mouse_leave())
			{
				m_container->on_mouse_event(m_over_element, mouse_event_leave);
				state_was_changed = true;
			}
		}
		m_over_element = over_el;
		if(m_over_element)
		{
			if(m_over_element->on_mouse_over())
			{
				state_was_changed = true;
			}
		}
	}

	string cursor;

	if(m_over_element)
	{
		if(m_over_element->on_lbutton_down())
		{
			state_was_changed = true;
		}
		cursor = m_over_element->css().get_cursor();
	}

	m_container->set_cursor(cursor.c_str());

	if(state_was_changed)
	{
		m_container->on_mouse_event(m_over_element, mouse_event_enter);
		return m_root->find_styles_changes(redraw_boxes);
	}

	return false;
}

bool document::on_lbutton_up( pixel_t /*x*/, pixel_t /*y*/, pixel_t /*client_x*/, pixel_t /*client_y*/, position::vector& redraw_boxes )
{
	if(!m_root || !m_root_render)
	{
		return false;
	}
	if(m_over_element)
	{
		if(m_over_element->on_lbutton_up(m_active_element == m_over_element))
		{
			return m_root->find_styles_changes(redraw_boxes);
		}
	}
	return false;
}

bool document::on_button_cancel(position::vector& redraw_boxes) {
	m_active_element = nullptr;
	return on_mouse_leave(redraw_boxes);
}

void document::get_fixed_boxes( position::vector& fixed_boxes )
{
	fixed_boxes = m_fixed_boxes;
}

void document::add_fixed_box( const position& pos )
{
	m_fixed_boxes.push_back(pos);
}

bool document::media_changed()
{
	container()->get_media_features(m_media);
	if (update_media_lists(m_media))
	{
		m_root->refresh_styles();
		m_root->compute_styles();
		prepare_text_layout(m_root);
		// The set of rendered elements can change across a media breakpoint
		// (e.g. display:none <-> block on responsive nav/hero blocks). The render
		// tree is built once in createFromString() from the computed display values,
		// so rebuild it here to add/remove render items for elements whose display
		// just changed; otherwise a newly-shown element keeps no render item and
		// never lays out (it collapses to zero).
		m_root_render = m_root->create_render_item(nullptr);
		if (m_root_render)
		{
			reset_table_grid_slots();
			m_root_render = m_root_render->init();
		}
		return true;
	}
	return false;
}

bool document::lang_changed()
{
	if (!m_media_lists.empty())
	{
		string culture;
		container()->get_language(m_lang, culture);
		if (!culture.empty())
		{
			m_culture = m_lang + '-' + culture;
		}
		else
		{
			m_culture.clear();
		}
		m_root->refresh_styles();
		m_root->compute_styles();
		prepare_text_layout(m_root);
		return true;
	}
	return false;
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

void document::prepare_text_layout(const std::shared_ptr<element>& parent)
{
	text_language_scope scope(m_container, parent->language());
	for (auto it = parent->m_children.begin(); it != parent->m_children.end(); )
	{
		auto child = *it;
		auto text = std::dynamic_pointer_cast<el_text>(child);
		const auto mode = child->css().get_word_break();
		const auto line_mode = child->css().get_line_break();
		const auto wrap = child->css().get_overflow_wrap();
		const auto hyphen_policy = child->css().get_hyphens();
		string source;
		if (text) text->get_text(source);
		const bool has_soft_hyphen = source.find("\xC2\xAD") != string::npos;
		const bool expose_graphemes = mode == word_break_break_all || mode == word_break_break_word ||
			wrap != overflow_wrap_normal || line_mode != line_break_auto;
		if (text && !child->is_space() && (expose_graphemes || has_soft_hyphen ||
			hyphen_policy == hyphens_auto))
		{
			std::vector<string> source_clusters;
			if (expose_graphemes)
			{
				source_clusters = m_container->grapheme_clusters(source);
			}
			else
			{
				auto breaks = hyphen_policy == hyphens_auto
					? m_container->automatic_hyphen_breaks(source)
					: std::vector<unsigned char>(source.size(), 0);
				if (breaks.size() != source.size()) breaks.assign(source.size(), 0);
				for (std::size_t i = 1; i < source.size(); ++i)
					if (static_cast<unsigned char>(source[i - 1]) == 0xc2 &&
						static_cast<unsigned char>(source[i]) == 0xad) breaks[i] = 1;
				std::size_t start = 0;
				for (std::size_t i = 0; i < source.size(); ++i)
				{
					if (!breaks[i] && i + 1 != source.size()) continue;
					source_clusters.push_back(source.substr(start, i + 1 - start));
					start = i + 1;
				}
			}
			if (source_clusters.size() > 1)
			{
				std::vector<string> painted_clusters;
				if (expose_graphemes)
					painted_clusters = m_container->grapheme_clusters(text->layout_text());
				else if (text->layout_text().size() == source.size())
				{
					std::size_t painted_cursor = 0;
					for (const auto& fragment : source_clusters)
					{
						painted_clusters.push_back(text->layout_text().substr(
							painted_cursor, fragment.size()));
						painted_cursor += fragment.size();
					}
				}
				const bool preserve_transform = painted_clusters.size() == source_clusters.size();
				// A discretionary break can cut a ligature. Assigning the whole
				// ligature's advance to its first piece would desynchronize layout
				// from paint. Measure these pieces through the same contextual
				// shaping path used to paint them; keep ordinary grapheme hints.
				const bool split_for_hyphens = has_soft_hyphen || hyphen_policy == hyphens_auto;
				const auto contextual_advances = preserve_transform && !split_for_hyphens
					? m_container->text_advances(text->layout_text(), child->css().get_font(), painted_clusters,
						child->css().get_direction())
					: std::vector<pixel_t>{};
				auto insertion = std::next(it);
				parent->m_children.erase(it);
				std::uint32_t source_cursor = text->source_begin();
				for (std::size_t index = 0; index < source_clusters.size(); ++index)
				{
					const auto source_end = source_cursor +
						static_cast<std::uint32_t>(source_clusters[index].size());
					auto part = std::make_shared<el_text>(source_clusters[index].c_str(), shared_from_this(),
						text->source_node(), source_cursor, source_end);
					source_cursor = source_end;
					part->parent(parent);
					part->compute_styles(false);
					// compute_styles() sees each generated grapheme as an independent text
					// node.  Reapply the transform result from the original node even when a
					// particular cluster is unchanged, otherwise `capitalize` uppercases the
					// first character of every generated node.
					if (preserve_transform)
					{
						part->set_layout_text(painted_clusters[index]);
						if (contextual_advances.size() == painted_clusters.size())
							part->set_contextual_layout_width(
								std::max(pixel_t(0), contextual_advances[index]));
					}
					parent->m_children.insert(insertion, part);
				}
				it = insertion;
				continue;
			}
		}
		if (!text) prepare_text_layout(child);
		++it;
	}
	// split_text() and emergency wrapping intentionally expose normal and
	// fallback line opportunities as adjacent text nodes. CSS contextual
	// punctuation spacing must still see across those internal boundaries.
	for (auto it = parent->m_children.begin(); it != parent->m_children.end(); ++it)
	{
		auto next = std::next(it);
		if (next == parent->m_children.end()) break;
		auto before = std::dynamic_pointer_cast<el_text>(*it);
		auto after = std::dynamic_pointer_cast<el_text>(*next);
		if (!before || !after || before->is_space() || after->is_space()) continue;
		// Revisit generated fragments too. Contextual advances are retained as
		// hints on them, and the idempotent container hooks below also cover the
		// case where a platform measurement did not commit a trimmed boundary.
		// Record the immutable logical boundary. Width-dependent compression is
		// evaluated by el_text only when a formatting context needs geometry.
		// Seeded whole-run advances from grapheme splitting are kept intact.
		before->set_spacing_after(after->layout_text());
		after->set_spacing_before(before->layout_text());
	}
}

void document::fix_tables_layout()
{
	for (const auto& el_ptr : m_tabular_elements)
	{
		switch (el_ptr->src_el()->css().get_display())
		{
		case display_inline_table:
		case display_table:
			fix_table_children(el_ptr, display_table_row_group, "table-row-group");
			break;
		case display_table_footer_group:
		case display_table_row_group:
		case display_table_header_group:
			{
				auto parent = el_ptr->parent();
				if (parent)
				{
					if (parent->src_el()->css().get_display() != display_inline_table)
						fix_table_parent(el_ptr, display_table, "table");
				}
				fix_table_children(el_ptr, display_table_row, "table-row");
			}
			break;
		case display_table_row:
			fix_table_parent(el_ptr, display_table_row_group, "table-row-group");
			fix_table_children(el_ptr, display_table_cell, "table-cell");
			break;
		case display_table_cell:
			fix_table_parent(el_ptr, display_table_row, "table-row");
			break;
		// TODO: make table layout fix for table-caption, table-column etc. elements
		case display_table_caption:
		case display_table_column:
		case display_table_column_group:
		default:
			break;
		}
	}
}

void document::fix_table_children(const std::shared_ptr<render_item>& el_ptr, style_display disp, const char* disp_str)
{
	std::list<std::shared_ptr<render_item>> tmp;
	auto first_iter = el_ptr->children().begin();
	auto cur_iter = el_ptr->children().begin();

	auto flush_elements = [&]()
	{
		element::ptr annon_tag = std::make_shared<html_tag>(el_ptr->src_el(), string("display:") + disp_str);
		std::shared_ptr<render_item> annon_ri;
		if(annon_tag->css().get_display() == display_table_cell)
		{
			annon_tag->set_tagName("table_cell");
			annon_ri = std::make_shared<render_item_block>(annon_tag);
		} else if(annon_tag->css().get_display() == display_table_row)
		{
			annon_ri = std::make_shared<render_item_table_row>(annon_tag);
		} else
		{
			annon_ri = std::make_shared<render_item_table_part>(annon_tag);
		}
		for(const auto& el : tmp)
		{
			annon_ri->add_child(el);
		}
		// add annon item as tabular for future processing
		add_tabular(annon_ri);
		annon_ri->parent(el_ptr);
		first_iter = el_ptr->children().insert(first_iter, annon_ri);
		cur_iter = std::next(first_iter);
		while (cur_iter != el_ptr->children().end() && (*cur_iter)->parent() != el_ptr)
		{
			cur_iter = el_ptr->children().erase(cur_iter);
		}
		first_iter = cur_iter;
		tmp.clear();
	};

	while (cur_iter != el_ptr->children().end())
	{
		const auto child_display = (*cur_iter)->src_el()->css().get_display();
		const bool matching_table_group = disp == display_table_row_group &&
			(child_display == display_table_header_group ||
			 child_display == display_table_footer_group);
		if (child_display != disp && !matching_table_group)
		{
			if (!(*cur_iter)->src_el()->is_table_skip() || ((*cur_iter)->src_el()->is_table_skip() && !tmp.empty()))
			{
				if (disp != display_table_row_group || (*cur_iter)->src_el()->css().get_display() != display_table_caption)
				{
					if (tmp.empty())
					{
						first_iter = cur_iter;
					}
					tmp.push_back((*cur_iter));
				}
			}
			cur_iter++;
		}
		else if (!tmp.empty())
		{
			flush_elements();
		}
		else
		{
			cur_iter++;
		}
	}
	if (!tmp.empty())
	{
		flush_elements();
	}
}

void document::fix_table_parent(const std::shared_ptr<render_item>& el_ptr, style_display disp, const char* disp_str)
{
	auto parent = el_ptr->parent();

	const auto parent_display = parent->src_el()->css().get_display();
	const bool matching_table_group = disp == display_table_row_group &&
		(parent_display == display_table_header_group ||
		 parent_display == display_table_footer_group);
	if (parent_display != disp && !matching_table_group)
	{
		auto this_element = std::find_if(parent->children().begin(), parent->children().end(),
			[&](const std::shared_ptr<render_item>& el)
			{
				if (el == el_ptr)
				{
					return true;
				}
				return false;
			}
		);
		if (this_element != parent->children().end())
		{
			style_display el_disp = el_ptr->src_el()->css().get_display();
			auto first = this_element;
			auto last = this_element;
			auto cur = this_element;

			// find first element with same display
			while (true)
			{
				if (cur == parent->children().begin()) break;
				cur--;
				if ((*cur)->src_el()->is_table_skip() || (*cur)->src_el()->css().get_display() == el_disp)
				{
					first = cur;
				}
				else
				{
					break;
				}
			}

			// find last element with same display
			cur = this_element;
			while (true)
			{
				cur++;
				if (cur == parent->children().end()) break;

				if ((*cur)->src_el()->is_table_skip() || (*cur)->src_el()->css().get_display() == el_disp)
				{
					last = cur;
				}
				else
				{
					break;
				}
			}

			// extract elements with the same display and wrap them with anonymous object
			element::ptr annon_tag = std::make_shared<html_tag>(parent->src_el(), string("display:") + disp_str);
			std::shared_ptr<render_item> annon_ri;
			if(annon_tag->css().get_display() == display_table || annon_tag->css().get_display() == display_inline_table)
			{
				annon_ri = std::make_shared<render_item_table>(annon_tag);
			} else if(annon_tag->css().get_display() == display_table_row)
			{
				annon_ri = std::make_shared<render_item_table_row>(annon_tag);
			} else
			{
				annon_ri = std::make_shared<render_item_table_part>(annon_tag);
			}
			std::for_each(first, std::next(last, 1),
				[&annon_ri](std::shared_ptr<render_item>& el)
				{
					annon_ri->add_child(el);
				}
			);
			first = parent->children().erase(first, std::next(last));
			parent->children().insert(first, annon_ri);
			add_tabular(annon_ri);
			annon_ri->parent(parent);
		}
	}
}

void document::append_children_from_string(element& parent, const char* str, bool replace_existing)
{
	// parent must belong to this document
	if (parent.get_document().get() != this)
	{
		return;
	}

	GumboOptions opts = kGumboDefaultOptions;
	// This is require to prevent creating html, head, body tags around the fragment
	// Although Gumbo always creates html tag anyway. We have to ignore it in create_node.
	opts.fragment_context = GUMBO_TAG_BODY;
	// parse document into GumboOutput
	GumboOutput* output = gumbo_parse_with_options(&opts, str, strlen(str));

	// Create litehtml::elements.
	elements_list child_elements;
	// Create elements excluding the root node
	create_node(output->root, child_elements, true, false, parent.m_language);

	// Destroy GumboOutput
	gumbo_destroy_output(&kGumboDefaultOptions, output);

	auto parent_render = parent.get_render_item();

	if (replace_existing)
	{
		parent.clearRecursive();
		parent_render->children().clear();
	}

	// Let's process created elements tree
	for (const auto& child : child_elements)
	{
		// Add the child element to parent
		parent.appendChild(child);

		// apply master CSS
		child->apply_stylesheet(m_master_css);

		// parse elements attributes
		child->parse_attributes();

		// Apply parsed styles.
		child->apply_stylesheet(m_styles);

		// Apply user styles if any
		child->apply_stylesheet(m_user_css);

		// Initialize m_css
		child->compute_styles();

		// Finally initialize elements
		if(parent_render)
		{
			auto child_render = child->create_render_item(parent_render);
			if (child_render)
			{
				child_render = child_render->init();
				parent_render->add_child(child_render);
			}
		}
	}
	// Now the m_tabular_elements is filled with tabular elements.
	// We have to check the tabular elements for missing table elements
	// and create the anonymous boxes in visual table layout
	fix_tables_layout();
}

void document::dump(dumper& cout)
{
	if(m_root_render)
	{
		m_root_render->dump(cout);
	}
}

} // namespace litehtml
