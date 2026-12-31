#include "book/core/html_document.h"
#include "embedded_images.h"
#include "html_fonts.h"
#include "html_markup.h"
#include "html_page_input.h"
#include "html_page_list.h"
#include "html_reading_input.h"
#include "html_scene_limits.h"
#include "html_text.h"
#include "book/core/svg.h"
#include "book/core/bidi_engine.h"
#include <litehtml.h>
#include <litehtml/el_cdata.h>
#include <litehtml/el_comment.h>
#include <litehtml/el_text.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <functional>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <unordered_set>

namespace bookcore::html {
namespace {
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

class SvgElement final : public litehtml::html_tag {
public:
    const std::string key;
    const bookcore::svg::Size size;
    SvgElement(const litehtml::document::ptr& doc, std::string id, bookcore::svg::Size intrinsic)
        : html_tag(doc), key(std::move(id)), size(intrinsic) {
        m_css.set_display(litehtml::display_inline_block);
    }
    bool is_replaced() const override { return true; }
    void parse_attributes() override {
        if (auto w = get_attr("width")) map_to_dimension_property(litehtml::_width_, w);
        if (auto h = get_attr("height")) map_to_dimension_property(litehtml::_height_, h);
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
public:
    explicit MediaElement(const litehtml::document::ptr& doc) : html_tag(doc) {
        m_css.set_display(litehtml::display_inline_block);
    }
    bool is_replaced() const override { return true; }
    void parse_attributes() override {
        if (auto w = get_attr("width")) map_to_dimension_property(litehtml::_width_, w);
        if (auto h = get_attr("height")) map_to_dimension_property(litehtml::_height_, h);
    }
};

// A picture that cannot be read is replaced by its alternative text, as in a
// browser. The icon of a link leaves a mark, so the link can still be followed.
class PictureElement final : public litehtml::html_tag {
    std::function<bool(const std::string&)> unreadable_;
    bool replaced_ = true;

    static bool shows_more(const litehtml::element& e, const litehtml::element* self, int depth = 0) {
        if (&e == self || depth > 64) return false;
        if (const auto* text = dynamic_cast<const litehtml::el_text*>(&e)) return !text->is_white_space();
        const std::string_view name = e.get_tagName();
        if (name == "img" || name == "svg" || name == "math" || name == "video" || name == "audio") return true;
        return std::ranges::any_of(e.children(), [&](const auto& c) { return shows_more(*c, self, depth + 1); });
    }
    std::string alternative() const {
        constexpr std::size_t longest = 480, longest_icon = 48;
        std::string text = get_attr("alt", "");
        const auto first = text.find_first_not_of(" \t\r\n\f");
        text = first == std::string::npos ? "" : text.substr(first, text.find_last_not_of(" \t\r\n\f") - first + 1);
        auto link = parent();
        for (int depth = 0; link && depth < 64 && link->tag() != litehtml::_a_; ++depth) link = link->parent();
        if (link && link->tag() == litehtml::_a_) {
            const bool followed = *link->get_attr("href", "");
            // Duokan icons carry the whole note in their alt.
            const bool note = !followed && attribute_has_token(link, "class", "duokan-footnote");
            if (note || (followed && text.size() > longest_icon) || (followed && text.empty()))
                return shows_more(*link, this) ? "" : "[*]";
        }
        if (text.size() > longest) {
            auto end = longest;
            while (end && (static_cast<unsigned char>(text[end]) & 0xC0) == 0x80) --end;
            text.resize(end);
            text += "\u2026";
        }
        return text;
    }

public:
    PictureElement(const litehtml::document::ptr& doc, std::function<bool(const std::string&)> unreadable)
        : html_tag(doc), unreadable_(std::move(unreadable)) {
        m_css.set_display(litehtml::display_inline_block);
    }
    bool is_replaced() const override { return replaced_; }
    // The tree is complete here, and author styles are still to come.
    void parse_attributes() override {
        if (const auto text = alternative(); !text.empty() && unreadable_(get_attr("src", ""))) {
            replaced_ = false;
            set_tagName("-tag-alt");
            appendChild(std::make_shared<litehtml::el_text>(text.c_str(), get_document()));
            return;
        }
        if (auto w = get_attr("width")) map_to_dimension_property(litehtml::_width_, w);
        if (auto h = get_attr("height")) map_to_dimension_property(litehtml::_height_, h);
        for (const auto side : {litehtml::_margin_left_, litehtml::_margin_right_})
            if (auto space = get_attr("hspace")) map_to_dimension_property(side, space);
        for (const auto side : {litehtml::_margin_top_, litehtml::_margin_bottom_})
            if (auto space = get_attr("vspace")) map_to_dimension_property(side, space);
        if (std::atoi(get_attr("border", "")) > 0) {
            map_to_pixel_length_property(litehtml::_border_width_, get_attr("border"));
            m_style.add_property(litehtml::_border_style_, "solid");
        }
    }
    void compute_styles(bool recursive) override {
        html_tag::compute_styles(recursive);
        if (replaced_) return;
        // The size was meant for the picture.
        const auto automatic = litehtml::css_length::predef_value(0);
        m_css.set_width(automatic);
        m_css.set_height(automatic);
        m_css.set_min_width(automatic);
        m_css.set_min_height(automatic);
        m_css.set_max_width(automatic);
        m_css.set_max_height(automatic);
    }
};

// What the parser and the CSS cascade ask of the host: fonts and their
// metrics, stylesheets, text segmentation. Boxes are laid out and painted
// elsewhere, so nothing here measures or draws.
class Container final : public litehtml::document_container {
public:
    Platform& platform;
    Scene scene;
    std::string base;
    const std::string chapter;
    std::size_t replaced_pictures = 0;
    // A missing lang means unknown, not Chinese. This matters for line
    // breaking, system font selection and contextual CJK punctuation.
    std::string document_language = "und";
    std::string active_language = document_language;
    float width, height;
    std::unordered_set<std::string> imported, warning_set;
    std::unordered_set<std::uint32_t> text_nodes;
    unsigned font_face_count = 0;
    const LayoutStageCallback* stage_ready = nullptr;

    Container(Platform& p, std::string b, float w, float h, std::string language,
              const LayoutStageCallback* stages = nullptr)
        : platform(p), base(std::move(b)), chapter(base),
          document_language(normalize_document_language(std::move(language))),
          width(w), height(h), stage_ready(stages) {
        platform.set_language(document_language);
    }
    std::optional<litehtml::writing_mode> writing_mode;
    std::optional<litehtml::writing_mode> page_writing_mode() const override { return writing_mode; }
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
        else if (name == "styles_computed") (*stage_ready)(LayoutStage::StylesComputed);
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
    void register_text_node(std::uint32_t id, const litehtml::string& text,
                            std::uint32_t html_begin, std::uint32_t html_end) override {
        if (id == 0 || html_begin > html_end || !text_nodes.insert(id).second)
            throw std::runtime_error("Invalid or duplicate DOM text node");
        if (scene.text_nodes.size() >= 1000000 || text.size() > 16U * 1024U * 1024U)
            throw std::runtime_error("DOM text node budget exceeded");
        scene.text_nodes.push_back({id, text, html_begin, html_end});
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
    bool unreadable(const std::string& source) {
        const auto first = source.find_first_not_of(" \t\r\n\f");
        const auto address = first == std::string::npos ? std::string()
            : source.substr(first, source.find_last_not_of(" \t\r\n\f") - first + 1);
        const auto path = address.empty() ? std::string() : platform.resolve(address, chapter);
        const auto size = path.empty() ? Box{} : platform.image_size(path);
        if (size.width > 0 && size.height > 0 && std::isfinite(size.width) && std::isfinite(size.height)) return false;
        if (++replaced_pictures > 4096) return false;
        if (scene.warnings.size() < 64) warn("Missing image: " + (path.empty() ? address : path).substr(0, 256));
        return true;
    }
    litehtml::uint_ptr create_font(const litehtml::font_description& d,
                                   const litehtml::document*, litehtml::font_metrics* fm) override {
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
        if (auto mark = detail::emphasis_mark(d.emphasis_style)) {
            // CSS Text Decoration draws emphasis marks with the element's font
            // settings scaled to 50%. Use that rule uniformly; glyph-specific
            // compensation belongs in a dedicated emphasis font, not layout.
            auto metric_font = create_platform_font(families, std::max(.01f, d.size / 2.f),
                                                    d.weight,
                                                    italic_match, 0, 0, {}, oblique, d.oblique_angle,
                                                    static_cast<std::uint8_t>(d.synthesis));
            fm->emphasis_height = metric_font.ascent + metric_font.descent;
            fm->emphasis_under = (d.emphasis_position & litehtml::text_emphasis_position_under) != 0;
            fm->emphasis_font = metric_font.id;
            if (d.emphasis_position & (litehtml::text_emphasis_position_left |
                                       litehtml::text_emphasis_position_right))
                warn("Horizontal text-emphasis ignores vertical side preference");
        }
        if (d.small_caps && (d.synthesis & 8U)) {
            // For a font without small capitals: its capitals, reduced. The
            // layout knows the faces and decides which of the two to use.
            auto plain = features;
            std::erase_if(plain, [](const FontFeature& f) { return f.tag == text::small_caps_feature || f.tag == text::capitals_to_small_caps_feature; });
            fm->small_caps_font = create_platform_font(families, std::max(.01f, d.size * text::small_caps_scale),
                                                       d.weight, italic_match, 0, d.letter_spacing, plain, oblique,
                                                       d.oblique_angle, static_cast<std::uint8_t>(d.synthesis)).id;
        }
        fm->font_size = d.size;
        fm->ascent = f.ascent; fm->descent = f.descent;
        fm->height = f.ascent + f.descent; fm->x_height = f.x_height; fm->ch_width = f.zero_width;
        fm->draw_spaces = true;
        fm->sub_shift = d.size / 5; fm->super_shift = d.size / 3;
        return f.id;
    }
    void delete_font(litehtml::uint_ptr) override {}
    litehtml::pixel_t pt_to_px(float p) const override { return p * 96 / 72; }
    litehtml::pixel_t device_pixel_ratio() const override { return platform.device_scale(); }
    litehtml::pixel_t get_default_font_size() const override { return 16; }
    std::string format_counter(litehtml::list_style_type type, int value) override {
        return typeset::format_counter(type, value);
    }
    // The platform's sans family when the publication does not choose one.
    const char* get_default_font_name() const override { return "sans-serif"; }
    void set_base_url(const char* url) override { base = resolve(url, base.c_str()); }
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
    litehtml::element::ptr create_svg(const std::string& source, const litehtml::string_map&,
                                     const litehtml::document::ptr& doc) override {
        if (scene.svgs.size() >= 4096) throw std::length_error("Inline SVG count exceeds budget");
        decltype(bookcore::svg::size(source)) dimensions{};
        std::string valid = source;
        try {
            dimensions = bookcore::svg::size(source);
        } catch (const std::invalid_argument&) {
            // A drawing that cannot be read leaves a dot, not a lost chapter.
            const std::string note = "Unreadable inline SVG left out";
            if (scene.warnings.size() < 64 && std::ranges::find(scene.warnings, note) == scene.warnings.end())
                scene.warnings.push_back(note);
            valid = "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"1\" height=\"1\"/>";
            dimensions = bookcore::svg::size(valid);
        }
        auto key = "inline-svg:" + std::to_string(scene.svgs.size());
        scene.svgs.push_back({key, std::move(valid), base});
        return std::make_shared<SvgElement>(doc, key, dimensions);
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
        if (name == "audio" || name == "video") return std::make_shared<MediaElement>(doc);
        if (name == "img")
            return std::make_shared<PictureElement>(doc, [this](const std::string& source) { return unreadable(source); });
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
    std::vector<litehtml::string> grapheme_clusters(const litehtml::string& text) override {
        return bookcore::html::grapheme_clusters(text, active_language);
    }

    void link(const std::shared_ptr<litehtml::document>&, const litehtml::element::ptr&) override {}
};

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
} // namespace

std::string detail::reading_language(const std::string& value) {
    return normalize_document_language(value);
}

// Comments and CDATA sections paint nothing. The DOM reader walks elements,
// so they are dropped from its private document; text on either side stays in
// separate text nodes with unchanged offsets.
static void drop_comments(const litehtml::element::ptr& root, Platform& platform) {
    std::vector<litehtml::element::ptr> stack{root}, drop;
    std::size_t visited = 0;
    while (!stack.empty()) {
        if ((++visited & 4095) == 0) platform.check_cancelled();
        const auto element = std::move(stack.back());
        stack.pop_back();
        drop.clear();
        for (const auto& child : element->children()) {
            if (std::dynamic_pointer_cast<litehtml::el_comment>(child) ||
                std::dynamic_pointer_cast<litehtml::el_cdata>(child))
                drop.push_back(child);
            else
                stack.push_back(child);
        }
        for (const auto& child : drop) element->removeChild(child);
    }
}

void detail::with_styled_document(const std::string& source, const std::string& path,
                                float w, float h, Platform& platform,
                                const std::string& reader_styles, const std::string& language,
                                const LayoutStageCallback& stages, const DomVisitor& visitor,
                                std::optional<WritingMode> writing_mode) {
    validate_viewport(source, w, h, platform, reader_styles);
    Container container(platform, path, w, h, language, &stages);
    if (writing_mode)
        container.writing_mode = *writing_mode == WritingMode::VerticalRl ? litehtml::writing_mode_vertical_rl :
                                 *writing_mode == WritingMode::VerticalLr ? litehtml::writing_mode_vertical_lr :
                                                                            litehtml::writing_mode_horizontal_tb;
    // Pagination preferences belong to the book layout policy. Keep them
    // in the UA cascade so authors and readers can explicitly select auto.
    static const std::string default_styles = litehtml::master_css +
        "\n[hidden] { display: none }"
        "\nh1,h2,h3,h4,h5,h6,caption { break-after: avoid; break-inside: avoid }";
    const auto html = html_from_xhtml(source, path);
    auto doc = litehtml::document::createFromString(
        litehtml::estring(html ? *html : source, litehtml::encoding::utf_8), &container,
        default_styles, reader_styles);
    if (!doc || !doc->root()) throw std::runtime_error("HTML parsing failed");
    platform.check_cancelled();
    drop_comments(doc->root(), platform);
    // ::first-letter splits its text node into an inline wrapper that keeps
    // the original DOM node and source offsets.
    if (auto root = std::dynamic_pointer_cast<litehtml::html_tag>(doc->root()))
        root->materialize_first_letters();
    platform.check_cancelled();
    if (stages) stages(LayoutStage::DocumentCreated);
    visitor(doc->root(), std::move(container.scene), container.document_language);
}

bool detail::placeholder_audio(const litehtml::element::ptr& element) {
    return element->tag() == litehtml::_id("audio") && has_adjacent_standard_audio(element);
}

std::optional<std::string> detail::emphasis_mark(std::string style) {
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

bool detail::inline_svg_info(const litehtml::element& element, std::string& key, Box& intrinsic) {
    const auto* svg = dynamic_cast<const SvgElement*>(&element);
    if (!svg) return false;
    key = svg->key;
    intrinsic = {0, 0, svg->size.width, svg->size.height};
    return true;
}

std::vector<TextNode> extract_text_nodes(const std::string& source, const std::string& path,
                                         Platform& host) {
    // Text nodes are registered while the DOM is built; the viewport only
    // satisfies the container. No render pass runs.
    constexpr float width = 360, height = 600;
    detail::EmbeddedImages platform(host);
    validate_viewport(source, width, height, platform, {});
    Container container(platform, path, width, height, {});
    const auto html = detail::html_from_xhtml(source, path);
    auto doc = litehtml::document::createFromString(
        litehtml::estring(html ? *html : source, litehtml::encoding::utf_8), &container, litehtml::master_css, {});
    if (!doc) throw std::runtime_error("HTML parsing failed");
    platform.check_cancelled();
    return std::move(container.scene.text_nodes);
}
} // namespace bookcore::html
