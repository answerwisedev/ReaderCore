#ifndef LH_DOCUMENT_CONTAINER_H
#define LH_DOCUMENT_CONTAINER_H

#include "types.h"
#include "web_color.h"
#include "background.h"
#include "borders.h"
#include "border_image.h"
#include "element.h"
#include "font_description.h"
#include "css_tokenizer.h"
#include "css_shadow.h"
#include "text_decoration.h"
#include <memory>
#include <functional>
#include <optional>

namespace litehtml
{
	// What parsing and styling ask of the host.
	class document_container
	{
	public:
		// Cooperative cancellation is optional. The predicate is safe to call
		// from the vendored C parser; check_cancelled may throw only after C has
		// returned to C++.
		virtual bool cancellation_requested() const { return false; }
		virtual void check_cancelled() const {}
		// BookCore profiling hook. Stable names describe portable parser/style/
		// render-tree boundaries; ordinary litehtml hosts may ignore them.
		virtual void report_layout_stage(const string&) {}
		virtual void report_layout_warning(const string&) {}
	public:
		virtual litehtml::uint_ptr	create_font(const font_description& descr, const document* doc, litehtml::font_metrics* fm) = 0;
		virtual void				delete_font(litehtml::uint_ptr hFont) = 0;
		// BookCore semantic-source extension. Text-node ids are document-local;
		// ranges are UTF-8 byte offsets in the decoded DOM Text node.
		virtual void register_text_node(std::uint32_t, const string&, std::uint32_t, std::uint32_t) {}
		virtual pixel_t				pt_to_px(float pt) const = 0;
		virtual pixel_t device_pixel_ratio() const { return 1; }
		virtual pixel_t				get_default_font_size() const = 0;
		virtual const char*			get_default_font_name() const = 0;

		virtual	void				set_base_url(const char* base_url) = 0;
		virtual void				link(const std::shared_ptr<litehtml::document>& doc, const litehtml::element::ptr& el) = 0;
		virtual void				import_css(litehtml::string& text, const litehtml::string& url, litehtml::string& baseurl) = 0;
		// BookCore extension: original descriptor tokens, before computed fonts.
		virtual void font_face(const css_token_vector&, const string&) {}
		virtual std::vector<string> grapheme_clusters(const string& text);
		// The text of counter() in a list style.
		virtual string format_counter(list_style_type, int value) { return std::to_string(value); }
		// Resolve HTML dir=auto / unicode-bidi:plaintext using UAX #9 P2/P3.
		virtual css_direction resolve_text_direction(const string&, css_direction fallback)
		{ return fallback == direction_rtl ? direction_rtl : direction_ltr; }
		// The writing mode the reader chose for the page, if not the book's own.
		virtual std::optional<writing_mode> page_writing_mode() const { return std::nullopt; }
		// BookCore: raw SVG subtree from the original parser input. A returned
		// replaced element owns its subtree; do not flatten SVG text into HTML.
		virtual element::ptr create_svg(const string&, const string_map&, const std::shared_ptr<document>&) { return nullptr; }
		virtual litehtml::element::ptr	create_element( const char* tag_name,
														const litehtml::string_map& attributes,
														const std::shared_ptr<litehtml::document>& doc) = 0;

		virtual void				get_media_features(litehtml::media_features& media) const = 0;
		virtual void				get_language(litehtml::string& language, litehtml::string& culture) const = 0;
		virtual string normalize_language(const string& language) const { return language; }
		virtual const string& text_language() const;
		virtual void set_text_language(const string&) {}
		virtual litehtml::string	resolve_color(const litehtml::string& /*color*/) const { return litehtml::string(); }

	protected:
		virtual ~document_container() = default;
	};

	// Some host measurement services use an ambient locale. Restore it after
	// nested inline spans, including early exits, without changing document metadata.
	class text_language_scope
	{
		document_container* m_host = nullptr;
		string m_previous;
	public:
		text_language_scope(document_container* host, const string& language)
		{
			if (host && host->text_language() != language)
			{
				m_host = host;
				m_previous = host->text_language();
				host->set_text_language(language);
			}
		}
		~text_language_scope() { if (m_host) m_host->set_text_language(m_previous); }
		text_language_scope(const text_language_scope&) = delete;
		text_language_scope& operator=(const text_language_scope&) = delete;
	};
}

#endif  // LH_DOCUMENT_CONTAINER_H
