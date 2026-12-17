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

namespace litehtml
{
	struct list_marker
	{
		string			image;
		const char*		baseurl;
		list_style_type	marker_type;
		web_color		color;
		position		pos;
		int				index;
		uint_ptr		font;
	};

	enum mouse_event
	{
		mouse_event_enter,
		mouse_event_leave,
	};

	// call back interface to draw text, images and other elements
	class document_container
	{
	public:
		// Opt in only for a logical Flow document. The rich render tree
		// retains its own fragmentation, flex and multicolumn CSS subset.
		bool flow_columns = false;

		// Cooperative cancellation is optional. The predicate is safe to call
		// from the vendored C parser; check_cancelled may throw only after C has
		// returned to C++.
		virtual bool cancellation_requested() const { return false; }
		virtual void check_cancelled() const {}
		// BookCore profiling hook. Stable names describe portable parser/style/
		// render-tree boundaries; ordinary litehtml hosts may ignore them.
		virtual void report_layout_stage(const string&) {}
		// A block child has completed normal-flow layout. The callback
		// runs synchronously while the formatting context remains alive; hosts
		// may temporarily paint a completed prefix, restoring all state before
		// returning. Nested owners require validated pending ancestor positions.
		virtual void report_normal_flow_frontier(
			const std::shared_ptr<render_item>&, const std::shared_ptr<render_item>&,
			pixel_t, pixel_t) {}
		virtual void report_layout_warning(const string&) {}
		// BookCore extension for wide table/read-only overflow interaction. The
		// key is stable for one render tree and never leaves the host scene.
		virtual void begin_horizontal_scroll_region(
			uint_ptr, const position&, pixel_t) {}
		virtual void end_horizontal_scroll_region() {}
		// Commands in a fixed-position subtree use viewport coordinates. Hosts
		// replay them in painter order without translating by the document offset.
		virtual void begin_viewport_fixed() {}
		virtual void end_viewport_fixed() {}
		// BookCore extension: marks the real resolved paint commands belonging
		// to one horizontal collapsed-table edge. Paged presenters can replay
		// that ink at a fragment boundary without reconstructing CSS borders.
		virtual void begin_table_fragment_edge(uint_ptr, pixel_t) {}
		virtual void end_table_fragment_edge() {}
		virtual std::pair<pixel_t,pixel_t> text_em(const string&, uint_ptr, const font_metrics& fm)
		{ return {fm.ascent,fm.descent}; }
		// BookCore extension: unnormalized metrics for the faces that actually
		// shaped this run. Used only by CSS line-height: normal.
		virtual std::pair<pixel_t,pixel_t> text_line_metrics(const string&, uint_ptr,
			const font_metrics& fm) { return {fm.ascent,fm.descent}; }
	public:
		virtual litehtml::uint_ptr	create_font(const font_description& descr, const document* doc, litehtml::font_metrics* fm) = 0;
		virtual void				delete_font(litehtml::uint_ptr hFont) = 0;
		virtual pixel_t				text_width(const char* text, litehtml::uint_ptr hFont,
			css_direction direction = direction_ltr) = 0;
		virtual pixel_t text_width_context(const char* text, litehtml::uint_ptr font,
			const string&, const string&, pixel_t, pixel_t,
			css_direction direction = direction_ltr)
		{ return text_width(text, font, direction); }
		// BookCore extension: one immutable shaping run is shared by all DOM text
		// fragments in that run. The byte range identifies this fragment without
		// retaining a prefix and suffix copy on every el_text. Older containers
		// retain exact behavior through the allocating compatibility fallback.
		virtual pixel_t text_width_context_range(
			const char* text, const std::shared_ptr<const string>& context,
			std::uint32_t begin, std::uint32_t end, litehtml::uint_ptr font,
			pixel_t current_width, pixel_t isolated_width,
			css_direction direction = direction_ltr)
		{
			if (!context || begin > end || end > context->size()) return 0;
			return text_width_context(text, font,
				context->substr(0, begin), context->substr(end),
				current_width, isolated_width, direction);
		}
		virtual std::vector<pixel_t> text_advances(const string&, litehtml::uint_ptr font,
			const std::vector<string>& clusters, css_direction direction = direction_ltr) {
			std::vector<pixel_t> out;
			out.reserve(clusters.size());
			for (const auto& cluster : clusters) out.push_back(text_width(cluster.c_str(), font, direction));
			return out;
		}
		// BookCore extension for CSS Text contextual spacing across the word/
		// grapheme nodes used by litehtml line breaking. The default is inert.
		virtual pixel_t text_spacing_trim(const string&, uint_ptr, const string&,
			pixel_t before_width) { return before_width; }
		virtual pixel_t text_spacing_trim_start(const string&, const string&, uint_ptr,
			pixel_t after_width) { return after_width; }
		// Optional CSS Text contextual spacing at a soft line end. The returned
		// width is used only if this text fragment actually ends a wrapped line.
		virtual pixel_t text_line_end_trim(const string&, uint_ptr,
			pixel_t width) { return width; }
		virtual void				draw_text(litehtml::uint_ptr hdc, const char* text, litehtml::uint_ptr hFont,
			litehtml::web_color color, const litehtml::position& pos,
			css_direction direction = direction_ltr) = 0;
		virtual void draw_shadowed_text(uint_ptr hdc, const char* text, uint_ptr font,
			web_color color, const position& pos, const text_shadow_list&,
			css_direction direction = direction_ltr)
		{ draw_text(hdc, text, font, color, pos, direction); }
		// Optional CSS text-emphasis painter. The font handle identifies both the
		// shaped text font and its computed emphasis style in the host container.
		virtual void draw_text_emphasis(uint_ptr, const char*, uint_ptr, const position&,
			css_direction = direction_ltr) {}
		// BookCore semantic-source extension. Text-node ids are document-local;
		// ranges are UTF-8 byte offsets in the decoded DOM Text node.
		virtual void register_text_node(std::uint32_t, const string&, std::uint32_t, std::uint32_t) {}
		virtual void set_text_source(std::uint32_t, std::uint32_t, std::uint32_t) {}
		// U+2010 was inserted at a break or replaced an existing U+00AD.
		virtual void set_conditional_hyphen(bool /*replaces_soft_hyphen*/) {}
		virtual void set_text_context(const string&, const string&) {}
		virtual void set_text_context_range(const std::shared_ptr<const string>& context,
			std::uint32_t begin, std::uint32_t end) {
			if (!context || begin > end || end > context->size()) {
				set_text_context({}, {});
				return;
			}
			set_text_context(context->substr(0, begin), context->substr(end));
		}
		// Boundary actually used for layout's leading punctuation compression.
		// Paint adjacency is not evidence: justification can insert a gap.
		virtual void set_text_spacing_before(const string&) {}
		virtual void set_text_decorations(const std::vector<text_decoration_fragment>&) {}
        virtual void draw_decoration_span(uint_ptr, uint_ptr, web_color, const position&,
            const std::vector<text_decoration_fragment>&, const text_shadow_list&,
            css_direction = direction_ltr) {}
		// Paint-only decoration/emphasis styles do not break text shaping.
		// Capable containers may return a canonical text-font handle while the
		// original CSS handle continues to identify independent paint effects.
		virtual uint_ptr text_font(uint_ptr font) const { return font; }
		virtual void clear_text_source() {}
		virtual void text_paint_boundary() {}
		// Optional compositing-group boundary. CSS opacity applies once to the
		// completed element subtree, not independently to every overlapping child.
		virtual void begin_opacity(float) {}
		virtual void end_opacity() {}
		virtual void draw_box_shadows(uint_ptr, const position&, const borders&,
			const box_shadow_list&, web_color, bool /*inset*/) {}
		virtual pixel_t				pt_to_px(float pt) const = 0;
		virtual pixel_t device_pixel_ratio() const { return 1; }
		virtual pixel_t				get_default_font_size() const = 0;
		virtual const char*			get_default_font_name() const = 0;
		virtual void				draw_list_marker(litehtml::uint_ptr hdc, const litehtml::list_marker& marker) = 0;
		virtual void				load_image(const char* src, const char* baseurl, bool redraw_on_ready) = 0;
		virtual void				get_image_size(const char* src, const char* baseurl, litehtml::size& sz) = 0;
		virtual void				draw_image(litehtml::uint_ptr hdc, const background_layer& layer, const std::string& url, const std::string& base_url) = 0;
		virtual void				draw_solid_fill(litehtml::uint_ptr hdc, const background_layer& layer, const web_color& color) = 0;
		virtual void				draw_linear_gradient(litehtml::uint_ptr hdc, const background_layer& layer, const background_layer::linear_gradient& gradient) = 0;
		virtual void				draw_radial_gradient(litehtml::uint_ptr hdc, const background_layer& layer, const background_layer::radial_gradient& gradient) = 0;
		virtual void				draw_conic_gradient(litehtml::uint_ptr hdc, const background_layer& layer, const background_layer::conic_gradient& gradient) = 0;
		virtual void				draw_borders(litehtml::uint_ptr hdc, const litehtml::borders& borders, const litehtml::position& draw_pos, bool root) = 0;
		// Optional CSS Backgrounds and Borders extension. The default preserves
		// compatibility with litehtml containers that do not paint border images.
		virtual void draw_border_image(litehtml::uint_ptr, const litehtml::border_image&,
			const litehtml::borders&, const litehtml::position&) {}

		virtual	void				set_caption(const char* caption) = 0;
		virtual	void				set_base_url(const char* base_url) = 0;
		virtual void				link(const std::shared_ptr<litehtml::document>& doc, const litehtml::element::ptr& el) = 0;
		virtual void				on_anchor_click(const char* url, const litehtml::element::ptr& el) = 0;
		virtual bool				on_element_click(const litehtml::element::ptr& /*el*/) { return false; };
		virtual void				on_mouse_event(const litehtml::element::ptr& el, litehtml::mouse_event event) = 0;
		virtual	void				set_cursor(const char* cursor) = 0;
		virtual	void				transform_text(litehtml::string& text, litehtml::text_transform tt) = 0;
		virtual void				import_css(litehtml::string& text, const litehtml::string& url, litehtml::string& baseurl) = 0;
		// BookCore extension: original descriptor tokens, before computed fonts.
		virtual void font_face(const css_token_vector&, const string&) {}
		// BookCore extension: break-after flags per UTF-8 byte for an entire
		// inline context, so markup boundaries do not become line opportunities.
		virtual std::vector<unsigned char> line_breaks(const string&) { return {}; }
		virtual std::vector<unsigned char> line_breaks(const string& text, line_break)
		{ return line_breaks(text); }
		virtual std::vector<unsigned char> break_all_line_breaks(const string& text) { return line_breaks(text); }
		virtual std::vector<unsigned char> automatic_hyphen_breaks(const string&) { return {}; }
		virtual std::vector<string> grapheme_clusters(const string& text);
		// Optional UAX #9 ordering for already line-broken inline text fragments.
		// Returned values index [fragments] in visual left-to-right order.
		virtual std::vector<std::size_t> bidi_visual_order(
			const std::vector<string>& fragments, css_direction) {
			std::vector<std::size_t> order(fragments.size());
			for (std::size_t i = 0; i < order.size(); ++i) order[i] = i;
			return order;
		}
		// Paragraph-aware UAX #9 path. The opaque handle preserves embedding
		// levels across soft line breaks; ranges are UTF-8 offsets in that source.
		virtual uint_ptr prepare_bidi_paragraph(const string&, css_direction) { return 0; }
		virtual std::vector<std::size_t> bidi_visual_order(
			uint_ptr, const std::vector<std::pair<std::uint32_t, std::uint32_t>>& ranges,
			std::uint32_t, std::uint32_t) {
			std::vector<std::size_t> order(ranges.size());
			for (std::size_t i = 0; i < order.size(); ++i) order[i] = i;
			return order;
		}
		// Resolve HTML dir=auto / unicode-bidi:plaintext using UAX #9 P2/P3.
		virtual css_direction resolve_text_direction(const string&, css_direction fallback)
		{ return fallback == direction_rtl ? direction_rtl : direction_ltr; }
		// BookCore: raw SVG subtree from the original parser input. A returned
		// replaced element owns its subtree; do not flatten SVG text into HTML.
		virtual element::ptr create_svg(const string&, const string_map&, const std::shared_ptr<document>&) { return nullptr; }
		virtual void				set_clip(const litehtml::position& pos, const litehtml::border_radiuses& bdr_radius) = 0;
		// BookCore extension: retain the outer contour until the host-neutral
		// painter normalizes its radii, then derives the padding-edge curve.
		virtual void set_overflow_clip(const position& inner, const position& outer,
			const border_radiuses& outer_radius) {
			margins inset;
			inset.left = inner.x - outer.x;
			inset.top = inner.y - outer.y;
			inset.right = outer.right() - inner.right();
			inset.bottom = outer.bottom() - inner.bottom();
			auto radius = outer_radius;
			radius -= inset;
			set_clip(inner, radius);
		}
		virtual void				del_clip() = 0;
		virtual void				get_viewport(litehtml::position& viewport) const = 0;
		virtual litehtml::element::ptr	create_element( const char* tag_name,
														const litehtml::string_map& attributes,
														const std::shared_ptr<litehtml::document>& doc) = 0;

		virtual void				get_media_features(litehtml::media_features& media) const = 0;
		virtual void				get_language(litehtml::string& language, litehtml::string& culture) const = 0;
		virtual string normalize_language(const string& language) const { return language; }
		virtual const string& text_language() const;
		virtual void set_text_language(const string&) {}
		virtual litehtml::string	resolve_color(const litehtml::string& /*color*/) const { return litehtml::string(); }
		virtual void				split_text(const char* text, const std::function<void(const char*)>& on_word, const std::function<void(const char*)>& on_space);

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
