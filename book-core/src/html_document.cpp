#include "book/core/html_document.h"
#if BOOKCORE_BUILD_TEXT && BOOKCORE_BUILD_BIDI
#include "book/core/reader.h"
#endif
#include "html_fonts.h"
#include "html_scene_limits.h"
#include "html_fragmentation.h"
#include "html_flow_input.h"
#include "html_fixed_input.h"
#include "html_page_markers.h"
#include "html_reading_input.h"
#include "html_text.h"
#include "hyphenation.h"
#include "html_paint.h"
#include "html_gradient.h"
#include "book/core/svg.h"
#include "book/core/bidi_engine.h"
#include <litehtml.h>
#include <litehtml/el_text.h>
#include <litehtml/render_image.h>
#include <litehtml/render_fraction.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <functional>
#include <iterator>
#include <map>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

namespace bookcore::html {
namespace {
Box box(const litehtml::position& p) { return {p.x, p.y, p.width, p.height}; }

// EPUB package metadata is only a fallback. Keep the value deliberately small
// and predictable before it reaches ICU, HarfBuzz and the platform font
// matcher. Invalid/empty language tags mean unknown instead of silently
// inventing a locale.
std::string normalize_document_language(std::string value) {
    const auto begin = value.find_first_not_of(" \t\r\n\f");
    if (begin == std::string::npos) return "und";
    const auto end = value.find_last_not_of(" \t\r\n\f");
    value = value.substr(begin, end - begin + 1);
    if (value.size() > 128) return "und";
    // Bound each subtag and accept only ASCII letters in the primary tag.
    // A missing declaration inherits, but an explicitly malformed one resets.
    std::size_t length = 0;
    bool primary = true;
    for (auto& c : value) {
        if (c == '-' || c == '_') {
            if (length == 0 || (primary && length == 1 && value.front() != 'i' && value.front() != 'x'))
                return "und";
            c = '-';
            length = 0;
            primary = false;
            continue;
        }
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
        if (++length > 8 || (!(c >= 'a' && c <= 'z') && (primary || c < '0' || c > '9')))
            return "und";
    }
    if (length == 0 || (primary && length < 2)) return "und";
    return value;
}

bool attribute_has_token(const litehtml::element::ptr& element, const char* attribute,
                         const std::string& token) {
    const char* raw = element->get_attr(attribute);
    if (!raw) return false;
    std::string value = litehtml::lowcase(raw);
    std::size_t begin = 0;
    while (begin < value.size()) {
        while (begin < value.size() && std::isspace(static_cast<unsigned char>(value[begin]))) ++begin;
        auto end = begin;
        while (end < value.size() && !std::isspace(static_cast<unsigned char>(value[end]))) ++end;
        if (value.substr(begin, end - begin) == token) return true;
        begin = end;
    }
    return false;
}

std::optional<LayoutStage> authoritative_preview_defer_reason(
        const litehtml::element::ptr& element, float containing_width, float containing_height) {
    if (!element) return std::nullopt;
    const auto& css = element->css();
    // Non-generated boxes cannot affect this or any later viewport; author
    // stylesheets often contain feature demonstrations in hidden metadata.
    if (css.get_display() == litehtml::display_none) return std::nullopt;
    // Positioned descendants are resolved after normal-flow layout and can be
    // painted back into an earlier viewport. Multi-column placement likewise
    // redistributes children only after their natural flow has been measured.
    if (css.get_position() == litehtml::element_position_absolute ||
        css.get_position() == litehtml::element_position_fixed)
        return LayoutStage::PreviewDeferredPositioned;
    if (css.get_position() == litehtml::element_position_relative) {
        const auto& offsets = css.get_offsets();
        const bool top_moves_up = !offsets.top.is_predefined() &&
            offsets.top.calc_percent(containing_height) < 0;
        const bool bottom_moves_up = offsets.top.is_predefined() &&
            !offsets.bottom.is_predefined() && offsets.bottom.calc_percent(containing_height) > 0;
        if (top_moves_up || bottom_moves_up) return LayoutStage::PreviewDeferredPositioned;
    }
    // A descendant multi-column box finishes its own redistribution before it
    // returns to the body's normal-flow loop. Only a root/body multicolumn
    // context can still relocate the children used by the frontier callback.
    if ((element->is_root() || element->is_body()) && css.has_columns())
        return LayoutStage::PreviewDeferredColumns;

    const auto& margins = css.get_margins();
    if (margins.top.calc_percent(containing_width) < 0 ||
        margins.bottom.calc_percent(containing_width) < 0)
        return LayoutStage::PreviewDeferredNegativeMargins;

    // A root/body image or gradient is sized against the completed document
    // box, so painting it with a provisional height would change the viewport.
    if (element->is_root() || element->is_body()) {
        const auto& background = css.get_bg();
        if (std::any_of(background.m_image.begin(), background.m_image.end(),
                        [](const auto& image) { return !image.is_empty(); }))
            return LayoutStage::PreviewDeferredRootBackground;
    }

    for (const auto& child : element->children())
        if (auto reason = authoritative_preview_defer_reason(
                child, containing_width, containing_height)) return reason;
    return std::nullopt;
}

using PendingFrontier = std::vector<std::pair<std::shared_ptr<litehtml::render_item>, litehtml::position>>;
std::optional<PendingFrontier> nested_frontier_positions(
        const std::shared_ptr<litehtml::render_item>& owner, float bottom) {
    PendingFrontier result;
    bool has_body = false;
    for (auto item = owner; item; item = item->parent()) {
        litehtml::position position;
        if (!item->pending_normal_flow_position(position)) return std::nullopt;
        position.height = std::max(0.f, bottom);
        bottom += position.y;
        has_body |= item->src_el()->is_body();
        result.emplace_back(item, position);
    }
    return has_body ? std::optional<PendingFrontier>(std::move(result)) : std::nullopt;
}

struct InlineFootnotes {
    std::unordered_set<std::string> author_ids;
    std::size_t next = 0;
    explicit InlineFootnotes(const litehtml::element::ptr& root) {
        std::function<void(const litehtml::element::ptr&)> visit = [&](const auto& element) {
            for (const auto* key : {"id", "name"})
                if (const auto* value = element->get_attr(key); value && *value) author_ids.insert(value);
            for (const auto& child : element->children()) visit(child);
        };
        visit(root);
    }
    std::string identifier() {
        std::string value;
        do { value = std::string(inline_footnote_id_prefix) + std::to_string(++next); }
        while (author_ids.contains(value));
        return value;
    }
};

std::string inline_footnote_text(const litehtml::element::ptr& element) {
    std::string text;
    std::function<void(const litehtml::element::ptr&)> visit = [&](const auto& current) {
        if (current->get_tagName() && litehtml::lowcase(current->get_tagName()) == "img") {
            if (const auto* alt = current->get_attr("alt"); alt && *alt) {
                const std::string_view value(alt);
                if (text.size() + value.size() + (text.empty() ? 0U : 2U) > 64U * 1024U) return;
                if (!text.empty()) text += "\n\n";
                text += value;
            }
        }
        for (const auto& child : current->children()) visit(child);
    };
    visit(element);
    if (text.find_first_not_of(" \t\r\n\f") == std::string::npos) text.clear();
    return text;
}

void collect_element_interactions(const litehtml::element::ptr& element, Scene& scene,
                                  std::unordered_set<std::string>& seen,
                                  InlineFootnotes& inline_notes,
                                  detail::PrintPageMarkers<std::size_t>& page_markers,
                                  litehtml::position::vector& inline_scratch,
								  std::vector<std::shared_ptr<litehtml::render_item>>& link_renderers,
								  std::vector<std::shared_ptr<litehtml::render_item>>& media_renderers,
								  std::size_t& media_source_count) {
    if (!element) return;
    const auto tag_name = element->get_tagName()
		? litehtml::lowcase(element->get_tagName()) : std::string{};
    if (!page_markers.pending.empty()) {
        if (const auto* text = dynamic_cast<const litehtml::el_text*>(element.get())) {
            page_markers.attach(*text);
        } else if (tag_name == "img" || tag_name == "svg" || tag_name == "math" ||
                   tag_name == "aside" || tag_name == "table" || tag_name == "figure") {
            page_markers.pending.clear();
        }
    }
    const bool is_anchor = tag_name == "a";
	const bool is_media = tag_name == "audio" || tag_name == "video";
    const bool is_footnote = attribute_has_token(element, "epub:type", "footnote") ||
        attribute_has_token(element, "epub:type", "endnote") ||
        attribute_has_token(element, "role", "doc-footnote") ||
        attribute_has_token(element, "role", "doc-endnote") ||
        attribute_has_token(element, "class", "footnote") ||
        attribute_has_token(element, "class", "endnote") ||
        attribute_has_token(element, "class", "duokan-footnote-item");
    const char* raw = element->get_attr("id");
    if ((!raw || !*raw) && is_anchor) {
        raw = element->get_attr("name");
    }
    if (raw && *raw && std::char_traits<char>::length(raw) <= 64U * 1024U) {
        std::string id(raw);
        if (seen.insert(id).second) {
            bool placed = false;
            float left = 0, top = 0, right = 0, bottom = 0;
            const auto include_position = [&](const litehtml::position& position) {
                const float current_left = position.x;
                const float current_top = position.y;
                const float current_right = position.x + std::max(0.0F, position.width);
                const float current_bottom = position.y + std::max(0.0F, position.height);
                if (!placed) {
                    left = current_left; top = current_top;
                    right = current_right; bottom = current_bottom;
                    placed = true;
                } else {
                    left = std::min(left, current_left); top = std::min(top, current_top);
                    right = std::max(right, current_right); bottom = std::max(bottom, current_bottom);
                }
            };
            element->run_on_renderers([&](const std::shared_ptr<litehtml::render_item>& renderer) {
                if(renderer->css().get_display() == litehtml::display_inline) {
                    // Inline m_pos is not a text rectangle. Use the already
                    // laid-out fragments and ancestor transforms; do not add
                    // phantom text or replace block/cell content-box anchors.
                    // Request-local scratch retains capacity across anchors;
                    // collecting a chapter must not allocate once per span.
                    inline_scratch.clear();
                    renderer->get_rendering_boxes(inline_scratch);
                    if(renderer->css().get_position() == litehtml::element_position_relative)
                        for(auto& fragment : inline_scratch) {
                            fragment.x += renderer->pos().x;
                            fragment.y += renderer->pos().y;
                        }
                    for(const auto& fragment : inline_scratch) include_position(fragment);
                    // Genuinely empty legacy named anchors remain targets.
                    if(inline_scratch.empty()) include_position(renderer->get_placement());
                } else {
                    include_position(renderer->get_placement());
                }
                return true;
            });
            // display:none has no layout position and therefore is not a scroll target.
            if (placed) {
                if (tag_name == "span" && (attribute_has_token(element, "epub:type", "pagebreak") ||
                        attribute_has_token(element, "role", "doc-pagebreak")))
                    page_markers.pending.push_back(scene.anchors.size());
                std::string footnote_text;
                if (is_footnote) {
                    element->get_text(footnote_text);
                    if (footnote_text.size() > 64U * 1024U)
                        footnote_text.resize(64U * 1024U);
                }
                scene.anchors.push_back({std::move(id),
                    {left, top, right - left, bottom - top}, is_footnote,
                    std::move(footnote_text)});
            }
        }
    }
    if (is_anchor) {
        const char* href = element->get_attr("href");
        std::string generated_href, generated_id, inline_text;
        if ((!href || !*href) && attribute_has_token(element, "class", "duokan-footnote")) {
            inline_text = inline_footnote_text(element);
            if (!inline_text.empty()) {
                generated_id = inline_notes.identifier();
                generated_href = "#" + generated_id;
                href = generated_href.c_str();
            }
        }
        if (href && *href && std::char_traits<char>::length(href) <= 64U * 1024U) {
            const bool is_noteref = attribute_has_token(element, "epub:type", "noteref") ||
                attribute_has_token(element, "role", "doc-noteref") ||
                attribute_has_token(element, "class", "noteref") ||
                attribute_has_token(element, "class", "footnote-ref") ||
                attribute_has_token(element, "class", "duokan-footnote");
            struct LinkFragment {
				Box bounds;
				std::shared_ptr<litehtml::render_item> renderer;
			};
			std::vector<LinkFragment> fragments;
            std::function<void(const litehtml::element::ptr&)> collect_fragments =
                [&](const litehtml::element::ptr& current) {
                    current->run_on_renderers([&](const std::shared_ptr<litehtml::render_item>& renderer) {
                        const auto position = renderer->get_placement();
                        if (position.width > 0 && position.height > 0) {
                            const auto candidate = box(position);
                            const bool duplicate = std::any_of(fragments.begin(), fragments.end(),
                                [&](const LinkFragment& value) {
                                    return value.bounds.x == candidate.x &&
										value.bounds.y == candidate.y &&
										value.bounds.width == candidate.width &&
										value.bounds.height == candidate.height;
                                });
                            if (!duplicate) fragments.push_back({candidate, renderer});
                        }
                        return fragments.size() < 1024;
                    });
                    if (fragments.size() >= 1024) return;
                    for (const auto& child : current->children()) collect_fragments(child);
                };
            collect_fragments(element);
            for (const auto& fragment : fragments) {
                scene.links.push_back({href, fragment.bounds, is_noteref});
				link_renderers.push_back(fragment.renderer);
			}
            if (!generated_id.empty() && !fragments.empty()) {
                // The icon is the source position. The text is already decoded
                // by the HTML parser and survives ordinary scene serialization.
                seen.insert(generated_id);
                scene.anchors.push_back({generated_id, fragments.front().bounds, true, std::move(inline_text)});
            }
        }
    }
	if (is_media) {
		std::vector<MediaSource> sources;
		const auto append_source = [&](const char* source, const char* type) {
			if (!source || !*source) return;
			if (std::char_traits<char>::length(source) > 64U * 1024U ||
				(type && std::char_traits<char>::length(type) > 4096U)) return;
			if (sources.size() >= 32)
				throw std::runtime_error("HTML media source candidate count exceeds budget");
			sources.push_back({source, type ? type : ""});
		};
		const char* raw_source = element->get_attr("src");
		if (raw_source && *raw_source) {
			append_source(raw_source, element->get_attr("type"));
		} else {
			for (const auto& child : element->children()) {
				if (!child->get_tagName() || litehtml::lowcase(child->get_tagName()) != "source")
					continue;
				append_source(child->get_attr("src"), child->get_attr("type"));
			}
		}
		if (!sources.empty()) {
			MediaRegion value;
			value.source = sources.front().source;
			value.media_type = sources.front().media_type;
			value.kind = tag_name == "video" ? MediaKind::Video : MediaKind::Audio;
			value.controls = element->get_attr("controls") != nullptr;
			value.autoplay = element->get_attr("autoplay") != nullptr;
			value.loop = element->get_attr("loop") != nullptr;
			value.muted = element->get_attr("muted") != nullptr;
			value.alternative_sources.assign(sources.begin() + 1, sources.end());
			element->run_on_renderers([&](const std::shared_ptr<litehtml::render_item>& renderer) {
				const auto position = renderer->get_placement();
				if (position.width > 0 && position.height > 0) {
					if (media_source_count + sources.size() > 16384)
						throw std::runtime_error("HTML media source count exceeds budget");
					auto region = value;
					region.bounds = box(position);
					scene.media_regions.push_back(std::move(region));
					media_renderers.push_back(renderer);
					media_source_count += sources.size();
				}
				return scene.media_regions.size() < 4096;
			});
		}
	}
    if (seen.size() > 65536)
        throw std::runtime_error("HTML element anchor count exceeds budget");
    if (scene.links.size() > 131072) {
        throw std::runtime_error("HTML link region count exceeds budget");
	}
	if (scene.media_regions.size() > 4096) {
		throw std::runtime_error("HTML media region count exceeds budget");
	}
    for (const auto& child : element->children())
		collect_element_interactions(
			child, scene, seen, inline_notes, page_markers, inline_scratch, link_renderers, media_renderers,
			media_source_count);
}

// A fixed page has no independently pannable subviews. Resolve interaction
// rectangles against the same initial viewports as the display list. Cache
// ancestor placement once per clipping renderer, not once per word.
struct FixedClips {
    std::unordered_map<litehtml::uint_ptr, litehtml::position> boxes;
    std::vector<bool> added;

    template<class Region>
    void apply(std::vector<Region>& regions,
               const std::vector<std::shared_ptr<litehtml::render_item>>& renderers,
               float width, float height) {
        if (regions.size() != renderers.size())
            throw std::logic_error("HTML interaction renderer association mismatch");
        for (std::size_t i = 0; i < regions.size(); ++i) {
            auto& b = regions[i].bounds;
            litehtml::position pos(b.x, b.y, b.width, b.height);
            pos = pos.intersect({0, 0, width, height});
            for (auto item = renderers[i]; item && !pos.empty(); item = item->parent()) {
                if (!item->is_visible()) {
                    pos.clear();
                    break;
                }
                // Overflow clips descendants, not the element's own hit box.
                if (item == renderers[i]) continue;
                const auto key = reinterpret_cast<litehtml::uint_ptr>(item.get());
                auto found = boxes.find(key);
                if (found == boxes.end()) {
                    // Table grids paint cells directly. Their viewport, if any,
                    // was recorded in begin_horizontal_scroll_region.
                    const auto display = item->css().get_display();
                    if (item->css().get_overflow() == litehtml::overflow_visible ||
                        display == litehtml::display_inline || display == litehtml::display_table ||
                        display == litehtml::display_inline_table || display == litehtml::display_table_row ||
                        display == litehtml::display_table_row_group || display == litehtml::display_table_header_group ||
                        display == litehtml::display_table_footer_group) continue;
                    auto padding = item->get_placement();
                    padding += item->get_paddings();
                    found = boxes.emplace(key, padding).first;
                }
                pos = pos.intersect(found->second);
            }
            b = box(pos);
        }
        std::erase_if(regions, [](const auto& r) { return r.bounds.width <= 0 || r.bounds.height <= 0; });
    }
};

template<class Region>
void assign_interaction_scroll_regions(std::vector<Region>& regions,
	const std::vector<std::shared_ptr<litehtml::render_item>>& renderers,
	const std::unordered_map<litehtml::uint_ptr, std::uint32_t>& region_ids) {
	// Horizontal regions are registered while the completed display list is
	// painted. Retain each link fragment's source renderer until that point and
	// walk its real ancestor chain to the nearest registered scroll container. This is
	// exact for nested/overlapping content and O(links * DOM depth), rather than
	// comparing every link rectangle with every region.
	if (regions.size() != renderers.size())
		throw std::logic_error("HTML interaction renderer association mismatch");
	for (std::size_t index = 0; index < regions.size(); ++index) {
		auto& region = regions[index];
		region.scroll_region = 0;
		for (auto renderer = renderers[index]; renderer; renderer = renderer->parent()) {
			const auto found = region_ids.find(
				reinterpret_cast<litehtml::uint_ptr>(renderer.get()));
			if (found != region_ids.end()) {
				region.scroll_region = found->second;
				break;
			}
		}
	}
}

litehtml::position tile_window(const litehtml::background_layer& layer) {
    return layer.paint_window ? layer.clip_box.intersect(*layer.paint_window) : layer.clip_box;
}
std::uint32_t color(litehtml::web_color c) {
    return (std::uint32_t(c.alpha) << 24) | (std::uint32_t(c.red) << 16) |
           (std::uint32_t(c.green) << 8) | c.blue;
}
std::optional<std::string> emphasis_mark(std::string style) {
    litehtml::trim(style);
    if (style.empty() || style == "none") return std::nullopt;
    if (style.size() >= 2 && ((style.front() == '\'' && style.back() == '\'') ||
                             (style.front() == '"' && style.back() == '"'))) {
        style = style.substr(1, style.size() - 2);
        if (style.empty() || style.size() > 64) return std::nullopt;
        return style;
    }
    const bool open = style.find("open") != std::string::npos;
    const bool filled = style.find("filled") != std::string::npos;
    const auto shape = [&](const char* name) { return style.find(name) != std::string::npos; };
    if (!open && !filled && !shape("dot") && !shape("circle") &&
        !shape("double-circle") && !shape("triangle") && !shape("sesame"))
        return std::nullopt;
    if (shape("double-circle")) return open ? "\u25CE" : "\u25C9";
    if (shape("circle"))        return open ? "\u25CB" : "\u25CF";
    if (shape("triangle"))      return open ? "\u25B3" : "\u25B2";
    if (shape("sesame"))        return open ? "\uFE46" : "\uFE45";
    return open ? "\u25E6" : "\u2022"; // Dot is the horizontal default.
}
class SvgElement final : public litehtml::html_tag {
    std::string key;
    bookcore::svg::Size intrinsic;
    std::function<void(Box)> paint_svg;
public:
    SvgElement(const litehtml::document::ptr& doc, std::string id, bookcore::svg::Size size,
               std::function<void(Box)> draw)
        : html_tag(doc), key(std::move(id)), intrinsic(size), paint_svg(std::move(draw)) {
        m_css.set_display(litehtml::display_inline_block);
    }
    const std::string& svg_key() const { return key; }
    bookcore::svg::Size svg_size() const { return intrinsic; }
    bool is_replaced() const override { return true; }
    void parse_attributes() override {
        if (auto w = get_attr("width")) map_to_dimension_property(litehtml::_width_, w);
        if (auto h = get_attr("height")) map_to_dimension_property(litehtml::_height_, h);
    }
    void get_content_size(litehtml::size& out, litehtml::pixel_t) override {
        out.width = intrinsic.width; out.height = intrinsic.height;
    }
    std::shared_ptr<litehtml::render_item> create_render_item(const std::shared_ptr<litehtml::render_item>& parent) override {
        auto item = std::make_shared<litehtml::render_item_image>(shared_from_this());
        item->parent(parent); return item;
    }
    void draw(litehtml::uint_ptr hdc, litehtml::pixel_t x, litehtml::pixel_t y, const litehtml::position* clip,
              const std::shared_ptr<litehtml::render_item>& item) override {
        html_tag::draw(hdc, x, y, clip, item);
        auto p = item->pos(); p.x += x; p.y += y;
        if (p.width > 0 && p.height > 0 && p.does_intersect(clip)) paint_svg(box(p));
    }
};
// Some EPUBs include a Duokan placeholder and a standard player as
// adjacent siblings. Match the authored pair before creating boxes so the
// placeholder leaves neither a hit target nor a blank line.
bool has_adjacent_standard_audio(const litehtml::element::ptr& legacy) {
    if (legacy->get_attr("controls") || !legacy->get_attr("placeholder") ||
        !attribute_has_token(legacy, "class", "duokan-audio") ||
        legacy->get_attr("autoplay") || legacy->get_attr("loop") ||
        legacy->get_attr("muted")) return false;

    const auto single_source = [](const litehtml::element::ptr& audio) -> std::string_view {
        if (const auto* src = audio->get_attr("src"); src && *src) return src;
        std::string_view result;
        for (const auto& child : audio->children()) {
            if (child->tag() != litehtml::_id("source")) continue;
            const auto* src = child->get_attr("src");
            if (!src || !*src) continue;
            if (!result.empty()) return {};
            result = src;
        }
        return result;
    };
    const auto source = single_source(legacy);
    if (source.empty()) return false;
    const auto parent = legacy->parent();
    if (!parent) return false;
    const auto matches = [&](const litehtml::element::ptr& candidate) {
        return candidate && candidate->tag() == litehtml::_id("audio") &&
            candidate->get_attr("controls") &&
            candidate->css().get_display() != litehtml::display_none &&
            candidate->css().get_visibility() == litehtml::visibility_visible &&
            single_source(candidate) == source;
    };

    litehtml::element::ptr previous;
    bool found_legacy = false;
    for (const auto& sibling : parent->children()) {
        if (sibling->is_white_space() || sibling->is_comment()) continue;
        if (found_legacy) return matches(sibling);
        if (sibling == legacy) {
            if (matches(previous)) return true;
            found_legacy = true;
        } else {
            previous = sibling;
        }
    }
    return false;
}

class MediaElement final : public litehtml::html_tag {
    litehtml::size intrinsic;
    std::function<void(Box)> paint_media;
public:
    MediaElement(const litehtml::document::ptr& doc, litehtml::size size,
                 std::function<void(Box)> draw)
        : html_tag(doc), intrinsic(size), paint_media(std::move(draw)) {
        // Audio/video are inline-level replaced elements. An atomic inline
        // render item gives them image-like baseline and intrinsic sizing.
        m_css.set_display(litehtml::display_inline_block);
    }
    bool is_replaced() const override { return true; }
    void parse_attributes() override {
        if (auto w = get_attr("width")) map_to_dimension_property(litehtml::_width_, w);
        if (auto h = get_attr("height")) map_to_dimension_property(litehtml::_height_, h);
    }
    void get_content_size(litehtml::size& out, litehtml::pixel_t) override {
        out = intrinsic;
    }
    std::shared_ptr<litehtml::render_item> create_render_item(
        const std::shared_ptr<litehtml::render_item>& parent) override {
        if (css().get_display() == litehtml::display_none ||
            (tag() == litehtml::_id("audio") && has_adjacent_standard_audio(shared_from_this())))
            return nullptr;
        auto item = std::make_shared<litehtml::render_item_image>(shared_from_this());
        item->parent(parent);
        return item;
    }
    void draw(litehtml::uint_ptr hdc, litehtml::pixel_t x, litehtml::pixel_t y,
              const litehtml::position* clip,
              const std::shared_ptr<litehtml::render_item>& item) override {
        html_tag::draw(hdc, x, y, clip, item);
        auto p = item->pos(); p.x += x; p.y += y;
        if (p.width > 0 && p.height > 0 && p.does_intersect(clip)) paint_media(box(p));
    }
};
class Container final : public litehtml::document_container {
public:
    Platform& platform;
    Scene scene;
    std::string base;
    // Missing HTML lang/xml:lang means unknown, not Chinese. This matters for
    // Unicode line breaking, system-font locale selection and contextual CJK
    // punctuation spacing. Script-sensitive behavior can still be inferred
    // from the actual text without inventing document metadata.
    std::string document_language = "und";
    std::string active_language = document_language;
    float width, height;
    std::map<litehtml::uint_ptr, Font> fonts;
    // Every scene font, including auxiliary emphasis faces that are not
    // returned as litehtml font handles, must retain BookCore baseline metrics.
    std::map<std::uint32_t, Font> paint_fonts;
    std::map<std::string, litehtml::uint_ptr> shaping_fonts;
    std::map<litehtml::uint_ptr, litehtml::uint_ptr> text_font_aliases;
    std::map<litehtml::uint_ptr, float> word_spacing;
    std::map<litehtml::uint_ptr, float> letter_spacing;
	struct Decoration {
		int lines = 0;
		litehtml::text_decoration_style style = litehtml::text_decoration_style_solid;
		float thickness = 1;
		float font_size = 16;
		std::uint32_t color = 0;
		bool current_color = true;
		bool under = false;
		bool from_font = false;
		bool from_font_position = false;
		int skip_ink = litehtml::text_decoration_skip_ink_auto;
		float underline_offset = 0;
	};
	std::map<litehtml::uint_ptr, Decoration> decorations;
    using DecorationInkCache = std::map<std::tuple<float,float,float,int>,
        std::vector<std::pair<float,float>>>;
    std::vector<litehtml::text_decoration_fragment> text_decorations;
    struct Emphasis {
        std::string mark;
        Font font;
        std::uint32_t color = 0;
        bool under = false;
    };
    std::map<litehtml::uint_ptr, Emphasis> emphases;
    std::size_t emphasis_mark_count = 0;
    std::unordered_set<std::string> imported;
    std::unordered_set<std::string> warning_set;
    std::optional<FixedClips> fixed_clips;
	std::unordered_map<litehtml::uint_ptr, std::uint32_t> horizontal_region_ids;
	std::vector<std::uint32_t> horizontal_region_stack;
	std::vector<std::vector<std::uint32_t>> viewport_fixed_scopes;
	std::unordered_map<litehtml::uint_ptr, std::uint32_t> table_fragmentation_ids;
	std::uint32_t active_table_fragment_edge = 0;
	float active_table_fragment_edge_y = 0;
    unsigned font_face_count = 0;
    std::size_t gradient_stop_count = 0;
    std::size_t text_paint_start = 0;
    bool has_text_shadow = false;
    bool has_text_decoration = false;
    std::vector<std::size_t> opacity_layers;
    struct ActiveTextSource {
        std::uint32_t node = 0;
        std::uint32_t begin = 0;
        std::uint32_t end = 0;
        std::string shape_before;
        std::string shape_after;
        std::shared_ptr<const litehtml::string> shape_context;
        std::uint32_t shape_begin = 0;
        std::uint32_t shape_end = 0;
        std::string spacing_before;
        bool conditional_hyphen = false;
        bool replaces_soft_hyphen = false;
    } text_source;
    std::unordered_map<std::uint32_t, std::size_t> text_node_indexes;
    struct PreparedBidi {
        std::string source;
        bookcore::text::BidiAnalysis analysis;
    };
    std::vector<PreparedBidi> bidi_paragraphs;
    const LayoutStageCallback* stage_ready = nullptr;
    float preview_frontier = 0;
    float preview_frontier_limit = 0;
    bool compact_plain_text = false;
    std::function<void(const std::shared_ptr<litehtml::render_item>&,
                       const std::shared_ptr<litehtml::render_item>&,
                       float, float, float)> frontier_ready;
    Container(Platform& p, std::string b, float w, float h, std::string language,
              const LayoutStageCallback* stages = nullptr, float frontier = 0,
              float frontier_limit = 0, bool compact_text = false)
        : platform(p), base(std::move(b)),
          document_language(normalize_document_language(std::move(language))),
          width(w), height(h), stage_ready(stages), preview_frontier(frontier),
          preview_frontier_limit(std::max(frontier, frontier_limit)),
          compact_plain_text(compact_text) {
        platform.set_language(document_language);
    }
    bool cancellation_requested() const override {
        return platform.cancellation_requested();
    }
    void check_cancelled() const override { platform.check_cancelled(); }
    void report_layout_stage(const litehtml::string& name) override {
        if (!stage_ready || !*stage_ready) return;
        if (name == "html_parsed") (*stage_ready)(LayoutStage::HtmlParsed);
        else if (name == "dom_created") (*stage_ready)(LayoutStage::DomCreated);
        else if (name == "master_styles_applied") (*stage_ready)(LayoutStage::MasterStylesApplied);
        else if (name == "attributes_parsed") (*stage_ready)(LayoutStage::AttributesParsed);
        else if (name == "author_styles_parsed") (*stage_ready)(LayoutStage::AuthorStylesParsed);
        else if (name == "author_styles_applied") (*stage_ready)(LayoutStage::AuthorStylesApplied);
        else if (name == "reader_styles_applied") (*stage_ready)(LayoutStage::ReaderStylesApplied);
        else if (name == "computed_values_resolved") (*stage_ready)(LayoutStage::ComputedValuesResolved);
        else if (name == "first_letters_prepared") (*stage_ready)(LayoutStage::FirstLettersPrepared);
        else if (name == "styles_computed") (*stage_ready)(LayoutStage::StylesComputed);
        else if (name == "render_tree_created") (*stage_ready)(LayoutStage::RenderTreeCreated);
    }
    void report_normal_flow_frontier(
            const std::shared_ptr<litehtml::render_item>& body,
            const std::shared_ptr<litehtml::render_item>& completed,
            litehtml::pixel_t bottom, litehtml::pixel_t body_width) override {
        if (preview_frontier <= 0 || !frontier_ready) return;
        float document_bottom = bottom;
        if (!body->src_el()->is_body()) {
            const auto positions = nested_frontier_positions(body, bottom);
            if (!positions) return;
            for (const auto& entry : *positions) document_bottom += entry.second.y;
        }
        if (document_bottom < preview_frontier) return;
        // Usually publish one viewport first, then the complete requested
        // prefetch prefix. If one completed block jumps across both targets,
        // skip the redundant smaller publication.
        const float published_bottom = document_bottom >= preview_frontier_limit
            ? preview_frontier_limit : preview_frontier;
        if (stage_ready && *stage_ready) (*stage_ready)(LayoutStage::PreviewLayoutFrontier);
        if (frontier_ready)
            frontier_ready(body, completed, bottom, body_width, published_bottom);
        preview_frontier = published_bottom + .01f < preview_frontier_limit
            ? preview_frontier_limit : 0;
    }
    litehtml::position paint_box(const litehtml::position& p) const {
        // Align edges, not origin and size separately. Adjacent boxes then
        // share an edge, and borders/backgrounds/shadow knockouts agree.
        // Keep layout, text advances and shadow offsets in fractional CSS px.
        const double scale = platform.device_scale();
        const auto snap = [scale](double n) { return float(std::floor(n * scale + .5) / scale); };
        const auto left = snap(p.x), top = snap(p.y);
        return {left, top, snap(double(p.x) + p.width) - left, snap(double(p.y) + p.height) - top};
    }
    litehtml::background_layer paint_layer(const litehtml::background_layer& source) const {
        auto layer = source;
        layer.border_box = paint_box(source.border_box);
        layer.clip_box = paint_box(source.clip_box);
        return layer; // Image/gradient origin and tiling phase remain fractional.
    }
    void warn(const std::string& s) {
        if (warning_set.contains(s)) return;
        if (warning_set.size() >= 1023) {
            constexpr auto limit = "HTML warning count limit reached";
            if (warning_set.insert(limit).second) scene.warnings.push_back(limit);
            return;
        }
        warning_set.insert(s);
        scene.warnings.push_back(s);
    }
	void begin_horizontal_scroll_region(litehtml::uint_ptr key,
		const litehtml::position& viewport, litehtml::pixel_t content_width) override {
		if (!key || !(viewport.width > 0 && viewport.height > 0) ||
			!std::isfinite(viewport.x) || !std::isfinite(viewport.y) ||
			!std::isfinite(viewport.width) || !std::isfinite(viewport.height) ||
			!std::isfinite(content_width) || content_width <= viewport.width)
			throw std::invalid_argument("Invalid horizontal scroll region");
        if (fixed_clips) {
            // Keep one coordinate space for painting and text selection.
            // Ordinary overflow already emits a padding clip, but wide
            // tables otherwise have only a host-managed scroll viewport.
            if (fixed_clips->boxes.emplace(key, viewport).second && fixed_clips->boxes.size() > 4096)
                throw std::length_error("Horizontal scroll region limit exceeded");
            const bool covered = !scene.commands.empty() &&
                (scene.commands.back().kind == CommandKind::Clip ||
                 scene.commands.back().kind == CommandKind::ClipPath) &&
                scene.commands.back().box == box(viewport);
            fixed_clips->added.push_back(!covered);
            if (!covered) emit(CommandKind::Clip, box(viewport));
            return;
        }
		auto found = horizontal_region_ids.find(key);
		std::uint32_t id = 0;
		if (found == horizontal_region_ids.end()) {
			if (scene.horizontal_scroll_regions.size() >= 4096)
				throw std::length_error("Horizontal scroll region limit exceeded");
			id = static_cast<std::uint32_t>(scene.horizontal_scroll_regions.size() + 1);
			horizontal_region_ids.emplace(key, id);
			scene.horizontal_scroll_regions.push_back({
				id,
				horizontal_region_stack.empty() ? 0 : horizontal_region_stack.back(),
				box(viewport),
				content_width,
			});
		} else id = found->second;
		horizontal_region_stack.push_back(id);
	}
	void end_horizontal_scroll_region() override {
        if (fixed_clips) {
            if (fixed_clips->added.empty()) throw std::logic_error("Unbalanced fixed viewport");
            if (fixed_clips->added.back()) del_clip();
            fixed_clips->added.pop_back();
            return;
        }
		if (horizontal_region_stack.empty())
			throw std::logic_error("Unbalanced horizontal scroll region");
		horizontal_region_stack.pop_back();
	}
	void begin_viewport_fixed() override {
		text_paint_boundary();
		viewport_fixed_scopes.push_back(std::move(horizontal_region_stack));
		horizontal_region_stack.clear();
	}
	void end_viewport_fixed() override {
		text_paint_boundary();
		if (viewport_fixed_scopes.empty() || !horizontal_region_stack.empty())
			throw std::logic_error("Unbalanced fixed-position paint scope");
		horizontal_region_stack = std::move(viewport_fixed_scopes.back());
		viewport_fixed_scopes.pop_back();
	}
	void register_table_fragmentation_context(
		litehtml::uint_ptr key, std::uint32_t id) {
		if (!key || !id || id > 4096 || !table_fragmentation_ids.emplace(key, id).second)
			throw std::logic_error("Invalid table fragmentation context registration");
	}
	void begin_table_fragment_edge(
		litehtml::uint_ptr key, litehtml::pixel_t y) override {
		if (active_table_fragment_edge || !std::isfinite(y))
			throw std::logic_error("Nested or invalid table fragment edge paint");
		const auto found = table_fragmentation_ids.find(key);
		if (found == table_fragmentation_ids.end()) return;
		active_table_fragment_edge = found->second;
		active_table_fragment_edge_y = y;
	}
	void end_table_fragment_edge() override {
		active_table_fragment_edge = 0;
		active_table_fragment_edge_y = 0;
	}
    void push(Command command) {
        platform.check_cancelled();
        if (scene.commands.size() >= 500000) throw std::runtime_error("HTML display list limit exceeded");
		command.viewport_fixed = command.viewport_fixed || !viewport_fixed_scopes.empty();
		if (!command.scroll_region && !horizontal_region_stack.empty())
			command.scroll_region = horizontal_region_stack.back();
		if (active_table_fragment_edge) {
			command.table_fragment_edge = active_table_fragment_edge;
			command.table_fragment_edge_y = active_table_fragment_edge_y;
		}
        scene.commands.push_back(std::move(command));
    }
	void coalesce_plain_text_commands() {
		// The decision is fixed from immutable source size before layout starts.
		// A staged first viewport and its completed scene must never disagree on
		// command boundaries merely because one currently has fewer commands.
		if (!compact_plain_text) return;
		// CJK line breaking may expose one independently shaped command per
		// grapheme even though an entire visual line has one paint state. Keep the
		// shaped glyphs and their DOM byte ranges authoritative, but collapse only
		// strictly equivalent LTR commands which can share one paint origin.
		// Paint barriers, style boundaries, bidi runs, incomplete ligature
		// projections and opening-punctuation offsets deliberately remain separate.
		const auto same_font = [](const GlyphFont& left, const GlyphFont& right) {
			if (left.source != right.source ||
				left.collection_index != right.collection_index ||
				left.weight != right.weight || left.italic != right.italic ||
				left.axes.size() != right.axes.size()) return false;
			for (std::size_t index = 0; index < left.axes.size(); ++index)
				if (left.axes[index].tag != right.axes[index].tag ||
					left.axes[index].value != right.axes[index].value) return false;
			return true;
		};
		const auto complete_source = [](const Command& command) {
			if (!command.shaped_text || command.shaped_text->runs.empty() ||
				command.source_begin >= command.source_end) return false;
			std::vector<std::pair<std::uint32_t, std::uint32_t>> ranges;
			for (const auto& run : command.shaped_text->runs) {
				if (run.right_to_left) return false;
				for (const auto& glyph : run.glyphs)
					if (glyph.source_begin < glyph.source_end)
						ranges.emplace_back(glyph.source_begin, glyph.source_end);
			}
			if (ranges.empty()) return false;
			std::sort(ranges.begin(), ranges.end());
			auto covered = command.source_begin;
			for (const auto& range : ranges) {
				if (range.first > covered) return false;
				covered = std::max(covered, range.second);
				if (covered >= command.source_end) return true;
			}
			return false;
		};
		const auto compatible = [&](const Command& left, const Command& right) {
			if (left.kind != CommandKind::Text || right.kind != CommandKind::Text ||
				!left.text_node || left.text_node != right.text_node ||
				left.source_end != right.source_begin ||
				left.font != right.font || left.color != right.color ||
				left.viewport_fixed != right.viewport_fixed ||
				left.scroll_region != right.scroll_region ||
				left.table_fragment_edge != right.table_fragment_edge ||
				left.table_fragment_edge_y != right.table_fragment_edge_y ||
				left.shadow_layer != right.shadow_layer ||
				left.text_paint_order != right.text_paint_order ||
				left.decoration_origin != right.decoration_origin ||
				left.text_offset_x != 0 || right.text_offset_x != 0 ||
				left.blur_radius != 0 || right.blur_radius != 0 ||
				!left.shaped_text || !right.shaped_text ||
				std::abs(left.shaped_text->font_size - right.shaped_text->font_size) >= .01f ||
				std::abs(left.box.y - right.box.y) >= .01f ||
				std::abs(left.box.height - right.box.height) >= .01f ||
				std::abs(left.text_baseline - right.text_baseline) >= .01f ||
				right.box.x < left.box.x - .01f || right.text_x < left.text_x - .01f ||
				std::abs((left.box.x - left.text_x) -
					(right.box.x - right.text_x)) >= .01f)
				return false;
			return complete_source(left) && complete_source(right);
		};
		const auto merge = [&](Command& target, const Command& incoming) {
			const float dx = incoming.text_x - target.text_x;
			const float dy = incoming.text_baseline - target.text_baseline;
			// Source-backed text commands own the anchored ShapedText copy made by
			// emit_source_text(). Once moved into `compact`, that object normally
			// has a single owner. Extend it in place so merging a CJK line does not
			// copy the complete accumulated glyph vector once for every grapheme.
			// Keep the copy fallback as an invariant-preserving guard if a future
			// paint path deliberately shares an anchored command.
			auto shaped = target.shaped_text.use_count() == 1
				? std::const_pointer_cast<ShapedText>(target.shaped_text)
				: std::make_shared<ShapedText>(*target.shaped_text);
			for (const auto& source_run : incoming.shaped_text->runs) {
				auto run = source_run;
				for (auto& glyph : run.glyphs) {
					glyph.x += dx;
					glyph.y += dy;
				}
				if (!shaped->runs.empty() &&
					shaped->runs.back().source_end == run.source_begin &&
					shaped->runs.back().right_to_left == run.right_to_left &&
					same_font(shaped->runs.back().font, run.font)) {
					auto& previous = shaped->runs.back();
					previous.source_end = run.source_end;
					previous.glyphs.insert(previous.glyphs.end(),
						std::make_move_iterator(run.glyphs.begin()),
						std::make_move_iterator(run.glyphs.end()));
				} else shaped->runs.push_back(std::move(run));
			}
			shaped->x_advance = std::max(shaped->x_advance,
				dx + incoming.shaped_text->x_advance);
			shaped->y_advance = std::max(shaped->y_advance,
				dy + incoming.shaped_text->y_advance);
			shaped->ascent = std::max(shaped->ascent, incoming.shaped_text->ascent);
			shaped->descent = std::max(shaped->descent, incoming.shaped_text->descent);
			shaped->em_ascent = std::max(shaped->em_ascent, incoming.shaped_text->em_ascent);
			shaped->em_descent = std::max(shaped->em_descent, incoming.shaped_text->em_descent);
			shaped->x_height = std::max(shaped->x_height, incoming.shaped_text->x_height);
			target.shaped_text = std::move(shaped);
			target.text += incoming.text;
			target.source_end = incoming.source_end;
			const float right = std::max(target.box.x + target.box.width,
				incoming.box.x + incoming.box.width);
			target.box.width = right - target.box.x;
		};

		std::vector<Command> compact;
		compact.reserve(scene.commands.size());
		for (auto& command : scene.commands) {
			if (!compact.empty() && compatible(compact.back(), command))
				merge(compact.back(), command);
			else compact.push_back(std::move(command));
		}
		scene.commands = std::move(compact);
	}
	void finalize_table_fragment_edges() {
		for (auto& table : scene.table_fragmentation_contexts) table.edges.clear();
		const auto eligible = [](const TableFragmentationContext& table, float y) {
			const auto near = [y](float value) { return std::abs(value - y) < .01f; };
			if (near(table.table_top) || near(table.table_bottom) ||
				(table.header_top != table.header_bottom &&
					(near(table.header_top) || near(table.header_bottom))) ||
				(table.footer_top != table.footer_bottom &&
					(near(table.footer_top) || near(table.footer_bottom)))) return true;
			return std::any_of(table.continuation_boundaries.begin(),
				table.continuation_boundaries.end(), near);
		};
		for (auto& command : scene.commands) {
			if (!command.table_fragment_edge) continue;
			if (command.table_fragment_edge > scene.table_fragmentation_contexts.size())
				throw std::logic_error("Table fragment edge refers to an unknown table");
			auto& table = scene.table_fragmentation_contexts[command.table_fragment_edge - 1];
			if (!eligible(table, command.table_fragment_edge_y) ||
				(command.kind != CommandKind::Fill && command.kind != CommandKind::FillPath &&
					command.kind != CommandKind::StrokePath) ||
				!(command.box.width > 0 && command.box.height > 0) ||
				!std::isfinite(command.box.x) || !std::isfinite(command.box.y) ||
				!std::isfinite(command.box.width) || !std::isfinite(command.box.height)) {
				command.table_fragment_edge = 0;
				command.table_fragment_edge_y = 0;
				continue;
			}
			auto found = std::find_if(table.edges.begin(), table.edges.end(), [&](const auto& edge) {
				return std::abs(edge.y - command.table_fragment_edge_y) < .01f;
			});
			if (found == table.edges.end()) {
				table.edges.push_back({command.table_fragment_edge_y, command.box});
				continue;
			}
			const float right = std::max(found->ink.x + found->ink.width,
				command.box.x + command.box.width);
			const float bottom = std::max(found->ink.y + found->ink.height,
				command.box.y + command.box.height);
			found->ink.x = std::min(found->ink.x, command.box.x);
			found->ink.y = std::min(found->ink.y, command.box.y);
			found->ink.width = right - found->ink.x;
			found->ink.height = bottom - found->ink.y;
		}
		for (auto& table : scene.table_fragmentation_contexts)
			std::sort(table.edges.begin(), table.edges.end(),
				[](const auto& left, const auto& right) { return left.y < right.y; });
	}
    void emit(CommandKind kind, Box p, std::uint32_t c = 0,
              std::uint32_t f = 0, std::string text = {}, bool viewport_fixed = false) {
        Command out{}; out.kind=kind; out.box=p; out.color=c; out.font=f; out.text=std::move(text);
        out.viewport_fixed = viewport_fixed;
        if ((kind == CommandKind::Text || kind == CommandKind::TextShadow) &&
            f != 0 && !out.text.empty()) {
            out.text_x = p.x;
            out.text_baseline = p.y + p.height - paint_fonts.at(f).descent;
            out.shaped_text = platform.shape(out.text, f, active_language);
        }
        push(std::move(out));
    }
    void emit_source_text(Box p, std::uint32_t c, std::uint32_t font,
                          std::string text, std::size_t painted_begin,
                          std::size_t painted_end, std::size_t painted_size,
                          litehtml::css_direction direction,
                          const litehtml::string* spacing_before = nullptr) {
        Command out{};
        out.kind = CommandKind::Text;
        out.box = p;
        out.color = c;
        out.font = font;
        out.text = std::move(text);
        out.text_x = p.x;
        out.text_baseline = p.y + p.height - paint_fonts.at(font).descent;
        // Opening punctuation stores its ink in the right half of a fullwidth
        // cell. Reducing only its advance makes that ink overlap the next cell.
        // Keep the allocated box intact and kern the blank leading half instead.
        // Use the logical spacing boundary that layout consumed, not the last
        // painted command: it may be on the preceding soft line or behind a
        // paint/clip boundary. Positioned run fragments supply their own
        // preceding cluster without rescanning the display list.
        // Only an already-trimmed one-grapheme cell is eligible; natural
        // paragraph/explicit line starts and proportional marks are unchanged.
        const auto& before = spacing_before ? *spacing_before : text_source.spacing_before;
        if (font != 0 && cjk_opening_spacing_boundary("\xE3\x80\x80", out.text) &&
            cjk_opening_spacing_boundary(before, out.text) &&
            bookcore::html::grapheme_clusters(out.text, active_language).size() == 1) {
            const auto natural = platform.measure_directional(
                out.text, font, direction == litehtml::direction_rtl);
            const auto em = platform.measure_directional(
                "\xE6\xB0\xB4", font, direction == litehtml::direction_rtl);
            const auto trimmed = collapse_cjk_opening_spacing(before, out.text, natural, em);
            if (trimmed < natural && p.width <= trimmed + std::max(0.f, tracking(font)) + .01f)
                out.text_offset_x = trimmed - natural;
        }
        const auto node = text_node_indexes.find(text_source.node);
        const bool valid_source = text_source.node != 0 && node != text_node_indexes.end() &&
            text_source.begin <= text_source.end &&
            text_source.end <= scene.text_nodes[node->second].text.size();
        const bool valid_paint = valid_source && painted_begin <= painted_end &&
            painted_end <= painted_size;
        const auto source_size = text_source.end - text_source.begin;
        const bool exact = valid_paint && !text_source.conditional_hyphen && source_size == painted_size;
        // A discretionary U+2010 has no source bytes when automatic. A visible
        // soft hyphen represents exactly its original two bytes. Preserve the
        // preceding clusters, even if painting splits this run for spacing.
        const std::size_t replaced = text_source.replaces_soft_hyphen ? 2 : 0;
        const bool hyphenated = valid_paint && text_source.conditional_hyphen &&
            source_size >= replaced && painted_size == source_size - replaced + 3;
        const auto source_offset = [&](std::size_t offset) {
            if (hyphenated && offset >= painted_size - 3)
                return offset >= painted_size ? text_source.end :
                    text_source.end - static_cast<std::uint32_t>(replaced);
            return text_source.begin + static_cast<std::uint32_t>(offset);
        };
        if (valid_source) {
            out.text_node = text_source.node;
            out.source_begin = exact || hyphenated ? source_offset(painted_begin) : text_source.begin;
            out.source_end = exact || hyphenated ? source_offset(painted_end) : text_source.end;
        }
        if (font != 0 && !out.text.empty()) {
            const bool complete_painted_source = valid_source && exact && painted_begin == 0 &&
                painted_end == painted_size && out.text.size() == painted_size;
            const auto shaped = complete_painted_source && text_source.shape_context
                ? platform.shape_contextual_range_directional(
                    *text_source.shape_context, text_source.shape_begin,
                    text_source.shape_end, font, active_language,
                    direction == litehtml::direction_rtl)
                : complete_painted_source
                ? platform.shape_contextual_directional(
                    out.text, font, active_language, text_source.shape_before,
                    text_source.shape_after, direction == litehtml::direction_rtl)
                : platform.shape_directional(
                    out.text, font, active_language, direction == litehtml::direction_rtl);
            if (shaped) {
                auto anchored = std::make_shared<ShapedText>(*shaped);
                for (auto& run : anchored->runs) {
                    if (exact || hyphenated) {
                        run.source_begin = source_offset(painted_begin + run.source_begin);
                        run.source_end = source_offset(painted_begin + run.source_end);
                        for (auto& glyph : run.glyphs) {
                            glyph.source_begin = source_offset(painted_begin + glyph.source_begin);
                            glyph.source_end = source_offset(painted_begin + glyph.source_end);
                        }
                    } else if (valid_source) {
                        run.source_begin = out.source_begin;
                        run.source_end = out.source_end;
                        for (auto& glyph : run.glyphs) {
                            glyph.source_begin = out.source_begin;
                            glyph.source_end = out.source_end;
                        }
                    }
                }
                out.shaped_text = std::move(anchored);
            }
        }
        push(std::move(out));
    }
    void register_text_node(std::uint32_t id, const litehtml::string& text,
                            std::uint32_t html_begin, std::uint32_t html_end) override {
        if (id == 0 || html_begin > html_end || text_node_indexes.contains(id))
            throw std::runtime_error("Invalid or duplicate DOM text node");
        if (scene.text_nodes.size() >= 1000000 || text.size() > 16U * 1024U * 1024U)
            throw std::runtime_error("DOM text node budget exceeded");
        text_node_indexes.emplace(id, scene.text_nodes.size());
        scene.text_nodes.push_back({id, text, html_begin, html_end});
    }
    void set_text_source(std::uint32_t node, std::uint32_t begin,
                         std::uint32_t end) override {
        const auto found = text_node_indexes.find(node);
        if (node == 0 || found == text_node_indexes.end() || begin > end ||
            end > scene.text_nodes[found->second].text.size()) {
            text_source = {};
            return;
        }
        text_source = {};
        text_source.node = node;
        text_source.begin = begin;
        text_source.end = end;
    }
    void set_conditional_hyphen(bool replaces_soft_hyphen) override {
        text_source.conditional_hyphen = true;
        text_source.replaces_soft_hyphen = replaces_soft_hyphen;
    }
    void set_text_context(const litehtml::string& before,
                          const litehtml::string& after) override {
        text_source.shape_context.reset();
        text_source.shape_begin = text_source.shape_end = 0;
        text_source.shape_before = before;
        text_source.shape_after = after;
    }
    void set_text_context_range(
        const std::shared_ptr<const litehtml::string>& context,
        std::uint32_t begin, std::uint32_t end) override {
        text_source.shape_before.clear();
        text_source.shape_after.clear();
        if (!context || begin > end || end > context->size()) {
            text_source.shape_context.reset();
            text_source.shape_begin = text_source.shape_end = 0;
            return;
        }
        text_source.shape_context = context;
        text_source.shape_begin = begin;
        text_source.shape_end = end;
    }
    void set_text_spacing_before(const litehtml::string& before) override {
        text_source.spacing_before = before;
    }
    void clear_text_source() override { text_source = {}; }
    void set_text_decorations(const std::vector<litehtml::text_decoration_fragment>& fragments) override {
        text_decorations = fragments;
    }
    litehtml::uint_ptr text_font(litehtml::uint_ptr font) const override {
        return font == 0 ? 0 : text_font_aliases.at(font);
    }
    std::vector<std::size_t> bidi_visual_order(
        const std::vector<litehtml::string>& fragments,
        litehtml::css_direction direction) override {
        std::vector<std::size_t> logical(fragments.size());
        for (std::size_t i = 0; i < logical.size(); ++i) logical[i] = i;
        if (fragments.size() < 2) return logical;

        std::string source;
        std::vector<std::vector<std::pair<std::uint32_t, std::uint32_t>>> visible_ranges;
        visible_ranges.reserve(fragments.size());
        for (const auto& fragment : fragments) {
            if (source.size() > UINT32_MAX - fragment.size()) return logical;
            const auto begin = static_cast<std::uint32_t>(source.size());
            source += fragment;
            const auto end = static_cast<std::uint32_t>(source.size());

            // CSS embedding/isolate controls belong to the analysis stream,
            // but have no visual box. Do not let a control-only bidi run choose
            // an atomic fragment's visual position ahead of its actual content.
            std::vector<std::pair<std::uint32_t, std::uint32_t>> visible;
            auto run_begin = begin;
            for (auto offset = begin; offset < end;) {
                const bool formatting_control = offset + 2 < end &&
                    static_cast<unsigned char>(source[offset]) == 0xE2 &&
                    ((static_cast<unsigned char>(source[offset + 1]) == 0x80 &&
                      static_cast<unsigned char>(source[offset + 2]) >= 0xAA &&
                      static_cast<unsigned char>(source[offset + 2]) <= 0xAE) ||
                     (static_cast<unsigned char>(source[offset + 1]) == 0x81 &&
                      static_cast<unsigned char>(source[offset + 2]) >= 0xA6 &&
                      static_cast<unsigned char>(source[offset + 2]) <= 0xA9));
                if (!formatting_control) { ++offset; continue; }
                if (run_begin < offset) visible.emplace_back(run_begin, offset);
                offset += 3;
                run_begin = offset;
            }
            if (run_begin < end) visible.emplace_back(run_begin, end);
            visible_ranges.emplace_back(std::move(visible));
        }
        if (source.empty()) return logical;

        try {
            const auto analysis = bookcore::text::BidiAnalysis::analyze(
                source, direction == litehtml::direction_rtl
                    ? bookcore::text::BaseDirection::RightToLeft
                    : bookcore::text::BaseDirection::LeftToRight);
            if (analysis.paragraphs().empty()) return logical;
            const auto line = analysis.line(0, 0, static_cast<std::uint32_t>(source.size()));
            std::vector<std::size_t> visual;
            visual.reserve(fragments.size());
            std::vector<bool> emitted(fragments.size());
            for (const auto& run : line.visual_runs) {
                auto emit = [&](std::size_t index) {
                    const bool intersects_visible = std::any_of(
                        visible_ranges[index].begin(), visible_ranges[index].end(),
                        [&](const auto& visible) {
                            return visible.second > run.source_begin && visible.first < run.source_end;
                        });
                    if (!emitted[index] && intersects_visible) {
                        emitted[index] = true;
                        visual.push_back(index);
                    }
                };
                if (run.right_to_left()) {
                    for (std::size_t i = fragments.size(); i > 0; --i) emit(i - 1);
                } else {
                    for (std::size_t i = 0; i < fragments.size(); ++i) emit(i);
                }
            }
            for (std::size_t i = 0; i < fragments.size(); ++i)
                if (!emitted[i]) visual.push_back(i);
            return visual.size() == fragments.size() ? visual : logical;
        } catch (const std::exception&) {
            warn("Bidirectional line analysis failed");
            return logical;
        }
    }
    litehtml::uint_ptr prepare_bidi_paragraph(
        const litehtml::string& source, litehtml::css_direction direction) override {
        if (source.empty()) return 0;
        try {
            bidi_paragraphs.push_back({source, bookcore::text::BidiAnalysis::analyze(
                source, direction == litehtml::direction_rtl
                    ? bookcore::text::BaseDirection::RightToLeft
                    : bookcore::text::BaseDirection::LeftToRight)});
            return static_cast<litehtml::uint_ptr>(bidi_paragraphs.size());
        } catch (const std::exception&) {
            warn("Bidirectional paragraph analysis failed");
            return 0;
        }
    }
    std::vector<std::size_t> bidi_visual_order(
        litehtml::uint_ptr handle,
        const std::vector<std::pair<std::uint32_t, std::uint32_t>>& ranges,
        std::uint32_t line_begin, std::uint32_t line_end) override {
        std::vector<std::size_t> logical(ranges.size());
        for (std::size_t i = 0; i < logical.size(); ++i) logical[i] = i;
        if (handle == 0 || handle > bidi_paragraphs.size() || ranges.size() < 2 ||
            line_begin >= line_end) return logical;
        const auto& prepared = bidi_paragraphs[handle - 1];
        if (line_end > prepared.source.size()) return logical;
        std::size_t paragraph_index = prepared.analysis.paragraphs().size();
        for (std::size_t i = 0; i < prepared.analysis.paragraphs().size(); ++i) {
            const auto& paragraph = prepared.analysis.paragraphs()[i];
            if (line_begin >= paragraph.source_begin && line_end <= paragraph.source_end) {
                paragraph_index = i;
                break;
            }
        }
        if (paragraph_index == prepared.analysis.paragraphs().size()) return logical;

        auto intersects_visible = [&](const auto& range, const auto& run) {
            auto offset = std::max(range.first, run.source_begin);
            const auto end = std::min(range.second, run.source_end);
            while (offset < end) {
                const bool control = offset + 2 < prepared.source.size() &&
                    static_cast<unsigned char>(prepared.source[offset]) == 0xE2 &&
                    ((static_cast<unsigned char>(prepared.source[offset + 1]) == 0x80 &&
                      static_cast<unsigned char>(prepared.source[offset + 2]) >= 0xAA &&
                      static_cast<unsigned char>(prepared.source[offset + 2]) <= 0xAE) ||
                     (static_cast<unsigned char>(prepared.source[offset + 1]) == 0x81 &&
                      static_cast<unsigned char>(prepared.source[offset + 2]) >= 0xA6 &&
                      static_cast<unsigned char>(prepared.source[offset + 2]) <= 0xA9));
                if (!control) return true;
                offset += 3;
            }
            return false;
        };
        try {
            const auto line = prepared.analysis.line(paragraph_index, line_begin, line_end);
            std::vector<std::size_t> visual;
            std::vector<bool> emitted(ranges.size(), false);
            for (const auto& run : line.visual_runs) {
                auto emit = [&](std::size_t index) {
                    if (!emitted[index] && intersects_visible(ranges[index], run)) {
                        emitted[index] = true;
                        visual.push_back(index);
                    }
                };
                if (run.right_to_left()) {
                    for (std::size_t i = ranges.size(); i > 0; --i) emit(i - 1);
                } else {
                    for (std::size_t i = 0; i < ranges.size(); ++i) emit(i);
                }
            }
            for (std::size_t i = 0; i < ranges.size(); ++i)
                if (!emitted[i]) visual.push_back(i);
            return visual.size() == ranges.size() ? visual : logical;
        } catch (const std::exception&) {
            warn("Bidirectional line analysis failed");
            return logical;
        }
    }
    litehtml::css_direction resolve_text_direction(
        const litehtml::string& source, litehtml::css_direction fallback) override {
        if (source.empty()) return fallback == litehtml::direction_rtl
            ? litehtml::direction_rtl : litehtml::direction_ltr;
        try {
            const auto analysis = bookcore::text::BidiAnalysis::analyze(source,
                fallback == litehtml::direction_rtl
                    ? bookcore::text::BaseDirection::AutoRightToLeft
                    : bookcore::text::BaseDirection::AutoLeftToRight);
            return !analysis.paragraphs().empty() && (analysis.paragraphs().front().base_level & 1U)
                ? litehtml::direction_rtl : litehtml::direction_ltr;
        } catch (const std::exception&) {
            warn("Automatic text direction analysis failed");
            return fallback == litehtml::direction_rtl
                ? litehtml::direction_rtl : litehtml::direction_ltr;
        }
    }
    Font create_platform_font(const std::vector<std::string>& families, float size,
                              int weight, bool italic, int decoration,
                              float letter_spacing,
                              const std::vector<FontFeature>& features,
                              bool oblique = false, float angle = 0,
                              std::uint8_t synthesis = synthesis_all) {
        auto font = platform.font_with_style(families, size, weight, italic, decoration,
                                  letter_spacing, features, oblique, angle, synthesis);
        if (font.id == 0) throw std::runtime_error("Platform returned an invalid font id");
        paint_fonts[font.id] = font;
        auto existing = std::find_if(scene.fonts.begin(), scene.fonts.end(),
            [&](const FontDefinition& value) { return value.id == font.id; });
        FontDefinition definition{font.id, families, size, weight, italic, decoration,
                                  letter_spacing, features, oblique, angle, synthesis};
        if (existing == scene.fonts.end()) {
            if (scene.fonts.size() >= 65536) throw std::runtime_error("HTML font count limit reached");
            scene.fonts.push_back(std::move(definition));
        }
        else if (existing->families != families || existing->size != size ||
                 existing->weight != weight || existing->italic != italic ||
                 existing->decoration != decoration ||
                 existing->letter_spacing != letter_spacing ||
                 existing->features != features || existing->oblique != oblique ||
                 existing->oblique_angle != angle || existing->synthesis != synthesis)
            throw std::runtime_error("Platform reused one font id for different definitions");
        return font;
    }
    std::string resolve(const char* url, const char* from) {
        return platform.resolve(url ? url : "", from && *from ? from : base);
    }
    litehtml::uint_ptr create_font(const litehtml::font_description& d,
                                   const litehtml::document* doc, litehtml::font_metrics* fm) override {
        // Text decorations are portable display-list geometry. Do not delegate
        // them to a platform font flag, which cannot express author color,
        // thickness, overline, double/dashed/dotted or wavy styles.
        const auto families = font_families(d.family);
        std::vector<FontFeature> features;
        features.reserve(d.features.size());
        for (const auto& feature : d.features)
            features.push_back({feature.tag, feature.value});
        const bool oblique = d.style == litehtml::font_style_oblique;
        // CSS Fonts permits legacy italic/oblique matching on a common scale;
        // its 11deg threshold is separate from the requested ink angle. Real
        // oblique descriptors/variable-slant family matching are a later layer.
        const bool italic_match = d.style == litehtml::font_style_italic ||
            (oblique && d.oblique_angle >= 11);
        Font f = create_platform_font(families, d.size, d.weight,
                                      italic_match, 0, d.letter_spacing, features,
                                      oblique, d.oblique_angle, static_cast<std::uint8_t>(d.synthesis));
        fonts[f.id] = f;
        word_spacing[f.id] = d.word_spacing;
        letter_spacing[f.id] = d.letter_spacing;
        if (auto mark = emphasis_mark(d.emphasis_style)) {
            // CSS Text Decoration draws emphasis marks with the element's font
            // settings scaled to 50%. Use that rule uniformly; glyph-specific
            // compensation belongs in a dedicated emphasis font, not layout.
            auto metric_font = create_platform_font(families, std::max(.01f, d.size / 2.f),
                                                    d.weight,
                                                    italic_match, 0, 0, {}, oblique, d.oblique_angle,
                                                    static_cast<std::uint8_t>(d.synthesis));
            emphases[f.id] = {*mark, metric_font, color(d.emphasis_color),
                (d.emphasis_position & litehtml::text_emphasis_position_under) != 0};
            fm->emphasis_height = metric_font.ascent + metric_font.descent;
            fm->emphasis_under = emphases[f.id].under;
            if (d.emphasis_position & (litehtml::text_emphasis_position_left |
                                       litehtml::text_emphasis_position_right))
                warn("Horizontal text-emphasis ignores vertical side preference");
        }
        fm->font_size = d.size;
        fm->ascent = f.ascent; fm->descent = f.descent;
        fm->height = f.ascent + f.descent; fm->x_height = f.x_height; fm->ch_width = f.zero_width;
        fm->draw_spaces = true;
        fm->sub_shift = d.size / 5; fm->super_shift = d.size / 3;
		if (d.decoration_line != litehtml::text_decoration_line_none) {
			auto length = d.decoration_thickness;
			const bool from_font = length.is_predefined() &&
				length.predef() == litehtml::text_decoration_thickness_from_font;
			float thickness = std::max(1.f / platform.device_scale(), d.size / 16.f);
			if (!length.is_predefined()) {
				doc->cvt_units(length, *fm, d.size);
				thickness = length.units() == litehtml::css_units_percentage ?
					length.calc_percent(d.size) : length.val();
				thickness = std::max(1.f / platform.device_scale(), thickness);
			}
			auto offset = d.underline_offset;
			float underline_offset = 0;
			if (!offset.is_predefined()) {
				if (offset.units() == litehtml::css_units_percentage)
					underline_offset = offset.calc_percent(d.size);
				else {
					doc->cvt_units(offset, *fm, d.size);
					underline_offset = offset.val();
				}
				if (!std::isfinite(underline_offset) || std::abs(underline_offset) > 100000) {
					warn("Text underline offset budget exceeded");
					underline_offset = 0;
				}
			}
			decorations[f.id] = {d.decoration_line, d.decoration_style, thickness, d.size,
				color(d.decoration_color), d.decoration_color.is_current_color,
				(d.underline_position & litehtml::text_underline_position_under) != 0,
				from_font,
				(d.underline_position & litehtml::text_underline_position_from_font) != 0,
				d.decoration_skip_ink,
				underline_offset};
		}
        // CSS font handles also identify paint effects, but those effects do
        // not change shaping. Share one text handle for identical family,
        // size/style/synthesis/features/tracking/word-spacing definitions.
        // Keep the original handle for decoration origins and emphasis marks.
        auto text_description = d;
        text_description.decoration_line = litehtml::text_decoration_line_none;
        text_description.decoration_thickness = litehtml::css_length::predef_value();
        text_description.decoration_style = litehtml::text_decoration_style_solid;
        text_description.decoration_color = litehtml::web_color::current_color;
        text_description.decoration_skip_ink = litehtml::text_decoration_skip_ink_auto;
        text_description.underline_position = litehtml::text_underline_position_auto;
        text_description.underline_offset = litehtml::css_length::predef_value();
        text_description.emphasis_style.clear();
        text_description.emphasis_color = litehtml::web_color::current_color;
        text_description.emphasis_position = litehtml::text_emphasis_position_over;
        const auto alias = shaping_fonts.emplace(text_description.hash(), f.id).first->second;
        text_font_aliases[f.id] = alias;
        return f.id;
    }
    void delete_font(litehtml::uint_ptr) override {}
    float tracking(litehtml::uint_ptr font) const {
        // litehtml may ask the line-end hook about anonymous atomic inline
        // fragments which do not own a font. Font handle 0 is that sentinel,
        // not a platform font, and therefore contributes no tracking.
        if (font == 0) return 0;
        const auto found = letter_spacing.find(font);
        if (found == letter_spacing.end())
            throw std::runtime_error("Missing letter-spacing for font handle " +
                                     std::to_string(font));
        return found->second;
    }
    std::pair<float,float> text_em(const litehtml::string& text, litehtml::uint_ptr font,
                                  const litehtml::font_metrics& fm) override {
        const auto metrics=platform.text_em(text,static_cast<std::uint32_t>(font));
        if(metrics[0]+metrics[1] <= 0) return {fm.ascent,fm.descent};
        return {metrics[0],metrics[1]};
    }
    std::pair<float,float> text_line_metrics(const litehtml::string& text,
                                             litehtml::uint_ptr font,
                                             const litehtml::font_metrics& fm) override {
        const auto metrics=platform.text_line_metrics(text,static_cast<std::uint32_t>(font));
        if(metrics[0]+metrics[1] <= 0) return {fm.ascent,fm.descent};
        return {metrics[0],metrics[1]};
    }
    litehtml::pixel_t text_width_impl(const char* text, litehtml::uint_ptr font,
                                      const litehtml::string& before,
                                      const litehtml::string& after,
                                      litehtml::css_direction direction,
                                      const litehtml::string* shared_context = nullptr,
                                      std::uint32_t shared_begin = 0,
                                      std::uint32_t shared_end = 0) {
        const bool rtl = direction == litehtml::direction_rtl;
        auto width = shared_context
            ? platform.measure_contextual_range_directional(
                *shared_context, shared_begin, shared_end,
                static_cast<std::uint32_t>(font), rtl)
            : before.empty() && after.empty()
            ? platform.measure_directional(text, static_cast<std::uint32_t>(font), rtl)
            : platform.measure_contextual_directional(
                text, static_cast<std::uint32_t>(font), before, after, rtl);
        const std::string run(text);
        const bool cjk_language=active_language.rfind("zh",0)==0 ||
            active_language.rfind("ja",0)==0 || active_language.rfind("ko",0)==0;
        if ((cjk_language || has_cjk_typographic_context(run)) && may_need_cjk_spacing(run)) {
            const auto clusters=bookcore::html::grapheme_clusters(run,active_language);
            const auto full_cjk=[](const std::string& value) {
                return value=="\xE2\x80\x98" || value=="\xE2\x80\x99" ||
                    value=="\xE2\x80\x9C" || value=="\xE2\x80\x9D" ||
                    value=="\xC2\xB7";
            };
            bool adjust=std::any_of(clusters.begin(),clusters.end(),full_cjk);
            for(std::size_t i=0;i+1<clusters.size() && !adjust;++i)
                adjust=cjk_closing_spacing_boundary(clusters[i],clusters[i+1],cjk_language) ||
                    cjk_opening_spacing_boundary(clusters[i],clusters[i+1]);
            if(adjust) {
                const auto em=platform.measure_directional(
                    "\xE6\xB0\xB4", static_cast<std::uint32_t>(font), rtl);
                auto advances=platform.measure_advances_directional(
                    run, clusters, static_cast<std::uint32_t>(font), rtl);
                if(advances.size()==clusters.size()) {
                    for(std::size_t i=0;i<advances.size();++i)
                        if(cjk_language && full_cjk(clusters[i])) advances[i]=em;
                    for(std::size_t i=0;i+1<advances.size();++i) {
                        advances[i]=collapse_cjk_closing_spacing(
                            clusters[i],clusters[i+1],advances[i],advances[i],em,cjk_language);
                        advances[i+1]=collapse_cjk_opening_spacing(
                            clusters[i],clusters[i+1],advances[i+1],em);
                    }
                    width=0;
                    for(const auto advance:advances) width+=advance;
                }
            }
        }
        const auto spacing = word_spacing.at(font);
        if (spacing != 0) width += spacing * word_separators(text).size();
        // CSS tracking belongs between typographic units. Retain one trailing
        // spacing quantum on every internal litehtml text fragment so adjacent
        // DOM/style/CJK fragments remain separated; text_line_end_trim removes
        // it only from the fragment that actually ends the visual line.
        if (!run.empty()) width += tracking(font);
        return width;
    }
    litehtml::pixel_t text_width(const char* text, litehtml::uint_ptr font,
                                 litehtml::css_direction direction) override {
        return text_width_impl(text, font, {}, {}, direction);
    }
    litehtml::pixel_t text_width_context(const char* text, litehtml::uint_ptr font,
                                         const litehtml::string& before,
                                         const litehtml::string& after,
                                         litehtml::pixel_t current_width,
                                         litehtml::pixel_t measured_isolated_width,
                                         litehtml::css_direction direction) override {
        // Internal grapheme splitting may already have applied contextual CJK
        // punctuation compression to current_width. Preserve that adjustment
        // and add only the delta introduced by cross-DOM shaping context.
        // Ordinary nodes just measured this exact isolated width in
        // el_text::ensure_layout_width. Reuse it instead of shaping the same
        // request twice. Generated grapheme fragments carry a pre-seeded
        // contextual width and pass -1, retaining the original fallback.
        const auto isolated = measured_isolated_width >= 0
            ? measured_isolated_width
            : text_width_impl(text, font, {}, {}, direction);
        const auto contextual = text_width_impl(text, font, before, after, direction);
        return std::max(litehtml::pixel_t(0), current_width + contextual - isolated);
    }
    litehtml::pixel_t text_width_context_range(
        const char* text, const std::shared_ptr<const litehtml::string>& context,
        std::uint32_t begin, std::uint32_t end, litehtml::uint_ptr font,
        litehtml::pixel_t current_width, litehtml::pixel_t measured_isolated_width,
        litehtml::css_direction direction) override {
        if (!context || begin > end || end > context->size() ||
            context->compare(begin, end - begin, text) != 0)
            return text_width_context(text, font, {}, {}, current_width,
                                      measured_isolated_width, direction);
        const auto isolated = measured_isolated_width >= 0
            ? measured_isolated_width
            : text_width_impl(text, font, {}, {}, direction);
        const auto contextual = text_width_impl(
            text, font, {}, {}, direction, context.get(), begin, end);
        return std::max(litehtml::pixel_t(0), current_width + contextual - isolated);
    }
    std::vector<litehtml::pixel_t> text_advances(const litehtml::string& text,
                                                 litehtml::uint_ptr font,
                                                 const std::vector<litehtml::string>& clusters,
                                                 litehtml::css_direction direction) override {
        const bool rtl = direction == litehtml::direction_rtl;
        auto values = platform.measure_advances_directional(
            text, clusters, static_cast<std::uint32_t>(font), rtl);
        if (values.size() != clusters.size())
            return document_container::text_advances(text, font, clusters, direction);
        const auto spacing = word_spacing.at(font);
        const bool cjk_language=active_language.rfind("zh",0)==0 ||
            active_language.rfind("ja",0)==0 || active_language.rfind("ko",0)==0;
        const bool cjk=cjk_language || has_cjk_typographic_context(text);
        bool needs_em = cjk_language && std::any_of(clusters.begin(), clusters.end(),
            [](const auto& cluster) {
                return cluster=="\xE2\x80\x98" || cluster=="\xE2\x80\x99" ||
                    cluster=="\xE2\x80\x9C" || cluster=="\xE2\x80\x9D" || cluster=="\xC2\xB7";
            });
        for (std::size_t i=0; cjk && !needs_em && i+1<clusters.size(); ++i)
            needs_em = cjk_closing_spacing_boundary(clusters[i],clusters[i+1],cjk_language) ||
                cjk_opening_spacing_boundary(clusters[i],clusters[i+1]);
        const auto em=needs_em?platform.measure_directional(
            "\xE6\xB0\xB4", static_cast<std::uint32_t>(font), rtl):0.f;
        for (std::size_t i = 0; i < values.size(); ++i) {
            if(cjk_language && (clusters[i]=="\xE2\x80\x98" || clusters[i]=="\xE2\x80\x99" ||
                clusters[i]=="\xE2\x80\x9C" || clusters[i]=="\xE2\x80\x9D" ||
                clusters[i]=="\xC2\xB7")) values[i]=em;
            values[i] += spacing * word_separators(clusters[i]).size();
            values[i] = std::max(0.f, values[i]);
        }
        if (!values.empty()) values.back() += tracking(font);
        if(needs_em) for(std::size_t i=0;i+1<values.size();++i) {
            values[i]=collapse_cjk_closing_spacing(
                clusters[i],clusters[i+1],values[i],values[i],em,cjk_language);
            values[i+1]=collapse_cjk_opening_spacing(
                clusters[i],clusters[i+1],values[i+1],em);
        }
        return values;
    }
    litehtml::pixel_t text_spacing_trim(const litehtml::string& before, litehtml::uint_ptr font,
                                        const litehtml::string& after,
                                        litehtml::pixel_t before_width) override {
        const bool cjk=active_language.rfind("zh",0)==0 || active_language.rfind("ja",0)==0 ||
            active_language.rfind("ko",0)==0 || has_cjk_typographic_context(before) ||
            has_cjk_typographic_context(after);
        const bool cjk_language=active_language.rfind("zh",0)==0 ||
            active_language.rfind("ja",0)==0 || active_language.rfind("ko",0)==0;
        if(!cjk || !cjk_closing_spacing_boundary(before,after,cjk_language)) return before_width;
        std::size_t start=before.empty()?0:before.size()-1;
        while(start>0 && (static_cast<unsigned char>(before[start])&0xc0)==0x80) --start;
        const auto tail=before.substr(start);
        const auto em=platform.measure("\xE6\xB0\xB4", static_cast<std::uint32_t>(font));
        const bool quote=tail=="\xE2\x80\x98" || tail=="\xE2\x80\x99" ||
            tail=="\xE2\x80\x9C" || tail=="\xE2\x80\x9D";
        const auto closing=cjk_language && quote ? em :
            platform.measure(tail,static_cast<std::uint32_t>(font));
        return collapse_cjk_closing_spacing(
            before, after, before_width, closing, em, cjk_language);
    }
    litehtml::pixel_t text_spacing_trim_start(const litehtml::string& before,
                                              const litehtml::string& after,
                                              litehtml::uint_ptr font,
                                              litehtml::pixel_t after_width) override {
        const bool cjk=active_language.rfind("zh",0)==0 || active_language.rfind("ja",0)==0 ||
            active_language.rfind("ko",0)==0 || has_cjk_typographic_context(before) ||
            has_cjk_typographic_context(after);
        if(!cjk || !cjk_opening_spacing_boundary(before,after)) return after_width;
        std::size_t end=1;
        const auto first=static_cast<unsigned char>(after[0]);
        if((first&0xe0)==0xc0) end=2; else if((first&0xf0)==0xe0) end=3;
        else if((first&0xf8)==0xf0) end=4;
        end=std::min(end,after.size());
        const auto opening_text=after.substr(0,end);
        const auto em=platform.measure("\xE6\xB0\xB4",static_cast<std::uint32_t>(font));
        const auto opening=platform.measure(opening_text,static_cast<std::uint32_t>(font));
        const auto adjusted=collapse_cjk_opening_spacing(before,after,opening,em);
        // A break-all fragment can already carry the contextual half-em
        // advance calculated for the original run. Do not subtract the full
        // natural glyph width from that pre-adjusted one-grapheme box again.
        if(after_width <= adjusted + .01f) return after_width;
        return after_width-opening+adjusted;
    }
    litehtml::pixel_t text_line_end_trim(const litehtml::string& text, litehtml::uint_ptr font,
                                         litehtml::pixel_t width) override {
        width = std::max(0.f, width - (text.empty() ? 0.f : tracking(font)));
        const bool cjk=active_language.rfind("zh",0)==0 || active_language.rfind("ja",0)==0 ||
            active_language.rfind("ko",0)==0 || has_cjk_typographic_context(text);
        if(!cjk || !cjk_line_end_spacing_boundary(text)) return width;
        std::size_t start=text.size()-1;
        while(start>0 && (static_cast<unsigned char>(text[start])&0xc0)==0x80) --start;
        const auto tail=text.substr(start);
        const auto em=platform.measure("\xE6\xB0\xB4",static_cast<std::uint32_t>(font));
        const bool cjk_language=active_language.rfind("zh",0)==0 ||
            active_language.rfind("ja",0)==0 || active_language.rfind("ko",0)==0;
        const bool quote=tail=="\xE2\x80\x99" || tail=="\xE2\x80\x9D";
        const auto closing=cjk_language && quote ? em :
            platform.measure(tail,static_cast<std::uint32_t>(font));
        // The line box applies this only when the natural width does not fit
        // and the halfwidth closing punctuation makes the soft line fit.
        return trim_cjk_line_end_spacing(text,width,closing,em);
    }
    void draw_text(litehtml::uint_ptr, const char* text, litehtml::uint_ptr font,
                   litehtml::web_color c, const litehtml::position& p,
                   litehtml::css_direction direction) override {
        const auto id = static_cast<std::uint32_t>(font);
        const bool rtl = direction == litehtml::direction_rtl;
        const auto spacing = word_spacing.at(font);
        if (spacing == 0 || word_separators(text).empty()) {
            const std::string run(text);
            const auto clusters=bookcore::html::grapheme_clusters(run,active_language);
            // A single grapheme has no internal glyph origin to reposition.
            // Its authoritative box and contextual shape are consumed below;
            // measuring two extra advance arrays here only repeats font
            // matching and shaping for CJK line-break fragments.
            if(clusters.size()>1) {
                auto natural=platform.measure_advances_directional(run, clusters, id, rtl);
                auto advances=text_advances(run,font,clusters,direction);
                if(natural.size()==clusters.size() && advances.size()==clusters.size()) {
                    // Consume the boundary used by layout. A preceding paint
                    // command can have a justification gap, a different font
                    // baseline box, a shadow or a clipping/stacking boundary.
                    // None of those change this element's reserved quote cell.
                    if (!text_source.spacing_before.empty()) {
                        const auto em=platform.measure("\xE6\xB0\xB4",id);
                        advances.front()=collapse_cjk_opening_spacing(
                            text_source.spacing_before,run,advances.front(),em);
                    }
                    float native_x=0, core_x=0;
                    bool positioned=false;
                    for(std::size_t i=1;i<clusters.size();++i) {
                        native_x+=natural[i-1]; core_x+=advances[i-1];
                        if(std::abs(native_x-core_x)>.01f) positioned=true;
                    }
                    if(positioned) {
                        float x=p.x;
                        std::size_t source_cursor=0;
                        for(std::size_t i=0;i<clusters.size();++i) {
                            // The element box is authoritative for any trailing
                            // contextual or soft-line-end trim. That changes the
                            // next element's origin, not earlier glyph origins.
                            const float advance=i+1==clusters.size() ?
                                std::max(0.f,p.x+p.width-x) : std::max(0.f,advances[i]);
                            const auto source_end=source_cursor+clusters[i].size();
                            emit_source_text({x,p.y,advance,p.height},color(c),id,clusters[i],
                                             source_cursor,source_end,run.size(),direction,
                                             i == 0 ? nullptr : &clusters[i - 1]);
                            source_cursor=source_end;
                            x+=advance;
                        }
                        return;
                    }
                }
            }
            emit_source_text(box(p), color(c), id, run, 0, run.size(), run.size(), direction);
            return;
        }
        // The layout already decided wrapping for this entire run (including
        // NBSP). Split only drawing commands at separators, not DOM or break
        // opportunities, so spacing changes both the advance and visible ink.
        const std::string run(text);
        const auto separators = word_separators(run);
        if (separators.empty()) {
            emit_source_text(box(p), color(c), id, run, 0, run.size(), run.size(), direction);
            return;
        }
        float x = p.x;
        auto draw_part = [&](std::size_t start, std::size_t end, float offset) {
            if (end <= start) return;
            const auto part = run.substr(start, end - start);
            const auto advance = platform.measure_directional(part, id, rtl);
            emit_source_text({x + offset, p.y, advance, p.height}, color(c), id, part,
                             start, end, run.size(), direction);
            x += advance;
        };
        std::size_t start = 0;
        for (const auto& separator : separators) {
            draw_part(start, separator.first, 0);
            draw_part(separator.first, separator.second, spacing / 2);
            x += spacing;
            start = separator.second;
        }
        draw_part(start, run.size(), 0);
    }
	void draw_text_decoration(litehtml::uint_ptr font, litehtml::web_color current,
	                          const litehtml::position& p, const char* raw,
	                          litehtml::css_direction direction,
                              const litehtml::css_shadow* shadow = nullptr,
                              std::uint16_t shadow_layer = 0,
                              DecorationInkCache* ink_cache = nullptr) {
		for (const auto& fragment : text_decorations)
            draw_decoration_fragment(fragment, font, current, p, raw, direction, shadow, shadow_layer, ink_cache);
    }
    void draw_decoration_fragment(const litehtml::text_decoration_fragment& fragment,
                              litehtml::uint_ptr font, litehtml::web_color current,
                              const litehtml::position& p, const char* raw,
                              litehtml::css_direction direction,
                              const litehtml::css_shadow* shadow, std::uint16_t shadow_layer,
                              DecorationInkCache* ink_cache) {
		const auto found = decorations.find(fragment.font);
		if (found == decorations.end() || p.width <= 0) return;
		auto decoration = found->second;
        decoration.skip_ink = fragment.skip_ink;
		const float glyph_baseline = p.y + p.height - fonts.at(font).descent;
		float thickness = decoration.thickness;
		std::array<float,2> font_metrics{};
		if (decoration.from_font || decoration.from_font_position) {
			font_metrics = platform.text_decoration_metrics(
				raw && *raw ? raw : " ", static_cast<std::uint32_t>(fragment.font), direction == litehtml::direction_rtl);
			if (decoration.from_font && std::isfinite(font_metrics[1]) && font_metrics[1] > 0)
				thickness = std::max(1.f / platform.device_scale(), font_metrics[1]);
		}
		const float baseline = p.y + fragment.baseline_offset;
		const auto ink = shadow
            ? color(shadow->color.is_current_color ? current : shadow->color)
            : decoration.current_color ? color(fragment.color) : decoration.color;
		if ((ink >> 24) == 0) return;
        const float dx = shadow ? shadow->x.val() : 0;
        const float dy = shadow ? shadow->y.val() : 0;
        const float blur = shadow ? shadow->blur.val() : 0;
        const float padding = shadow ? std::ceil(1.5f * blur + 2.f) : 0;
		const auto is_cjk_script = [](std::uint32_t tag) {
			return tag == 0x48616e69U || // Hani
				tag == 0x48697261U || // Hira
				tag == 0x4b616e61U || // Kana
				tag == 0x426f706fU || // Bopo
				tag == 0x48616e67U || // Hang
				tag == 0x48726b74U || // Hrkt
				tag == 0x4a70616eU || tag == 0x4b6f7265U || // Jpan, Kore
				tag == 0x48616e73U || tag == 0x48616e74U;   // Hans, Hant
		};
		auto excluded_ink = [&](float y, float half_height) {
			std::vector<std::pair<float,float>> intervals;
			if (decoration.skip_ink == litehtml::text_decoration_skip_ink_none ||
				!raw || !*raw) return intervals;
            const auto cache_key = std::make_tuple(y, half_height, thickness, decoration.skip_ink);
            if (ink_cache) {
                const auto cached = ink_cache->find(cache_key);
                if (cached != ink_cache->end()) return cached->second;
            }
			// CSS Text Decoration deliberately leaves the skip margin to the UA.
			// Tie it to the painted stroke instead of a particular font, screen
			// density, or reference browser: a one-stroke clearance keeps
			// antialiased glyph edges from visually touching the decoration while
			// the device-pixel floor prevents it disappearing on hairlines.
			const float side_gap = std::max(1.f / platform.device_scale(), thickness);
			const float lane_top = y - half_height;
			const float lane_bottom = y + half_height;
			const auto glyph_ink = text_source.shape_context
				? platform.text_decoration_ink_range(
					*text_source.shape_context, text_source.shape_begin,
					text_source.shape_end, static_cast<std::uint32_t>(font),
					active_language, direction == litehtml::direction_rtl,
					lane_top - glyph_baseline, lane_bottom - glyph_baseline)
				: platform.text_decoration_ink(
					raw, static_cast<std::uint32_t>(font), active_language,
					text_source.shape_before, text_source.shape_after,
					direction == litehtml::direction_rtl,
					lane_top - glyph_baseline, lane_bottom - glyph_baseline);
			for (const auto& glyph : glyph_ink) {
				if (decoration.skip_ink == litehtml::text_decoration_skip_ink_auto &&
					is_cjk_script(glyph.script_tag)) continue;
				const float left = std::max(p.x, p.x + glyph.left - side_gap);
				const float right = std::min(p.x + p.width,
				                             p.x + glyph.right + side_gap);
				if (right > left) intervals.emplace_back(left, right);
			}
			std::sort(intervals.begin(), intervals.end());
			std::vector<std::pair<float,float>> merged;
			for (const auto& interval : intervals) {
				if (merged.empty() || interval.first > merged.back().second)
					merged.push_back(interval);
				else
					merged.back().second = std::max(merged.back().second, interval.second);
			}
            if (ink_cache) ink_cache->emplace(cache_key, merged);
			return merged;
		};
		auto stroke = [&](float y, bool allow_skip_ink, TextPaintOrder order) {
			const float amplitude = decoration.style == litehtml::text_decoration_style_wavy ?
				std::max(.75f * thickness, decoration.font_size / 24.f) : 0.f;
			const auto excluded = allow_skip_ink
				? excluded_ink(y, amplitude + thickness / 2.f) : std::vector<std::pair<float,float>>{};
			auto path = [&](float left, float width) {
				std::vector<float> result;
				std::size_t wave_segments = 0;
				float step = std::max(.5f, amplitude);
				if (decoration.style == litehtml::text_decoration_style_wavy && width / step > 4096) {
					step = width / 4096;
					warn("Text decoration wave segment budget exceeded");
				}
				auto segment = [&](float segment_left, float segment_right) {
					if (segment_right <= segment_left) return;
					if (decoration.style != litehtml::text_decoration_style_wavy) {
						result.insert(result.end(), {0, segment_left, y, 1, segment_right, y});
						return;
					}
					// Cubic Hermite interpolation of a sine wave. Endpoints and
					// derivatives share one line-relative phase, including after
					// skip-ink gaps and across merged grapheme fragments. No browser
					// pixel constants or host-specific wave rasterization are used.
					const double frequency = 6.2831853071795864769 / (4 * step);
					const auto wave_y = [&](double x) {
						return y + std::sin((x - left) * frequency) * amplitude;
					};
					const auto slope = [&](double x) {
						return std::cos((x - left) * frequency) * amplitude * frequency;
					};
					result.insert(result.end(), {0, segment_left, float(wave_y(segment_left))});
					for (double x = segment_left; x < segment_right;) {
						if (wave_segments++ >= 4096) {
							warn("Text decoration wave segment budget exceeded");
							break;
						}
						const double next = std::min(double(segment_right),
							left + (std::floor((x - left) / step) + 1) * step);
						if (next <= x) break;
						const double third = (next - x) / 3;
						result.insert(result.end(), {2, float(x + third), float(wave_y(x) + third * slope(x)),
							float(next - third), float(wave_y(next) - third * slope(next)),
							float(next), float(wave_y(next))});
						x = next;
					}
				};
				float cursor = left;
				for (const auto& interval : excluded) {
					segment(cursor, std::max(cursor, interval.first));
					cursor = std::max(cursor, interval.second);
				}
				segment(cursor, left + width);
				return result;
			};
            auto painted_path = [&](float left, float width) {
                auto result = path(left, width);
                // Move every control point, retaining the unshifted skip-ink
                // intersections and wave phase for all shadow layers.
                if (shadow) for (std::size_t i = 0; i < result.size();) {
                    const auto verb = result[i++];
                    const auto points = verb == 2 ? 3 : verb == 3 ? 0 : 1;
                    for (int point = 0; point < points; ++point, i += 2) {
                        result[i] += dx;
                        result[i + 1] += dy;
                    }
                }
                return result;
            };
			Command command{};
			command.kind = shadow ? CommandKind::TextDecorationShadow : CommandKind::TextDecoration;
			command.color = ink;
			command.font = static_cast<std::uint32_t>(decoration.style) + 1; // internal merge key
			command.stroke_width = thickness;
            command.blur_radius = blur;
            command.shadow_layer = shadow_layer;
            command.text_paint_order = order;
            command.decoration_origin = fragment.origin;
			command.box = {p.x + dx - padding, y + dy - amplitude - thickness / 2 - padding,
				p.width + 2 * padding, 2 * amplitude + thickness + 2 * padding};
			command.path = painted_path(p.x, p.width);
			if (command.path.empty()) return;
            if (!shadow) has_text_decoration = true;
			if (decoration.style != litehtml::text_decoration_style_wavy) {
				if (decoration.style == litehtml::text_decoration_style_dotted) {
					command.dashes = {0, 2 * thickness}; command.round_caps = true;
				} else if (decoration.style == litehtml::text_decoration_style_dashed) {
					command.dashes = {3 * thickness, thickness};
				}
			}
			// Unicode/CJK segmentation can emit one text run per grapheme. Join
			// adjacent decoration fragments on the same visual line so wave and
			// dash phase remains continuous across those shaping boundaries.
			// A fragment whose stroke was actually cut carries exclusions local
			// to this shaped text run, so it cannot be widened by the generic
			// decoration merger. When `auto` deliberately leaves the stroke
			// continuous (notably for CJK), retain the normal cross-grapheme merge
			// and avoid one display-list command per character.
			if (excluded.empty()) {
				for (auto i = scene.commands.size(); i > text_paint_start; --i) {
					auto& previous = scene.commands[i - 1];
					if (previous.kind != CommandKind::Text && previous.kind != CommandKind::TextShadow &&
						previous.kind != CommandKind::TextDecoration &&
                        previous.kind != CommandKind::TextDecorationShadow) break;
					if (previous.kind == command.kind && previous.font == command.font &&
						previous.color == command.color && previous.stroke_width == command.stroke_width &&
                        previous.blur_radius == blur && previous.shadow_layer == shadow_layer &&
                        previous.text_paint_order == order &&
                        previous.decoration_origin == fragment.origin &&
						previous.round_caps == command.round_caps && previous.dashes == command.dashes &&
						std::abs(previous.box.y - command.box.y) < .01f &&
						std::abs(previous.box.x + previous.box.width - command.box.x - 2 * padding) < .01f) {
						previous.box.width += p.width;
						previous.path = painted_path(previous.box.x + padding - dx,
                            previous.box.width - 2 * padding);
						return;
					}
				}
			}
			push(std::move(command));
		};
		auto line = [&](float y, bool allow_skip_ink, TextPaintOrder order) {
			if (decoration.style == litehtml::text_decoration_style_double) {
				stroke(y - .6f * thickness, allow_skip_ink, order);
				stroke(y + .6f * thickness, allow_skip_ink, order);
			} else stroke(y, allow_skip_ink, order);
		};
		if (decoration.lines & litehtml::text_decoration_line_underline) {
			const float automatic = baseline + std::max(thickness, fragment.descent * .15f) -
				1.f / platform.device_scale();
			// CSS `under` keeps the stroke below the font's descent box. Keep the
			// entire stroke inside the line box where possible instead of moving
			// layout or using an Android-only Paint underline metric.
			const float positioned = decoration.from_font_position &&
				std::isfinite(font_metrics[0]) && font_metrics[0] > 0
				? baseline + font_metrics[0]
				: decoration.under
					? std::max(automatic, baseline + fragment.descent - thickness / 2)
					: automatic;
			line(positioned + decoration.underline_offset +
				(decoration.style == litehtml::text_decoration_style_wavy ? .75f * thickness : 0.f), true,
                TextPaintOrder::Underline);
		}
		if (decoration.lines & litehtml::text_decoration_line_overline)
			line(baseline - fragment.ascent - 1.1f * thickness, true, TextPaintOrder::Overline);
		if (decoration.lines & litehtml::text_decoration_line_line_through)
			line(baseline - fonts.at(fragment.strike_font).x_height / 2 - .75f * thickness,
                false, TextPaintOrder::LineThrough);
	}
    void draw_shadowed_text(litehtml::uint_ptr hdc, const char* text, litehtml::uint_ptr font,
                           litehtml::web_color c, const litehtml::position& p,
                           const litehtml::text_shadow_list& shadows,
                           litehtml::css_direction direction) override {
		if (shadows.empty()) {
			draw_text_decoration(font, c, p, text, direction);
			draw_text(hdc, text, font, c, p, direction);
			return;
		}
		if (shadows.size() > 64) {
			warn("Text shadow layer budget exceeded");
			draw_text_decoration(font, c, p, text, direction);
			draw_text(hdc, text, font, c, p, direction);
			return;
		}
        // First capture the exact same spaced runs as foreground text; effects
        // never participate in measurement, line breaking, or document height.
        const auto start = scene.commands.size();
        draw_text(hdc, text, font, c, p, direction);
        std::vector<Command> foreground(scene.commands.begin()+start, scene.commands.end());
        scene.commands.resize(start);
        std::vector<std::optional<Box>> foreground_ink;
        foreground_ink.reserve(foreground.size());
        for (const auto& command : foreground) {
            foreground_ink.push_back(command.shaped_text
                ? platform.text_ink_bounds(*command.shaped_text, command.font)
                : std::nullopt);
        }
        // One exact outline query per unshifted stroke band, even with 64
        // layers. This memo is scoped to this text fragment, not a global font
        // cache, so fonts, synthesis, bidi context and anchors cannot leak.
        DecorationInkCache ink_cache;
        for (auto it = shadows.rbegin(); it != shadows.rend(); ++it) {
            const float dx=it->x.val(), dy=it->y.val(), blur=it->blur.val();
            if (!std::isfinite(dx) || !std::isfinite(dy) || !std::isfinite(blur) ||
                std::abs(dx)>100000 || std::abs(dy)>100000 || blur<0 || blur>256) {
                warn("Text shadow geometry budget exceeded"); continue;
            }
            const auto ink = it->color.is_current_color ? c : it->color;
            if (!ink.alpha) continue;
            const auto layer = static_cast<std::uint16_t>(it - shadows.rbegin());
            draw_text_decoration(font, c, p, text, direction, &*it, layer, &ink_cache);
            has_text_shadow = true;
            for (std::size_t index = 0; index < foreground.size(); ++index) {
                auto command = foreground[index];
                command.kind=CommandKind::TextShadow; command.color=color(ink);
                command.text_x += dx;
                command.text_baseline += dy;
                command.box.x+=dx; command.box.y+=dy; command.blur_radius=blur;
                if (const auto& bounds = foreground_ink[index]) {
                    command.box = {command.text_x + command.text_offset_x + bounds->x,
                                   command.text_baseline + bounds->y,
                                   bounds->width, bounds->height};
                }
                // Three CSS Gaussian sigmas plus one device-pixel guard. This
                // is a portable conservative culling box, not layout geometry.
                const float padding = std::ceil(blur * 1.5f + 1.f / platform.device_scale());
                command.box.x -= padding; command.box.y -= padding;
                command.box.width += 2 * padding; command.box.height += 2 * padding;
                command.shadow_layer = layer;
                has_text_shadow = true;
                push(std::move(command));
            }
        }
		draw_text_decoration(font, c, p, text, direction, nullptr, 0, &ink_cache);
        for (auto& command : foreground) push(std::move(command));
    }
    void draw_decoration_span(litehtml::uint_ptr, litehtml::uint_ptr font,
                              litehtml::web_color current, const litehtml::position& p,
                              const std::vector<litehtml::text_decoration_fragment>& fragments,
                              const litehtml::text_shadow_list& shadows,
                              litehtml::css_direction direction) override {
        // Edge intervals have no glyph ink, source node or shaping context.
        // Paint with the affected inline's effects, not the nearest text leaf's.
        const auto paint = [&](const litehtml::css_shadow* shadow, std::uint16_t layer) {
            for (const auto& fragment : fragments)
                draw_decoration_fragment(fragment, font, current, p, nullptr, direction, shadow, layer, nullptr);
        };
        if (shadows.size() > 64) warn("Text shadow layer budget exceeded");
        else for (auto it = shadows.rbegin(); it != shadows.rend(); ++it) {
            const float dx = it->x.val(), dy = it->y.val(), blur = it->blur.val();
            if (!std::isfinite(dx) || !std::isfinite(dy) || !std::isfinite(blur) ||
                std::abs(dx) > 100000 || std::abs(dy) > 100000 || blur < 0 || blur > 256) {
                warn("Text shadow geometry budget exceeded"); continue;
            }
            const auto ink = it->color.is_current_color ? current : it->color;
            if (!ink.alpha) continue;
            paint(&*it, static_cast<std::uint16_t>(it - shadows.rbegin()));
            has_text_shadow = true;
        }
        paint(nullptr, 0);
    }
    void draw_text_emphasis(litehtml::uint_ptr, const char* raw, litehtml::uint_ptr font,
                            const litehtml::position& p,
                            litehtml::css_direction direction) override {
        const auto found = emphases.find(font);
        if (found == emphases.end() || !raw || !*raw) return;
        const auto& emphasis = found->second;
        const std::string text(raw);
        const auto clusters = grapheme_clusters(text);
        if (clusters.size() > 8192 || emphasis_mark_count + clusters.size() > 131072) {
            warn("Text emphasis mark budget exceeded"); return;
        }
        const auto original = fonts.at(font).id;
        std::vector<float> advances;
        advances.reserve(clusters.size());
        float total = 0;
        for (const auto& cluster : clusters) {
            const float advance = platform.measure_directional(
                cluster, original, direction == litehtml::direction_rtl) +
                word_spacing.at(font) * word_separators(cluster).size();
            advances.push_back(advance); total += advance;
        }
        const float scale = total > 0 && p.width > 0 ? p.width / total : 1;
        const float mark_width = platform.measure(emphasis.mark, emphasis.font.id);
        const float mark_height = emphasis.font.ascent + emphasis.font.descent;
        // For over marks, align the marker baseline to the top of the text
        // font box. Accounting for the marker descent avoids positioning the
        // glyph's complete line box (rather than its baseline) above the text.
        const float y = emphasis.under ? p.y + p.height :
            p.y - mark_height + emphasis.font.descent;
        float x = p.x;
        for (std::size_t i = 0; i < clusters.size(); ++i) {
            const float advance = advances[i] * scale;
            if (word_separators(clusters[i]).empty()) {
                emit(CommandKind::Text,
                     {x + (advance - mark_width) / 2, y, mark_width, mark_height},
                     emphasis.color, emphasis.font.id, emphasis.mark);
                scene.commands.back().text_paint_order = TextPaintOrder::Emphasis;
                ++emphasis_mark_count;
            }
            x += advance;
        }
    }
    void text_paint_boundary() override {
        if (has_text_shadow || has_text_decoration) {
            // Shadows must not cover neighboring foreground glyphs (including
            // separately segmented CJK). Backgrounds, clips and stacking-context
            // boundaries remain ordering barriers; never reorder across them.
            auto text_command=[](const Command& c) {
				return c.kind==CommandKind::Text || c.kind==CommandKind::TextShadow ||
					c.kind==CommandKind::TextDecoration || c.kind==CommandKind::TextDecorationShadow;
            };
            auto begin=scene.commands.begin()+text_paint_start;
            while(begin!=scene.commands.end()) {
                begin=std::find_if(begin,scene.commands.end(),text_command);
                auto end=std::find_if_not(begin,scene.commands.end(),text_command);
                const auto foreground = std::stable_partition(begin,end,[](const Command& c){
                    return c.kind==CommandKind::TextShadow || c.kind==CommandKind::TextDecorationShadow;
                });
                // Segmented CJK otherwise interleaves layers per grapheme and
                // a later back-layer can cover its neighbor's front-layer.
                std::stable_sort(begin, foreground, [](const Command& a, const Command& b) {
                    return a.shadow_layer < b.shadow_layer;
                });
                // CSS text-decoration painting order, even without shadows.
                // A fixed number of stable partitions keeps this linear in
                // command count and never crosses a non-text paint barrier.
                if (has_text_decoration) {
                    auto phase = foreground;
                    for (const auto order : {TextPaintOrder::Underline, TextPaintOrder::Overline,
                                             TextPaintOrder::Text, TextPaintOrder::Emphasis})
                        phase = std::stable_partition(phase, end, [order](const Command& c) {
                            return c.text_paint_order == order;
                        });
                }
                begin=end;
            }
        }
        has_text_shadow=false;
        has_text_decoration=false;
        text_paint_start=scene.commands.size();
    }
    void reset_paint_commands() {
        if (!opacity_layers.empty())
            throw std::runtime_error("Cannot reset an active HTML paint group");
        scene.commands.clear();
        text_paint_start = 0;
        has_text_shadow = false;
        has_text_decoration = false;
        emphasis_mark_count = 0;
        gradient_stop_count = 0;
        text_source = {};
    }
    void begin_opacity(float value) override {
        text_paint_boundary();
        Command marker{};
        marker.kind = CommandKind::OpacityBegin;
        marker.color = std::uint32_t(std::lround(std::clamp(value, 0.f, 1.f) * 255.f)) << 24;
        opacity_layers.push_back(scene.commands.size());
        push(std::move(marker));
    }
    void end_opacity() override {
        text_paint_boundary();
        if (opacity_layers.empty()) throw std::runtime_error("Unbalanced HTML opacity group");
        const auto start = opacity_layers.back();
        opacity_layers.pop_back();
        bool has_ink = false;
        bool has_viewport_fixed = false;
        Box ink{};
        for (std::size_t i = start + 1; i < scene.commands.size(); ++i) {
            const auto& command = scene.commands[i];
            has_viewport_fixed = has_viewport_fixed || command.viewport_fixed;
            if (command.kind == CommandKind::Clip || command.kind == CommandKind::Restore ||
                command.kind == CommandKind::OpacityBegin || command.kind == CommandKind::OpacityEnd ||
                !(command.box.width > 0 && command.box.height > 0) ||
                !std::isfinite(command.box.x) || !std::isfinite(command.box.y) ||
                !std::isfinite(command.box.width) || !std::isfinite(command.box.height)) continue;
            if (!has_ink) { ink = command.box; has_ink = true; }
            else {
                const float right = std::max(ink.x + ink.width, command.box.x + command.box.width);
                const float bottom = std::max(ink.y + ink.height, command.box.y + command.box.height);
                ink.x = std::min(ink.x, command.box.x);
                ink.y = std::min(ink.y, command.box.y);
                ink.width = right - ink.x;
                ink.height = bottom - ink.y;
            }
        }
        if (!has_ink) {
            scene.commands.erase(scene.commands.begin() + start);
            text_paint_start = scene.commands.size();
            return;
        }
        scene.commands[start].box = ink;
        scene.commands[start].viewport_fixed = has_viewport_fixed;
        Command marker{};
        marker.kind = CommandKind::OpacityEnd;
        marker.box = ink;
        marker.viewport_fixed = has_viewport_fixed;
        push(std::move(marker));
        text_paint_start = scene.commands.size();
    }
    void draw_box_shadows(litehtml::uint_ptr, const litehtml::position& p, const litehtml::borders& borders,
                          const litehtml::box_shadow_list& shadows, litehtml::web_color current, bool inset) override {
        if(shadows.size()>64) { warn("Box shadow layer budget exceeded"); return; }
        for(auto it=shadows.rbegin(); it!=shadows.rend(); ++it) {
            if(it->inset!=inset) continue;
            const float x=it->x.val(), y=it->y.val(), blur=it->blur.val(), spread=it->spread.val();
            if(!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(blur) || !std::isfinite(spread) ||
               std::abs(x)>100000 || std::abs(y)>100000 || blur<0 || blur>256 || std::abs(spread)>4096) {
                warn("Box shadow geometry budget exceeded"); continue;
            }
            const auto ink=it->color.is_current_color ? current : it->color;
            if(ink.alpha) paint::shadow(*it,borders,box(paint_box(p)),color(ink),[this](Command command){push(std::move(command));});
        }
    }
    litehtml::pixel_t pt_to_px(float p) const override { return p * 96 / 72; }
    litehtml::pixel_t device_pixel_ratio() const override { return platform.device_scale(); }
    litehtml::pixel_t get_default_font_size() const override { return 16; }
    // Reader UA policy: use the platform UI sans family when the publication
    // does not choose one. Author declarations and user reader overrides still
    // resolve through the normal CSS cascade.
    const char* get_default_font_name() const override { return "sans-serif"; }
    void draw_list_marker(litehtml::uint_ptr, const litehtml::list_marker& m) override {
        if (!m.image.empty()) {
            emit(CommandKind::Image, box(m.pos), 0, 0, resolve(m.image.c_str(), m.baseurl)); return;
        }
        if (m.marker_type == litehtml::list_style_type_none) return;
        if (m.marker_type == litehtml::list_style_type_square) {
            emit(CommandKind::Fill, box(m.pos), color(m.color));
        } else if (m.marker_type == litehtml::list_style_type_disc ||
                   m.marker_type == litehtml::list_style_type_circle) {
            emit(CommandKind::Ellipse, box(m.pos), color(m.color),
                 m.marker_type == litehtml::list_style_type_circle ? 1 : 0);
        } else {
            warn("Unknown list marker style; using decimal fallback");
            emit(CommandKind::Text, box(m.pos), color(m.color),
                 static_cast<std::uint32_t>(m.font), std::to_string(m.index) + ".");
        }
    }
    void load_image(const char*, const char*, bool) override {}
    void get_image_size(const char* src, const char* from, litehtml::size& sz) override {
        const auto p = platform.image_size(resolve(src, from));
        sz.width = p.width; sz.height = p.height;
        if (sz.width <= 0 || sz.height <= 0) warn("Unsupported or missing image");
    }
    void draw_image(litehtml::uint_ptr, const litehtml::background_layer& layer,
                    const std::string& url, const std::string& from) override {
        const bool fixed = layer.attachment == litehtml::background_attachment_fixed;
        const auto visible = fixed ? litehtml::position(0, 0, width, height) : tile_window(layer);
        if (visible.width <= 0 || visible.height <= 0) return;
        push(paint::background_clip(paint_layer(layer)));
        const auto path = resolve(url.c_str(), from.c_str());
        auto p = layer.origin_box;
        if (p.width > 0 && p.height > 0) {
            const bool repeat_x = layer.repeat == litehtml::background_repeat_repeat ||
                                  layer.repeat == litehtml::background_repeat_repeat_x;
            const bool repeat_y = layer.repeat == litehtml::background_repeat_repeat ||
                                  layer.repeat == litehtml::background_repeat_repeat_y;
            const float x0 = repeat_x ? p.x + std::floor((visible.x - p.x)/p.width)*p.width : p.x;
            const float y0 = repeat_y ? p.y + std::floor((visible.y - p.y)/p.height)*p.height : p.y;
            for (float y = y0; y < (repeat_y ? visible.bottom() : y0 + 1); y += p.height)
                for (float x = x0; x < (repeat_x ? visible.right() : x0 + 1); x += p.width)
                    emit(CommandKind::Image, {x, y, p.width, p.height}, 0, 0, path, fixed);
        }
        emit(CommandKind::Restore, {});
    }
    void draw_solid_fill(litehtml::uint_ptr, const litehtml::background_layer& l,
                         const litehtml::web_color& c) override {
        const auto aligned = paint_layer(l);
        const bool rounded = paint::rounded(paint::radii(l.border_radius));
        if (rounded) {
            auto fill = paint::background_clip(aligned);
            fill.kind = fill.kind == CommandKind::ClipPath ? CommandKind::FillPath : CommandKind::Fill;
            fill.color = color(c);
            push(std::move(fill));
        } else emit(CommandKind::Fill, box(aligned.clip_box), color(c));
    }
    void draw_gradient(const litehtml::background_layer& layer,
                       const litehtml::background_layer::gradient_base& source,
                       CommandKind kind, std::array<float,4> geometry) {
        const auto& p=layer.origin_box;
        if(p.width<=0 || p.height<=0) return;
        const bool fixed=layer.attachment==litehtml::background_attachment_fixed;
        const auto visible=fixed ? litehtml::position(0,0,width,height) : tile_window(layer);
        if(visible.width<=0 || visible.height<=0) return;
        std::shared_ptr<Gradient> gradient;
        try { gradient=paint::gradient(source,kind,geometry); }
        catch(const std::exception& e) { warn(e.what()); return; }
        gradient->geometry[0]-=p.x; gradient->geometry[1]-=p.y;
        if(kind==CommandKind::LinearGradient) { gradient->geometry[2]-=p.x; gradient->geometry[3]-=p.y; }
        const bool rx=layer.repeat==litehtml::background_repeat_repeat || layer.repeat==litehtml::background_repeat_repeat_x;
        const bool ry=layer.repeat==litehtml::background_repeat_repeat || layer.repeat==litehtml::background_repeat_repeat_y;
        const float x0=rx ? p.x+std::floor((visible.x-p.x)/p.width)*p.width : p.x;
        const float y0=ry ? p.y+std::floor((visible.y-p.y)/p.height)*p.height : p.y;
        const double nx=rx ? std::ceil((visible.right()-x0)/p.width) : 1;
        const double ny=ry ? std::ceil((visible.bottom()-y0)/p.height) : 1;
        if(nx<=0 || ny<=0) return;
        if(!std::isfinite(nx*ny) || nx>4096 || ny>4096 || nx*ny>4096) { warn("Gradient background tile budget exceeded"); return; }
        const auto cost=static_cast<std::size_t>(nx*ny)*gradient->offsets.size();
        if(cost>262144-gradient_stop_count) { warn("Gradient shader data budget exceeded"); return; }
        gradient_stop_count+=cost;
        push(paint::background_clip(paint_layer(layer)));
        for(int y=0;y<int(ny);++y) for(int x=0;x<int(nx);++x) {
            Command cmd{}; cmd.kind=kind; cmd.box={x0+x*p.width,y0+y*p.height,p.width,p.height};
            cmd.gradient=gradient; cmd.viewport_fixed=fixed; push(std::move(cmd));
        }
        emit(CommandKind::Restore,{});
    }
    void draw_linear_gradient(litehtml::uint_ptr, const litehtml::background_layer& layer,
                              const litehtml::background_layer::linear_gradient& g) override {
        draw_gradient(layer,g,CommandKind::LinearGradient,{g.start.x,g.start.y,g.end.x,g.end.y});
    }
    void draw_radial_gradient(litehtml::uint_ptr, const litehtml::background_layer& layer,
                              const litehtml::background_layer::radial_gradient& g) override {
        draw_gradient(layer,g,CommandKind::RadialGradient,{g.position.x,g.position.y,g.radius.x,g.radius.y});
    }
    void draw_conic_gradient(litehtml::uint_ptr, const litehtml::background_layer& layer,
                             const litehtml::background_layer::conic_gradient& g) override {
        draw_gradient(layer,g,CommandKind::ConicGradient,{g.position.x,g.position.y,g.angle,0});
    }
    void draw_borders(litehtml::uint_ptr, const litehtml::borders& b,
                      const litehtml::position& p, bool) override {
        paint::borders(b, box(paint_box(p)), [this](Command cmd) { push(std::move(cmd)); });
    }
    void draw_border_image(litehtml::uint_ptr, const litehtml::border_image& image,
                           const litehtml::borders& borders, const litehtml::position& bounds) override {
        const auto path = resolve(image.source.c_str(), image.baseurl.c_str());
        if (path.empty()) return;
        const auto intrinsic = platform.image_size(path);
        float sw = intrinsic.width, sh = intrinsic.height;
        if (!(sw > 0 && sh > 0) || !std::isfinite(sw) || !std::isfinite(sh)) {
            warn("Border image has no usable intrinsic size"); return;
        }
        auto slice = [](const litehtml::css_length& value, float extent) {
            return std::clamp(value.units() == litehtml::css_units_percentage ?
                float(value.calc_percent(extent)) : value.val(), 0.f, extent);
        };
        float st=slice(image.slice[0],sh), sr=slice(image.slice[1],sw);
        float sb=slice(image.slice[2],sh), sl=slice(image.slice[3],sw);
        if (sl+sr > sw && sl+sr > 0) { const float k=sw/(sl+sr); sl*=k; sr*=k; }
        if (st+sb > sh && st+sb > 0) { const float k=sh/(st+sb); st*=k; sb*=k; }

        const auto border_box=paint_box(bounds);
        const float border_widths[4]={float(borders.top.width),float(borders.right.width),
            float(borders.bottom.width),float(borders.left.width)};
        auto outset=[&](int side) {
            const auto& value=image.outset[side];
            return std::max(0.f,value.units()==litehtml::css_units_none ?
                value.val()*border_widths[side] : value.val());
        };
        const float ot=outset(0), oright=outset(1), ob=outset(2), ol=outset(3);
        const Box p={border_box.x-ol,border_box.y-ot,
            border_box.width+ol+oright,border_box.height+ot+ob};
        auto image_width=[&](int side, float extent, float natural) {
            const auto& value=image.width[side];
            if(value.is_predefined()) return natural;
            if(value.units()==litehtml::css_units_none) return value.val()*border_widths[side];
            if(value.units()==litehtml::css_units_percentage) return float(value.calc_percent(extent));
            return value.val();
        };
        float dt=std::max(0.f,image_width(0,p.height,st));
        float dr=std::max(0.f,image_width(1,p.width,sr));
        float db=std::max(0.f,image_width(2,p.height,sb));
        float dl=std::max(0.f,image_width(3,p.width,sl));
        float overlap=1.f;
        if(dl+dr>0) overlap=std::min(overlap,p.width/(dl+dr));
        if(dt+db>0) overlap=std::min(overlap,p.height/(dt+db));
        if(overlap<1.f) { dl*=overlap; dr*=overlap; dt*=overlap; db*=overlap; }
        const float xs[4]={p.x,p.x+dl,p.x+p.width-dr,p.x+p.width};
        const float ys[4]={p.y,p.y+dt,p.y+p.height-db,p.y+p.height};
        const float sx[4]={0,sl,sw-sr,sw};
        const float sy[4]={0,st,sh-sb,sh};
        auto piece=[&](float x0,float y0,float x1,float y1,float u0,float v0,float u1,float v1) {
            if (!(x1>x0 && y1>y0 && u1>u0 && v1>v0)) return;
            Command command{}; command.kind=CommandKind::ImageSlice;
            command.box={x0,y0,x1-x0,y1-y0}; command.text=path;
            command.image_source={u0/sw,v0/sh,(u1-u0)/sw,(v1-v0)/sh};
            push(std::move(command));
        };
        // Corners never repeat.
        piece(xs[0],ys[0],xs[1],ys[1],sx[0],sy[0],sx[1],sy[1]);
        piece(xs[2],ys[0],xs[3],ys[1],sx[2],sy[0],sx[3],sy[1]);
        piece(xs[2],ys[2],xs[3],ys[3],sx[2],sy[2],sx[3],sy[3]);
        piece(xs[0],ys[2],xs[1],ys[3],sx[0],sy[2],sx[1],sy[3]);

        auto strip=[&](bool horizontal, litehtml::border_image_repeat mode,
                       float x0,float y0,float x1,float y1,float u0,float v0,float u1,float v1) {
            const float length=horizontal ? x1-x0 : y1-y0;
            const float cross=horizontal ? y1-y0 : x1-x0;
            const float source_length=horizontal ? u1-u0 : v1-v0;
            const float source_cross=horizontal ? v1-v0 : u1-u0;
            if (!(length>0 && cross>0 && source_length>0 && source_cross>0)) return;
            if (mode==litehtml::border_image_stretch) { piece(x0,y0,x1,y1,u0,v0,u1,v1); return; }
            float natural=source_length*cross/source_cross;
            if (!(natural>0) || !std::isfinite(natural)) { piece(x0,y0,x1,y1,u0,v0,u1,v1); return; }
            int count=1; float tile=natural, gap=0, start=0;
            if (mode==litehtml::border_image_round) {
                count=std::max(1,int(std::round(length/natural))); tile=length/count;
            } else if (mode==litehtml::border_image_space) {
                count=std::max(1,int(std::floor(length/natural)));
                if (count==1) start=(length-natural)/2;
                else gap=(length-count*natural)/(count-1);
            } else {
                count=std::max(1,int(std::ceil(length/natural))+1);
                start=(length-count*natural)/2;
            }
            if (count>4096) { warn("Border image tile budget exceeded"); return; }
            for(int i=0;i<count;++i) {
                const float a=start+i*(tile+gap), b=a+tile;
                const float ca=std::max(0.f,a), cb=std::min(length,b);
                if (!(cb>ca)) continue;
                const float q0=(ca-a)/tile, q1=(cb-a)/tile;
                if(horizontal) piece(x0+ca,y0,x0+cb,y1,u0+q0*(u1-u0),v0,u0+q1*(u1-u0),v1);
                else piece(x0,y0+ca,x1,y0+cb,u0,v0+q0*(v1-v0),u1,v0+q1*(v1-v0));
            }
        };
        strip(true,image.repeat_x,xs[1],ys[0],xs[2],ys[1],sx[1],sy[0],sx[2],sy[1]);
        strip(true,image.repeat_x,xs[1],ys[2],xs[2],ys[3],sx[1],sy[2],sx[2],sy[3]);
        strip(false,image.repeat_y,xs[0],ys[1],xs[1],ys[2],sx[0],sy[1],sx[1],sy[2]);
        strip(false,image.repeat_y,xs[2],ys[1],xs[3],ys[2],sx[2],sy[1],sx[3],sy[2]);
        if(image.fill) {
            if(image.repeat_x!=litehtml::border_image_stretch || image.repeat_y!=litehtml::border_image_stretch)
                warn("Repeated border-image center currently stretches");
            piece(xs[1],ys[1],xs[2],ys[2],sx[1],sy[1],sx[2],sy[2]);
        }
    }
    void set_caption(const char*) override {}
    void set_base_url(const char* url) override { base = resolve(url, base.c_str()); }
    void link(const std::shared_ptr<litehtml::document>&, const litehtml::element::ptr&) override {}
    void on_anchor_click(const char*, const litehtml::element::ptr&) override {}
    void on_mouse_event(const litehtml::element::ptr&, litehtml::mouse_event) override {}
    void set_cursor(const char*) override {}
    void transform_text(litehtml::string& text, litehtml::text_transform t) override {
        // Do not corrupt UTF-8 bytes. Unicode case mapping is tracked separately.
        bool first = true;
        for (char& c : text) {
            const auto byte = static_cast<unsigned char>(c);
            if (byte < 128) {
                if (t == litehtml::text_transform_uppercase ||
                    (t == litehtml::text_transform_capitalize && first)) c = char(std::toupper(byte));
                else if (t == litehtml::text_transform_lowercase) c = char(std::tolower(byte));
                first = std::isspace(byte);
            }
        }
    }
    void import_css(litehtml::string& text, const litehtml::string& url, litehtml::string& from) override {
        auto resolved = resolve(url.c_str(), from.c_str());
        from = resolved;
        // A finite budget also bounds cyclic @import chains without fetching network resources.
        if (imported.size() >= 128 || !imported.insert(resolved).second) {
            warn("Repeated or excessive CSS import skipped"); return;
        }
        text = platform.read_css(resolved);
        // Existing hosts expose empty content for both an empty stylesheet
        // and a failed local lookup. Do not misreport either as a network error.
        if (text.empty()) warn("External stylesheet is empty or unavailable");
    }
    void font_face(const litehtml::css_token_vector& tokens, const std::string& from) override {
        if (++font_face_count > 256) { warn("Font face count limit reached"); return; }
        auto face = parse_font_face(tokens, from.empty() ? base : from, platform,
                                    [this](const auto& warning) { warn(warning); });
        if (face) {
            scene.font_faces.push_back(*face);
            platform.font_face(*face);
        }
    }
    void set_clip(const litehtml::position& p, const litehtml::border_radiuses& radius) override {
        push(paint::clip(box(p), paint::radii(radius)));
    }
    void set_overflow_clip(const litehtml::position& inner, const litehtml::position& outer,
                           const litehtml::border_radiuses& radius) override {
        litehtml::background_layer layer;
        layer.clip_box = inner;
        layer.border_box = outer;
        layer.border_radius = radius;
        // The same normalized outer contour is shared by background, border
        // and overflow: normalize before deriving the padding-edge curve.
        push(paint::background_clip(layer));
    }
    void del_clip() override { emit(CommandKind::Restore, {}); }
    void get_viewport(litehtml::position& p) const override { p = litehtml::position(0, 0, width, height); }
    litehtml::element::ptr create_svg(const std::string& source, const litehtml::string_map&,
                                     const litehtml::document::ptr& doc) override {
        if (scene.svgs.size() >= 128) throw std::runtime_error("Inline SVG count exceeds budget");
        auto dimensions = bookcore::svg::size(source);
        auto key = "inline-svg:" + std::to_string(scene.svgs.size());
        scene.svgs.push_back({key, source, base});
        return std::make_shared<SvgElement>(doc, key, dimensions, [this, key](Box p) {
            emit(CommandKind::Svg, p, 0, 0, key);
        });
    }
    litehtml::element::ptr create_element(const char* tag, const litehtml::string_map& attributes,
                                          const std::shared_ptr<litehtml::document>& doc) override {
        const std::string name(tag);
        if (name == "html") {
            auto lang = attributes.find("lang");
            if (lang == attributes.end()) lang = attributes.find("xml:lang");
            if (lang != attributes.end()) {
                document_language = normalize_document_language(lang->second);
                set_text_language(document_language);
            }
        }
        if (name == "audio" || name == "video") {
            const bool video = name == "video";
            const bool controls = attributes.contains("controls");
            const auto value = [&](const char* key) {
                const auto found = attributes.find(key);
                return found == attributes.end() ? std::string{} : found->second;
            };
            const auto poster_value = video ? value("poster") : std::string{};
            const auto poster = poster_value.empty() ? std::string{} :
                resolve(poster_value.c_str(), base.c_str());
            litehtml::size intrinsic(300, video ? 150 : (controls ? 54 : 0));
            if (video && !poster.empty()) {
                const auto image = platform.image_size(poster);
                if (image.width > 0 && image.height > 0) {
                    // Keep the HTML default video width but retain the media
                    // ratio, so a single author width/height resolves like a
                    // browser without eagerly decoding the video stream.
                    intrinsic.width = 300;
                    intrinsic.height = 300 * image.height / image.width;
                }
            }
            return std::make_shared<MediaElement>(doc, intrinsic,
                [this, video, controls, poster](Box p) {
                    if (video) {
                        emit(CommandKind::Fill, p, 0xff101010);
                        if (!poster.empty()) emit(CommandKind::Image, p, 0, 0, poster);
                        if (controls) {
                            const float bar = std::min(36.f, p.height * .24f);
                            emit(CommandKind::Fill,
                                {p.x, p.y + p.height - bar, p.width, bar}, 0xb3000000);
                            const float button = std::min(18.f, bar * .5f);
                            emit(CommandKind::Ellipse,
                                {p.x + 10, p.y + p.height - bar / 2 - button / 2,
                                 button, button}, 0xffeeeeee);
                        }
                    } else if (controls) {
                        emit(CommandKind::Fill, p, 0xfff1f3f4);
                        const float button = std::min(30.f, p.height * .56f);
                        emit(CommandKind::Ellipse,
                            {p.x + 12, p.y + (p.height - button) / 2, button, button},
                            0xff303134);
                        const float track_x = p.x + 54;
                        const float track_width = std::max(0.f, p.width - 70);
                        emit(CommandKind::Fill,
                            {track_x, p.y + p.height / 2 - 1, track_width, 2},
                            0xff9aa0a6);
                    }
                });
        }
        if (name == "math" || name == "mfrac")
            return std::make_shared<litehtml::el_math>(doc);
        if (name == "svg")
            warn("Specialized element rendering pending: " + name);
        return nullptr;
    }
    void get_media_features(litehtml::media_features& m) const override {
        m.type = litehtml::media_type_screen; m.width = width; m.height = height;
        m.device_width = width; m.device_height = height; m.color = 8; m.resolution = 96;
    }
    void report_layout_warning(const litehtml::string& message) override { warn(message); }
    std::string normalize_language(const std::string& value) const override {
        return normalize_document_language(value);
    }
    const std::string& text_language() const override { return active_language; }
    void set_text_language(const std::string& value) override {
        if (value == active_language) return;
        active_language = value;
        platform.set_language(active_language);
    }
    void get_language(litehtml::string& language, litehtml::string& culture) const override {
        language = document_language; culture.clear();
    }
    void split_text(const char* text, const std::function<void(const char*)>& word,
                    const std::function<void(const char*)>& space) override {
        split_html_text(text, active_language, word, space);
    }
    std::vector<unsigned char> line_breaks(const std::string& text) override {
        return text_breaks(text, active_language);
    }
    std::vector<unsigned char> line_breaks(const std::string& text,
        litehtml::line_break mode) override {
        const auto mapped = mode == litehtml::line_break_loose ? LineBreakMode::Loose :
            mode == litehtml::line_break_normal ? LineBreakMode::Normal :
            mode == litehtml::line_break_strict ? LineBreakMode::Strict :
            mode == litehtml::line_break_anywhere ? LineBreakMode::Anywhere :
            LineBreakMode::Auto;
        return text_breaks(text, active_language, mapped);
    }
    std::vector<unsigned char> break_all_line_breaks(const std::string& text) override {
        return break_all_text_breaks(text, active_language);
    }
    std::vector<unsigned char> automatic_hyphen_breaks(const std::string& text) override {
        return bookcore::html::automatic_hyphen_breaks(text, active_language);
    }
    std::vector<litehtml::string> grapheme_clusters(const litehtml::string& text) override {
        return bookcore::html::grapheme_clusters(text, active_language);
    }
};
}
namespace {
void validate_viewport(const std::string& source, float w, float h, Platform& platform,
                       const std::string& reader_styles) {
    platform.check_cancelled();
    if (!std::isfinite(w) || !std::isfinite(h) || w <= 0 || h <= 0)
        throw std::invalid_argument("Invalid HTML viewport");
    if (!std::isfinite(platform.device_scale()) || platform.device_scale() <= 0)
        throw std::invalid_argument("Invalid HTML device scale");
    if (source.size() > detail::html_source_limit) throw std::length_error("HTML source exceeds 16 MiB");
    if (reader_styles.size() > detail::reader_style_limit)
        throw std::length_error("Reader stylesheet exceeds 256 KiB");
}
}

std::string detail::reading_language(const std::string& value) {
    return normalize_document_language(value);
}

void detail::with_flow_document(const std::string& source, const std::string& path,
                                float w, float h, Platform& platform,
                                const std::string& reader_styles, const std::string& language,
                                const LayoutStageCallback& stages, const FlowVisitor& visitor) {
    validate_viewport(source, w, h, platform, reader_styles);
    Container container(platform, path, w, h, language, &stages);
    container.flow_columns = true;
    // Pagination preferences belong to the book layout policy. Keep them
    // in the UA cascade so authors and readers can explicitly select auto.
    static const std::string flow_defaults = std::string(litehtml::flow_master_css) +
        "\n[hidden] { display: none }"
        "\nh1,h2,h3,h4,h5,h6,caption { break-after: avoid; break-inside: avoid }";
    auto doc = litehtml::document::createFromString(
        litehtml::estring(source, litehtml::encoding::utf_8), &container,
        flow_defaults, reader_styles, litehtml::document::build_stage::styled_dom);
    if (!doc || !doc->root()) throw std::runtime_error("HTML parsing failed");
    platform.check_cancelled();
    if (stages) stages(LayoutStage::DocumentCreated);
    visitor(doc->root(), std::move(container.scene), container.document_language);
}

bool detail::inline_svg_info(const litehtml::element& element, std::string& key, Box& intrinsic) {
    const auto* svg = dynamic_cast<const SvgElement*>(&element);
    if (!svg) return false;
    key = svg->svg_key();
    const auto size = svg->svg_size();
    intrinsic = {0, 0, size.width, size.height};
    return true;
}

static void collect_fragmentation(Container& container, const std::shared_ptr<litehtml::document>& doc) {
	std::vector<litehtml::fragmentation_boundary> layout_breaks;
	doc->get_fragmentation_breaks(layout_breaks);
	if (layout_breaks.size() > 500000)
		throw std::length_error("HTML fragmentation boundary limit exceeded");
	container.scene.fragmentation_breaks = {
		{0, FragmentationRule::Allow},
		{container.scene.height, FragmentationRule::Allow},
	};
	container.scene.fragmentation_breaks.reserve(layout_breaks.size() + 2);
	for (const auto& value : layout_breaks) {
		const auto forced = litehtml::is_forced_fragmentation_break(value.rule);
		const auto rule = forced
			? FragmentationRule::Force
			: value.rule == litehtml::fragmentation_break_avoid
				? FragmentationRule::Avoid : FragmentationRule::Allow;
		container.scene.fragmentation_breaks.push_back({
			std::clamp(value.position, 0.f, container.scene.height), rule, detail::page_side(value.rule),
		});
	}
	std::vector<litehtml::float_fragmentation_region> float_regions;
	doc->get_float_fragmentation_regions(float_regions);
	std::vector<litehtml::flex_fragmentation_region> flex_regions;
	doc->get_flex_fragmentation_regions(flex_regions);
	if (float_regions.size() > 500000 || flex_regions.size() > 500000 ||
		float_regions.size() > 500000 - flex_regions.size())
		throw std::length_error("HTML protected fragmentation region limit exceeded");
	std::stable_sort(container.scene.fragmentation_breaks.begin(),
		container.scene.fragmentation_breaks.end(), [](const auto& left, const auto& right) {
			return left.y < right.y;
		});
	std::vector<FragmentationBoundary> merged_breaks;
	merged_breaks.reserve(container.scene.fragmentation_breaks.size());
	for (const auto& value : container.scene.fragmentation_breaks) {
		if (!merged_breaks.empty() && std::abs(merged_breaks.back().y - value.y) < .01f) {
			if (value.rule == FragmentationRule::Force) {
				merged_breaks.back().rule = value.rule;
				merged_breaks.back().page_side = value.page_side;
			} else if (merged_breaks.back().rule != FragmentationRule::Force &&
				value.rule > merged_breaks.back().rule) {
				merged_breaks.back().rule = value.rule;
				merged_breaks.back().page_side = FragmentationPageSide::Any;
			}
		} else merged_breaks.push_back(value);
	}
	// A normal-flow line edge can still slice a float beside that flow or a
	// sibling in the same visual flex row. Make an interior edge selectable only
	// when every covering protected region certifies that same y; otherwise keep
	// it as Prohibit so the paginator can identify and defer the complete band.
	// Range additions keep this O((B + C) log B), including nested/overlapping
	// floats and flex lines, instead of scanning every region at every boundary.
	std::vector<int> protected_cover_delta(merged_breaks.size() + 1);
	std::vector<int> protected_safe_matches(merged_breaks.size());
	std::size_t protected_continuation_count = 0;
	const auto accumulate_region = [&](const auto& region) {
		if (region.continuation_positions.size() >
			500000 - protected_continuation_count)
			throw std::length_error(
				"HTML protected continuation boundary limit exceeded");
		protected_continuation_count += region.continuation_positions.size();
		const float top = std::clamp(region.top, 0.f, container.scene.height);
		const float bottom = std::clamp(region.bottom, 0.f, container.scene.height);
		if (bottom <= top + .01f) return;
		auto first = std::upper_bound(merged_breaks.begin(), merged_breaks.end(), top + .01f,
			[](float y, const FragmentationBoundary& boundary) { return y < boundary.y; });
		auto last = std::lower_bound(first, merged_breaks.end(), bottom - .01f,
			[](const FragmentationBoundary& boundary, float y) { return boundary.y < y; });
		const auto first_index = static_cast<std::size_t>(first - merged_breaks.begin());
		const auto last_index = static_cast<std::size_t>(last - merged_breaks.begin());
		if (first_index == last_index) return;
		++protected_cover_delta[first_index];
		--protected_cover_delta[last_index];
		for (const auto source_position : region.continuation_positions) {
			const float position = std::clamp(source_position, top, bottom);
			auto found = std::lower_bound(first, last, position - .01f,
				[](const FragmentationBoundary& boundary, float y) {
					return boundary.y < y;
				});
			if (found != last && std::abs(found->y - position) < .01f)
				++protected_safe_matches[
					static_cast<std::size_t>(found - merged_breaks.begin())];
		}
	};
	for (const auto& region : float_regions) accumulate_region(region);
	for (const auto& region : flex_regions) accumulate_region(region);
	int active_protected_regions = 0;
	for (std::size_t index = 0; index < merged_breaks.size(); ++index) {
		active_protected_regions += protected_cover_delta[index];
		auto& boundary = merged_breaks[index];
		if (active_protected_regions > 0 && boundary.rule != FragmentationRule::Force) {
			boundary.rule = protected_safe_matches[index] == active_protected_regions
				? FragmentationRule::Avoid : FragmentationRule::Prohibit;
			boundary.page_side = FragmentationPageSide::Any;
		}
	}
	container.scene.fragmentation_breaks = std::move(merged_breaks);
	std::vector<litehtml::table_fragmentation_context> layout_tables;
	doc->get_table_fragmentation_contexts(layout_tables);
	if (layout_tables.size() > 4096)
		throw std::length_error("HTML table fragmentation context limit exceeded");
	std::size_t table_continuation_count = 0;
	container.scene.table_fragmentation_contexts.reserve(layout_tables.size());
	for (const auto& source : layout_tables) {
		if (source.continuation_positions.size() > 4096 ||
			table_continuation_count > 500000 ||
			source.continuation_positions.size() > 500000 - table_continuation_count)
			throw std::length_error("HTML table continuation boundary limit exceeded");
		table_continuation_count += source.continuation_positions.size();
		TableFragmentationContext context;
		context.id = static_cast<std::uint32_t>(
			container.scene.table_fragmentation_contexts.size() + 1);
		context.table_left = source.table_left;
		context.table_right = source.table_right;
		context.table_top = std::clamp(source.table_top, 0.f, container.scene.height);
		context.table_bottom = std::clamp(source.table_bottom, 0.f, container.scene.height);
		context.header_top = std::clamp(source.header_top, 0.f, container.scene.height);
		context.header_bottom = std::clamp(source.header_bottom, 0.f, container.scene.height);
		context.footer_top = std::clamp(source.footer_top, 0.f, container.scene.height);
		context.footer_bottom = std::clamp(source.footer_bottom, 0.f, container.scene.height);
		context.continuation_boundaries.reserve(source.continuation_positions.size());
		for (const auto source_value : source.continuation_positions) {
			const float value = std::clamp(source_value, 0.f, container.scene.height);
			// A nested table can certify one of its own row edges while the
			// enclosing cell/row remains atomic because a sibling has no matching
			// safe edge. Such a local edge is useful to table layout but cannot be
			// advertised as a document continuation origin. Retain only positions
			// which survived the completed scene's global boundary intersection.
			const auto found = std::lower_bound(container.scene.fragmentation_breaks.begin(),
				container.scene.fragmentation_breaks.end(), value - .01f,
				[](const FragmentationBoundary& boundary, float target) {
					return boundary.y < target;
				});
			if (found != container.scene.fragmentation_breaks.end() &&
				std::abs(found->y - value) < .01f &&
				found->rule != FragmentationRule::Prohibit)
				context.continuation_boundaries.push_back(value);
		}
		if (context.continuation_boundaries.empty()) continue;
		container.scene.table_fragmentation_contexts.push_back(std::move(context));
		container.register_table_fragmentation_context(
			source.key, container.scene.table_fragmentation_contexts.back().id);
	}
}

static Scene layout_impl(
        const std::string& source, const std::string& path, float w, float h, Platform& platform,
        const std::string& reader_styles, const std::string& document_language,
        const std::function<void(const Scene&)>* preview_ready = nullptr,
        float preview_top = 0, float preview_bottom = 0,
        const LayoutStageCallback* stage_ready = nullptr, bool fixed = false,
        const std::function<std::optional<Scene>(const std::shared_ptr<litehtml::element>&, const Scene&)>& select = {}) {
    const auto stage = [&](LayoutStage value) {
        if (stage_ready && *stage_ready) (*stage_ready)(value);
    };
    validate_viewport(source, w, h, platform, reader_styles);
    const float first_preview_bottom = std::min(preview_bottom, preview_top + h);
    constexpr std::size_t minimum_text_compaction_source_bytes = 4096;
    Container container(platform, path, w, h, document_language, stage_ready,
                        first_preview_bottom, preview_bottom,
                        source.size() >= minimum_text_compaction_source_bytes);
    if (fixed) container.fixed_clips.emplace();
    // Reader styles are a separate cascade layer, never injected into or used
    // to rewrite the source document. Empty preserves raw author mode.
    auto doc = litehtml::document::createFromString(
        litehtml::estring(source, litehtml::encoding::utf_8), &container,
        litehtml::master_css, reader_styles);
    if (!doc) throw std::runtime_error("HTML parsing failed");
    detail::collect_reading_order(doc->root(), container.scene, platform, path);
    stage(LayoutStage::DocumentCreated);
    platform.check_cancelled();
    if (select) {
        if (auto scene = select(doc->root(),container.scene)) return std::move(*scene);
    }
    bool preview_published = false;
    const auto root_tag = std::dynamic_pointer_cast<litehtml::html_tag>(doc->root());
    auto preview_defer_reason = root_tag && root_tag->has_first_line_styles()
        ? std::optional<LayoutStage>(LayoutStage::PreviewDeferredFirstLine)
        : authoritative_preview_defer_reason(doc->root(), w, h);
    if (preview_ready && preview_defer_reason) stage(*preview_defer_reason);
    const bool can_publish_during_first_layout = !preview_defer_reason;
    if (preview_ready && can_publish_during_first_layout) {
        container.frontier_ready = [&](const std::shared_ptr<litehtml::render_item>& body,
                                       const std::shared_ptr<litehtml::render_item>& completed,
                                       float bottom, float body_width,
                                       float published_bottom) {
            platform.check_cancelled();
            if (!body->src_el()->is_body()) {
                const auto pending = nested_frontier_positions(body, bottom);
                if (!pending) throw std::logic_error("Nested frontier lost its active layout stack");
                PendingFrontier saved;
                std::vector<std::pair<std::shared_ptr<litehtml::render_item>, bool>> future;
                auto prefix_end = completed;
                for (const auto& [item, position] : *pending) {
                    saved.emplace_back(item, item->pos());
                    item->pos() = position;
                    bool after_prefix = false;
                    for (const auto& child : item->children()) {
                        if (after_prefix) {
                            future.emplace_back(child, child->skip());
                            child->skip(true);
                        }
                        if (child == prefix_end) after_prefix = true;
                    }
                    prefix_end = item;
                }
                const auto restore = [&] {
                    for (auto& [item, skipped] : future) item->skip(skipped);
                    for (auto& [item, position] : saved) item->pos() = position;
                };
                container.scene.width = w;
                container.scene.height = std::max(h, published_bottom);
                const litehtml::position preview_clip(
                    0, preview_top, w, published_bottom - preview_top);
                try {
                    doc->draw(0, 0, 0, &preview_clip);
                    platform.check_cancelled();
                    container.text_paint_boundary();
					container.coalesce_plain_text_commands();
                    stage(LayoutStage::PreviewPaintComplete);
                    (*preview_ready)(container.scene);
                    preview_published = true;
                    platform.check_cancelled();
                    container.reset_paint_commands();
                } catch (...) { restore(); throw; }
                restore();
                return;
            }
            auto body_position = body->pos();
            // render_item_block::_render recalculates this position after its
            // children return, using the margin that child-margin collapse may
            // have just propagated into the body.  The frontier callback runs
            // inside that child loop, so reproduce that pending final-position
            // adjustment for the provisional draw.
            const auto authored_margin_top =
                body->css().get_margins().top.calc_percent(body_width);
            body->pos().y += body->get_margins().top - authored_margin_top;
            body->pos().width = body_width;
            body->pos().height = bottom;

            std::vector<std::pair<std::shared_ptr<litehtml::render_item>, litehtml::position>> ancestors;
            for (auto ancestor = body->parent(); ancestor; ancestor = ancestor->parent()) {
                ancestors.emplace_back(ancestor, ancestor->pos());
                if (ancestor->pos().width <= 0) ancestor->pos().width = w;
                ancestor->pos().height = std::max(ancestor->pos().height, published_bottom);
            }

            std::vector<std::pair<std::shared_ptr<litehtml::render_item>, bool>> future;
            bool after_completed = false;
            for (const auto& child : body->children()) {
                if (after_completed) {
                    future.emplace_back(child, child->skip());
                    child->skip(true);
                }
                if (child == completed) after_completed = true;
            }

            container.scene.width = w;
            container.scene.height = std::max(h, published_bottom);
            const litehtml::position preview_clip(
                0, preview_top, container.scene.width, published_bottom - preview_top);
            try {
                doc->draw(0, 0, 0, &preview_clip);
                platform.check_cancelled();
                container.text_paint_boundary();
				container.coalesce_plain_text_commands();
                stage(LayoutStage::PreviewPaintComplete);
                (*preview_ready)(container.scene);
                preview_published = true;
                platform.check_cancelled();
                container.reset_paint_commands();
            } catch (...) {
                for (auto& [item, skipped] : future) item->skip(skipped);
                for (auto& [item, position] : ancestors) item->pos() = position;
                body->pos() = body_position;
                throw;
            }
            for (auto& [item, skipped] : future) item->skip(skipped);
            for (auto& [item, position] : ancestors) item->pos() = position;
            body->pos() = body_position;
        };
    }
    doc->render(w);
    container.frontier_ready = {};
    stage(LayoutStage::LayoutComplete);
    platform.check_cancelled();
    // A pre-paginated document has one immutable containing block.
    // Overshoot is clipped by its page slot and never creates another page.
    container.scene.width = fixed ? w : std::max(w, doc->width());
    container.scene.height = fixed ? h : std::max(h, doc->height());
    if (fixed)
        container.scene.fragmentation_breaks = {{0, FragmentationRule::Allow}, {h, FragmentationRule::Allow}};
    else collect_fragmentation(container, doc);
    std::unordered_set<std::string> anchor_ids;
    InlineFootnotes inline_notes(doc->root());
    detail::PrintPageMarkers<std::size_t> page_markers;
    litehtml::position::vector inline_anchor_scratch;
	std::vector<std::shared_ptr<litehtml::render_item>> link_renderers;
	std::vector<std::shared_ptr<litehtml::render_item>> media_renderers;
	std::size_t media_source_count = 0;
    collect_element_interactions(
		doc->root(), container.scene, anchor_ids, inline_notes, page_markers, inline_anchor_scratch,
		link_renderers, media_renderers, media_source_count);
    const auto place_print_pages = [&] {
        page_markers.place(container.scene, 0, platform, [&](std::size_t index, Box bounds) {
            container.scene.anchors.at(index).bounds = bounds;
        });
    };
    stage(LayoutStage::InteractionsComplete);
    platform.check_cancelled();
    if (preview_ready && !preview_published) {
        const litehtml::position preview_clip(
            0, preview_top, container.scene.width, preview_bottom - preview_top);
        doc->draw(0, 0, 0, &preview_clip);
        platform.check_cancelled();
        container.text_paint_boundary();
		container.coalesce_plain_text_commands();
        place_print_pages();
        stage(LayoutStage::PreviewPaintComplete);
        (*preview_ready)(container.scene);
        platform.check_cancelled();
        container.reset_paint_commands();
    }
    const litehtml::position clip(0, 0, container.scene.width, container.scene.height);
	doc->draw(0, 0, 0, &clip);
    platform.check_cancelled();
    container.text_paint_boundary();
	container.coalesce_plain_text_commands();
	container.finalize_table_fragment_edges();
    place_print_pages();
    if (container.fixed_clips) {
        container.fixed_clips->apply(container.scene.links, link_renderers, w, h);
        container.fixed_clips->apply(container.scene.media_regions, media_renderers, w, h);
    } else {
        assign_interaction_scroll_regions(
            container.scene.links, link_renderers, container.horizontal_region_ids);
        assign_interaction_scroll_regions(
            container.scene.media_regions, media_renderers, container.horizontal_region_ids);
    }
    stage(LayoutStage::FullPaintComplete);
    return std::move(container.scene);
}

Scene layout(const std::string& source, const std::string& path, float w, float h, Platform& platform,
             const std::string& reader_styles, const std::string& document_language) {
    return layout_impl(source, path, w, h, platform, reader_styles, document_language);
}

Scene detail::layout_fixed_xhtml(const std::string& source, const std::string& path, float w, float h,
                                  Platform& platform, const std::string& language) {
    return layout_impl(source, path, w, h, platform, {}, language, nullptr, 0, 0, nullptr, true);
}

Scene layout_staged(
        const std::string& source, const std::string& path, float w, float h, Platform& platform,
        float preview_top, float preview_bottom,
        const std::function<void(const Scene&)>& preview_ready,
        const std::string& reader_styles, const std::string& document_language,
        const LayoutStageCallback& stage_ready) {
    if (!preview_ready) throw std::invalid_argument("HTML preview callback is required");
    if (!std::isfinite(preview_top) || !std::isfinite(preview_bottom) ||
        preview_top < 0 || preview_bottom <= preview_top)
        throw std::invalid_argument("Invalid HTML preview window");
    return layout_impl(source, path, w, h, platform, reader_styles, document_language,
                       &preview_ready, preview_top, preview_bottom, &stage_ready);
}
} // namespace bookcore::html

#if BOOKCORE_BUILD_TEXT && BOOKCORE_BUILD_BIDI
namespace bookcore::reader {
Page fixed_page(const std::string&,const std::string&,float,float,html::Platform&,const Options&);

static size_t missing(const html::Scene& scene) {
    size_t count = 0;
    for (const auto& cmd : scene.commands) if (cmd.shaped_text)
        for (const auto& run : cmd.shaped_text->runs)
            for (const auto& glyph : run.glyphs) if (!glyph.id) ++count;
    return count;
}

Page layout(const std::string& source,const std::string& href,float width,float height,
            html::Platform& platform,const Options& options) {
    if (!options.fixed_media.empty()) return fixed_page(source,href,width,height,platform,options);
    Page page;
    auto& diag = page.diagnostics;
    std::optional<html::Scene> incomplete;
    auto select = [&](const auto& root,const html::Scene& seed) -> std::optional<html::Scene> {
        auto& flags = diag.requested;
        auto scan = [&](auto& self, const std::shared_ptr<litehtml::element>& el) -> void {
            if (!el || el->css().get_display() == litehtml::display_none) return;
            if (el->get_tagName() && litehtml::lowcase(el->get_tagName()) == "math") flags.math = true;
            if (auto tag = std::dynamic_pointer_cast<litehtml::html_tag>(el)) {
                // Only elements compute column properties. Text nodes keep a
                // default column-width that is not the predefined `auto`.
                if (el->css().has_columns()) flags.columns = true;
                const auto mode = tag->flow_keyword(litehtml::_id("writing-mode"));
                flags.vertical_rl |= mode == "vertical-rl";
                flags.vertical_lr |= mode == "vertical-lr";
            }
            for (const auto& child : el->children()) self(self,child);
        };
        scan(scan,root);
        if (!flags.requires_flow()) return {};
        if (!options.fonts) { diag.needs_fonts = true; return {}; }
        html::AutoLayoutOptions flow;
        flow.engine = html::LayoutEnginePreference::FlowOnly;
        flow.document_language = options.language;
        flow.reader_styles = options.styles;
        try {
            auto result = html::layout_auto(source,href,width,height,platform,
                [&](uint32_t id){return options.fonts(id,seed);},flow);
            if (missing(result.scene)) { incomplete = std::move(result.scene); return {}; }
            diag.engine = Engine::Flow;
            return std::move(result.scene);
        } catch (const html::FlowUnsupported& error) {
            diag.fallback = error.what();
            return {};
        }
    };
    auto preview = [&](const html::Scene& scene){ if (!incomplete) options.preview(scene); };
    std::function<void(const html::Scene&)> callback = preview;
    page.scene = html::layout_impl(source,href,width,height,platform,options.styles,options.language,
        options.preview ? &callback : nullptr,options.top,options.bottom,&options.stage,false,select);
    if (incomplete) {
        if (missing(*incomplete) <= missing(page.scene)) {
            page.scene = std::move(*incomplete);
            diag.engine = Engine::Flow;
        } else diag.fallback = "Incomplete Flow font coverage";
    }
    // Keep an alternate engine's rejection separate from author CSS warnings.
    // The chosen scene describes only the capabilities actually used.
    return page;
}
}
#endif
