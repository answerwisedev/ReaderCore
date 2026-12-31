#include "html_page_dom_internal.h"
#include "html_chapter_request.h"
#include "html_page_list.h"
#include "html_page_math_dom.h"
#include "html_page_table_dom.h"
#include "html_text.h"
#include "book/core/bidi_engine.h"
#include <set>
#include <algorithm>
#include <array>
#include <cmath>
#include <iterator>
#include <stdexcept>
#include <unordered_set>
#include <utility>

namespace bookcore::html::typeset {
namespace {
using namespace dom;

bool has_token(const Element& e, const char* attr, std::string_view token) {
    const auto* raw = e->get_attr(attr);
    if (!raw) return false;
    const auto value = litehtml::lowcase(raw);
    const std::string_view words(value);
    constexpr auto spaces = " \n\t\r\f";
    auto at = words.find_first_not_of(spaces);
    while (at != words.npos) {
        const auto end = words.find_first_of(spaces, at);
        if (words.substr(at, end - at) == token) return true;
        if (end == words.npos) break;
        at = words.find_first_not_of(spaces, end);
    }
    return false;
}

bool is_note(const Element& e) {
    return has_token(e, "epub:type", "footnote") || has_token(e, "role", "doc-footnote");
}

// Any element that readers show as a note: its anchor carries its text.
bool names_note(const Element& e) {
    return is_note(e) || has_token(e, "epub:type", "endnote") || has_token(e, "role", "doc-endnote") ||
           has_token(e, "class", "footnote") || has_token(e, "class", "endnote") ||
           has_token(e, "class", "duokan-footnote-item");
}

constexpr std::size_t note_preview_limit = 64 * 1024;

void resolve_columns(Axes& axes, const Element& root, const Element& body, const PageOptions& options) {
    constexpr std::size_t limit = 64;
    const auto& host = options.columns;
    if (host && (host->count > limit || !std::isfinite(host->width) || host->width < 0 ||
        (host->gap && (!std::isfinite(*host->gap) || *host->gap < 0)) ||
        (host->fill && *host->fill != ColumnFill::Auto && *host->fill != ColumnFill::Balance &&
                       *host->fill != ColumnFill::BalanceAll)))
        throw std::invalid_argument("Invalid column options");
    if (options.continuous) return;

    // Layout combines html and body into one viewport. Prefer an explicit body
    // track definition (including an auto reset), otherwise use the root.
    const auto tag = std::dynamic_pointer_cast<litehtml::html_tag>(body);
    const auto has = [&](litehtml::string_id property) { return tag && tag->has_property(property); };
    const auto& owner = !has(litehtml::_column_count_) && !has(litehtml::_column_width_) &&
                        root->css().has_columns() ? root : body;
    const auto& css = owner->css();
    const auto extent = axes.full_inline_size();
    const auto& gap_style = has(litehtml::_column_gap_) ? body->css() : css;
    const auto gap = host && host->gap ? *host->gap : resolved_length(gap_style.get_column_gap_length(), extent);
    auto count = host ? host->count : static_cast<std::size_t>(css.get_column_count());
    const auto width = host ? host->width : resolved_length(css.get_column_width(), extent);
    if (width > 0) {
        // Both the width and gap can be arbitrarily large CSS lengths.
        // Bound the quotient before converting it to an integer.
        const auto fit = std::floor((double(extent) + gap) / (double(width) + gap));
        const auto tracks = static_cast<std::size_t>(std::clamp(fit, 1., double(limit)));
        count = count ? std::min(count, tracks) : tracks;
    }
    while (count > 1 && gap * (count - 1) >= extent) --count;
    if (count <= 1) return;
    axes.columns = count;
    axes.column_gap = gap;
    axes.reverse_columns = body->css().get_direction() == litehtml::direction_rtl;
    auto fill = keyword(body, "column-fill");
    if (fill == "inherit" || (fill.empty() && owner == root)) fill = keyword(root, "column-fill");
    axes.column_fill = fill == "auto" ? ColumnFill::Auto :
                       fill == "balance-all" ? ColumnFill::BalanceAll : ColumnFill::Balance;
    if (host && host->fill) axes.column_fill = *host->fill;
    const auto& rule = (has(litehtml::_column_rule_style_) ? body->css() : css).get_column_rule();
    if (css.get_visibility() == litehtml::visibility_visible) axes.column_rule = border_rule(rule);
}

WritingMode writing(const Element& element, WritingMode inherited) {
    const auto mode = keyword(element, "writing-mode");
    if (mode == "vertical-rl") return WritingMode::VerticalRl;
    if (mode == "vertical-lr") return WritingMode::VerticalLr;
    if (mode == "horizontal-tb" || mode == "initial") return WritingMode::HorizontalTb;
    return inherited;
}

// A label is one short run: "1." of an item from right to left shows its
// period on the left, and letters of its own direction are shaped in it.
void order_label(typeset::ListMarker& marker, bool rtl) {
    auto& label = marker.text;
    if (!rtl || label.empty()) return;
    const auto analysis = text::BidiAnalysis::analyze(label, text::BaseDirection::AutoLeftToRight);
    marker.rtl = !analysis.paragraphs().empty() && (analysis.paragraphs().front().base_level & 1U);
    if (!marker.rtl && label.size() > 1 && label.back() == '.')
        std::rotate(label.begin(), label.end() - 1, label.end());
}

bool heading_tag(std::string_view name) {
    return name.size() == 2 && name[0] == 'h' && name[1] >= '1' && name[1] <= '6';
}

// Diagnostic contract (plan §3.6): every computed style the layout ignores or
// approximates is reported, naming the property. Rejections are thrown
// elsewhere; these are the styles the layout still renders without.
void note_approximations(const Element& e, std::set<std::string>& out, const InlineRuns& runs, int depth = 0) {
    const auto& painted = runs.painted_backgrounds;
    const auto& borders = runs.painted_borders;
    if (depth > 512 || out.size() >= 16) return;
    const auto& css = e->css();
    if (css.get_display() == litehtml::display_none) return;
    if (const auto tag = std::dynamic_pointer_cast<litehtml::html_tag>(e);
        tag && tag->has_first_line_style() && !runs.first_lines.contains(e.get()))
        out.insert("Approximated style: ::first-line not applied");
    const auto& bg = css.get_bg();
    const int layers = painted.contains(e.get()) ? 0 : static_cast<int>(bg.m_image.size());
    for (int i = 0; i < layers; ++i) {
        if (bg.m_image[i].is_empty()) continue;
        switch (bg.get_layer_type(i)) {
        case litehtml::background::type_image:
            out.insert("Approximated style: background-image not painted"); break;
        case litehtml::background::type_linear_gradient:
        case litehtml::background::type_radial_gradient:
        case litehtml::background::type_conic_gradient:
            out.insert("Approximated style: background gradient not painted"); break;
        default: break;
        }
    }
    if (!css.get_border_image().source.empty() && !painted.contains(e.get()) && !borders.contains(e.get()))
        out.insert("Approximated style: border-image not painted");
    if (depth && css.has_columns() && !runs.column_boxes.contains(e.get()))
        out.insert("Approximated style: columns of a nested box shown as one");
    {
        const auto& b = css.get_borders();
        const bool inline_box = css.get_display() == litehtml::display_inline;
        // Groove, ridge, inset and outset are shaded per side.
        bool sides = false;
        if (inline_box && e->get_tagName() != std::string_view("br")) {
            const auto& p = css.get_padding();
            const bool vertical = keyword(e, "writing-mode").starts_with("vertical");
            const auto& start = vertical ? b.top : b.left;
            const auto& end = vertical ? b.bottom : b.right;
            for (const auto* side : {&start, &end})
                if (side->style != litehtml::border_style_none && side->style != litehtml::border_style_hidden &&
                    side->width.val() > 0)
                    sides = true;
            if ((vertical ? p.top : p.left).val() > 0 || (vertical ? p.bottom : p.right).val() > 0) sides = true;
        }
        // Laid out in horizontal text.
        if (sides && keyword(e, "writing-mode").starts_with("vertical"))
            out.insert("Approximated layout: inline box start and end borders and padding ignored");
        // Rounded corners matter only where the box paints something.
        const auto& r = b.radius;
        const bool rounded = r.top_left_x.val() > 0 || r.top_right_x.val() > 0 || r.bottom_right_x.val() > 0 ||
                             r.bottom_left_x.val() > 0 || r.top_left_y.val() > 0 || r.top_right_y.val() > 0 ||
                             r.bottom_right_y.val() > 0 || r.bottom_left_y.val() > 0;
        bool bordered = false;
        for (const auto* side : {&b.top, &b.right, &b.bottom, &b.left})
            bordered |= side->style != litehtml::border_style_none && side->style != litehtml::border_style_hidden &&
                        side->width.val() > 0 && side->color.alpha;
        const bool layered = std::ranges::any_of(css.get_bg().m_image, [](const auto& i) { return !i.is_empty(); });
        const bool fragments = css.get_display() == litehtml::display_inline &&
                               !keyword(e, "writing-mode").starts_with("vertical");
        if (rounded && !fragments && (bordered || css.get_bg().m_color.alpha || layered) && !runs.rounded_boxes.contains(e.get()))
            out.insert("Approximated style: border-radius corners painted square");
    }
    // Outer shadows of images and main-story boxes are painted (M3 A);
    // inset shadows and other boxes are not yet.
    if (const auto tag = tag_name(e); !css.get_box_shadows().empty() && !runs.shadowed_boxes.contains(e.get()) &&
        !((tag == "img" || tag == "svg") && typeset::read_shadows(*e)) &&
        (css.get_display() != litehtml::display_inline || replaced_inline(e) ||
         keyword(e, "writing-mode").starts_with("vertical")))
        out.insert("Approximated style: box-shadow not painted");
    const auto excess = [&](const auto& shadows, const char* kind) {
        if (shadows.size() > 64) out.insert(std::string(kind) + " shadow layer budget exceeded");
        else if (std::ranges::any_of(shadows, [](const auto& s) { return !typeset::reasonable_shadow(s); }))
            out.insert(std::string(kind) + " shadow geometry budget exceeded");
    };
    excess(css.get_box_shadows(), "Box");
    excess(css.get_text_shadows(), "Text");
    if (css.get_opacity() < 1 && !runs.faded_boxes.contains(e.get())) out.insert("Approximated style: opacity not applied");
    const auto display = css.get_display();
    if ((display == litehtml::display_flex || display == litehtml::display_inline_flex) &&
        !runs.flex_rows.contains(e.get())) {
        const auto direction = css.get_flex_direction();
        std::size_t items = 0;
        for (const auto& child : e->children()) {
            if (const auto text = std::dynamic_pointer_cast<litehtml::el_text>(child)) {
                if (!text->is_space()) ++items;
            } else if (child->css().get_display() != litehtml::display_none) ++items;
        }
        if (items > 1 && (direction == litehtml::flex_direction_row ||
                          direction == litehtml::flex_direction_row_reverse))
            out.insert("Approximated layout: display:flex row items stacked as blocks");
    }
    const auto name = tag_name(e);
    // Replaced elements are inline-block in the UA sheet; the layout sizes them itself.
    const bool replaced = name == "img" || name == "svg" || name == "math" || name == "video" ||
                          name == "audio" || name == "object" || name == "iframe" || name == "embed" ||
                          name == "input" || name == "button" || name == "select" || name == "textarea";
    if (display == litehtml::display_inline_block && !replaced) {
        const auto& p = css.get_padding();
        const bool sized = !css.get_width().is_predefined() || !css.get_height().is_predefined() ||
                           css.get_borders().is_visible() ||
                           p.left.val() || p.right.val() || p.top.val() || p.bottom.val();
        if (sized && !runs.atomic_boxes.contains(e.get()))
            out.insert("Approximated layout: inline-block width, height, padding and border ignored");
    }
    for (const auto& child : e->children())
        if (!std::dynamic_pointer_cast<litehtml::el_text>(child)) note_approximations(child, out, runs, depth + 1);
}

// An author canvas has to be exact. Report what is not laid out and has no
// diagnostic elsewhere: clipping.
void check_canvas(const Element& e, std::set<std::string>& out, const InlineRuns& runs, unsigned depth = 0) {
    if (depth > 512) throw std::length_error("DOM nesting limit exceeded");
    const auto& css = e->css();
    const auto name = tag_name(e);
    if (css.get_display() == litehtml::display_none) return;
    if (name != "html" && name != "body" && name != "img" && name != "svg" && name != "table") {
        const bool atomic = css.get_display() == litehtml::display_inline_block ||
                            css.get_position() == litehtml::element_position_absolute ||
                            css.get_position() == litehtml::element_position_fixed;
        if (css.get_overflow() != litehtml::overflow_visible && !atomic && !runs.clipped_boxes.contains(e.get()) &&
            (!css.get_height().is_predefined() || !css.get_max_height().is_predefined()))
            out.insert("Approximated layout: fixed page overflow clipping");
    }
    for (const auto& child : e->children())
        if (!std::dynamic_pointer_cast<litehtml::el_text>(child)) check_canvas(child, out, runs, depth + 1);
}

// The inline box litehtml materializes for ::first-letter.
bool first_letter_box(const Element& e) {
    return e->get_attr("data-litehtml-first-letter") != nullptr;
}

} // namespace

namespace dom {

std::string keyword(const Element& element, const char* name) {
    auto tag = std::dynamic_pointer_cast<litehtml::html_tag>(element);
    return tag ? tag->keyword(litehtml::_id(name)) : std::string{};
}

std::string inherited_keyword(Element element, const char* name) {
    for (; element; element = element->parent()) {
        const auto value = keyword(element, name);
        if (value == "initial") break;
        if (!value.empty() && value != "inherit" && value != "unset") return value;
    }
    return {};
}

bool replaced_inline(const Element& e) {
    const auto name = tag_name(e);
    return name == "img" || name == "svg" || name == "math" || name == "video" || name == "audio" ||
           name == "object" || name == "iframe" || name == "embed" || name == "input" || name == "button" ||
           name == "select" || name == "textarea";
}

std::string tag_name(const Element& element) {
    const auto* tag = element->get_tagName();
    return tag ? litehtml::lowcase(tag) : "";
}

ForcedBreak forced_break(litehtml::css_fragmentation_break rule) {
    if (litehtml::is_forced_fragmentation_break(rule)) return detail::page_side(rule);
    return {};
}

void fragment_style(Block& b, const litehtml::css_properties& css, bool columns) {
    const auto avoid = [columns](litehtml::css_fragmentation_break value) {
        return value == litehtml::fragmentation_break_avoid ||
               (columns && value == litehtml::fragmentation_break_avoid_column);
    };
    b.force_before = forced_break(css.get_break_before());
    b.force_after = forced_break(css.get_break_after());
    b.column_before = columns && css.get_break_before() == litehtml::fragmentation_break_column;
    b.column_after = columns && css.get_break_after() == litehtml::fragmentation_break_column;
    b.avoid_before = avoid(css.get_break_before());
    b.avoid_after = avoid(css.get_break_after());
    b.avoid_inside = avoid(css.get_break_inside());
}

void take_before(Block& first, Block& parent) {
    if (!first.force_before) first.force_before = parent.force_before;
    first.column_before = !first.force_before && (first.column_before || parent.column_before);
    first.avoid_before = !first.force_before && !first.column_before && (first.avoid_before || parent.avoid_before);
    parent.force_before.reset();
    parent.column_before = parent.avoid_before = false;
}

static void align_inline(detail::InlineAlign& out, const Element& e, const Style& style, const Style& around) {
    out.align = image_align(e->css().get_vertical_align());
    out.baseline_shift = style.baseline_shift;
    // The content area of the text around, not its em box.
    out.text_ascent = around.size * (around.ascent > 0 ? around.ascent + (around.area - 1) / 2 : 1.f);
    out.text_descent = around.size * (around.ascent > 0 ? around.area : 1.f) - out.text_ascent;
    if (const auto parent = e->parent()) out.x_height = parent->css().get_font_metrics().x_height;
}

static void frame_effects(InlineFrame& frame, const Element& e, const Style& parent) {
    const auto& css = e->css();
    frame.around = parent.decorations;
    frame.rtl = css.get_direction() == litehtml::direction_rtl;
    if (const auto outline = border_rule(css.get_outline()); outline.size > 0) {
        typeset::BoxDecoration look;
        look.outline = outline;
        look.outline_offset = css.get_outline_offset();
        look.outline_shape = typeset::read_outline(*e);
        frame.look = std::make_shared<const typeset::BoxDecoration>(std::move(look));
    }
    if (css.get_box_shadows().empty() || replaced_inline(e)) return;
    frame.shadows = typeset::read_shadows(*e, typeset::ShadowKind::Outer);
    frame.inner_shadows = typeset::read_shadows(*e, typeset::ShadowKind::Inset);
}

Style style_of(const Element& e, const Style& parent, bool inline_bg) {
    const auto& css = e->css();
    auto value = keyword(e, "text-orientation");
    if (value.empty() || value == "inherit" || value == "unset") value = parent.orientation;
    const auto color = css_color(css.get_color());
    const auto hyphens = css.get_hyphens() == litehtml::hyphens_none ? Hyphens::None :
                         css.get_hyphens() == litehtml::hyphens_auto ? Hyphens::Auto : Hyphens::Manual;
    const auto ws = [&] {
        switch (css.get_white_space()) {
        case litehtml::white_space_pre: return WhiteSpace::Pre;
        case litehtml::white_space_pre_wrap: return WhiteSpace::PreWrap;
        case litehtml::white_space_pre_line: return WhiteSpace::PreLine;
        case litehtml::white_space_nowrap: return WhiteSpace::Nowrap;
        default: return WhiteSpace::Normal;
        }
    }();
    const auto spacing = keyword(e, "text-spacing-trim");
    const auto space_all = spacing.empty() || spacing == "inherit" || spacing == "unset" ?
                           parent.space_all : spacing == "space-all";
    const bool hidden = css.get_visibility() != litehtml::visibility_visible;
    const std::uint32_t own_bg = (inline_bg && !hidden) ? css_color(css.get_bg().m_color) : 0;
    const std::uint32_t bg = inline_bg ? ((own_bg >> 24) ? own_bg : parent.background) : 0;
    float baseline_shift = 0;
    if (inline_bg) {
        baseline_shift = parent.baseline_shift + static_cast<float>(css.get_vertical_align_shift());
        if (css.get_vertical_align() == litehtml::va_super) baseline_shift += parent.size * 0.35f;
        else if (css.get_vertical_align() == litehtml::va_sub) baseline_shift -= parent.size * 0.20f;
    }
    const auto transform = [&] {
        switch (css.get_text_transform()) {
        case litehtml::text_transform_uppercase: return TextTransform::Uppercase;
        case litehtml::text_transform_lowercase: return TextTransform::Lowercase;
        case litehtml::text_transform_capitalize: return TextTransform::Capitalize;
        default: return TextTransform::None;
        }
    }();
    const auto& metrics = css.get_font_metrics();
    // Nested relative sizes multiply without end.
    const float em = std::clamp(float(css.get_font_size()), 0.f, 4096.f);
    const float ascent = em > 0 && metrics.ascent + metrics.descent > 0 ?
        .5f + (metrics.ascent - metrics.descent) / (2 * em) : 0.f;
    const float area = ascent > 0 ? (metrics.ascent + metrics.descent) / em : 1.f;
    float offset = inline_bg ? parent.offset : 0.f, slide = inline_bg ? parent.slide : 0.f;
    if (inline_bg && css.get_position() == litehtml::element_position_relative &&
        css.get_display() == litehtml::display_inline) {
        // The size of the containing block is not known here: percentages of
        // it count as zero, as they do for its usual automatic height.
        const auto& o = css.get_offsets();
        const auto shift = [](const litehtml::css_length& a, const litehtml::css_length& b) {
            const auto set = [](const litehtml::css_length& l) {
                return !l.is_predefined() && l.units() != litehtml::css_units_percentage;
            };
            return set(a) ? float(a.val()) : set(b) ? -float(b.val()) : 0.f;
        };
        offset += shift(o.top, o.bottom);
        slide += css.get_direction() == litehtml::direction_rtl ? -shift(o.right, o.left) : shift(o.left, o.right);
    }
    auto frame = inline_bg ? parent.frame : nullptr;
    if (inline_bg && !hidden && css.get_display() == litehtml::display_inline) {
        const auto& b = css.get_borders();
        InlineFrame own{border_rule(b.top, detail::RuleSide::Top), border_rule(b.right, detail::RuleSide::Right), border_rule(b.bottom, detail::RuleSide::Bottom),
                    border_rule(b.left, detail::RuleSide::Left),
                        resolved_insets(css.get_padding(), 0), nullptr, own_bg, typeset::read_rounded(*e), parent.frame,
                        em, ascent, area, baseline_shift, offset, slide,
                        resolved_length(css.get_margins().left, 0, 0), resolved_length(css.get_margins().right, 0, 0), {}};
        // Start and end padding and borders take inline space even when
        // nothing is painted there (M3 A).
        if ((own.top.size > 0 && (own.top.color >> 24)) || (own.bottom.size > 0 && (own.bottom.color >> 24)) ||
            own.left.size > 0 || own.right.size > 0 ||
            own.padding.left > 0 || own.padding.right > 0 || own.margin_left != 0 || own.margin_right != 0 ||
            (own_bg >> 24) || border_rule(css.get_outline()).size > 0 ||
            (!css.get_box_shadows().empty() && !replaced_inline(e))) {
            own.id = target_id(*e);
            frame_effects(own, e, parent);
            frame = std::make_shared<const InlineFrame>(std::move(own));
        }
    }
    auto fade = inline_bg ? parent.fade : nullptr;
    if (const auto tag = tag_name(e); inline_bg && !hidden && css.get_opacity() < 1 &&
        (css.get_display() == litehtml::display_inline || tag == "img" || tag == "svg"))
        fade = std::make_shared<const Fade>(Fade{std::max(0.f, float(css.get_opacity())), std::move(fade)});
    auto decorations = hidden ? nullptr : read_decorations(*e, parent.decorations, baseline_shift);
    auto emphasis = hidden ? nullptr : read_emphasis(*e, parent.emphasis);
    // text-shadow is inherited: reuse the parent's layers when equal, so
    // spans across elements still merge.
    TextShadows shadows;
    if (const auto& list = css.get_text_shadows(); !list.empty() && !hidden) {
        std::vector<TextShadowLayer> layers;
        if (list.size() <= 64) for (const auto& s : list) {
            const float x = s.x.val(), y = s.y.val(), blur = s.blur.val();
            if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(blur) || std::abs(x) > 100000 ||
                std::abs(y) > 100000 || blur < 0 || blur > 256)
                continue;
            layers.push_back({x, y, blur, s.color.is_current_color ? 0u : css_color(s.color),
                              s.color.is_current_color});
        }
        if (!layers.empty()) {
            if (parent.shadows && *parent.shadows == layers) shadows = parent.shadows;
            else shadows = std::make_shared<const std::vector<TextShadowLayer>>(std::move(layers));
        }
    }
    return {static_cast<std::uint32_t>(css.get_font()), color, em,
            float(css.line_height().computed_value), value, e->language(), hyphens, ws, space_all,
            hidden, bg, std::move(decorations), std::move(emphasis), baseline_shift, transform, std::move(frame), std::move(shadows), offset,
            ascent, area, css.get_word_spacing().is_predefined() ? 0.f : float(css.get_word_spacing().val()), slide,
            css.line_height().css_value.is_predefined(), std::move(fade),
            static_cast<std::uint32_t>(metrics.small_caps_font),
            css.get_font_variant() == litehtml::font_variant_all_small_caps};
}

void check_supported(const Element& e, WritingMode mode, bool allow_float, bool placed) {
    const auto ws = e->css().get_white_space();
    if (ws != litehtml::white_space_normal && ws != litehtml::white_space_pre &&
        ws != litehtml::white_space_pre_wrap && ws != litehtml::white_space_pre_line &&
        ws != litehtml::white_space_nowrap)
        throw UnsupportedLayout("Unsupported white-space value");
    if (writing(e, mode) != mode) throw UnsupportedLayout("Layout requires one writing mode here");
    if (!allow_float && e->css().get_float() != litehtml::float_none)
        throw UnsupportedLayout("Layout does not support a float here");
    if (placed) return;
    switch (e->css().get_position()) {
    case litehtml::element_position_static: break;
    case litehtml::element_position_relative: break;  // painted shifted, see relative_shift
    case litehtml::element_position_absolute: throw UnsupportedLayout("Layout requires unpositioned text: absolute");
    case litehtml::element_position_fixed: throw UnsupportedLayout("Layout requires unpositioned text: fixed");
    }
}

Combine combination(const Element& element, Combine inherited) {
    const auto value = keyword(element, "text-combine-upright");
    if (value.empty() || value == "inherit" || value == "unset") return inherited;
    if (value == "initial" || value == "none") return {};
    const auto limit = value == "all" ? 1 : value.back() - '0';
    return limit == inherited.limit ? inherited : Combine{limit, element.get()};
}

} // namespace dom

namespace {

// ::before and ::after are boxes like any other. litehtml expands content:
// strings, counters, quotes and attr() into their text children. The text has
// no place in the source: it is painted, not selected or searched.
bool generated_box(const litehtml::element& e) {
    const std::string_view name = e.get_tagName();
    return name == "-tag-before" || name == "-tag-after" || name == "-tag-alt";
}

// The text in place of a picture that cannot be read.
bool alternative_text(const Element& e) { return tag_name(e) == "-tag-alt"; }

// A box of content:"" that paints nothing and takes no room.
bool nothing_generated(const Element& e) {
    if (!generated_box(*e)) return false;
    const auto& css = e->css();
    if (css.get_display() == litehtml::display_none) return true;
    std::string text;
    for (const auto& part : e->children()) {
        if (!std::dynamic_pointer_cast<litehtml::el_text>(part)) return false;
        part->get_text(text);
    }
    if (!text.empty()) return false;
    const auto any = [](const auto& o) {
        return std::ranges::any_of(std::array{&o.left, &o.right, &o.top, &o.bottom}, [](auto* l) { return l->val() != 0; });
    };
    return css.get_clear() == litehtml::clear_none && !css.get_bg().m_color.alpha && !css.get_borders().is_visible() &&
           css.get_box_shadows().empty() && !any(css.get_padding()) && !any(css.get_margins()) &&
           css.get_width().is_predefined() && css.get_height().is_predefined() &&
           std::ranges::all_of(css.get_bg().m_image, [](const auto& i) { return i.is_empty(); });
}

void append_generated(std::vector<Span>& spans, const litehtml::el_text& part, const Style& style, InlineRuns& runs) {
    std::string text;
    part.get_text(text);
    if (text.empty()) return;
    runs.generated_bytes += text.size();
    if (text.size() > 4096 || runs.generated.size() >= 65536 || runs.generated_bytes > 4 * 1024 * 1024)
        throw std::length_error("Generated content budget exceeded");
    // A counter and the string after it are one run of text.
    if (!spans.empty() && spans.back().generated && spans.back().style == style && spans.back().begin == 0 &&
        spans.back().node == typeset::generated_node_base + runs.generated.size() - 1) {
        runs.generated.back().text += text;
        spans.back().end = static_cast<std::uint32_t>(runs.generated.back().text.size());
        return;
    }
    const auto id = typeset::generated_node_base + static_cast<std::uint32_t>(runs.generated.size());
    Span span{id, 0, static_cast<std::uint32_t>(text.size()), style};
    span.generated = true;
    runs.generated.push_back({id, std::move(text), 0, 0});
    spans.push_back(std::move(span));
}

void append_span(std::vector<Span>& spans, const litehtml::el_text& text, const Style& style,
                 Combine combine, InlineRuns& runs) {
    if (!(style.size > 0)) return;
    if (const auto parent = text.parent(); !text.source_node() && parent && generated_box(*parent))
        return append_generated(spans, text, style, runs);
    if (!text.source_node() || text.source_begin() == text.source_end()) return;
    const auto length = text.source_end() - text.source_begin();
    const auto add = [&](std::size_t first, std::size_t end, bool cell) {
        if (first == end) return;
        const auto begin = text.source_begin() + static_cast<std::uint32_t>(first);
        const auto stop = text.source_begin() + static_cast<std::uint32_t>(end);
        if (!cell && !spans.empty() && !spans.back().combine && spans.back().node == text.source_node() &&
            spans.back().end == begin && spans.back().style == style) spans.back().end = stop;
        else {
            // Alternating digits and letters can expand one text node
            // into a span per byte, each with its own inherited language.
            if (combine.limit) {
                runs.expanded_bytes += sizeof(Span) + style.language.size() + style.orientation.size();
                if (runs.expanded_bytes > 64 * 1024 * 1024)
                    throw std::length_error("Vertical source span budget exceeded");
            }
            spans.push_back({text.source_node(), begin, stop, style, cell});
        }
    };
    if (!combine.limit) {
        runs.previous_owner = nullptr;
        return add(0, length, false);
    }
    if (length > 256 * 1024) throw std::length_error("Paragraph exceeds 256 KiB");
    std::string value;
    text.get_text(value);
    if (value.size() != length) throw std::invalid_argument("Mismatched vertical source text");
    // CSS Writing Modes 4 §9.1.1: a box boundary alone cannot cause
    // either half of one candidate sequence to combine. Remember even
    // rejected overlong runs, but never join separate DOM node ids.
    const auto adjacent = runs.previous_owner == combine.owner && runs.previous_span < spans.size() &&
                          spans.back().node == runs.previous_node && spans[runs.previous_span].node == runs.previous_node;
    runs.previous_owner = nullptr;
    runs.previous_node = text.source_node();
    std::size_t cursor = 0;
    const auto candidate = [&](std::size_t first, std::size_t end) {
        const auto all = combine.limit == 1;
        const auto interrupted = (!first || all) && adjacent;
        if (interrupted) spans[runs.previous_span].combine = false;
        add(cursor, first, false);
        add(first, end, !interrupted && (all || end - first <= std::size_t(combine.limit)));
        if (all || end == length) {
            runs.previous_owner = combine.owner;
            runs.previous_span = spans.size() - 1;
        }
        cursor = end;
    };
    if (combine.limit == 1) {
        constexpr auto spaces = " \t\n\r\f";
        const auto first = value.find_first_not_of(spaces);
        if (first != value.npos) candidate(first, value.find_last_not_of(spaces) + 1);
        else if (adjacent) {
            spans[runs.previous_span].combine = false;
            runs.previous_owner = combine.owner;
            runs.previous_span = spans.size();
        }
    } else if (value.find_first_of("0123456789") != value.npos) {
        // A keycap emoji or a digit with a combining mark is not an
        // isolated ASCII digit. Never split its extended grapheme cluster.
        std::size_t first = 0, offset = 0;
        for (const auto& cluster : grapheme_clusters(value, style.language)) {
            if (cluster.size() != 1 || cluster[0] < '0' || cluster[0] > '9') {
                if (first != offset) candidate(first, offset);
                first = offset + cluster.size();
            }
            offset += cluster.size();
        }
        if (first != offset) candidate(first, offset);
    }
    add(cursor, length, false);
}

std::pair<std::string_view, std::string_view> controls_for(const Element& child) {
    const bool rtl = child->css().get_direction() == litehtml::direction_rtl;
    switch (child->css().get_unicode_bidi()) {
    case litehtml::unicode_bidi_isolate: return {rtl ? "\u2067" : "\u2066", "\u2069"};
    case litehtml::unicode_bidi_plaintext: return {"\u2068", "\u2069"};
    case litehtml::unicode_bidi_embed: return {rtl ? "\u202B" : "\u202A", "\u202C"};
    case litehtml::unicode_bidi_override: return {rtl ? "\u202E" : "\u202D", "\u202C"};
    case litehtml::unicode_bidi_isolate_override:
        return {rtl ? "\u2068\u202E" : "\u2068\u202D", "\u202C\u2069"};
    default: return {};
    }
}

} // namespace

namespace dom {

// Hanging indents reach into the margins and padding around the lines, up to
// the edge of the page or of the box that lays them out by itself.
void set_indent(Block& b, const Element& e, float width) {
    b.indent = e->css().get_text_indent().calc_percent(width);
    b.hang = 0;
    if (!(b.indent < 0)) return;
    const auto declared = [](const Element& at) { return writing(at, WritingMode(-1)); };
    auto root = e;
    while (declared(root) == WritingMode(-1) && root->parent()) root = root->parent();
    const auto mode = writing(root, WritingMode::HorizontalTb);
    const auto room = [&](const litehtml::css_margins& edges) {
        const auto& at = mode != WritingMode::HorizontalTb ? edges.top : b.rtl ? edges.right : edges.left;
        return at.is_predefined() ? 0.f : std::max(0.f, at.calc_percent(width));
    };
    for (auto at = e; at && writing(at, mode) == mode; at = at->parent()) {
        const auto& css = at->css();
        b.hang += room(css.get_padding());
        if (css.get_display() == litehtml::display_table_cell || css.get_display() == litehtml::display_inline_block ||
            css.get_float() != litehtml::float_none || css.get_position() == litehtml::element_position_absolute)
            break;
        b.hang += room(css.get_margins());
    }
}

void block_style(Block& b, const Element& child, const Style& style, float width) {
    const auto& css = child->css();
    b.leading = std::max(style.leading, 0.f);  // tight lines overlap, as CSS has them
    b.language = style.language;
    const auto align = css.get_text_align();
    const bool pre_ws = style.white_space == WhiteSpace::Pre || style.white_space == WhiteSpace::PreWrap;
    b.justify = !pre_ws && align == litehtml::text_align_justify &&
                css.get_text_justify() != litehtml::text_justify_none;
    switch (css.get_text_justify()) {
    case litehtml::text_justify_inter_word: b.text_justify = TextJustify::InterWord; break;
    case litehtml::text_justify_inter_character: b.text_justify = TextJustify::InterCharacter; break;
    default: b.text_justify = TextJustify::Auto; break;
    }
    switch (css.get_line_break()) {
    case litehtml::line_break_loose: b.line_break = LineBreakMode::Loose; break;
    case litehtml::line_break_normal: b.line_break = LineBreakMode::Normal; break;
    case litehtml::line_break_anywhere: b.line_break = LineBreakMode::Anywhere; break;
    default: b.line_break = LineBreakMode::Strict; break;
    }
    b.breaks_words = (css.get_overflow_wrap() != litehtml::overflow_wrap_normal ||
                      css.get_word_break() == litehtml::word_break_break_word) &&
                     css.get_white_space() != litehtml::white_space_nowrap && css.get_white_space() != litehtml::white_space_pre;
    switch (css.get_word_break()) {
    case litehtml::word_break_break_all: b.word_break = WordBreak::BreakAll; break;
    case litehtml::word_break_keep_all: b.word_break = WordBreak::KeepAll; break;
    default: b.word_break = WordBreak::Normal; break;
    }
    b.rtl = css.get_direction() == litehtml::direction_rtl;
    const bool right = align == litehtml::text_align_right ||
        (b.rtl && (align == litehtml::text_align_start || align == litehtml::text_align_justify)) ||
        (!b.rtl && align == litehtml::text_align_end);
    b.align = right ? Alignment::Right : align == litehtml::text_align_center ?
              Alignment::Center : Alignment::Left;
    if (const auto last = inherited_keyword(child, "text-align-last"); !last.empty() && last != "auto") {
        b.justify_last = !pre_ws && last == "justify";
        b.last_align = last == "center" ? Alignment::Center :
            last == "right" || last == (b.rtl ? "start" : "end") || (b.rtl && last == "justify") ? Alignment::Right : Alignment::Left;
    }
    b.balance = inherited_keyword(child, "text-wrap") == "balance";
    set_indent(b, child, width);
    const auto& fm = css.get_font_metrics();
    b.x_height = fm.x_height;
    b.ascent = style.ascent > 0 ? style.size * style.ascent : style.size;
    b.descent = style.size - b.ascent;
}

void skip_reading_text(const Element& e, InlineRuns& runs, int depth) {
    if (depth > 128) throw std::length_error("Inline nesting limit exceeded");
    for (const auto& child : e->children()) {
        if (auto text = std::dynamic_pointer_cast<litehtml::el_text>(child))
            runs.fallback.insert(text->source_node());
        else skip_reading_text(child, runs, depth + 1);
    }
}

} // namespace dom

namespace {

float definite_length(const litehtml::css_length& l, const MediaContext& media);
Block figure_block(const Element&, const Style&, const MediaContext&);
void inline_border_image(Style&, const Element&, const Style& inherited, const MediaContext&);
void link_frame(Style&, const Element&, const Style& inherited, const MediaContext&);
void ease_inline_edges(Style&, const Style& inherited, const Block&, const MediaContext&);
// Fills an atomic box's content in its own media context.
Block positioned_block(const Element&, const Style&, const MediaContext&, Block* paragraph = nullptr,
                       const BoxContent& = {});
bool overlay_box(const Element&, const Style&, const MediaContext&);
void box_look(typeset::BoxDecoration&, const Element&, const MediaContext&);
bool out_of_flow(const Element&);
bool offset_on_both_axes(const Element&);
std::shared_ptr<const InlineBlockBox> media_box(const Element&, const MediaContext&, const Style* around = nullptr);
bool atomic_inline_block(const Element&);
bool framed_picture(const Element&, const MediaContext&);
std::shared_ptr<const InlineBlockBox> framed_image(const Element&, const Style& around, const MediaContext&);
LinkInfo read_link(const Element&, const MediaContext&, bool in_body);
void keep_note(const Element& note, InlineRuns& runs);

// Elements the browser replaces, or whose parts have their own layout. Any
// other element is a box like any other: a span in a line, a container
// where it is a block.
bool special_element(const std::string& name) {
    static constexpr std::array special{
        "audio", "canvas", "embed", "iframe", "input", "math", "meter", "object", "progress", "rp", "rt", "rtc",
        "ruby", "select", "textarea", "video", "br", "img", "svg", "table"};
    return name.empty() || std::ranges::find(special, name) != special.end();
}

bool inline_level(const Element& e) {
    const auto display = e->css().get_display();
    return display == litehtml::display_inline || display == litehtml::display_inline_block ||
           display == litehtml::display_inline_flex || display == litehtml::display_inline_table ||
           display == litehtml::display_inline_text;
}

void collect_ruby(const Element&, const Style&, WritingMode, const MediaContext&, Block&, int, Combine);

void lift_prefix(Block& block, std::vector<Block>& lifted) {
    if (!block.pieces.empty()) {
        auto prefix = std::move(block.pieces);
        block.pieces.clear();
        Block fragment = block;
        fragment.pieces = std::move(prefix);
        fragment.after = {};
        fragment.pad_bottom = 0;
        fragment.bottom_rule = {};
        fragment.force_after.reset();
        fragment.column_after = false;
        fragment.avoid_after = block.avoid_inside;
        lifted.push_back(std::move(fragment));
        block.id.clear();
        block.indent = block.before = block.pad_top = 0;
        block.top_rule = {};
        block.force_before.reset();
        block.column_before = block.avoid_before = false;
        block.clear = FloatSide::None;
    }
}

bool print_boundary(const Element& child) {
    return has_token(child, "epub:type", "pagebreak") || has_token(child, "role", "doc-pagebreak");
}


// The last resort for content that cannot be laid out as styled (see
// PlainContent). Nothing readable is lost: `line` ends the line or block
// wherever CSS would have stacked boxes.
void plain_content(const Element& element, const Style& parent, const MediaContext& media, Source* group,
                   bool annotation, const LinkInfo* link, int depth, const std::function<Block&()>& target,
                   const std::function<void()>& line) {
    if (depth > 512) throw std::length_error("DOM nesting limit exceeded");
    const auto& css = element->css();
    const auto name = tag_name(element);
    if (css.get_display() == litehtml::display_none || name == "script" || name == "style" || name == "annotation" || name == "annotation-xml") {
        skip_reading_text(element, media.runs, depth);
        return;
    }
    auto style = style_of(element, parent, true);
    style.frame = parent.frame;  // boxes were given up with the layout
    const bool stacked = !group && css.get_display() != litehtml::display_inline &&
                         css.get_display() != litehtml::display_inline_block &&
                         css.get_display() != litehtml::display_inline_flex &&
                         css.get_display() != litehtml::display_table_cell &&
                         css.get_display() != litehtml::display_inline_table;
    if (stacked) line();
    if (!style.hidden) media.runs.remember_id(element);
    LinkInfo info;
    const auto* active = link;
    if (name == "a" && !link && !group) {
        info = read_link(element, media, false);
        if (!info.href.empty()) active = &info;
    }
    if (name == "br" && !group) {
        target().pieces.emplace_back().newline = true;
    } else if ((name == "img" || name == "svg") && !group) {
        if (!style.hidden) try {
            auto linked = media;
            linked.link = active;
            auto image = linked.image(*element, media.width);
            target().pieces.emplace_back().image = std::make_shared<InlineImage>(std::move(image));
        } catch (const std::invalid_argument&) {
            // An image without a usable source has nothing to show.
        }
    } else if (name != "img" && name != "svg") {
        for (const auto& child : element->children()) {
            const auto text = std::dynamic_pointer_cast<litehtml::el_text>(child);
            if (!text) {
                plain_content(child, style, media, group, annotation, active, depth + 1, target, line);
                continue;
            }
            if (style.hidden || !(style.size > 0)) {
                if (text->source_node()) media.runs.hidden_nodes.insert(text->source_node());
            } else {
                media.runs.inline_ids.attach(*text);
                media.runs.shown_nodes.insert(text->source_node());
                if (!text->is_space() && text->source_node() && text->source_end() > text->source_begin()) {
                    media.runs.last_text_node = text->source_node();
                    media.runs.last_text_end = text->source_end();
                    ++media.runs.visible_texts;
                }
                if (active) media.links.record(*text, *active);
                if (media.note_text && media.note_text->size() < note_preview_limit && !annotation)
                    text->get_text(*media.note_text);
            }
            if (group) {
                append_span(annotation ? group->annotation : group->base, *text, style, {}, media.runs);
                continue;
            }
            auto& pieces = target().pieces;
            if (pieces.empty() && text->is_space()) continue;
            if (pieces.empty() || !pieces.back().plain_text())
                pieces.emplace_back();
            append_span(pieces.back().base, *text, style, {}, media.runs);
        }
    }
    if (stacked) line();
}

void space_edges(Block& block, std::size_t begin, std::size_t spans, const Style& style, const Style& outside);

// A link that is a box of its own (floated, positioned, an item of a row)
// links all its content. Where a link is open already it adds nothing.
struct OwnLink {
    LinkInfo info;
    MediaContext media;
    OwnLink(const Element& e, const MediaContext& around) : media(around) {
        if (around.link || tag_name(e) != "a") return;
        info = read_link(e, around, false);
        info.id.clear();  // the box itself has it
        if (!info.href.empty()) media.link = &info;
    }
    OwnLink(const OwnLink&) = delete;
};

void collect(const Element& element, const Style& inherited, WritingMode mode, const MediaContext& media,
             Block& block, std::vector<Block>* lifted = nullptr, Source* group = nullptr,
             bool annotation = false, int depth = 0, const LinkInfo* link = nullptr,
             Combine parent = {}, std::optional<litehtml::elements_list::const_iterator> only = {}) {
    if (depth > 128) throw std::length_error("Inline nesting limit exceeded");
    if (!link) link = media.link;
    if (!link && depth == 0)
        if (const OwnLink own(element, media); own.media.link)
            return collect(element, inherited, mode, own.media, block, lifted, group, annotation, depth, nullptr, parent, only);
    const auto combine = media.runs.vertical ?
        combination(element, depth ? parent : media.runs.body) : Combine{};
    const auto end = only ? std::next(*only) : element->children().end();
    const auto visible_before = media.runs.visible_texts;
    const auto entered = block.pieces.size();
    for (auto i = only.value_or(element->children().begin()); i != end; ++i) {
        const auto& child = *i;
        if (const auto text = std::dynamic_pointer_cast<litehtml::el_text>(child)) {
            // Unlike display:none, visibility:hidden still participates in
            // shaping and line breaking. A descendant can restore visibility.
            // Text of size 0 (the usual way to drop the space between inline
            // blocks) is not even in the line.
            const bool nothing = !(inherited.size > 0);
            const bool generated = !text->source_node();
            if (generated && !nothing) {
                // Painted only.
            } else if (inherited.hidden || nothing) {
                if (text->source_node()) media.runs.hidden_nodes.insert(text->source_node());
                if (nothing) continue;
            } else {
                media.runs.inline_ids.attach(*text);
                media.runs.shown_nodes.insert(text->source_node());
                if (!text->is_space() && text->source_node() && text->source_end() > text->source_begin()) {
                    media.runs.last_text_node = text->source_node();
                    media.runs.last_text_end = text->source_end();
                    ++media.runs.visible_texts;
                }
                if (media.main_story && !annotation && !block.figure) media.runs.page_markers.attach(*text);
                if (link) media.links.record(*text, *link);
                if (media.note_text && media.note_text->size() < note_preview_limit && !annotation)
                    text->get_text(*media.note_text);
            }
            if (group) append_span(annotation ? group->annotation : group->base, *text, inherited, combine, media.runs);
            else {
                const bool keep_space = inherited.white_space == WhiteSpace::Pre ||
                                        inherited.white_space == WhiteSpace::PreWrap;
                if (block.pieces.empty() && text->is_space() && !keep_space) continue;
                if (block.pieces.empty() || !block.pieces.back().plain_text())
                    block.pieces.emplace_back();
                append_span(block.pieces.back().base, *text, inherited, combine, media.runs);
                // It has no source to find the link by.
                if (auto& spans = block.pieces.back().base;
                    generated && link && !inherited.hidden && !spans.empty() && alternative_text(element))
                    spans.back().link = media.links.box(*link);
            }
            continue;
        }
        const Reading reading(media.runs.plain, child.get());
        const auto name = tag_name(child);
        if (name == "rp") {
            skip_reading_text(child, media.runs, depth + 1);
            continue;
        }
        if (child->css().get_display() == litehtml::display_none) continue;
        if (media.runs.plain.elements.contains(child.get())) {
            plain_content(child, inherited, media, group, annotation, link, depth + 1, [&]() -> Block& { return block; },
                          [&] {
                              if (!group && !block.pieces.empty() && !block.pieces.back().newline)
                                  block.pieces.emplace_back().newline = true;
                          });
            continue;
        }
        if (is_note(child)) throw UnsupportedLayout("Layout requires top-level footnotes");
        if (media.main_story && !annotation && !block.figure && name == "span" && print_boundary(child))
            media.runs.remember_marker(child);
        if (name == "img" || name == "svg" || name == "math" || child->css().get_float() != litehtml::float_none)
            media.runs.page_markers.pending.clear();
        if (name == "math") {
            if (group) throw UnsupportedLayout("MathML inside ruby");
            auto math = math_formula(child, inherited, mode, media, link);
            if (!math->display) {
                block.pieces.emplace_back().math = std::move(math);
                continue;
            }
            if (!lifted || link) {
                // A line of its own where the formula cannot leave the run.
                if (!block.pieces.empty() && !block.pieces.back().newline) block.pieces.emplace_back().newline = true;
                block.pieces.emplace_back().math = std::move(math);
                block.pieces.emplace_back().newline = true;
                continue;
            }
            lift_prefix(block, *lifted);
            auto formula = math_block(child, std::move(math), media);
            formula.content.start += block.content.start;
            formula.content.end += block.content.end;
            formula.margins.start += block.content.start;
            formula.margins.end += block.content.end;
            if (!block.id.empty()) formula.opening_ids.push_back(std::exchange(block.id, {}));
            formula.before += block.before;
            formula.pad_top += block.pad_top;
            if (block.top_rule.size) formula.top_rule = block.top_rule;
            if (block.clear != FloatSide::None) formula.clear = block.clear;
            take_before(formula, block);
            if (block.avoid_inside && !formula.force_after && !formula.column_after) formula.avoid_after = true;
            block.indent = block.before = block.pad_top = 0;
            block.top_rule = {};
            block.clear = FloatSide::None;
            lifted->push_back(std::move(formula));
            continue;
        }
        if (nothing_generated(child)) continue;
        if (first_letter_box(child)) {
            const bool floated = child->css().get_float() != litehtml::float_none;
            // A floated first letter (a drop cap) is lifted like any other
            // inline float below; it is the first content of its paragraph.
            if ((floated && !media.cell && (!lifted || group || annotation || link || media.axes.vertical())) ||
                child->css().get_position() != litehtml::element_position_static)
                throw UnsupportedLayout("Layout does not support floated ::first-letter");
            if (!floated) {
                check_supported(child, mode);
                auto style = style_of(child, inherited, true);
                if (style.fade != inherited.fade) media.runs.faded_boxes.insert(child.get());
                inline_border_image(style, child, inherited, media);
                ease_inline_edges(style, inherited, block, media);
                // A ::first-line wrapper may hold a floated letter.
                collect(child, style, mode, media, block, lifted, group, annotation, depth + 1, link, combine);
                continue;
            }
        }
        if (lifted && !media.cell && child->css().get_float() != litehtml::float_none) {
            // Keep a float encountered after text behind the preceding source.
            // The continuation is a run-in block with no new paragraph indent.
            lift_prefix(block, *lifted);
            auto f = figure_block(child, inherited, media);
            // A float belongs inside its paragraph's content box. Transfer
            // the outer clearance and margin exactly once. The paragraph
            // retains its own padding and paints its border independently.
            f.figure->in_paragraph = true;
            f.content = block.content;
            f.figure->parent_clear = block.clear;
            f.before = block.before;
            f.pad_top = block.pad_top;
            take_before(f, block);
            if (block.avoid_inside && !f.force_after && !f.column_after) f.avoid_after = true;
            block.before = 0;
            block.clear = FloatSide::None;
            lifted->push_back(std::move(f));
            continue;
        }
        // An absolutely positioned part of a paragraph (M3 D) leaves the line.
        // Its static position is only known where the paragraph starts.
        if (out_of_flow(child) && lifted && !group && !annotation && !link && !block.figure &&
            (block.pieces.empty() || offset_on_both_axes(child))) {
            lifted->push_back(positioned_block(child, inherited, media, &block));
            continue;
        }
        if (out_of_flow(child) && !group && !annotation && overlay_box(child, inherited, media)) continue;
        const bool beside = media.cell && child->css().get_float() != litehtml::float_none;
        if (beside) {
            // A cell is one stack of lines: a float in it takes its place in
            // the line, shrunk to fit like a float.
            auto& notes = media.runs.background_warnings;
            static const std::string note = "Approximated layout: a float inside a cell or box stands in its line";
            if (notes.size() < 16 && std::ranges::find(notes, note) == notes.end()) notes.push_back(note);
            if (name != "img" && name != "svg" && !group && !annotation && !link && !block.figure &&
                !media.axes.vertical()) {
                block.pieces.emplace_back().inline_block = inline_block_box(child, inherited, media);
                continue;
            }
        }
        check_supported(child, mode, beside);
        auto style = style_of(child, inherited, true);
        if (style.fade != inherited.fade) media.runs.faded_boxes.insert(child.get());
        if (!group && !annotation && !media.axes.vertical() && !style.hidden &&
            atomic_inline_block(child)) {
            block.pieces.emplace_back().inline_block = inline_block_box(child, inherited, media);
            continue;
        }
        if ((name == "audio" || name == "video") && !group && !annotation &&
            !media.axes.vertical() && !style.hidden && child->css().get_float() == litehtml::float_none &&
            child->css().get_display() != litehtml::display_none) {
            if (detail::placeholder_audio(child)) continue;
            block.pieces.emplace_back().inline_block = media_box(child, media, &inherited);
            continue;
        }
        if (name != "img" && name != "svg") inline_border_image(style, child, inherited, media);
        if (name == "a" && !link) link_frame(style, child, inherited, media);
        ease_inline_edges(style, inherited, block, media);
        // Inline images also flow in figure captions and floated text
        // (M3 A); their lines use the same painter as body paragraphs.
        if ((name == "img" || name == "svg") && !group) {
            if (framed_picture(child, media)) {
                block.pieces.emplace_back().inline_block = framed_image(child, inherited, media);
                block.pieces.back().fade = style.fade;
                continue;
            }
            auto img = media.image(*child, media.width);
            align_inline(img, child, style, inherited);
            img.offset = style.offset;
            img.slide = style.slide;
            block.pieces.emplace_back().image = std::make_shared<InlineImage>(std::move(img));
            block.pieces.back().fade = style.fade;
        } else if (name == "br" && !group) {
            if (!style.hidden && media.note_text && media.note_text->size() < note_preview_limit)
                *media.note_text += '\n';
            block.pieces.emplace_back().newline = true;
        } else if (name == "ruby" && !group) {
            collect_ruby(child, style, mode, media, block, depth + 1, combine);
        } else if (name == "object" || !special_element(name)) {
            // An object shows its fallback content.
            LinkInfo info;
            const auto* active = link;
            if (name == "a") {
                // A link inside a link cannot be followed on its own.
                if (!link) info = read_link(child, media, !block.figure);
                if (!info.href.empty()) active = &info;
            }
            auto inner = media;
            inner.link = active;
            if (!style.hidden && names_note(child)) keep_note(child, media.runs);
            if (!style.hidden && !(name == "a" && active == &info)) media.runs.remember_id(child);
            const bool separate = !group && child->css().get_display() == litehtml::display_block;
            if (separate && !block.pieces.empty()) block.pieces.emplace_back().newline = true;
            const auto [open, close] = controls_for(child);
            if (!group && !open.empty()) block.pieces.emplace_back().control = open;
            // Text joins the piece before it where it can.
            const auto begin = block.pieces.size(), spans = begin ? block.pieces.back().base.size() : 0;
            const auto texts = media.runs.visible_texts;
            collect(child, style, mode, inner, block, nullptr, group, annotation, depth + 1, active, combine);
            if (media.runs.visible_texts != texts)
                if (auto id = target_id(*child); !id.empty())
                    media.runs.inline_ends.try_emplace(std::move(id), media.runs.last_text_node);
            if (!group && style.frame && style.frame != inherited.frame && !media.axes.vertical())
                space_edges(block, begin, spans, style, inherited);
            else if (!group && !style.frame && begin && block.pieces.size() == begin &&
                     block.pieces.back().base.size() == spans && style.leading > inherited.leading) {
                // An empty box still has its line height.
                auto strut = style;
                strut.decorations = nullptr;
                strut.emphasis = nullptr;
                block.pieces.emplace_back().edge = std::make_shared<InlineEdge>(InlineEdge{std::move(strut)});
            }
            if (!group && !close.empty()) block.pieces.emplace_back().control = close;
            if (separate) block.pieces.emplace_back().newline = true;
        } else if (name == "img" || name == "svg") {
            throw UnsupportedLayout("Images inside ruby are unsupported");
        } else throw UnsupportedLayout("Unsupported inline element: " + name);
    }
    if (inherited.fade)
        for (auto k = std::min(entered, block.pieces.size()); k < block.pieces.size(); ++k)
            if (!block.pieces[k].fade) block.pieces[k].fade = inherited.fade;
    if (inherited.frame && !inherited.hidden && !group && !media.axes.vertical())
        for (auto k = std::min(entered, block.pieces.size()); k < block.pieces.size(); ++k)
            if (!block.pieces[k].frame) block.pieces[k].frame = inherited.frame;
    // Ids left at the end of a paragraph name the end of its last visible
    // text (whitespace after a <br/> collapses and paints nothing).
    if (depth == 0 && !group && media.runs.visible_texts != visible_before)
        media.runs.close_ids(media.runs.last_text_node, media.runs.last_text_end);
}

// An inline box whose first or last content is no text has no cell to carry
// that edge's margin, border and padding: put it in the line on its own.
void space_edges(Block& block, std::size_t begin, std::size_t spans, const Style& style, const Style& outside) {
    auto& pieces = block.pieces;
    const auto& frame = *style.frame;
    const auto inside = [](const Source& piece) { return piece.control.empty() && !piece.newline; };
    const auto edge = [&](bool opens, bool closes) {
        auto at = std::make_shared<InlineEdge>(InlineEdge{style, opens, closes});
        // The box's own lines do not cross its edges, those around it do.
        at->style.decorations = outside.decorations;
        at->style.emphasis = nullptr;
        frame.opened |= opens;
        frame.closed |= closes;
        Source piece;
        piece.edge = std::move(at);
        return piece;
    };
    const auto start = [&] { return pieces.begin() + static_cast<std::ptrdiff_t>(std::min(begin, pieces.size())); };
    const bool joined = begin && begin <= pieces.size() && pieces[begin - 1].base.size() > spans;
    const auto first = std::find_if(start(), pieces.end(), inside);
    if (first == pieces.end()) {
        if (!joined) pieces.push_back(edge(true, true));
        return;
    }
    const bool opens = !joined && first->base.empty();
    const auto last = std::find_if(pieces.rbegin(), pieces.rend(), inside);
    if (last->base.empty()) pieces.insert(last.base(), edge(false, true));
    if (opens) pieces.insert(std::find_if(start(), pieces.end(), inside), edge(true, false));
}

// Duokan readers keep a note's text in the alt of the icon that opens it.
std::string carried_note(const Element& e) {
    std::string text;
    const std::function<void(const Element&, int)> visit = [&](const Element& at, int depth) {
        if (depth > 64) return;
        if (tag_name(at) == "img" || tag_name(at) == "-tag-alt") {
            const std::string_view alt = at->get_attr("alt", "");
            if (!alt.empty() && text.size() + alt.size() + 2 <= note_preview_limit) {
                if (!text.empty()) text += "\n\n";
                text += alt;
            }
        }
        for (const auto& child : at->children()) visit(child, depth + 1);
    };
    visit(e, 0);
    if (text.find_first_not_of(" \t\r\n\f") == std::string::npos) text.clear();
    return text;
}

std::string unused_note_id(const Element& e, InlineRuns& runs) {
    if (!runs.author_ids) {
        auto& ids = runs.author_ids.emplace();
        auto root = e;
        while (auto parent = root->parent()) root = parent;
        const std::function<void(const Element&, int)> visit = [&](const Element& at, int depth) {
            if (depth > 1024) return;
            for (const auto* key : {"id", "name"})
                if (const auto* value = at->get_attr(key); value && *value) ids.insert(value);
            for (const auto& child : at->children()) visit(child, depth + 1);
        };
        visit(root, 0);
    }
    std::string id;
    do id = inline_footnote_id_prefix + std::to_string(++runs.carried_notes); while (runs.author_ids->contains(id));
    return id;
}

// A note laid out where it stands (Standard Ebooks' endnotes are
// `ol > li[epub:type~=footnote]`): its anchor carries its text.
void keep_note(const Element& note, InlineRuns& runs) {
    auto& notes = runs.in_place_notes;
    const std::string id = note->get_attr("id", "");
    if (id.empty() || notes.size() >= 65536 || note->css().get_display() == litehtml::display_none) return;
    std::string text;
    note->get_text(text);
    if (text.size() > note_preview_limit) text.resize(note_preview_limit);
    notes.emplace(id, std::move(text));
}

// An <a> element's target, and whether it opens a note.
LinkInfo read_link(const Element& e, const MediaContext& media, bool in_body) {
    LinkInfo info;
    info.href = e->get_attr("href", "");
    info.id = target_id(*e);
    if (info.href.size() > 65536 || info.id.size() > 65536) throw std::length_error("Link exceeds 64 KiB");
    const bool duokan = has_token(e, "class", "duokan-footnote");
    if (info.href.empty() && duokan && e->css().get_visibility() == litehtml::visibility_visible) {
        if (auto text = carried_note(e); !text.empty() && media.runs.in_place_notes.size() < 65536) {
            media.runs.remember_id(e);  // its own id, beside the note's
            info.id = unused_note_id(e, media.runs);
            info.href = "#" + info.id;
            info.footnote = true;
            media.runs.in_place_notes.emplace(info.id, std::move(text));
        }
        return info;
    }
    if (info.href.empty()) return info;
    const bool semantic = has_token(e, "epub:type", "noteref") || has_token(e, "role", "doc-noteref");
    info.footnote = semantic || duokan || has_token(e, "class", "noteref") || has_token(e, "class", "footnote-ref");
    // In a table, caption or box the reference is a link to the note where
    // it stands; only body text moves notes to a page. An icon cannot name
    // its note there either.
    info.in_body = semantic && in_body && media.allow_noteref;
    return info;
}

RubyAlign ruby_align(const Element& e) {
    switch (e->css().get_ruby_align()) {
    case 0: return RubyAlign::Start;
    case 1: return RubyAlign::Center;
    case 2: return RubyAlign::SpaceBetween;
    default: return RubyAlign::SpaceAround;
    }
}

void collect_ruby(const Element& ruby, const Style& style, WritingMode mode, const MediaContext& media,
                  Block& block, int depth, Combine parent) {
    const auto combine = media.runs.vertical ? combination(ruby, parent) : Combine{};
    // A segment is either one implicit base or a sequence of <rb> boxes,
    // followed by one group annotation or by one <rt> for each base.
    std::vector<Source> bases;
    std::size_t annotations = 0;
    bool implicit = false;
    const auto finish = [&] {
        if (annotations == 1 && bases.size() > 1) {
            auto& group = bases.front().base;
            for (std::size_t i = 1; i < bases.size(); ++i) {
                auto& spans = bases[i].base;
                group.insert(group.end(), std::make_move_iterator(spans.begin()), std::make_move_iterator(spans.end()));
            }
            bases.resize(1);
        }
        if (annotations && annotations != bases.size())
            throw std::invalid_argument("Ambiguous ruby annotation spans");
        for (auto& base : bases) {
            if (base.base.empty()) {
                if (!base.annotation.empty()) throw std::invalid_argument("Missing ruby base");
                continue;
            }
            base.ruby = !base.annotation.empty();
            block.pieces.push_back(std::move(base));
        }
        bases.clear();
        annotations = 0;
        implicit = false;
    };
    for (auto it = ruby->children().begin(); it != ruby->children().end(); ++it) {
        const auto& child = *it;
        const auto name = tag_name(child);
        if (name == "rp") {
            skip_reading_text(child, media.runs, depth + 1);
            continue;
        }
        if (child->is_text()) {
            std::string value;
            child->get_text(value);
            if (whitespace(value)) continue;
        } else if (child->css().get_display() == litehtml::display_none) continue;
        if (name == "rt" || name == "rb") {
            check_supported(child, mode);
            if (is_note(child)) throw UnsupportedLayout("Layout requires top-level footnotes");
        }
        if (name == "rt") {
            if (annotations >= bases.size()) throw std::invalid_argument("Unpaired ruby annotation");
            auto& base = bases[annotations++];
            if (child->css().get_ruby_position() == 2)
                throw UnsupportedLayout("Layout does not support inter-character ruby");
            base.ruby_under = child->css().get_ruby_position() == 1;
            base.ruby_overhang = child->css().get_ruby_overhang() == 0;
            base.annotation_align = ruby_align(child);
            collect(child, style_of(child, style), mode, media, block, nullptr, &base, true,
                    depth + 1, nullptr, combine);
            continue;
        }
        if (annotations) finish();
        if (name == "rb") {
            auto& base = bases.emplace_back();
            base.ruby_align = ruby_align(child);
            collect(child, style_of(child, style), mode, media, block, nullptr, &base, false,
                    depth + 1, nullptr, combine);
            implicit = false;
        } else {
            if (!implicit) bases.emplace_back().ruby_align = ruby_align(ruby);
            implicit = true;
            collect(ruby, style, mode, media, block, nullptr, &bases.back(), false,
                    depth, nullptr, parent, it);
        }
    }
    finish();
}

bool container_box(const Element& child);
bool nested_block(const Element& child);
bool unit_figure(const Element& figure);
bool transparent_inline(const Element& child);
void build_float_children(const Element& element, const Style& style,
                          const MediaContext& media, std::vector<Block>& out);

// A painted border-image replaces the border styles; the widths remain.
void replace_border_styles(Block& b) {
    if (!b.bg_image || !typeset::has_border_image(*b.bg_image)) return;
    for (auto* rule : {&b.top_rule, &b.bottom_rule, &b.inline_start_rule, &b.inline_end_rule}) rule->color = 0;
}

typeset::BackgroundRef block_background(const Element& element, const MediaContext& media) {
    const auto& layers = element->css().get_bg().m_image;
    if (std::ranges::all_of(layers, [](const auto& i) { return i.is_empty(); }) &&
        element->css().get_border_image().empty())
        return nullptr;
    auto& runs = media.runs;
    auto paint = typeset::read_background(*element, media.platform, media.path, [&](const std::string& w) {
        if (runs.background_warnings.size() < 16) runs.background_warnings.push_back(w);
    }, true, media.width);
    runs.painted_backgrounds.insert(element.get());
    return paint;
}

// An inline box's border-image (M3 A, horizontal text): its own frame
// carries the image, which replaces the edge styles.
void inline_border_image(Style& style, const Element& element, const Style& inherited,
                         const MediaContext& media) {
    const auto& css = element->css();
    const bool layers = std::ranges::any_of(css.get_bg().m_image, [](const auto& i) { return !i.is_empty(); });
    if ((css.get_border_image().empty() && !layers) || style.hidden || media.axes.vertical() ||
        css.get_display() != litehtml::display_inline)
        return;
    auto& runs = media.runs;
    auto image = typeset::read_background(*element, media.platform, media.path, [&](const std::string& w) {
        if (runs.background_warnings.size() < 16) runs.background_warnings.push_back(w);
    }, layers, media.width);
    if (!css.get_border_image().empty()) runs.painted_borders.insert(element.get());
    if (layers) runs.painted_backgrounds.insert(element.get());
    if (!image) return;
    const auto& b = css.get_borders();
    const auto color = typeset::has_layers(*image) ? style.background : css_color(css.get_bg().m_color);
    auto outer = inherited.frame;
    InlineFrame own{border_rule(b.top, detail::RuleSide::Top), border_rule(b.right, detail::RuleSide::Right), border_rule(b.bottom, detail::RuleSide::Bottom),
                    border_rule(b.left, detail::RuleSide::Left),
                    resolved_insets(css.get_padding(), 0), std::move(image), color, typeset::read_rounded(*element),
                    std::move(outer), style.size, style.ascent, style.area, style.baseline_shift, style.offset, style.slide,
                    resolved_length(css.get_margins().left, 0, 0), resolved_length(css.get_margins().right, 0, 0), {}};
    own.id = target_id(*element);
    frame_effects(own, element, inherited);
    style.frame = std::make_shared<const InlineFrame>(std::move(own));
}

constexpr const char* narrowed_margins = "Approximated layout: side margins narrowed to leave room for the text";

void warn_once(InlineRuns& runs, const char* message) {
    auto& all = runs.background_warnings;
    if (all.size() < 16 && std::ranges::find(all, message) == all.end()) all.push_back(message);
}

// Inline margins and padding wider than half of the line, with those around
// them, would keep even one letter from fitting: the rest of them is left out.
void ease_inline_edges(Style& style, const Style& inherited, const Block& block, const MediaContext& media) {
    if (!style.frame || style.frame == inherited.frame || media.runs.exact || media.cell || media.axes.vertical()) return;
    const auto edges = [](const InlineFrame& f) {
        return std::max(0.f, f.margin_left) + std::max(0.f, f.margin_right) + f.padding.horizontal();
    };
    const float own = edges(*style.frame);
    if (!(own > 0)) return;
    float room = block.content.width(media.width) / 2;
    for (const auto* f = style.frame->outer.get(); f; f = f->outer.get()) room -= edges(*f);
    if (!(own > room)) return;
    const float keep = std::max(0.f, room) / own;
    auto eased = *style.frame;
    for (auto* margin : {&eased.margin_left, &eased.margin_right}) if (*margin > 0) *margin *= keep;
    eased.padding.left *= keep;
    eased.padding.right *= keep;
    style.frame = std::make_shared<const InlineFrame>(std::move(eased));
    warn_once(media.runs, narrowed_margins);
}

// A non-replaced inline-block with its own size, padding, border or
// group painting is laid out as an atomic inline. Without them, its inline content flows
// in the line, which differs only by where it may break.
bool atomic_inline_block(const Element& e) {
    const auto& css = e->css();
    if (css.get_display() != litehtml::display_inline_block && css.get_display() != litehtml::display_inline_flex) return false;
    const auto name = tag_name(e);
    if (name == "img" || name == "svg" || name == "math" || name == "video" || name == "audio" ||
        name == "object" || name == "iframe" || name == "embed" || name == "input" || name == "button" ||
        name == "select" || name == "textarea")
        return false;
    const auto& p = css.get_padding();
    if (!css.get_width().is_predefined() || !css.get_height().is_predefined() || p.left.val() || p.right.val() ||
        p.top.val() || p.bottom.val())
        return true;
    if (css.get_opacity() < 1 || css.get_overflow() != litehtml::overflow_visible || !css.get_box_shadows().empty())
        return true;
    // Its background fills the whole line, not only the text.
    if (css_color(css.get_bg().m_color) >> 24) return true;
    const auto& b = css.get_borders();
    for (const auto* side : {&b.top, &b.right, &b.bottom, &b.left})
        if (side->style != litehtml::border_style_none && side->style != litehtml::border_style_hidden &&
            side->width.val() > 0)
            return true;
    return std::ranges::any_of(e->children(), [](const Element& c) { return nested_block(c) || tag_name(c) == "br"; });
}

// A picture in a line with something of its own around or beneath it.
bool framed_picture(const Element& e, const MediaContext& media) {
    const auto& css = e->css();
    if (media.axes.vertical() || css.get_visibility() != litehtml::visibility_visible) return false;
    const auto& p = css.get_padding();
    return p.left.val() || p.right.val() || p.top.val() || p.bottom.val() || css.get_borders().is_visible() ||
           css_color(css.get_bg().m_color) >> 24 || !css.get_border_image().empty() ||
           std::ranges::any_of(css.get_bg().m_image, [](const auto& i) { return !i.is_empty(); });
}

// <audio> and <video>: a replaced inline box with intrinsic sizes
// (300 by 150, 300 by 54 with audio controls, else 300 by 0; a readable
// poster keeps width 300 at its own ratio) and its placeholder painting.
// Playback belongs to the host (M3 A).
std::shared_ptr<const InlineBlockBox> media_box(const Element& e, const MediaContext& media, const Style* around) {
    auto& runs = media.runs;
    if (++runs.atomic_cells > 65536) throw std::length_error("Inline-block limit exceeded");
    const bool video = tag_name(e) == "video";
    const bool controls = e->get_attr("controls") != nullptr;
    float iw = 300, ih = video ? 150.f : (controls ? 54.f : 0.f);
    std::string poster;
    if (const std::string value = video ? e->get_attr("poster", "") : ""; !value.empty()) {
        poster = media.platform.resolve(value, media.path);
        if (!poster.empty()) {
            const auto image = media.platform.image_size(poster);
            if (image.width > 0 && image.height > 0 && std::isfinite(image.width) && std::isfinite(image.height))
                ih = 300 * image.height / image.width;
        }
    }
    const auto& css = e->css();
    auto box = std::make_shared<InlineBlockBox>();
    if (around) align_inline(box->line, e, style_of(e, *around, true), *around);
    box->id = target_id(*e);
    const float basis = media.width;
    box->padding = resolved_insets(css.get_padding(), basis);
    box->margin = resolved_insets(css.get_margins(), basis);
    const auto& b = css.get_borders();
    box->top = border_rule(b.top, detail::RuleSide::Top);
    box->right = border_rule(b.right, detail::RuleSide::Right);
    box->bottom = border_rule(b.bottom, detail::RuleSide::Bottom);
    box->left = border_rule(b.left, detail::RuleSide::Left);
    float w = resolved_length(css.get_width(), basis, -1), h = resolved_length(css.get_height(), media.height, -1);
    if (css.get_box_sizing() == litehtml::box_sizing_border_box) {
        if (w >= 0) w = std::max(0.f, w - box->padding.horizontal() - box->left.size - box->right.size);
        if (h >= 0) h = std::max(0.f, h - box->padding.vertical() - box->top.size - box->bottom.size);
    }
    if (w < 0 && h < 0) w = iw, h = ih;
    else if (w < 0) w = ih > 0 ? h * iw / ih : iw;
    else if (h < 0) h = w * ih / iw;
    box->width = w;
    box->height = h;
    box->background = css_color(css.get_bg().m_color);
    box->bg_image = block_background(e, media);
    if (box->bg_image && typeset::has_border_image(*box->bg_image))
        for (auto* rule : {&box->top, &box->right, &box->bottom, &box->left}) rule->color = 0;
    std::vector<MediaSource> sources;
    const auto source = [&](const Element& s) {
        const std::string_view src = s->get_attr("src", ""), type = s->get_attr("type", "");
        if (src.empty() || src.size() > 65536 || type.size() > 4096) return;
        if (sources.size() >= 32) throw UnsupportedLayout("Too many media sources");
        sources.push_back({std::string(src), std::string(type)});
    };
    if (*e->get_attr("src", "")) source(e);
    else for (const auto& child : e->children()) if (tag_name(child) == "source") source(child);
    if (!sources.empty()) {
        auto region = std::make_shared<MediaRegion>();
        region->source = std::move(sources.front().source);
        region->media_type = std::move(sources.front().media_type);
        region->kind = video ? MediaKind::Video : MediaKind::Audio;
        region->controls = controls;
        region->autoplay = e->get_attr("autoplay") != nullptr;
        region->loop = e->get_attr("loop") != nullptr;
        region->muted = e->get_attr("muted") != nullptr;
        region->alternative_sources.assign(std::make_move_iterator(sources.begin() + 1),
                                           std::make_move_iterator(sources.end()));
        box->region = std::move(region);
    }
    box->media = video ? (controls ? InlineMedia::VideoControls : InlineMedia::Video)
                       : (controls ? InlineMedia::Audio : InlineMedia::None);
    box->poster = std::move(poster);
    runs.atomic_boxes.insert(e.get());
    return box;
}

namespace {
// The link all of a box belongs to: that of an <a>, or of an inline <a>
// around the box. Pictures publish their own.
std::uint32_t box_link(const Element& e, const MediaContext& media) {
    const auto name = tag_name(e);
    if (name == "img" || name == "svg" || e->css().get_visibility() != litehtml::visibility_visible) return 0;
    const auto links = [](const Element& a) { return tag_name(a) == "a" && *a->get_attr("href", ""); };
    auto a = e;
    for (int depth = 0; !links(a); ++depth) {
        a = a->parent();
        if (!a || depth == 128 || a->css().get_display() != litehtml::display_inline) return 0;
    }
    auto info = read_link(a, media, false);
    info.id.clear();  // the box itself has it
    return media.links.box(std::move(info));
}

} // namespace

// The padding and borders around the text of a link belong to it too.
void link_frame(Style& style, const Element& e, const Style& inherited, const MediaContext& media) {
    if (!style.frame || style.frame == inherited.frame || media.axes.vertical()) return;
    const auto link = box_link(e, media);
    if (!link) return;
    auto own = *style.frame;
    own.link = link;
    style.frame = std::make_shared<const InlineFrame>(std::move(own));
}

namespace {
// Everything an atomic box paints around or over its whole self (M3 D).
void box_effects(InlineBlockBox& box, const Element& e, const MediaContext& media) {
    box.link = box_link(e, media);
    if (media.axes.vertical()) return;
    const auto& css = e->css();
    auto& runs = media.runs;
    box.clips = css.get_overflow() != litehtml::overflow_visible;
    if (!css.get_box_shadows().empty()) {
        box.shadows = typeset::read_shadows(*e, typeset::ShadowKind::Outer);
        box.inner_shadows = typeset::read_shadows(*e, typeset::ShadowKind::Inset);
        if (box.shadows && box.inner_shadows) runs.shadowed_boxes.insert(e.get());
    }
    if ((box.rounded = typeset::read_rounded(*e))) runs.rounded_boxes.insert(e.get());
    box.outline = border_rule(css.get_outline());
    box.outline_offset = css.get_outline_offset();
    box.outline_shape = typeset::read_outline(*e);
    box.ground = typeset::read_ground(*e, media.width);
    if (css.get_opacity() < 1) {
        box.opacity = std::max(0.f, float(css.get_opacity()));
        runs.faded_boxes.insert(e.get());
    }
}
} // namespace

} // namespace
namespace dom {
std::shared_ptr<const InlineBlockBox> inline_block_box(const Element& e, const Style& inherited,
                                                       const MediaContext& media, const BoxContent& fill) {
    thread_local unsigned depth = 0;
    if (depth >= 8) throw UnsupportedLayout("Inline-block nesting is too deep");
    struct Depth { Depth() { ++depth; } ~Depth() { --depth; } } guard;
    auto& runs = media.runs;
    if (++runs.atomic_cells > 65536) throw std::length_error("Inline-block limit exceeded");
    const auto& css = e->css();
    auto box = std::make_shared<InlineBlockBox>();
    if (css.get_float() == litehtml::float_none) align_inline(box->line, e, style_of(e, inherited, true), inherited);
    box->id = target_id(*e);
    const float basis = media.width;
    box->padding = resolved_insets(css.get_padding(), basis);
    box->margin = resolved_insets(css.get_margins(), basis);
    const auto& b = css.get_borders();
    box->top = border_rule(b.top, detail::RuleSide::Top);
    box->right = border_rule(b.right, detail::RuleSide::Right);
    box->bottom = border_rule(b.bottom, detail::RuleSide::Bottom);
    box->left = border_rule(b.left, detail::RuleSide::Left);
    const float frame_h = box->padding.horizontal() + box->left.size + box->right.size;
    const float frame_v = box->padding.vertical() + box->top.size + box->bottom.size;
    box->width = resolved_length(css.get_width(), basis, -1);
    box->height = resolved_length(css.get_height(), media.height, -1);
    box_effects(*box, e, media);
    {
        const bool whole = css.get_box_sizing() == litehtml::box_sizing_border_box;
        const auto limit = [&](const litehtml::css_length& l, float around, float frame, float& out) {
            if (l.is_predefined() || (l.units() == litehtml::css_units_percentage && !(around > 0))) return;
            out = std::max(0.f, resolved_length(l, around) - (whole ? frame : 0.f));
        };
        limit(css.get_min_width(), basis, frame_h, box->min_width);
        limit(css.get_max_width(), basis, frame_h, box->max_width);
        limit(css.get_min_height(), media.height, frame_v, box->min_height);
        limit(css.get_max_height(), media.height, frame_v, box->max_height);
    }
    if (css.get_box_sizing() == litehtml::box_sizing_border_box) {
        if (box->width >= 0) box->width = std::max(0.f, box->width - frame_h);
        if (box->height >= 0) box->height = std::max(0.f, box->height - frame_v);
    }
    if (box->width >= 0) box->width = std::max(box->min_width, std::min(box->max_width, box->width));
    if (box->height >= 0) box->height = std::max(box->min_height, std::min(box->max_height, box->height));
    box->background = css_color(css.get_bg().m_color);
    box->bg_image = block_background(e, media);
    if (box->bg_image && typeset::has_border_image(*box->bg_image))
        for (auto* rule : {&box->top, &box->right, &box->bottom, &box->left}) rule->color = 0;
    auto sub = media;
    sub.width = box->width > 0 ? box->width : std::max(1.f, media.width - frame_h - box->margin.horizontal());
    sub.multicolumn = false;
    sub.allow_noteref = false;
    sub.main_story = false;
    sub.cell = true;
    sub.definite = sub.picture_height = box->height;
    std::size_t cells = 0;
    struct Containing {
        InlineRuns& runs;
        bool active;
        ~Containing() { if (active) runs.positioned_containers.pop_back(); }
    } containing{runs, !media.axes.vertical() && css.get_position() != litehtml::element_position_static};
    if (containing.active)
        runs.positioned_containers.push_back({e.get(), sub.width, 0, &box->overlays, box->height});
    if (fill) fill(box->content, sub);
    else inline_block_content(box->content, e, inherited, sub, sub.width, cells);
    runs.atomic_boxes.insert(e.get());
    return box;
}

} // namespace dom
namespace {

// A picture as an atomic box, which has its frame, margins, shadows and id.
std::shared_ptr<const InlineBlockBox> framed_image(const Element& e, const Style& around, const MediaContext& media) {
    auto image = std::make_shared<InlineImage>(media.image(*e, media.width));
    auto box = std::make_shared<InlineBlockBox>(*inline_block_box(e, around, media, [](Block&, const MediaContext&) {}));
    image->margin = {};
    image->id.clear();
    image->shadows = {};
    box->image = std::move(image);
    return box;
}

// A table out of the flow: the box around it only has its place and margins.
std::shared_ptr<const InlineBlockBox> table_box(const Element& e, const Style& parent, const MediaContext& media) {
    const auto& css = e->css();
    auto box = std::make_shared<InlineBlockBox>();
    box->margin = resolved_insets(css.get_margins(), media.width);
    auto sub = media;
    sub.multicolumn = sub.allow_noteref = sub.main_story = false;
    sub.cell = sub.placed = true;
    std::size_t cells = 0;
    auto& parts = box->content.child_blocks;
    table_blocks(parts, e, parent, sub, cells);
    for (auto& part : parts) {
        if (part.table) {
            auto& table = *part.table;
            // Its percentage is of the page here, not of the box around it.
            if (table.requested_fraction > 0) table.requested_fraction = -1, table.requested_width = table.width;
            table.margin_start = table.margin_end = table.align = 0;
        }
        fit_cell_child(part, sub);
    }
    parts.front().before = parts.back().after = 0;
    media.runs.atomic_boxes.insert(e.get());
    return box;
}

// The width a box of vertical text gives its content: what the percentages
// of its children refer to. Without one of its own it is that around it.
float vertical_extent(const Element& e, float around, float frame) {
    const auto& css = e->css();
    const auto length = [&](const litehtml::css_length& l, float automatic) {
        if (l.is_predefined()) return automatic;
        const float value = resolved_length(l, around);
        return css.get_box_sizing() == litehtml::box_sizing_border_box ? std::max(0.f, value - frame) : value;
    };
    const float most = length(css.get_max_width(), std::numeric_limits<float>::infinity());
    const float asked = std::max(length(css.get_min_width(), 0), std::min(most, length(css.get_width(), around)));
    return asked > 0 ? asked : around;
}

// The float of a table is only its place and margins; the table paints itself.
Block float_table(const Element& element, const Style& parent, const MediaContext& media) {
    const auto& css = element->css();
    Block b;
    b.clear = clear_side(css.get_clear());
    fragment_style(b, css, media.multicolumn);
    b.figure = std::make_shared<FigureContent>();
    auto& f = *b.figure;
    f.text_only = true;
    f.side = float_side(css.get_float());
    f.margin = media.media_insets(css.get_margins(), media.width);
    const auto available = media.width - f.margin.horizontal();
    if (!(available > 0)) throw UnsupportedLayout("No space for a figure");
    block_style(b, element, parent, available);
    b.indent = 0;
    b.align = Alignment::Left;
    b.justify = false;
    auto box = std::make_shared<InlineBlockBox>(*table_box(element, parent, media));
    box->margin = {};
    b.pieces.emplace_back().inline_block = std::move(box);
    return b;
}

Block figure_block(const Element& element, const Style& parent, const MediaContext& outside) {
    auto media = outside;
    const auto mode = media.axes.mode;
    const bool vertical = media.axes.vertical();
    check_supported(element, mode, true);
    const auto name = tag_name(element);
    const auto& css = element->css();
    const auto style = style_of(element, parent);
    Block b;
    if (!style.hidden) {
        b.id = target_id(*element);
        b.background = css_color(css.get_bg().m_color);
        b.bg_image = block_background(element, media);
        if (name != "img" && name != "svg") {
            box_look(b, element, media);
            if (media.runs.exact && media.main_story && !vertical && css.get_overflow() != litehtml::overflow_visible) {
                b.clips = true;
                media.runs.clipped_boxes.insert(element.get());
            }
        } else if (!vertical && media.main_story && css.get_borders().is_visible()) {
            // The frame around the picture has its corners and shadows.
            if ((b.rounded = typeset::read_rounded(*element))) media.runs.rounded_boxes.insert(element.get());
            b.shadows = typeset::read_shadows(*element);
        }
    }
    const auto& borders = css.get_borders();
    if (vertical) {
        b.inline_start_rule = border_rule(borders.top, detail::RuleSide::Top);
        b.inline_end_rule = border_rule(borders.bottom, detail::RuleSide::Bottom);
        b.top_rule = border_rule(borders.right, detail::RuleSide::Right);
        b.bottom_rule = border_rule(borders.left, detail::RuleSide::Left);
        if (mode == WritingMode::VerticalLr) std::swap(b.top_rule, b.bottom_rule);
    } else {
        b.inline_start_rule = border_rule(borders.left, detail::RuleSide::Left);
        b.inline_end_rule = border_rule(borders.right, detail::RuleSide::Right);
        b.top_rule = border_rule(borders.top, detail::RuleSide::Top);
        b.bottom_rule = border_rule(borders.bottom, detail::RuleSide::Bottom);
    }
    if (style.hidden)
        b.inline_start_rule.color = b.inline_end_rule.color = b.top_rule.color = b.bottom_rule.color = 0;
    replace_border_styles(b);
    b.clear = clear_side(css.get_clear());
    fragment_style(b, css, media.multicolumn);
    b.figure = std::make_shared<FigureContent>();
    auto& f = *b.figure;
    f.side = float_side(css.get_float());
    const auto& margins = css.get_margins();
    f.auto_end = (vertical ? margins.bottom : margins.right).is_predefined();
    // From right to left a box begins at the right edge of its container.
    f.auto_start = (vertical ? margins.top : margins.left).is_predefined() ||
                   (!vertical && !f.auto_end && element->parent() &&
                    element->parent()->css().get_direction() == litehtml::direction_rtl);
    f.margin = media.media_insets(margins, media.width);
    f.padding = media.media_insets(css.get_padding(), media.width);
    f.padding.left += b.inline_start_rule.size;
    f.padding.right += b.inline_end_rule.size;
    f.padding.top += b.top_rule.size;
    f.padding.bottom += b.bottom_rule.size;
    const auto available = media.width - f.margin.horizontal() - f.padding.horizontal();
    if (!(available > 0)) throw UnsupportedLayout("No space for a figure");
    if (vertical && name != "img" && name != "svg")
        media.height = vertical_extent(element, media.height, f.padding.vertical());
    // A normal figure establishes a full track for its image and caption.
    // Floats with auto size instead shrink to their content.
    const bool unit = name == "figure" && unit_figure(element);
    const auto natural = name == "figure" && f.side == FloatSide::None ? available : -1.f;
    const bool border_box = css.get_box_sizing() == litehtml::box_sizing_border_box;
    const auto& max_dim = vertical ? css.get_max_height() : css.get_max_width();
    auto maximum = resolved_length(max_dim, media.width, available);
    if (border_box && !max_dim.is_predefined())
        maximum = std::max(0.f, maximum - f.padding.horizontal());
    const auto& raw_dim = vertical ? css.get_height() : css.get_width();
    auto requested = resolved_length(raw_dim, media.width, natural);
    if (border_box && !raw_dim.is_predefined() && requested > 0)
        requested = std::max(0.f, requested - f.padding.horizontal());
    f.width = std::min({available, maximum, requested});
    const auto basis = f.width > 0 ? f.width : available;
    if (name == "img" || name == "svg") {
        auto img = media.image(*element, media.width);
        img.margin = {}; // The image itself owns the outer margin box.
        if (b.shadows) img.shadows = {};
        img.id.clear();
        f.images.push_back(std::move(img));
        // Its CSS dimensions already live on the image. Use the final
        // scaled width for the outer edge, including after a page-height fit.
        f.width = -1;
    } else if (unit) {
        std::vector<Element> media_children;
        Element caption;
        for (const auto& child : element->children()) {
            if (const auto text = std::dynamic_pointer_cast<litehtml::el_text>(child)) {
                std::string value;
                text->get_text(value);
                if (!whitespace(value)) throw std::invalid_argument("Unwrapped figure text");
                continue;
            }
            if (child->css().get_display() == litehtml::display_none) continue;
            const auto child_tag = tag_name(child);
            if ((child_tag == "img" || child_tag == "svg") && (!caption || f.caption_before)) {
                if (media_children.size() >= 16)
                    throw UnsupportedLayout("Too many images in figure");
                media_children.push_back(child);
            } else if (child_tag == "figcaption" && !caption) {
                f.caption_before = media_children.empty();
                caption = child;
            } else {
                throw UnsupportedLayout("Layout expects images with an optional leading or trailing caption");
            }
        }
        if (media_children.empty()) throw std::invalid_argument("Missing figure image");
        for (const auto& child : media_children) {
            f.images.push_back(media.image(*child, basis));
            // A picture in the text stands on the baseline of its line.
            if (!vertical && inline_level(child) && f.images.back().align == detail::ImageAlign::Baseline)
                f.images.back().margin.bottom += std::max(0.f, (style.ascent > 0 ? style.size * (1 - style.ascent) : 0.f) +
                                                                   (style.leading - style.size) / 2);
        }
        if (caption) {
            check_supported(caption, mode);
            const auto label = style_of(caption, style);
            if (!label.hidden) f.caption_id = caption->get_attr("id", "");
            const auto margins = media.media_insets(caption->css().get_margins(), basis);
            const auto padding = media.media_insets(caption->css().get_padding(), basis);
            f.caption_start = margins.left + padding.left;
            f.caption_end = margins.right + padding.right;
            block_style(b, caption, label, basis - f.caption_start - f.caption_end);
            b.orphans = std::max(1, caption->css().get_orphans());
            b.widows = std::max(1, caption->css().get_widows());
            f.caption_gap = margins.top + padding.top;
            f.caption_after = margins.bottom + padding.bottom;
            collect(caption, label, mode, media, b);
        }
    } else if (name == "figure" || !special_element(name) || first_letter_box(element)) {
        f.text_only = true;
        if (!vertical) {
            const auto length = [&](const litehtml::css_length& l) {
                return l.is_predefined() || l.units() == litehtml::css_units_percentage ? 0.f : resolved_length(l, 0);
            };
            f.height = std::max(length(css.get_height()), length(css.get_min_height()));
            if (border_box) f.height = std::max(0.f, f.height - f.padding.vertical());
        }
        const bool has_nested = std::ranges::any_of(element->children(), nested_block);
        if (has_nested) {
            auto sub_media = media;
            sub_media.width = basis;
            sub_media.measure = basis;
            sub_media.multicolumn = false;
            sub_media.allow_noteref = false;
            sub_media.main_story = false;
            sub_media.floated = true;
            sub_media.definite = definite_length(css.get_height(), media);
            if (border_box && sub_media.definite >= 0)
                sub_media.definite = std::max(0.f, sub_media.definite - f.padding.vertical());
            build_float_children(element, style, sub_media, b.child_blocks);
            if (b.child_blocks.size() > 128)
                throw UnsupportedLayout("Floating container exceeds block limit");
            for (std::size_t i = 0; i < b.child_blocks.size(); ++i) {
                auto& sub = b.child_blocks[i];
                // A nested text float of definite width (M3 B, M0 case 09)
                // is placed against its edge of this float: exact when no
                // content follows it, which otherwise is not wrapped beside
                // it but continues below, reported. A right float needs this
                // float's final width.
                if (sub.figure && sub.figure->side != FloatSide::None && sub.figure->text_only &&
                    sub.child_blocks.empty() && sub.figure->width > 0 && !sub.writing_mode &&
                    (sub.figure->side == FloatSide::Left || f.width > 0)) {
                    const auto inner = *sub.figure;
                    const float box = inner.width + inner.padding.horizontal();
                    const float start = inner.side == FloatSide::Left
                        ? inner.margin.left : std::max(0.f, basis - inner.margin.right - box);
                    const float end = std::max(0.f, basis - start - box);
                    const bool left = inner.side == FloatSide::Left;
                    sub.margins = {start, end, left ? 0.f : std::max(0.f, start - inner.margin.left),
                                   left ? std::max(0.f, end - inner.margin.right) : 0.f};
                    sub.asked_width = box + sub.margins.fixed();
                    sub.content = sub.margins;
                    sub.content.start += inner.padding.left;
                    sub.content.end += inner.padding.right;
                    sub.pad_top = inner.padding.top;
                    sub.pad_bottom = inner.padding.bottom;
                    if (inner.height > 0) {
                        const auto id = ++media.runs.positioned_anchors;
                        sub.anchor_ids.push_back({id});
                        sub.closing_ids.push_back({id, 0, inner.height + inner.padding.vertical(), -1, typeset::own_level});
                    }
                    sub.before = inner.margin.top;
                    sub.after = inner.margin.bottom;
                    sub.figure.reset();
                    if (i + 1 < b.child_blocks.size() && media.runs.background_warnings.size() < 16)
                        media.runs.background_warnings.push_back(
                            "Approximated layout: content after a nested float is not wrapped beside it");
                }
                // Tables are laid out inside floats since M3 B.
                if (sub.writing_mode || (sub.figure && sub.figure->side != FloatSide::None))
                    throw UnsupportedLayout("Unsupported nested float or writing mode inside float");
                for (const auto& piece : sub.pieces)
                    if (piece.math) throw UnsupportedLayout("MathML inside ruby or figure");
            }
        } else {
            block_style(b, element, style, basis);
            b.orphans = std::max(1, css.get_orphans());
            b.widows = std::max(1, css.get_widows());
            collect(element, style, mode, media, b);
        }
    } else throw UnsupportedLayout("Unsupported float: " + name);
    return b;
}

} // namespace

namespace dom {

void decorate_box(typeset::BoxDecoration& box, const Element& element, const MediaContext& media) {
    box.bg_image = block_background(element, media);
    box_look(box, element, media);
}

void collect_inline(const Element& element, const Style& inherited, WritingMode mode,
                    const MediaContext& media, Block& b) {
    collect(element, inherited, mode, media, b);
}

} // namespace dom

namespace {

// Indents made for a wide page can take all of a phone's. Those of the page
// leave the text half of the width, or this many ems. Those inside it begin
// to give way at half of what is left, or this many ems, and never go on
// below the last.
constexpr float least_page_measure = 15, easy_measure = 10, least_measure = 3;

// Text narrower than `easy` gets a part of the missing room back, at least up
// to half of it. What was indented more than something else still is. Margins
// and padding give way by the same share; borders and edges outside the track
// stay. The box is not made wider than `asked`.
void leave_room(Block& b, float track, float measure, float em, float asked, InlineRuns& runs) {
    const float easy = std::min({track, measure / 2, easy_measure * em});
    const float left = track - b.content.start - b.content.end, lack = easy - left;
    if (!(lack > 0)) return;
    const float room = std::max(easy - easy / 2 * lack / (lack + easy), std::min(track, least_measure * em));
    const float missing = std::min(asked, room) - left;
    if (!(missing > .01f)) return;
    const float pad_start = b.content.start - b.margins.start - b.inline_start_rule.size;
    const float pad_end = b.content.end - b.margins.end - b.inline_end_rule.size;
    const float give = std::max(0.f, b.margins.start) + std::max(0.f, b.margins.end) + pad_start + pad_end;
    if (!(give > 0)) return;
    const float keep = std::max(0.f, 1 - missing / give);
    const auto shrink = [&](float& margin, float& content, float pad, float rule) {
        if (margin > 0) margin *= keep;
        content = margin + rule + pad * keep;
    };
    shrink(b.margins.start, b.content.start, pad_start, b.inline_start_rule.size);
    shrink(b.margins.end, b.content.end, pad_end, b.inline_end_rule.size);
    for (auto* inset : {&b.margins, &b.content}) {
        inset->slack_start *= keep;
        inset->slack_end *= keep;
    }
    warn_once(runs, narrowed_margins);
}

// Resolve the CSS normal-flow equation in the inline axis. Physical start
// here means left or top. Overconstraint follows the containing direction,
// independently of the paragraph's own bidi direction.
void inline_box(Block& b, const Element& child, const MediaContext& media) {
    const auto& css = child->css();
    const auto& m = css.get_margins();
    const auto& pad = css.get_padding();
    const auto& borders = css.get_borders();
    const auto& axes = media.axes;
    const bool vertical = axes.vertical();
    const float track = media.width;
    const auto& start = vertical ? m.top : m.left;
    const auto& end = vertical ? m.bottom : m.right;
    const auto& size = vertical ? css.get_height() : css.get_width();
    const auto& minimum = vertical ? css.get_min_height() : css.get_min_width();
    const auto& maximum = vertical ? css.get_max_height() : css.get_max_width();
    b.inline_start_rule = border_rule(vertical ? borders.top : borders.left, vertical ? detail::RuleSide::Top : detail::RuleSide::Left);
    b.inline_end_rule = border_rule(vertical ? borders.bottom : borders.right, vertical ? detail::RuleSide::Bottom : detail::RuleSide::Right);
    const auto inner_start = resolved_length(vertical ? pad.top : pad.left, track) + b.inline_start_rule.size;
    const auto inner_end = resolved_length(vertical ? pad.bottom : pad.right, track) + b.inline_end_rule.size;
    // A single body track can bleed into the reader's margins. Never let
    // one column cover another, or a negative edge escape the viewport.
    const bool bleed = axes.columns == 1 && media.main_story &&
                       std::abs(track + media.lead + media.trail - axes.inline_size()) < .01f;
    const float low = bleed ? -media.lead - (vertical ? axes.top : axes.left) : 0.f;
    const float high = bleed ? -media.trail - (vertical ? axes.bottom : axes.right) : 0.f;
    float cut_start = 0, cut_end = 0;
    const auto margin = [&](const auto& length, float bound, float& cut) {
        const auto value = length.is_predefined() ? 0.f : length.calc_percent(track);
        if (!std::isfinite(value)) throw std::invalid_argument("Invalid paragraph margin");
        cut = std::max(0.f, bound - value);
        return std::max(value, bound);
    };
    float a = margin(start, low, cut_start), z = margin(end, high, cut_end);
    const auto edges = inner_start + inner_end;
    const auto extent = [&](const auto& value, float fallback) {
        if (value.is_predefined()) return fallback;
        const auto length = resolved_length(value, track);
        return css.get_box_sizing() == litehtml::box_sizing_border_box ?
               std::max(edges, length) : length + edges;
    };
    const auto natural = track - a - z;
    const float least_start = a, least_end = z;
    const auto target = std::max(extent(minimum, edges),
        std::min(extent(maximum, std::numeric_limits<float>::infinity()), extent(size, natural)));
    if (!size.is_predefined() || target != natural) {
        const bool rtl = !vertical && child->parent() &&
                         child->parent()->css().get_direction() == litehtml::direction_rtl;
        const auto room = track - target;
        // A fixed desktop size can overflow a reader track. Reflow at its
        // edge, unless the author asked for a bleed or to be wider than a
        // box that has a fixed size itself: then at the page's.
        const auto around = child->parent();
        const auto fixed = [](const litehtml::css_length& l) {
            return !l.is_predefined() && l.units() != litehtml::css_units_percentage;
        };
        const bool wider = bleed && size.is_predefined() == false &&
            (size.units() == litehtml::css_units_percentage ? size.calc_percent(track) > track :
             around && fixed(vertical ? around->css().get_height() : around->css().get_width()));
        const float past_start = wider ? -media.lead : 0.f, past_end = wider ? -media.trail : 0.f;
        if (start.is_predefined() && end.is_predefined() && room >= 0) {
            a = z = room / 2;
        } else if (start.is_predefined() && room >= z) {
            a = room - z;
        } else if (end.is_predefined() && room >= a) {
            z = room - a;
        } else if (rtl) {
            a = std::max(std::min(past_start, a), room - z);
        } else {
            z = std::max(std::min(past_end, z), room - a);
        }
    }
    b.margins = {a, z};
    if ((media.cell || media.floated) && target < natural && size.units() != litehtml::css_units_percentage &&
        maximum.units() != litehtml::css_units_percentage) {
        b.margins.slack_start = std::max(0.f, a - least_start);
        b.margins.slack_end = std::max(0.f, z - least_end);
        if (!size.is_predefined()) b.asked_width = target + b.margins.fixed();
    }
    b.content = b.margins;
    // Where the box is cut at the edge, so is its padding: the text keeps
    // the place that a background as wide as the page was given around it.
    if (!size.is_predefined()) cut_start = cut_end = 0;
    b.content.start += std::max(b.inline_start_rule.size, inner_start - cut_start);
    b.content.end += std::max(b.inline_end_rule.size, inner_end - cut_end);
    // The canvas of a fixed page, and the width asked for, stay as they are.
    if (media.runs.exact || media.cell) return;
    const bool sized = (!size.is_predefined() || target < natural) && target > edges;
    leave_room(b, track, media.measure.value_or(axes.inline_size()), float(css.get_font_size()),
               sized ? target - edges : std::numeric_limits<float>::infinity(), media.runs);
}

// Everything else a box in the main story paints, in horizontal text.
// Boxes in notes keep the diagnostics, and those in cells do not fade.
void box_look(typeset::BoxDecoration& box, const Element& e, const MediaContext& media) {
    box.link = box_link(e, media);
    if (!(media.main_story || media.cell || media.floated) || media.axes.vertical()) return;
    const auto& css = e->css();
    auto& runs = media.runs;
    if (!css.get_box_shadows().empty()) {
        box.shadows = typeset::read_shadows(*e, typeset::ShadowKind::Outer);
        box.inner_shadows = typeset::read_shadows(*e, typeset::ShadowKind::Inset);
        if (box.shadows && box.inner_shadows) runs.shadowed_boxes.insert(e.get());
    }
    if ((box.rounded = typeset::read_rounded(*e))) runs.rounded_boxes.insert(e.get());
    box.outline = border_rule(css.get_outline());
    box.outline_offset = css.get_outline_offset();
    box.outline_shape = typeset::read_outline(*e);
    box.ground = typeset::read_ground(*e, media.width);
    if (css.get_opacity() < 1 && (media.main_story || (media.floated && !media.cell))) {
        box.opacity = std::max(0.f, float(css.get_opacity()));
        runs.faded_boxes.insert(e.get());
    }
}

} // namespace

namespace dom {

Block text_block(const Element& child, const Style& style, const Axes& axes, const MediaContext& media) {
    Block b;
    if (!style.hidden) {
        b.id = target_id(*child);
        b.background = css_color(child->css().get_bg().m_color);
        b.bg_image = block_background(child, media);
        box_look(b, child, media);
    }
    inline_box(b, child, media);
    if (style.hidden) b.inline_start_rule.color = b.inline_end_rule.color = 0;
    const float available = b.content.width(media.width);
    if (!(available > 0)) throw UnsupportedLayout("No inline space inside a paragraph");
    block_style(b, child, style, available);
    b.orphans = std::max(1, child->css().get_orphans());
    b.widows = std::max(1, child->css().get_widows());
    fragment_style(b, child->css(), media.multicolumn);
    b.clear = clear_side(child->css().get_clear());
    const auto& margin = child->css().get_margins();
    if (axes.vertical()) {
        const auto& css = child->css();
        b.before = margin.right.calc_percent(media.width);
        b.after = margin.left.calc_percent(media.width);
        b.top_rule = border_rule(css.get_borders().right, detail::RuleSide::Right);
        b.bottom_rule = border_rule(css.get_borders().left, detail::RuleSide::Left);
        if (style.hidden) b.top_rule.color = b.bottom_rule.color = 0;
        b.pad_top = resolved_length(css.get_padding().right, media.width) + b.top_rule.size;
        b.pad_bottom = resolved_length(css.get_padding().left, media.width) + b.bottom_rule.size;
        b.empty_height = resolved_length(css.get_width(), media.height);
        if (axes.mode == WritingMode::VerticalLr) {
            std::swap(b.before, b.after);
            std::swap(b.pad_top, b.pad_bottom);
            std::swap(b.top_rule, b.bottom_rule);
        }
    } else {
        b.before = margin.top.calc_percent(media.width);
        b.after = margin.bottom.calc_percent(media.width);
        const auto& css = child->css();
        b.top_rule = border_rule(css.get_borders().top, detail::RuleSide::Top);
        b.bottom_rule = border_rule(css.get_borders().bottom, detail::RuleSide::Bottom);
        if (style.hidden) b.top_rule.color = b.bottom_rule.color = 0;
        b.pad_top = resolved_length(css.get_padding().top, media.width) + b.top_rule.size;
        b.pad_bottom = resolved_length(css.get_padding().bottom, media.width) + b.bottom_rule.size;
        b.empty_height = resolved_length(css.get_height(), !media.runs.exact ? media.height : std::max(0.f, media.definite));
    }
    replace_border_styles(b);
    return b;
}

} // namespace dom

namespace {

// Notes that cannot be told apart stay where the author put them.
struct NoteConflict : std::invalid_argument { using std::invalid_argument::invalid_argument; };

struct NoteRange {
    std::size_t first, marker, end;
};

NoteRange note_blocks(std::vector<Block>& blocks, const Element& e, const Style& parent,
                      const Axes& axes, MediaContext media) {
    const auto start = blocks.size();
    auto marker = start;
    const auto id = std::string(e->get_attr("id", ""));
    check_supported(e, axes.mode);
    const auto style = style_of(e, parent);
    auto outer = text_block(e, style, axes, media);
    outer.id.clear();
    std::string text;
    media.allow_noteref = false;
    media.main_story = false;
    media.note_text = &text;
    const auto paragraph = [](const Element& child) {
        return child->css().get_display() != litehtml::display_none && tag_name(child) == "p";
    };
    if (std::any_of(e->children().begin(), e->children().end(), paragraph)) {
        media.width = outer.content.width(media.width);
        for (const auto& child : e->children()) {
            media.platform.check_cancelled();
            if (const auto t = std::dynamic_pointer_cast<litehtml::el_text>(child)) {
                std::string value;
                t->get_text(value);
                if (!whitespace(value)) throw std::invalid_argument("Mixed inline and paragraph footnote");
                continue;
            }
            if (child->css().get_display() == litehtml::display_none) continue;
            if (!paragraph(child) || is_note(child))
                throw UnsupportedLayout("Footnotes require inline text or paragraphs");
            check_supported(child, axes.mode);
            const auto inherited = style_of(child, style);
            auto b = text_block(child, inherited, axes, media);
            b.margins.start += outer.content.start;
            b.margins.end += outer.content.end;
            b.content.start += outer.content.start;
            b.content.end += outer.content.end;
            if (b.id == id) b.id.clear();
            if (!text.empty() && text.size() < note_preview_limit) text += '\n';
            const bool initial = text.empty();
            collect(child, inherited, axes.mode, media, b);
            if (initial) {
                if (has_marker(text)) marker = blocks.size();
                else text.clear();
            }
            blocks.push_back(std::move(b));
        }
        // The note pager does not emit a line for a blank paragraph. Keep
        // wrapper decoration on the first and last content lines.
        auto tail = blocks.size() - 1;
        while (tail > marker && blocks[tail].pieces.empty()) --tail;
        auto& first = blocks[marker];
        auto& last = blocks[tail];
        first.before += outer.before;
        first.pad_top += outer.pad_top;
        take_before(first, outer);
        first.clear = outer.clear;
        if (outer.top_rule.size) first.top_rule = outer.top_rule;
        last.after += outer.after;
        last.pad_bottom += outer.pad_bottom;
        if (outer.force_after) last.force_after = outer.force_after;
        last.column_after = !last.force_after && (last.column_after || outer.column_after);
        last.avoid_after = !last.force_after && !last.column_after && (last.avoid_after || outer.avoid_after);
        if (outer.avoid_inside) {
            for (auto i = marker; i <= tail; ++i) {
                blocks[i].avoid_inside = true;
                if (i < tail && !blocks[i].force_after && !blocks[i].column_after) blocks[i].avoid_after = true;
            }
        }
        if (outer.bottom_rule.size) last.bottom_rule = outer.bottom_rule;
    } else {
        collect(e, style, axes.mode, media, outer);
        blocks.push_back(std::move(outer));
    }

    // Only the popup preview is bounded. All paragraphs retain their original
    // source spans, including bytes beyond the end of this UTF-8 prefix.
    if (text.size() > note_preview_limit) {
        std::size_t end = note_preview_limit;
        while (end && (static_cast<unsigned char>(text[end]) & 0xc0) == 0x80) --end;
        text = text.substr(0, end);
    }
    if (!style.hidden) blocks[marker].footnote_id = id;
    blocks[marker].footnote_text = std::move(text);
    return {start, marker, blocks.size()};
}

void finalize_blocks(Model& model, const std::vector<NoteRange>& candidates,
                     const std::unordered_set<std::string>& note_ids, bool continuous) {
    const auto check_id = [&](const std::string& id) {
        if (!id.empty() && note_ids.contains(id))
            throw NoteConflict("Ambiguous footnote target");
    };
    const auto check_math = [&](const auto& self, const MathNode& node) -> void {
        check_id(node.id);
        for (const auto& child : node.children) self(self, child);
    };
    check_id(model.body_id);
    // Assign diagnostics before moving any footnote. A page can typeset the
    // same paragraph repeatedly without changing its number in DOM order.
    std::size_t ordinal = 0;
    for (auto& b : model.blocks) {
        check_id(b.id);
        if (b.figure) check_id(b.figure->caption_id);
        if (!note_ids.empty()) {
            for (const auto& id : b.opening_ids) check_id(id);
            for (const auto& frame : b.enclosures) check_id(frame.id);
            for (const auto& piece : b.pieces) {
                if (piece.image) {
                    check_id(piece.image->id);
                    check_id(piece.image->link_id);
                }
                if (piece.math) check_math(check_math, *piece.math);
            }
        }
        for (auto& child : b.child_blocks) {
            check_id(child.id);
            if (child.figure) check_id(child.figure->caption_id);
            if (!note_ids.empty()) {
                for (const auto& id : child.opening_ids) check_id(id);
                for (const auto& frame : child.enclosures) check_id(frame.id);
                for (const auto& piece : child.pieces) {
                    if (piece.image) {
                        check_id(piece.image->id);
                        check_id(piece.image->link_id);
                    }
                    if (piece.math) check_math(check_math, *piece.math);
                }
            }
            child.ordinal = ordinal++;
        }
        if (!b.table) b.ordinal = ordinal++;
        else for (auto& row : b.table->rows) {
            check_id(row.id);
            for (auto& cell : row.cells) {
                check_id(cell.content.id);
                cell.content.ordinal = ordinal++;
                // M2a: child blocks and nested tables of the cell.
                typeset::for_each_cell_block(cell.content, [&](const Block& part) {
                    if (&part == &cell.content) return;
                    check_id(part.id);
                    for (const auto& piece : part.pieces)
                        if (piece.image) {
                            check_id(piece.image->id);
                            check_id(piece.image->link_id);
                        }
                    if (part.table)
                        for (const auto& nested : part.table->rows) check_id(nested.id);
                });
                for (const auto& piece : cell.content.pieces)
                    if (piece.image) {
                        check_id(piece.image->id);
                        check_id(piece.image->link_id);
                    }
            }
        }
    }
    if (continuous || candidates.empty()) return;

    std::unordered_set<std::string_view> targets;
    for (const auto& [node, link] : model.links) {
        check_id(link.id);
        if (link.in_body && link.href.starts_with('#') && link.href.size() > 1)
            targets.emplace(std::string_view(link.href).substr(1));
    }
    if (targets.empty()) return;
    auto& blocks = model.blocks;
    std::size_t read = 0, write = 0;
    const auto keep_until = [&](std::size_t end) {
        while (read < end) {
            if (read != write) blocks[write] = std::move(blocks[read]);
            ++read;
            ++write;
        }
    };
    for (const auto& [first, marker, end] : candidates) {
        auto& head = blocks[marker];
        if (!targets.contains(head.footnote_id) || !has_marker(head.footnote_text)) continue;
        keep_until(first);
        auto& note = model.notes.emplace_back();
        note.id.swap(head.footnote_id);
        note.text.swap(head.footnote_text);
        note.blocks.reserve(end - first);
        while (read < end) {
            if (blocks[read].force_before || blocks[read].force_after ||
                blocks[read].column_before || blocks[read].column_after)
                throw NoteConflict("Forced break in a footnote");
            note.blocks.push_back(std::move(blocks[read++]));
        }
    }
    keep_until(blocks.size());
    blocks.resize(write);
}

// A box that paints nothing of its own and adds no space around its content.
bool plain_box(const Element& e) {
    const auto& css = e->css();
    const auto& p = css.get_padding();
    return !css.get_bg().m_color.alpha &&
           std::ranges::all_of(css.get_bg().m_image, [](const auto& i) { return i.is_empty(); }) &&
           css.get_border_image().empty() && !css.get_borders().is_visible() && css.get_opacity() == 1 &&
           css.get_box_shadows().empty() && !p.left.val() && !p.right.val() && !p.top.val() && !p.bottom.val() &&
           css.get_visibility() == litehtml::visibility_visible;
}

// An author's small-screen stylesheet can turn every cell of a table into a
// block (Standard Ebooks' drama tables at max-width 400px). CSS then wraps
// the blocks of each row in one anonymous cell of a one-column table; with
// no decoration or spacing, those anonymous boxes paint nothing and the
// table is laid out exactly as a stack of blocks.
bool stacked_table(const Element& table) {
    const auto& css = table->css();
    if (tag_name(table) != "table" || css.get_display() != litehtml::display_table || !plain_box(table))
        return false;
    if (css.get_border_collapse() != litehtml::border_collapse_collapse &&
        (css.get_border_spacing_x().val() || css.get_border_spacing_y().val()))
        return false;
    bool rows = false;
    const auto row = [&](const Element& tr) {
        if (tr->css().get_display() != litehtml::display_table_row || !plain_box(tr)) return false;
        bool cells = false;
        for (const auto& cell : tr->children()) {
            if (const auto text = std::dynamic_pointer_cast<litehtml::el_text>(cell)) {
                std::string value;
                text->get_text(value);
                if (!whitespace(value)) return false;
                continue;
            }
            const auto display = cell->css().get_display();
            if (display == litehtml::display_none) continue;
            const auto name = tag_name(cell);
            if (display != litehtml::display_block || (name != "td" && name != "th")) return false;
            cells = true;
        }
        rows = rows || cells;
        return true;
    };
    for (const auto& child : table->children()) {
        if (const auto text = std::dynamic_pointer_cast<litehtml::el_text>(child)) {
            std::string value;
            text->get_text(value);
            if (!whitespace(value)) return false;
            continue;
        }
        const auto display = child->css().get_display();
        if (display == litehtml::display_none || display == litehtml::display_table_column ||
            display == litehtml::display_table_column_group)
            continue;
        if (display == litehtml::display_table_row) {
            if (!row(child)) return false;
            continue;
        }
        if ((display != litehtml::display_table_row_group && display != litehtml::display_table_header_group &&
             display != litehtml::display_table_footer_group) || !plain_box(child))
            return false;
        for (const auto& tr : child->children()) {
            if (const auto text = std::dynamic_pointer_cast<litehtml::el_text>(tr)) {
                std::string value;
                text->get_text(value);
                if (!whitespace(value)) return false;
                continue;
            }
            if (tr->css().get_display() == litehtml::display_none) continue;
            if (!row(tr)) return false;
        }
    }
    return rows;
}

// A <figure> that the layout places as one unit: images with at most one
// figcaption before or after them. Any other figure is an ordinary block
// container in CSS and is laid out as one (M3 A).
bool unit_figure(const Element& figure) {
    bool images = false, inline_images = false, caption = false, caption_first = false;
    for (const auto& child : figure->children()) {
        if (const auto text = std::dynamic_pointer_cast<litehtml::el_text>(child)) {
            std::string value;
            text->get_text(value);
            if (!whitespace(value)) return false;
            continue;
        }
        if (child->css().get_display() == litehtml::display_none) continue;
        const auto name = tag_name(child);
        if (name == "img" || name == "svg") {
            if (caption && !caption_first) return false;
            if (images && (inline_images || inline_level(child))) return false;  // side by side in one line
            images = true;
            inline_images = inline_level(child);
        } else if (name == "figcaption" && !caption) {
            caption = true;
            caption_first = !images;
        } else {
            return false;
        }
    }
    return images;
}

// A row group, row or block cell of a table recorded as stacked.
bool stacked_part(const Element& e, const InlineRuns& runs) {
    if (runs.stacked_tables.empty()) return false;
    for (auto p = e->parent(); p; p = p->parent()) {
        if (tag_name(p) == "table") return runs.stacked_tables.contains(p.get());
        const auto display = p->css().get_display();
        if (display != litehtml::display_table_row && display != litehtml::display_table_row_group &&
            display != litehtml::display_table_header_group && display != litehtml::display_table_footer_group)
            return false;
    }
    return false;
}

// A block-level box of any element that is laid out as a container.
bool container_box(const Element& child) {
    return !std::dynamic_pointer_cast<litehtml::el_text>(child) && !inline_level(child) &&
           child->css().get_display() != litehtml::display_none && !special_element(tag_name(child));
}

bool nested_block(const Element& child) {
    if (std::dynamic_pointer_cast<litehtml::el_text>(child) ||
        child->css().get_display() == litehtml::display_none || nothing_generated(child)) return false;
    const auto name = tag_name(child);
    return ((name == "img" || name == "svg") && child->css().get_display() == litehtml::display_block) ||
           name == "table" || container_box(child) || transparent_inline(child);
}

// An inline element that wraps block-level content, such as
// XHTML <a id="x"/> parsed as an open element before a paragraph (M0 F6).
// CSS splits the inline around its blocks; it is laid out as a container.
bool transparent_inline(const Element& child) {
    if (std::dynamic_pointer_cast<litehtml::el_text>(child)) return false;
    if (child->css().get_display() != litehtml::display_inline || special_element(tag_name(child))) return false;
    return std::ranges::any_of(child->children(), nested_block);
}

// A box of its own height with nothing but a no-break space in it, as authors
// draw rectangles, is only its box: no line waits beside a float for it.
void drop_blank_text(const Element& e, Block& b) {
    if (!(b.empty_height > 0) || b.pieces.empty() || !std::ranges::all_of(b.pieces, &typeset::Source::plain_text)) return;
    std::string text;
    e->get_text(text);
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text.compare(i, 2, "\xc2\xa0") == 0) ++i;
        else if (!whitespace(std::string_view(text).substr(i, 1))) return;
    }
    b.pieces.clear();
}

// Records how the text of a paragraph looks on its first line. Which words
// are on it is known only once the lines are broken.
void style_first_line(const Element& e, const Style& own, Block& b, InlineRuns& runs) {
    const auto tag = std::dynamic_pointer_cast<litehtml::html_tag>(e);
    if (!tag || !tag->has_first_line_style() || b.pieces.empty()) return;
    std::unordered_map<std::uint32_t, std::vector<std::pair<std::uint32_t, Style>>> styles;
    const std::function<void(const Element&, const Style&)> visit = [&](const Element& at, const Style& style) {
        for (const auto& child : at->children()) {
            if (const auto text = std::dynamic_pointer_cast<litehtml::el_text>(child)) {
                if (text->source_node()) styles[text->source_node()].emplace_back(text->source_begin(), style);
            } else if (child->css().get_display() == litehtml::display_inline && !special_element(tag_name(child))) {
                visit(child, style_of(child, style, true));
            }
        }
    };
    const auto background = css_color(e->css().get_bg().m_color);
    tag->with_first_line_style([&] {
        auto style = style_of(e, own, false);
        if (const auto color = css_color(e->css().get_bg().m_color); color != background) style.background = color;
        visit(e, style);
    });
    for (auto& piece : b.pieces) {
        if (piece.ruby || piece.base.empty()) continue;
        auto line = piece.base;
        for (auto& span : line) {
            const auto found = styles.find(span.node);
            if (found == styles.end()) continue;
            const Style* style = nullptr;
            for (const auto& [begin, s] : found->second) if (begin <= span.begin) style = &s;
            if (!style || !(style->size > 0)) continue;
            auto frame = std::move(span.style.frame);
            span.style = *style;
            span.style.frame = std::move(frame);
        }
        piece.first_line = std::move(line);
    }
    runs.first_lines.insert(e.get());
}

void finish_text(std::vector<Block>& blocks, std::size_t start, Block& b) {
    // A trailing display formula already owns the last visible line.
    // Transfer the wrapper's closing edge instead of inserting an
    // artificial empty paragraph after it.
    if (b.pieces.empty() && blocks.size() > start && !blocks.back().pieces.empty() &&
        blocks.back().pieces.back().math && blocks.back().pieces.back().math->display) {
        auto& last = blocks.back();
        last.after += b.after;
        last.pad_bottom += b.pad_bottom;
        if (b.bottom_rule.size) last.bottom_rule = b.bottom_rule;
        if (b.force_after) last.force_after = b.force_after;
        last.column_after = !last.force_after && (last.column_after || b.column_after);
        last.avoid_after = !last.force_after && !last.column_after && (last.avoid_after || b.avoid_after);
        return;
    }
    blocks.push_back(std::move(b));
}

// Keep one flat resume cursor. Resolve each child in its local containing
// block before translating its geometry into the enclosing track.
// Returns the identity of the box.
std::uint32_t wrap_children(std::vector<Block>& blocks, std::size_t start, Block& outer, std::size_t& frames) {
    const auto translate = [&](detail::InlineInsets& inset) { inset.translate(outer.content); };
    // Out-of-flow positioned boxes are neither the head nor the tail.
    auto head_at = start, tail_at = blocks.size() - 1;
    while (head_at < tail_at && blocks[head_at].positioned) ++head_at;
    while (tail_at > head_at && blocks[tail_at].positioned) --tail_at;
    auto& head = blocks[head_at];
    auto& tail = blocks[tail_at];
    take_before(head, outer);
    if (outer.force_after) tail.force_after = outer.force_after;
    tail.column_after = !tail.force_after && (tail.column_after || outer.column_after);
    tail.avoid_after = !tail.force_after && !tail.column_after && (tail.avoid_after || outer.avoid_after);
    if (outer.clear != FloatSide::None) head.clear = outer.clear;
    const bool inside_top = outer.pad_top || outer.keeps_margins, inside_bottom = outer.pad_bottom || outer.keeps_margins;
    const auto opening = std::max(0.f, outer.pad_top + (inside_top ? float(head.before) : 0.f));
    const auto closing = std::max(0.f, outer.pad_bottom + (inside_bottom ? float(tail.after) : 0.f));
    head.before = inside_top ? outer.before : joined(outer.before, head.before);
    tail.after = inside_bottom ? outer.after : joined(outer.after, tail.after);
    bool first = true;
    const auto box = static_cast<std::uint32_t>(++frames);
    for (auto i = start; i < blocks.size(); ++i) {
        auto& b = blocks[i];
        translate(b.content);
        translate(b.margins);
        if (outer.asked_width > 0) b.asked_width = outer.asked_width;
        else if (b.asked_width > 0) b.asked_width += outer.content.fixed();
        if (b.positioned) {
            if (i < head_at) b.static_lead += outer.pad_top;
            continue;
        }
        if (b.table) b.table->x += outer.content.start;
        if (b.beside) translate(b.beside_box);
        for (auto& frame : b.enclosures) translate(frame.margins);
        if (outer.avoid_inside) {
            b.avoid_inside = true;
            if (&b != &tail && !b.force_after && !b.column_after) b.avoid_after = true;
        }
        if (first) {
            b.pad_top += opening;
            for (auto& edge : b.anchor_ids) edge.lead += opening;
        }
        if (b.figure && b.figure->side != FloatSide::None) {
            if (first) b.figure->in_paragraph = true;
            if (outer.opacity == 1 && !outer.clips && !outer.trims) continue;
            auto& frame = b.enclosures.emplace_back();  // it fades and is cut with the box
            static_cast<BoxDecoration&>(frame) = outer;
            frame.margins = outer.margins;
            frame.left = outer.inline_start_rule;
            frame.right = outer.inline_end_rule;
            frame.box = box;
            continue;
        }
        if (outer.inline_start_rule.size || outer.inline_end_rule.size || outer.paints() ||
            (first && (opening || !outer.id.empty())) || (&b == &tail && closing)) {
            // Nested rules can multiply one short paragraph into many
            // fragments of decoration. Bound that cost before allocating.
            if (++frames > 524288) throw std::length_error("Enclosure limit exceeded");
            Enclosure frame;
            static_cast<BoxDecoration&>(frame) = outer;
            frame.box = box;
            frame.margins = outer.margins;
            frame.left = outer.inline_start_rule;
            frame.right = outer.inline_end_rule;
            frame.first = first;
            if (first) {
                frame.id = std::exchange(outer.id, {});
                frame.top = outer.top_rule;
                frame.opening = opening;
            }
            if (&b == &tail) {
                frame.last = true;
                frame.bottom = outer.bottom_rule;
                frame.closing = closing;
            }
            b.enclosures.push_back(frame);
        }
        first = false;
    }
    if (!outer.id.empty()) head.opening_ids.push_back(std::move(outer.id));
    tail.pad_bottom += closing;
    for (auto& edge : tail.closing_ids) edge.lead += closing;
    return box;
}

// The containing block with this id starts at the first in-flow block from
// start on, and ends with the last one.
// Border-box heights: at least, and at most (-1 is auto).
struct BoxHeight {
    float least = 0, most = -1;
    bool cuts = false;  // overflow: hidden
    explicit operator bool() const { return least > 0 || most >= 0; }
};

void attach_container(std::vector<Block>& blocks, std::size_t start, std::uint32_t id, BoxHeight height = {},
                      std::uint32_t box = 0) {
    if (!id) return;
    const auto in_flow = [](const Block& b) {
        return !b.positioned && !(b.figure && b.figure->side != FloatSide::None);
    };
    const auto first = std::find_if(blocks.begin() + start, blocks.end(), in_flow);
    if (first == blocks.end()) return;
    first->anchor_ids.push_back({id});
    const auto last = std::find_if(blocks.rbegin(), blocks.rend(), in_flow);
    // Its own frame, if it has one, is the outermost so far.
    const auto count = static_cast<int>(last->enclosures.size());
    const int level = !box ? typeset::own_level : count && last->enclosures.back().box == box ? count - 1 : count;
    last->closing_ids.push_back({id, 0, height.least, height.most, level, height.cuts});
}

// A height that does not depend on content, or -1.
float definite_length(const litehtml::css_length& l, float around) {
    if (l.is_predefined()) return -1;
    if (l.units() != litehtml::css_units_percentage) return resolved_length(l, 0);
    return around < 0 ? -1 : resolved_length(l, around);
}
float definite_length(const litehtml::css_length& l, const MediaContext& media) {
    return definite_length(l, media.definite);
}

// The border-box height CSS gives a block of text or a container: the
// least one, and the one its content does not stretch, or -1.
BoxHeight box_height(const Element& e, const Block& b, const MediaContext& media) {
    if (media.axes.vertical() || !(media.main_story || media.cell || media.floated)) return {};
    const auto& css = e->css();
    const float frame = css.get_box_sizing() == litehtml::box_sizing_border_box ? 0.f : b.pad_top + b.pad_bottom;
    const auto length = [&](const litehtml::css_length& l) {
        const auto value = definite_length(l, media);
        return value < 0 ? -1.f : std::max(b.pad_top + b.pad_bottom, value + frame);
    };
    auto fixed = length(css.get_height());
    const auto least = length(css.get_min_height()), most = length(css.get_max_height());
    if (fixed >= 0 && most >= 0) fixed = std::min(fixed, most);
    if (fixed >= 0) fixed = std::max(fixed, least);
    const auto ceiling = fixed >= 0 ? fixed : most >= 0 ? std::max(most, least) : -1.f;
    const auto floor = std::max(fixed, least);
    return {floor > b.pad_top + b.pad_bottom ? floor : 0.f, ceiling, css.get_overflow() == litehtml::overflow_hidden};
}

// Lift forced boundaries into the parent story so the ordinary pager
// handles named sides, multicolumn breaks and checkpoint positions. Keep
// the opening anchor and decoration on the first fragment only.
void append_mixed_fragments(std::vector<Block>& blocks, Block outer) {
    auto children = std::move(outer.child_blocks);
    outer.child_blocks.clear();
    const auto& head = children.front();
    if (head.force_before) outer.force_before = head.force_before;
    outer.column_before = !outer.force_before && (outer.column_before || head.column_before);
    outer.avoid_before |= head.avoid_before;

    const auto& tail = children.back();
    if (!outer.force_after) outer.force_after = tail.force_after;
    outer.column_after = !outer.force_after && (outer.column_after || tail.column_after);
    outer.avoid_after |= tail.avoid_after;

    auto begin = children.begin();
    for (auto it = std::next(begin); it != children.end(); ++it) {
        const auto& prev = *std::prev(it);
        if (!prev.force_after && !prev.column_after && !it->force_before && !it->column_before)
            continue;
        auto part = outer;
        part.after = {};
        part.pad_bottom = 0;
        part.bottom_rule = {};
        part.force_after = prev.force_after;
        part.column_after = prev.column_after;
        part.avoid_after = false;
        part.child_blocks.assign(std::make_move_iterator(begin), std::make_move_iterator(it));
        blocks.push_back(std::move(part));

        outer.id.clear();
        outer.opening_ids.clear();
        outer.marker.reset();
        outer.clear = FloatSide::None;
        outer.before = outer.pad_top = 0;
        outer.top_rule = {};
        outer.force_before = it->force_before;
        outer.column_before = it->column_before;
        outer.avoid_before = false;
        begin = it;
    }
    if (begin == children.begin()) outer.child_blocks = std::move(children);
    else outer.child_blocks.assign(std::make_move_iterator(begin), std::make_move_iterator(children.end()));
    blocks.push_back(std::move(outer));
}

// A box positioned in the atomic box being read goes with that box.
bool overlay_box(const Element& e, const Style& parent, const MediaContext& media) {
    if (media.main_story || media.axes.vertical() ||
        e->css().get_position() != litehtml::element_position_absolute) return false;
    auto block = e->parent();
    while (block && block->css().get_position() == litehtml::element_position_static) block = block->parent();
    if (!block && media.cell && media.runs.outside) {
        auto page = media;
        page.main_story = true;
        page.width = media.axes.inline_size();
        media.runs.outside->push_back(positioned_block(e, parent, page));
        return true;
    }
    if (!block) return false;
    auto& containers = media.runs.positioned_containers;
    const auto found = std::ranges::find(containers, block.get(), &InlineRuns::PositionedContainer::element);
    if (found == containers.end() || !found->overlays) return false;
    if (found->overlays->size() >= 4096) throw std::length_error("Too many positioned boxes");
    auto* overlays = found->overlays;
    auto inside = media;
    inside.overlay = true;
    auto placed = positioned_block(e, parent, inside);
    overlays->push_back(placed.positioned);
    const auto& o = e->css().get_offsets();
    if ((o.left.is_predefined() && o.right.is_predefined()) || (o.top.is_predefined() && o.bottom.is_predefined())) {
        static const std::string note =
            "Approximated layout: a positioned box without offsets stands at the start of its box";
        auto& notes = media.runs.background_warnings;
        if (notes.size() < 16 && std::ranges::find(notes, note) == notes.end()) notes.push_back(note);
    }
    return true;
}

// An absolutely positioned or fixed block-level box (M3 D, M0 cases 02
// and 03): laid out like an inline-block, out of flow. Its containing
// block is the page (fixed, or no positioned ancestor) or the
// positioned parent's padding box. Other positioned ancestors, vertical or
// right-to-left text, and offsets needing a parent's height stay rejected.
bool out_of_flow(const Element& e) {
    const auto position = e->css().get_position();
    return position == litehtml::element_position_absolute || position == litehtml::element_position_fixed;
}

bool offset_on_both_axes(const Element& e) {
    const auto& o = e->css().get_offsets();
    return (!o.left.is_predefined() || !o.right.is_predefined()) &&
           (!o.top.is_predefined() || !o.bottom.is_predefined());
}

// paragraph: the block whose inline content holds e, if any.
Block positioned_block(const Element& e, const Style& parent, const MediaContext& media,
                       Block* paragraph, const BoxContent& fill) {
    const auto& css = e->css();
    const bool fixed = css.get_position() == litehtml::element_position_fixed;
    const auto rtl = [](const Element& el) { return el && el->css().get_direction() == litehtml::direction_rtl; };
    // From right to left, the place it would have in the flow is not known.
    if (media.axes.vertical() || (!media.main_story && !media.overlay) || media.multicolumn ||
        (rtl(e->parent()) && css.get_offsets().left.is_predefined() && css.get_offsets().right.is_predefined()))
        throw UnsupportedLayout(std::string("Layout requires unpositioned text: ") + (fixed ? "fixed" : "absolute"));
    Element block;
    if (!fixed)
        for (auto p = e->parent(); p; p = p->parent())
            if (p->css().get_position() != litehtml::element_position_static) {
                block = p;
                break;
            }
    // The nearest positioned ancestor: a container being built, or the
    // paragraph around e.
    auto& runs = media.runs;
    InlineRuns::PositionedContainer own{nullptr, media.width, 0};
    auto* container = &own;
    if (block) {
        const auto found = std::ranges::find(runs.positioned_containers, block.get(),
                                             &InlineRuns::PositionedContainer::element);
        if (found != runs.positioned_containers.end()) container = &*found;
        else {
            auto origin = e->parent();
            while (origin && origin != block && origin->css().get_display() == litehtml::display_inline)
                origin = origin->parent();
            if (!paragraph || origin != block || block->css().get_display() == litehtml::display_inline)
                throw UnsupportedLayout("Absolute box inside an unsupported positioned ancestor");
        }
    }
    PositionedBox p;
    p.page = !block;
    p.fixed = css.get_position() == litehtml::element_position_fixed;
    if (!p.page) {
        const auto& pc = block->css();
        const auto pad = resolved_insets(pc.get_padding(), container->width);
        p.pad_left = pad.left;
        p.pad_right = pad.right;
        p.border_top = border_rule(pc.get_borders().top, detail::RuleSide::Top).size;
        p.border_bottom = border_rule(pc.get_borders().bottom, detail::RuleSide::Bottom).size;
    }
    const float basis = p.page ? media.axes.width : container->width + p.pad_left + p.pad_right;
    const auto offset = [&](const litehtml::css_length& l, float base) {
        PositionedOffset r;
        if (l.is_predefined()) return r;
        r.set = true;
        if (l.units() == litehtml::css_units_percentage && !l.is_formula()) {
            r.percent = true;
            r.value = l.val();
        } else r.value = l.calc_percent(base);  // may be negative
        if (!std::isfinite(r.value) || std::abs(r.value) > 100000)
            throw UnsupportedLayout("Positioned offset out of range");
        return r;
    };
    const auto& o = css.get_offsets();
    p.left = offset(o.left, basis);
    p.right = offset(o.right, basis);
    p.top = offset(o.top, media.axes.height);
    p.bottom = offset(o.bottom, media.axes.height);
    // With a width and both offsets, the one at the line's end gives way.
    if (rtl(block ? block : e->parent()) && p.left.set && p.right.set && !css.get_width().is_predefined() &&
        !css.get_margins().left.is_predefined() && !css.get_margins().right.is_predefined())
        p.left = {};
    // A bottom offset alone, or a percentage of the parent's height, waits
    // for the end of the parent (resolved during layout).
    auto sub = media;
    sub.overlay = false;
    sub.width = basis;
    sub.measure = basis;
    if (container->overlays && container->height >= 0)
        sub.height = container->height + resolved_insets(block->css().get_padding(), container->width).vertical();
    // Elements whose content is not their children's text (M3 D).
    const auto name = tag_name(e);
    if (!fill && (name == "img" || name == "svg")) {
        p.box = *framed_image(e, style_of(e, parent), sub);
        p.box.fits = false;
    } else if (!fill && (name == "audio" || name == "video")) {
        p.box = *media_box(e, sub);
    } else if (!fill && name == "table" && css.get_display() == litehtml::display_table) {
        p.box = *table_box(e, parent, sub);
    } else if (!fill && (name == "math" || name == "table" || name == "object" || name == "iframe" ||
                         css.get_display() == litehtml::display_flex || css.get_column_count() > 1 ||
                         !css.get_column_width().is_predefined())) {
        throw UnsupportedLayout("Positioned " + (name.empty() ? std::string("box") : name) + " content");
    } else {
        p.box = *inline_block_box(e, style_of(e, parent), sub, fill);
    }
    p.level = css.get_z_index();
    Block b;
    if (!p.page && !container->overlays) {
        if (!container->anchor) container->anchor = ++runs.positioned_anchors;
        p.container = container->anchor;
    }
    if (paragraph) {
        if (own.anchor) {
            paragraph->anchor_ids.push_back({own.anchor});
            paragraph->closing_ids.push_back({own.anchor});
        }
        // In the paragraph's frame: its content box.
        b.margins = {paragraph->content.start, paragraph->content.end};
        b.content = b.margins;
        b.static_lead = paragraph->pad_top;
    }
    b.positioned = std::make_shared<const PositionedBox>(std::move(p));
    return b;
}

// Boxes that clip their overflow keep their floats inside and stand beside
// the floats around them.
bool contains_floats(const Element& e, const MediaContext& media) {
    return !media.axes.vertical() && e->css().get_overflow() != litehtml::overflow_visible &&
           e->css().get_display() != litehtml::display_inline;
}

void stand_beside(std::vector<Block>& blocks, std::size_t start, const Element& e, detail::InlineInsets margins,
                  const Block& frame, const MediaContext& media) {
    if (!media.main_story || !contains_floats(e, media)) return;
    for (auto i = start; i < blocks.size(); ++i)
        if (blocks[i].table || blocks[i].figure || blocks[i].writing_mode) return;
    const auto& css = e->css();
    const auto& m = css.get_margins();
    const float edges = frame.content.start - frame.margins.start + frame.content.end - frame.margins.end;
    const auto extent = [&](const litehtml::css_length& value, float fallback) {
        if (value.is_predefined()) return fallback;
        const auto length = resolved_length(value, media.width);
        return css.get_box_sizing() == litehtml::box_sizing_border_box ? std::max(edges, length) : length + edges;
    };
    auto box = std::make_shared<typeset::BesideFloats>();
    box->margins = margins;
    box->auto_start = m.left.is_predefined();
    box->auto_end = m.right.is_predefined();
    if (!box->auto_start) box->start = m.left.calc_percent(media.width);
    if (!box->auto_end) box->end = m.right.calc_percent(media.width);
    box->least = extent(css.get_min_width(), edges + 1);
    box->most = extent(css.get_max_width(), std::numeric_limits<float>::infinity());
    box->sized = !css.get_width().is_predefined();
    if (box->sized) box->width = std::max(box->least, std::min(box->most, extent(css.get_width(), 0)));
    box->height = box_height(e, frame, media).least;
    for (auto i = start; i < blocks.size(); ++i) {
        blocks[i].beside = box;
        blocks[i].beside_box = margins;
        blocks[i].beside_level = blocks[i].enclosures.size();
    }
}

struct StoryBuilder {
    std::vector<Block>& blocks;
    std::vector<NoteRange>& candidates;
    std::unordered_set<std::string>& note_ids;
    std::size_t& cells;
    std::size_t frames = 0;
    bool continuous = false;

    void append(const Element&, const Style&, const MediaContext&, unsigned);
};

// Plain content between blocks: one paragraph for each run of lines.
void plain_blocks(std::vector<Block>& blocks, const Element& element, const Element& container,
                  const Style& parent, const MediaContext& media) {
    std::optional<Block> paragraph;
    const auto end = [&] {
        if (paragraph && !paragraph->pieces.empty()) finish_text(blocks, blocks.size(), *paragraph);
        paragraph.reset();
    };
    plain_content(element, parent, media, nullptr, false, nullptr, 0, [&]() -> Block& {
        if (!paragraph) {
            paragraph.emplace();
            block_style(*paragraph, container, parent, media.width);
            paragraph->indent = 0;
        }
        return *paragraph;
    }, end);
    end();
    media.runs.close_ids(media.runs.last_text_node, media.runs.last_text_end);
}

// An inline picture or formula directly in the body that text follows, or
// another picture that has room beside it. One alone is a plate.
bool in_text_line(litehtml::elements_list::const_iterator at, const litehtml::elements_list& all, const Element& e,
                  const MediaContext& media) {
    if (!inline_level(e)) return false;
    const auto narrow = [&](const Element& picture) {
        const auto name = tag_name(picture);
        if (name == "math" || (name == "img" && !*picture->get_attr("src", ""))) return false;
        const auto image = media.image(*picture, media.width);
        const auto size = image.size(media.platform, std::numeric_limits<float>::infinity(),
                                     std::numeric_limits<float>::infinity());
        return size.width > 0 && size.width + image.margin.horizontal() <= media.width / 2;
    };
    bool beside = false;
    for (++at; at != all.end(); ++at) {
        const auto& next = *at;
        if (const auto text = std::dynamic_pointer_cast<litehtml::el_text>(next)) {
            if (text->is_space()) continue;
            return true;
        }
        const auto name = tag_name(next);
        const bool in_line = inline_level(next) && !out_of_flow(next) && next->css().get_float() == litehtml::float_none;
        if (name == "img" || name == "svg" || name == "math") {
            if (!in_line) break;
            if (!beside && narrow(e) && narrow(next)) beside = true;
            continue;
        }
        if (in_line && name != "br") return true;
        break;
    }
    return beside;
}

void StoryBuilder::append(const Element& container, const Style& parent,
                          const MediaContext& media, unsigned depth) {
    if (const OwnLink own(container, media); own.media.link && !media.link)
        return append(container, parent, own.media, depth);
    const auto& axes = media.axes;
    const auto mode = axes.mode;
    const auto begin = blocks.size();
    auto run = begin;
    std::optional<Block> anonymous;
    const auto flush = [&] {
        if (anonymous && !anonymous->pieces.empty())
            finish_text(blocks, run, *anonymous);
        anonymous.reset();
    };
    const bool preserve_ws = parent.white_space == WhiteSpace::Pre ||
                             parent.white_space == WhiteSpace::PreWrap;
    if (scroll_content(blocks, container, parent, media, cells) ||
        flex_content(blocks, container, parent, media, cells)) {
        for (const auto& child : container->children())
            if (!std::dynamic_pointer_cast<litehtml::el_text>(child) && out_of_flow(child) &&
                child->css().get_display() != litehtml::display_none)
                blocks.push_back(positioned_block(child, parent, media));
        return;
    }
    int list_counter = 1, list_step = 1;
    if (tag_name(container) == "ol") {
        const bool reversed = container->get_attr("reversed") != nullptr;
        list_step = reversed ? -1 : 1;
        if (const auto start_attr = parse_int_attr(*container, "start")) list_counter = *start_attr;
        else if (reversed) {
            int items = 0;
            for (const auto& c : container->children()) {
                if (!std::dynamic_pointer_cast<litehtml::el_text>(c) &&
                    c->css().get_display() == litehtml::display_list_item)
                    ++items;
            }
            list_counter = items;
        }
    }
    // Absolute descendants find their containing block here.
    struct Containing {
        InlineRuns& runs;
        bool active;
        ~Containing() { if (active) runs.positioned_containers.pop_back(); }
    } containing{media.runs, container->css().get_position() != litehtml::element_position_static};
    if (containing.active) media.runs.positioned_containers.push_back({container.get(), media.width, 0});
    // Locate a rejection at the innermost child being built (M1 diagnostics).
    const litehtml::element* current = container.get();
    // Blocks keep the start tag of the innermost element that built them.
    struct Origin {
        std::vector<Block>& blocks;
        std::size_t from;
        const litehtml::element* const& at;
        ~Origin() {
            for (auto i = from; i < blocks.size(); ++i)
                if (!blocks[i].source && at->source_end() && !dynamic_cast<const litehtml::el_text*>(at))
                    blocks[i].source = at->source_begin();
        }
    };
    try {
    for (auto it = container->children().begin(); it != container->children().end(); ++it) {
        const auto& child = *it;
        const Origin origin{blocks, blocks.size(), current};
        current = child.get();
        media.platform.check_cancelled();
        const auto text = std::dynamic_pointer_cast<litehtml::el_text>(child);
        if (!text && (child->css().get_display() == litehtml::display_none || nothing_generated(child))) continue;
        // Whitespace between blocks does not start an anonymous paragraph.
        if (text && !anonymous && !preserve_ws && text->is_space()) continue;
        const Reading reading(media.runs.plain, child.get());
        const bool plain = !text && media.runs.plain.elements.contains(child.get());
        if (plain && child->css().get_display() != litehtml::display_inline &&
            child->css().get_display() != litehtml::display_inline_block) {
            flush();
            plain_blocks(blocks, child, container, parent, media);
            continue;
        }
        const auto name = text ? std::string{} : tag_name(child);
        const bool standalone = !text && !depth && (((name == "img" || name == "svg" || name == "math") &&
             !((anonymous && !anonymous->pieces.empty() && inline_level(child)) ||
               in_text_line(it, container->children(), child, media))) ||
            child->css().get_float() != litehtml::float_none || is_note(child) ||
            (name == "span" && child->children().empty() && print_boundary(child)));
        // An offset box inside a run of text leaves the line without
        // breaking it; without offsets it stands where the text breaks.
        if (!text && !plain && out_of_flow(child) && overlay_box(child, parent, media)) continue;
        if (!text && !plain && out_of_flow(child) && (!anonymous || anonymous->pieces.empty() || offset_on_both_axes(child))) {
            blocks.push_back(positioned_block(child, parent, media));
            continue;
        }
        const bool in_line = media.cell && !text && !out_of_flow(child) &&
                             (name == "img" || name == "svg" || child->css().get_float() != litehtml::float_none);
        if (plain || in_line || (!standalone && (text || (!out_of_flow(child) && !nested_block(child))))) {
            // display:block: on a line of its own, without the text's height.
            const bool player = !plain && (name == "audio" || name == "video") && !inline_level(child) &&
                                child->css().get_float() == litehtml::float_none;
            if (player) flush();
            if (!anonymous) {
                anonymous.emplace();
                block_style(*anonymous, container, parent, media.width);
                anonymous->orphans = std::max(1, container->css().get_orphans());
                anonymous->widows = std::max(1, container->css().get_widows());
                if (blocks.size() != begin && depth) anonymous->indent = 0;
                run = blocks.size();
            }
            const bool own_line = in_line && child->css().get_display() == litehtml::display_block &&
                                  child->css().get_float() == litehtml::float_none;
            if (own_line && !anonymous->pieces.empty()) anonymous->pieces.emplace_back().newline = true;
            collect(container, parent, mode, media, *anonymous, media.cell ? nullptr : &blocks, nullptr, false, 0,
                    nullptr, {}, it);
            if (own_line) {
                const auto& m = child->css().get_margins();
                if (m.left.is_predefined() && m.right.is_predefined() && anonymous->pieces.size() == 1)
                    anonymous->align = Alignment::Center;
                flush();
            } else if (player && anonymous->pieces.size() == 1 && anonymous->pieces.front().inline_block) {
                auto box = std::make_shared<InlineBlockBox>(*anonymous->pieces.front().inline_block);
                const auto& m = child->css().get_margins();
                if (m.left.is_predefined()) anonymous->align = m.right.is_predefined() ? Alignment::Center : Alignment::Right;
                else anonymous->align = Alignment::Left;
                anonymous->justify = false;
                anonymous->indent = anonymous->leading = anonymous->ascent = anonymous->descent = 0;
                anonymous->before = std::exchange(box->margin.top, 0.f);
                anonymous->after = std::exchange(box->margin.bottom, 0.f);
                anonymous->pieces.front().inline_block = std::move(box);
                flush();
            }
            continue;
        }
        flush();
        // Blocks built for a relatively positioned block-level child are
        // painted shifted by its offset, accumulated through nested boxes.
        struct RelativeShift {
            std::vector<Block>& blocks;
            std::size_t begin;
            float dx, dy;
            ~RelativeShift() {
                if (!dx && !dy) return;
                for (auto i = begin; i < blocks.size(); ++i) {
                    blocks[i].shift_x += dx, blocks[i].shift_y += dy;
                    for (auto& frame : blocks[i].enclosures) frame.shift_x += dx, frame.shift_y += dy;
                }
            }
        } relative{blocks, blocks.size(), 0, 0};
        if (!text && child->css().get_position() == litehtml::element_position_relative &&
            child->css().get_display() != litehtml::display_inline) {
            const auto& o = child->css().get_offsets();
            const auto length = [](const litehtml::css_length& l, float basis) {
                return l.is_predefined() ? 0.f : l.calc_percent(basis);
            };
            // Percentages of a height that follows the content are automatic.
            const float tall = std::max(0.f, media.definite);
            const float x = !o.left.is_predefined() ? length(o.left, media.width) : -length(o.right, media.width);
            const float y = !o.top.is_predefined() ? length(o.top, tall) : -length(o.bottom, tall);
            if (std::isfinite(x) && std::isfinite(y) && std::abs(x) < 100000 && std::abs(y) < 100000)
                relative.dx = x, relative.dy = y;
        }
        if (!text && out_of_flow(child)) {
            blocks.push_back(positioned_block(child, parent, media));
            continue;
        }
        if (name == "span" && child->children().empty() && print_boundary(child)) {
            media.runs.remember_marker(child);
            continue;
        }
        // A source position in the main story cannot be transferred to an
        // unrelated note, caption, table or standalone formula.
        if (is_note(child) || name == "table" || name == "figure" || name == "img" || name == "svg" ||
            name == "math" || child->css().get_float() != litehtml::float_none)
            media.runs.page_markers.pending.clear();
        if (names_note(child) && (!is_note(child) || depth || media.runs.plain.places_note(child.get()))) {
            keep_note(child, media.runs);
        } else if (is_note(child)) {
            if (name != "aside" && name != "div" && name != "p" && name != "section")
                throw UnsupportedLayout("Unsupported footnote container");
            const auto range = note_blocks(blocks, child, parent, axes, media);
            const auto& id = blocks[range.marker].footnote_id;
            if (!id.empty() && !note_ids.insert(id).second)
                throw NoteConflict("Duplicate footnote id");
            candidates.push_back(range);
            continue;
        }
        if (name == "math") {
            blocks.push_back(math_block(child, math_formula(child, parent, mode, media), media));
            continue;
        }
        if (name == "table" && stacked_table(child)) media.runs.stacked_tables.insert(child.get());
        // Parts of a stacked table are laid out as block containers.
        // A figure that is not one image unit, and not floated, is a block
        // container like <div>.
        const bool figure_group = name == "figure" && child->css().get_float() == litehtml::float_none &&
                                  (media.cell || !unit_figure(child));
        const bool stacked = media.runs.stacked_tables.contains(child.get()) ||
                             ((name == "thead" || name == "tbody" || name == "tfoot" || name == "tr" ||
                               name == "td" || name == "th") && stacked_part(child, media.runs));
        if (multicol_block(blocks, child, parent, media, cells)) continue;
        if (name == "table" && !stacked && !media.cell && !axes.vertical() &&
            child->css().get_float() != litehtml::float_none) {
            blocks.push_back(float_table(child, parent, media));
            continue;
        }
        if (name == "table" && !stacked) {
            auto table_media = media;
            table_media.allow_noteref = false;
            table_media.main_story = false;
            std::vector<Block> outside;
            if (media.main_story) media.runs.outside = &outside;
            const auto at = blocks.size();
            table_blocks(blocks, child, parent, table_media, cells);
            if (media.main_story) media.runs.outside = nullptr;
            blocks.insert(blocks.begin() + static_cast<std::ptrdiff_t>(at), std::make_move_iterator(outside.begin()),
                          std::make_move_iterator(outside.end()));
            continue;
        }
        if ((name == "figure" && !figure_group) || name == "img" || name == "svg" ||
            child->css().get_float() != litehtml::float_none) {
            blocks.push_back(figure_block(child, parent, media));
            if (auto& b = blocks.back(); media.main_story && b.figure && b.figure->side == FloatSide::None) {
                // Its margins collapse with those of its neighbours.
                b.before = Margin(std::exchange(b.figure->margin.top, 0.f));
                b.after = Margin(std::exchange(b.figure->margin.bottom, 0.f));
            }
            continue;
        }
        const bool heading = heading_tag(name);
        const bool transparent = transparent_inline(child);
        if (special_element(name) && !stacked)
            throw UnsupportedLayout("Unsupported block: " + name);
        const auto child_mode = writing(child, mode);
        const bool child_vertical = child_mode != WritingMode::HorizontalTb;
        const bool orthogonal = child_vertical != axes.vertical();
        const bool independent = child_mode != mode;
        const bool cell = name == "td" || name == "th";
        const bool has_nested = (stacked && !cell) || (flex_row(child) && !axes.vertical()) ||
                                scroll_box(child, media) ||
                                (contains_floats(child, media) && name != "p" && !heading && !child_vertical && !axes.vertical() &&
                                 std::ranges::any_of(child->children(), [](const Element& e) {
                                     return !std::dynamic_pointer_cast<litehtml::el_text>(e) &&
                                            e->css().get_float() != litehtml::float_none &&
                                            e->css().get_display() != litehtml::display_none; })) ||
                                std::ranges::any_of(child->children(), nested_block);
        check_supported(child, child_mode);
        const auto style = style_of(child, parent);
        std::optional<ListMarker> item_marker;
        if (child->css().get_display() == litehtml::display_list_item) {
            if (const auto explicit_val = parse_int_attr(*child, "value")) list_counter = *explicit_val;
            const int index = list_counter;
            list_counter += list_step;
            const bool outside = child->css().get_list_style_position() == litehtml::list_style_position_outside;
            if (const auto& src = child->css().get_list_style_image(); !src.empty() && !style.hidden) {
                const auto& base = child->css().get_list_style_image_baseurl();
                const auto path = media.platform.resolve(src, base.empty() ? media.path : base);
                auto natural = path.empty() ? Box{} : media.platform.image_size(path);
                if (natural.width > 0 && natural.height > 0 && std::isfinite(natural.width) &&
                    std::isfinite(natural.height)) {
                    auto image = std::make_shared<InlineImage>();
                    image->path = path;
                    image->vertical = axes.vertical();
                    if (image->vertical) std::swap(natural.width, natural.height);
                    image->width = natural.width;
                    image->height = natural.height;
                    item_marker = ListMarker{{}, style, outside, ListMarker::Shape::None, 0, std::move(image), false};
                } else if (media.runs.background_warnings.size() < 16) {
                    // CSS falls back to list-style-type.
                    media.runs.background_warnings.push_back("Missing list-style-image: " + src.substr(0, 256));
                }
            }
            if (!style.hidden && !item_marker) {
                const auto type = child->css().get_list_style_type();
                const auto shape = list_marker_shape(type);
                auto label = !(style.size > 0) ? std::string{} : format_list_marker(type, index);
                if (!label.empty() || (style.size > 0 && shape != ListMarker::Shape::None))
                    item_marker = ListMarker{std::move(label), style, outside, shape, 0, nullptr, false};
            }
        }
        auto b = text_block(child, style, axes, media);
        b.heading = heading;
        if (transparent) {
            // The parts of an inline box around blocks have no box here.
            static_cast<typeset::BoxDecoration&>(b) = {};
            b.before = b.after = {};
            b.pad_top = b.pad_bottom = 0;
            b.top_rule = b.bottom_rule = b.inline_start_rule = b.inline_end_rule = {};
            b.margins = b.content = {};
        }
        if (independent) {
            b.writing_mode = child_mode;
            // Parallel vertical flows share the inline track. inline_box has
            // already resolved height, margins, padding and box-sizing.
            if (!orthogonal) b.child_inline_size = b.content.width(media.width);
            const auto& css = child->css();
            const auto& child_inline_dim = child_vertical ? css.get_height() : css.get_width();
            if (orthogonal && !child_inline_dim.is_predefined()) {
                float dim = resolved_length(child_inline_dim, media.height, -1);
                if (css.get_box_sizing() == litehtml::box_sizing_border_box && dim > 0)
                    dim = std::max(0.f, dim - b.pad_top - b.pad_bottom);
                b.child_inline_size = dim;
            }
            const float indent_basis = b.child_inline_size > 0 ? b.child_inline_size : media.height;
            set_indent(b, child, indent_basis);
        }
        const auto start = blocks.size();
        auto paragraph_media = media;
        paragraph_media.width = b.content.width(media.width);
        if (const auto& css = child->css(); !(axes.vertical() ? css.get_height() : css.get_width()).is_predefined())
            paragraph_media.measure = paragraph_media.width;
        if (child->css().get_column_count() <= 1) {
            paragraph_media.lead += b.content.start;
            paragraph_media.trail += b.content.end;
        }
        if (axes.vertical()) paragraph_media.height = vertical_extent(child, media.height, b.pad_top + b.pad_bottom);
        paragraph_media.definite = definite_length(child->css().get_height(), media);
        paragraph_media.picture_height = definite_length(child->css().get_height(), media.picture_height);
        if (child->css().get_box_sizing() == litehtml::box_sizing_border_box)
            for (auto* length : {&paragraph_media.definite, &paragraph_media.picture_height})
                if (*length >= 0) *length = std::max(0.f, *length - b.pad_top - b.pad_bottom);
        if (media.main_story && !axes.vertical() && child->css().get_overflow() != litehtml::overflow_visible) {
            if (media.runs.exact) {
                b.clips = true;
                media.runs.clipped_boxes.insert(child.get());
            } else {
                b.trims = child->css().get_overflow() == litehtml::overflow_hidden;
            }
        }
        // A link around blocks is one link on every line inside it.
        LinkInfo around;
        if (name == "a") {
            around = read_link(child, media, !has_nested);
            around.id.clear();  // the box itself has it
            if (!around.href.empty()) paragraph_media.link = &around;
        }
        if (has_nested && !independent) {
            if (depth >= 64) throw std::length_error("Block nesting limit exceeded");
            const auto previous = media.runs.body;
            if (axes.vertical()) media.runs.body = combination(child, previous);
            media.runs.loose_anchor = 0;
            append(child, style, paragraph_media, depth + 1);
            media.runs.body = previous;
            if (std::all_of(blocks.begin() + start, blocks.end(), [](const Block& x) { return x.positioned; })) {
                // Only out-of-flow content: the box itself stays, as an empty
                // block of its own height and decoration.
                for (auto i = start; i < blocks.size(); ++i) {
                    blocks[i].margins.start += b.content.start;
                    blocks[i].margins.end += b.content.end;
                    blocks[i].content = blocks[i].margins;
                    blocks[i].static_lead += b.pad_top;
                }
                if (const auto anchor = std::exchange(media.runs.loose_anchor, 0)) {
                    b.anchor_ids.push_back({anchor});
                    b.closing_ids.push_back({anchor});
                } else if (blocks.size() > start && b.id.empty() && !b.empty_height && !b.pad_top && !b.pad_bottom &&
                           resolved_length(child->css().get_height(), media.height) <= 0 &&
                           !b.force_before && !b.force_after && !b.column_before && !b.column_after) {
                    continue;  // takes no space: no in-flow content of its parent either
                }
            } else {
                auto anchor = std::exchange(media.runs.loose_anchor, 0);
                const auto height = box_height(child, b, media);
                if (height && !anchor) anchor = ++media.runs.positioned_anchors;
                if (contains_floats(child, media) &&
                    std::any_of(blocks.begin() + start, blocks.end(), [](const Block& x) {
                        return x.figure && x.figure->side != FloatSide::None; })) {
                    if (std::all_of(blocks.begin() + start, blocks.end(), [](const Block& x) {
                            return x.positioned || (x.figure && x.figure->side != FloatSide::None); })) {
                        Block opening;  // the box begins where its floats do
                        opening.source = blocks.back().source;
                        blocks.push_back(std::move(opening));
                    }
                    Block end;  // its floats are part of its height
                    end.clear = FloatSide::Both;
                    end.source = blocks.back().source;
                    blocks.push_back(std::move(end));
                }
                if ((b.paints() || b.pad_top || b.pad_bottom || typeset::BoxRules{b.top_rule, b.inline_end_rule,
                                                                             b.bottom_rule, b.inline_start_rule}.any()) &&
                    std::all_of(blocks.begin() + start, blocks.end(), [](const Block& x) {
                        return x.positioned || (x.figure && x.figure->side != FloatSide::None); })) {
                    Block empty;  // a box around floats alone keeps its own padding and decoration
                    empty.source = blocks.back().source;
                    blocks.push_back(std::move(empty));
                }
                b.keeps_margins = contains_floats(child, media) || (name == "tr" && stacked_part(child, media.runs));
                const auto margins = b.margins;
                const auto box = wrap_children(blocks, start, b, frames);
                stand_beside(blocks, start, child, margins, b, media);
                attach_container(blocks, start, anchor, height, box);
                if (item_marker && !blocks[start].marker && !blocks[start].table && !blocks[start].figure) {
                    const auto& first = blocks[start];
                    item_marker->inset = first.rtl ? first.content.end - margins.end : first.content.start - margins.start;
                    order_label(*item_marker, first.rtl && !axes.vertical());
                    blocks[start].marker = std::move(item_marker);
                }
                continue;
            }
        } else if (independent) {
            Axes sub_axes = axes;
            sub_axes.mode = child_mode;
            sub_axes.columns = 1;
            MediaContext sub_media{media.platform, media.path,
                                       b.child_inline_size > 0 ? b.child_inline_size : media.height,
                                       orthogonal ? b.content.width(media.width) : media.height,
                                       media.links, media.runs, sub_axes, false, nullptr, media.multicolumn, false};
            const bool saved_v = media.runs.vertical;
            const auto saved_body = media.runs.body;
            media.runs.vertical = child_vertical;
            media.runs.body = child_vertical ? combination(child, {}) : Combine{};
            struct RestoreRuns {
                InlineRuns& runs; bool v; Combine c;
                ~RestoreRuns() { runs.vertical = v; runs.body = c; }
            } restore_runs{media.runs, saved_v, saved_body};
            if (has_nested) {
                if (depth >= 64) throw std::length_error("Block nesting limit exceeded");
                std::vector<NoteRange> sub_notes;
                std::unordered_set<std::string> sub_note_ids;
                std::size_t sub_cells = 0;
                StoryBuilder sub_builder{b.child_blocks, sub_notes, sub_note_ids, sub_cells, frames, continuous};
                sub_builder.append(child, style, sub_media, depth + 1);
                frames = sub_builder.frames;
                if (b.child_blocks.size() > 256)
                    throw UnsupportedLayout("Orthogonal container exceeds block limit");
                for (const auto& sub_block : b.child_blocks) {
                    if (sub_block.table || sub_block.figure || sub_block.writing_mode)
                        throw UnsupportedLayout("Unsupported nested block inside orthogonal container");
                    for (const auto& piece : sub_block.pieces)
                        if (piece.image || piece.math)
                            throw UnsupportedLayout("Unsupported media or formula inside orthogonal block");
                }
            } else {
                collect(child, style, child_mode, sub_media, b, nullptr);
                for (const auto& piece : b.pieces)
                    if (piece.image || piece.math)
                        throw UnsupportedLayout("Unsupported media or formula inside orthogonal block");
            }
        } else {
            collect(child, style, mode, paragraph_media, b, &blocks);
            drop_blank_text(child, b);
            style_first_line(child, style, b, media.runs);
        }
        if (item_marker) {
            item_marker->inset = b.rtl ? b.content.end - b.margins.end : b.content.start - b.margins.start;
            order_label(*item_marker, b.rtl && !axes.vertical());
            b.marker = std::move(item_marker);
        }
        if (!continuous && b.writing_mode && !b.child_blocks.empty())
            append_mixed_fragments(blocks, std::move(b));
        else {
            const auto height = b.pieces.empty() ? BoxHeight{} : box_height(child, b, media);
            Block frame;
            frame.margins = b.margins, frame.content = b.content;
            frame.pad_top = b.pad_top, frame.pad_bottom = b.pad_bottom;
            finish_text(blocks, start, b);
            if (blocks.size() == start + 1) stand_beside(blocks, start, child, frame.margins, frame, media);
            if (height) attach_container(blocks, start, ++media.runs.positioned_anchors, height);
        }
    }

    flush();
    if (const auto container_anchor = containing.active ? media.runs.positioned_containers.back().anchor : 0) {
        // Boxes built deeper in are offset from this container by the
        // insets collected so far; its own parents only move them along.
        for (auto i = begin; i < blocks.size(); ++i)
            if (auto& b = blocks[i]; b.positioned && b.positioned->container == container_anchor &&
                                     (b.margins.start || b.margins.end)) {
                auto moved = std::make_shared<PositionedBox>(*b.positioned);
                moved->pad_left += b.margins.start;
                moved->pad_right += b.margins.end;
                b.positioned = std::move(moved);
            }
        // Attached once this container's own box is wrapped around them.
        if (depth) media.runs.loose_anchor = container_anchor;
        else attach_container(blocks, begin, container_anchor, {}, ~0u);
    }
    } catch (UnsupportedLayout& error) {
        // Text nodes and generated boxes have no start tag: use the container.
        const litehtml::element* at = current && current->source_end() ? current : container.get();
        if (!error.located() && at && at->source_end() > at->source_begin()) {
            error.source_begin = at->source_begin();
            error.source_end = at->source_end();
        }
        throw;
    }
}

void build_float_children(const Element& element, const Style& style,
                          const MediaContext& media, std::vector<Block>& out) {
    std::vector<NoteRange> sub_notes;
    std::unordered_set<std::string> sub_note_ids;
    std::size_t sub_cells = 0;
    std::size_t sub_frames = 0;
    StoryBuilder sub_builder{out, sub_notes, sub_note_ids, sub_cells, sub_frames};
    sub_builder.append(element, style, media, 1);
}

} // namespace

namespace dom {
bool has_block_children(const Element& element) {
    return flex_row(element) || std::ranges::any_of(element->children(), nested_block);
}

void collect_child(const Element& container, const Style& style, const MediaContext& media, Block& b,
                   litehtml::elements_list::const_iterator child) {
    collect(container, style, media.axes.mode, media, b, nullptr, nullptr, false, 0, nullptr, {}, child);
}

void build_cell_children(const Element& element, const Style& style,
                         const MediaContext& media, std::vector<Block>& out, std::size_t& cells) {
    std::vector<NoteRange> sub_notes;
    std::unordered_set<std::string> sub_note_ids;
    StoryBuilder builder{out, sub_notes, sub_note_ids, cells, 0};
    builder.append(element, style, media, 1);
}
} // namespace dom

namespace {
Model read_once(const Element& root, Scene& scene, Platform& platform, const std::string& path,
                const PageOptions& options, float width, float height, PlainContent& plain) {
    Model model;
    auto& [axes, body_id, background, background_image, blocks, notes, links, page_markers, inline_ids, hidden_nodes,
           generated, in_place_notes, inline_ends, partly_hidden] = model;
    axes.width = width;
    axes.height = height;
    Element body;
    for (const auto& e : root->children()) if (e->is_body()) { body = e; break; }
    if (!body) throw std::invalid_argument("Missing HTML body");
    const auto mode = document_writing_mode(root);
    axes.mode = options.writing_mode.value_or(mode);
    std::erase_if(scene.warnings, [](const std::string& message) {
        return message.starts_with("Unsupported CSS value: ") &&
               (message.ends_with("writing-mode: vertical-rl") ||
                message.ends_with("writing-mode: vertical-lr"));
    });
    const auto& m = body->css().get_margins();
    const auto& p = body->css().get_padding();
    const auto side = [width = axes.width](const auto& a, const auto& b) {
        return std::max(0.f, a.calc_percent(width) + b.calc_percent(width));
    };
    axes.left = side(m.left, p.left);
    axes.right = side(m.right, p.right);
    axes.top = side(m.top, p.top);
    axes.bottom = side(m.bottom, p.bottom);
    {
        const auto& borders = body->css().get_borders();
        const bool rl = axes.mode == WritingMode::VerticalRl, lr = axes.mode == WritingMode::VerticalLr;
        const auto& margin = rl ? m.right : lr ? m.left : m.top;
        const auto& padding = rl ? p.right : lr ? p.left : p.top;
        const auto& border = rl ? borders.right : lr ? borders.left : borders.top;
        if (padding.calc_percent(axes.width) == 0 && border.width.val() == 0)
            axes.collapsing_start = std::max(0.f, margin.calc_percent(axes.width));
        if (!axes.vertical() && p.bottom.calc_percent(axes.width) == 0 && borders.bottom.width.val() == 0)
            axes.collapsing_end = std::max(0.f, m.bottom.calc_percent(axes.width));
    }
    if (!options.fixed_canvas) {
        // The same for the margins of the page: they keep at most half of it
        // unless the text has enough without that.
        auto& start = axes.vertical() ? axes.top : axes.left;
        auto& end = axes.vertical() ? axes.bottom : axes.right;
        const float page = start + end + axes.inline_size();
        const float least = std::min(page / 2, least_page_measure * float(body->css().get_font_size()));
        if (axes.inline_size() < least) {
            const float keep = (page - least) / (start + end);
            start *= keep;
            end *= keep;
            scene.warnings.push_back(narrowed_margins);
        }
    }
    if (!(axes.inline_size() > 0 && axes.block_size() > 0))
    {
        // Page margins that leave no page: the text needs it more.
        const auto width = axes.width - axes.left - axes.right, height = axes.height - axes.top - axes.bottom;
        if (!(width > 0)) axes.left = axes.right = 0;
        if (!(height > 0)) axes.top = axes.bottom = 0;
        axes.collapsing_start = axes.collapsing_end = 0;
        scene.warnings.push_back("Approximated layout: page margins wider than the page are left out");
    }
    if (!(axes.inline_size() > 0 && axes.block_size() > 0))
        throw std::invalid_argument("Invalid viewport");
    resolve_columns(axes, root, body, options);
    const auto parent = style_of(body, style_of(root, {}));
    if (!parent.hidden) {
        body_id = body->get_attr("id", "");
        background = css_color(body->css().get_bg().m_color);
    }
    if (!(background >> 24) && root->css().get_visibility() == litehtml::visibility_visible)
        background = css_color(root->css().get_bg().m_color);
    LinkIndex index{links};
    InlineRuns runs{plain};
    runs.exact = options.fixed_canvas;
    {
        // CSS Backgrounds 3 §2.11.2: the root's background, else the body's.
        const auto layered = [](const Element& e) {
            return std::ranges::any_of(e->css().get_bg().m_image, [](const auto& i) { return !i.is_empty(); });
        };
        const auto& canvas = layered(root) ? root : body;
        if (layered(canvas) && canvas->css().get_visibility() == litehtml::visibility_visible) {
            background_image = typeset::read_background(*canvas, platform, path, [&](const std::string& w) {
                if (runs.background_warnings.size() < 16) runs.background_warnings.push_back(w);
            });
            runs.painted_backgrounds.insert(canvas.get());
        }
    }
    runs.vertical = axes.vertical();
    if (runs.vertical) runs.body = combination(body, combination(root, {}));
    const MediaContext media{platform, path, axes.inline_size(), axes.block_size(), index, runs, axes,
                                 true, nullptr, axes.columns > 1};
    std::vector<NoteRange> candidates;
    std::unordered_set<std::string> note_ids;
    std::size_t cells = 0;
    if (plain.elements.contains(body.get())) plain_blocks(blocks, body, body, parent, media);
    else {
        auto page = media;
        page.picture_height = definite_length(body->css().get_height(), definite_length(root->css().get_height(), height));
        if (runs.exact) {
            page.definite = height;
            page.definite = definite_length(root->css().get_height(), page);
            page.definite = definite_length(body->css().get_height(), page);
        }
        StoryBuilder{blocks, candidates, note_ids, cells, 0, options.continuous}.append(body, parent, page, 0);
    }
    finalize_blocks(model, candidates, note_ids, options.continuous);
    std::set<std::string> approximated;
    if (options.fixed_canvas) check_canvas(root, approximated, runs);
    note_approximations(body, approximated, runs);
    approximated.insert(runs.background_warnings.begin(), runs.background_warnings.end());
    in_place_notes = std::move(runs.in_place_notes);
    scene.warnings.insert(scene.warnings.end(), approximated.begin(), approximated.end());
    page_markers = std::move(runs.page_markers);
    // Ids after the last text of the chapter anchor on its last visible text.
    runs.close_ids(runs.last_text_node, runs.last_text_end);
    inline_ids = std::move(runs.inline_ids);
    inline_ends = std::move(runs.inline_ends);
    generated = std::move(runs.generated);
    hidden_nodes = std::move(runs.hidden_nodes);
    for (const auto node : runs.shown_nodes) if (hidden_nodes.erase(node)) partly_hidden.insert(node);
    // Fallback ruby punctuation and alternate MathML encodings are never
    // selectable. Retain the ids and source offsets of all other nodes.
    if (!runs.fallback.empty())
        std::erase_if(scene.text_nodes, [&](const auto& t) { return runs.fallback.contains(t.id); });
    if (!blocks.empty() && !blocks.front().force_before)
        blocks.front().force_before = forced_break(litehtml::combine_fragmentation_break(
            root->css().get_break_before(), body->css().get_break_before()));
    if (!blocks.empty() && blocks.front().force_before) blocks.front().column_before = false;
    return model;
}

void find_math(const Element& e, PlainContent& plain, unsigned depth = 0) {
    if (depth > 512) throw std::length_error("DOM nesting limit exceeded");
    if (tag_name(e) == "math") { plain.elements.insert(e.get()); return; }
    for (const auto& child : e->children())
        if (!std::dynamic_pointer_cast<litehtml::el_text>(child)) find_math(child, plain, depth + 1);
}

// Elements an earlier layout could not place. A repeated failure widens to
// the boxes around the element, at last to the whole body.
void mark_plain(const Element& e, const std::map<std::uint32_t, unsigned>& starts, PlainContent& plain) {
    const auto body = starts.contains(0);
    if (e->is_body() && body) { plain.elements.insert(e.get()); return; }
    if (const auto at = starts.find(e->source_begin()); !body && at != starts.end() && e->source_end()) {
        auto box = e;
        for (unsigned up = 1; up < at->second && !box->is_body() && box->parent(); ++up) box = box->parent();
        plain.elements.insert(box.get());
    }
    for (const auto& child : e->children())
        if (!std::dynamic_pointer_cast<litehtml::el_text>(child)) mark_plain(child, starts, plain);
}
} // namespace

WritingMode document_writing_mode(const Element& root) {
    const auto mode = writing(root, WritingMode::HorizontalTb);
    for (const auto& e : root->children()) if (e->is_body()) return writing(e, mode);
    return mode;
}

Model read_model(const Element& root, Scene& scene, Platform& platform, const std::string& path,
                 const PageOptions& options, float width, float height, const detail::PageSetup& setup) {
    PlainContent plain;
    if (setup.plain_math) find_math(root, plain);
    if (setup.unplaceable && !setup.unplaceable->empty()) mark_plain(root, *setup.unplaceable, plain);
    const auto warnings = scene.warnings;
    std::set<std::string> given_up;
    std::vector<LayoutDiagnostic> details;
    for (unsigned attempt = 0;; ++attempt) {
        plain.failed = nullptr;
        try {
            auto model = read_once(root, scene, platform, path, options, width, height, plain);
            scene.warnings.insert(scene.warnings.end(), given_up.begin(), given_up.end());
            if (setup.plain) *setup.plain = std::move(details);
            return model;
        } catch (const NoteConflict&) {
            if (plain.all_notes) throw;
            platform.check_cancelled();
            plain.all_notes = true;
            scene.warnings = warnings;
        } catch (const std::invalid_argument& error) {
            platform.check_cancelled();
            // A note's own layout has rules an ordinary box does not.
            if (const auto* at = plain.failed; at && !plain.all_notes && attempt < 32) {
                auto box = std::const_pointer_cast<litehtml::element>(at->shared_from_this());
                while (box && !is_note(box)) box = box->parent();
                if (box && plain.notes.insert(box.get()).second) {
                    scene.warnings = warnings;
                    continue;
                }
            }
            // Give up the layout of the element that failed, then of the
            // boxes around it, but never its content. Many separate
            // failures end with the whole body.
            Element body;
            for (const auto& e : root->children()) if (e->is_body()) { body = e; break; }
            if (!body) throw;
            const litehtml::element* at = plain.failed && attempt < 32 ? plain.failed : body.get();
            while (at && at != body.get() && plain.elements.contains(at)) {
                const auto up = at->parent();
                at = up.get();
            }
            if (!at || !plain.elements.insert(at).second) throw;
            if (details.size() < 64) {
                LayoutDiagnostic detail;
                detail.code = DiagnosticCode::Unsupported;
                detail.subject = tag_name(std::const_pointer_cast<litehtml::element>(at->shared_from_this()));
                detail.message = std::string("Approximated layout: shown as plain content: ") + error.what();
                detail.source_begin = at->source_begin();
                detail.source_end = at->source_end();
                given_up.insert(detail.message);
                details.push_back(std::move(detail));
            }
            scene.warnings = warnings;
        }
    }
}

} // namespace bookcore::html::typeset
