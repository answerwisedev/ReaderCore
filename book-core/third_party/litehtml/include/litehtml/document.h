#ifndef LH_DOCUMENT_H
#define LH_DOCUMENT_H

#include "stylesheet.h"
#include "types.h"
#include "master_css.h"
#include "encodings.h"
#include "font_description.h"
#include <vector>
#include <cstdint>
#include <stdexcept>

typedef struct GumboInternalOutput GumboOutput;

namespace litehtml
{
	struct css_text
	{
		typedef std::vector<css_text>	vector;

		string	text;
		string	baseurl;
		string	media;

		css_text() = default;

		css_text(const char* txt, const char* url, const char* media_str)
		{
			text	= txt ? txt : "";
			baseurl	= url ? url : "";
			media	= media_str ? media_str : "";
		}
	};

	class dumper
	{
	public:
		virtual ~dumper() {}
		virtual void begin_node(const string& descr) = 0;
		virtual void end_node() = 0;
		virtual void begin_attrs_group(const string& descr) = 0;
		virtual void end_attrs_group() = 0;
		virtual void add_attr(const string& name, const string& value) = 0;
	};

	class html_tag;

	class document : public std::enable_shared_from_this<document>
	{
	public:
		typedef std::shared_ptr<document>	ptr;
		typedef std::weak_ptr<document>		weak_ptr;
	private:
		std::shared_ptr<element>			m_root;
		document_container*					m_container;
		fonts_map							m_fonts;
		css_text::vector					m_css;
		litehtml::css						m_styles;
		litehtml::web_color					m_def_color;
		litehtml::css						m_master_css;
		litehtml::css						m_user_css;
		litehtml::size						m_size;
		std::shared_ptr<element>			m_over_element;
		std::shared_ptr<element>			m_active_element;
		media_query_list_list::vector		m_media_lists;
		media_features						m_media;
		string								m_lang;
		string								m_culture;
		string								m_text;
		document_mode						m_mode = no_quirks_mode;
		bool m_may_have_outlines = false;
		std::uint32_t m_next_text_node_id = 1;
	public:
		document(document_container* objContainer);
		virtual ~document();

		document_container*				container()	{ return m_container; }
		document_mode					mode() const { return m_mode; }
		// Conservative across style updates; false safely skips the ink pass.
		void note_outline() { m_may_have_outlines = true; }
		bool may_have_outlines() const { return m_may_have_outlines; }
		uint_ptr						get_font(const font_description& descr, font_metrics* fm);
		web_color						get_def_color()	{ return m_def_color; }
		void 							cvt_units(css_length& val, const font_metrics& metrics, pixel_t size) const;
		pixel_t							to_pixels(const css_length& val, const font_metrics& metrics, pixel_t size) const;
		void							add_stylesheet(const char* str, const char* baseurl, const char* media);
		std::shared_ptr<element>		create_element(const char* tag_name, const string_map& attributes);
		std::shared_ptr<element>		root();
		void							add_media_list(media_query_list_list::ptr list);
		bool							match_lang(const string& lang);
		std::shared_ptr<const element>	get_over_element() const { return m_over_element; }

		void							dump(dumper& cout);

		// see doc/document_createFromString.txt
		static document::ptr  createFromString(
			const estring&       str,
			document_container*  container,
			const string&        master_styles = litehtml::master_css,
			const string&        user_styles = "");

	private:
		uint_ptr add_font(const font_description& descr, font_metrics* fm);
		GumboOutput* parse_html(estring str);
		void create_node(void* gnode, elements_list& elements,
			std::shared_ptr<const string> language = {});
		bool update_media_lists(const media_features& features);
	};

	inline std::shared_ptr<element> document::root()
	{
		return m_root;
	}


	inline bool document::match_lang(const string& lang)
	{
		return lang == m_lang || lang == m_culture;
	}
}

#endif  // LH_DOCUMENT_H
