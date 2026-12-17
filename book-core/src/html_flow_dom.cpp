#include "html_flow_dom_internal.h"
#include "html_flow_list.h"
#include "html_flow_math_dom.h"
#include "html_flow_table_dom.h"
#include "html_text.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <iterator>
#include <stdexcept>
#include <unordered_set>
#include <utility>

namespace bookcore::html::flow {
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

constexpr std::size_t note_preview_limit = 64 * 1024;

void resolve_columns(Axes& axes, const Element& root, const Element& body, const FlowOptions& options) {
    constexpr std::size_t limit = 64;
    const auto& host = options.columns;
    if (host && (host->count > limit || !std::isfinite(host->width) || host->width < 0 ||
        (host->gap && (!std::isfinite(*host->gap) || *host->gap < 0)) ||
        (host->fill && *host->fill != ColumnFill::Auto && *host->fill != ColumnFill::Balance &&
                       *host->fill != ColumnFill::BalanceAll)))
        throw std::invalid_argument("Invalid Flow column options");
    if (options.continuous) return;

    // Flow combines html and body into one viewport. Prefer an explicit body
    // track definition (including an auto reset), otherwise use the root.
    const auto tag = std::dynamic_pointer_cast<litehtml::html_tag>(body);
    const auto has = [&](litehtml::string_id property) { return tag && tag->has_property(property); };
    const auto& owner = !has(litehtml::_column_count_) && !has(litehtml::_column_width_) &&
                        root->css().has_columns() ? root : body;
    const auto& css = owner->css();
    const auto extent = axes.full_inline_size();
    const auto& gap_style = has(litehtml::_column_gap_) ? body->css() : css;
    const auto gap = host && host->gap ? *host->gap : flow_length(gap_style.get_column_gap_length(), extent);
    auto count = host ? host->count : static_cast<std::size_t>(css.get_column_count());
    const auto width = host ? host->width : flow_length(css.get_column_width(), extent);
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
    if (rule.width.val() > 0 && rule.color.alpha && rule.style != litehtml::border_style_solid)
        throw FlowUnsupported("Flow requires solid column rules");
    if (css.get_visibility() == litehtml::visibility_visible) axes.column_rule = flow_rule(rule);
}

WritingMode writing(const Element& element, WritingMode inherited) {
    const auto mode = keyword(element, "writing-mode");
    if (mode == "vertical-rl") return WritingMode::VerticalRl;
    if (mode == "vertical-lr") return WritingMode::VerticalLr;
    if (mode == "horizontal-tb" || mode == "initial") return WritingMode::HorizontalTb;
    return inherited;
}

bool heading_tag(std::string_view name) {
    return name.size() == 2 && name[0] == 'h' && name[1] >= '1' && name[1] <= '6';
}

void check_initial_styles(const Element& e) {
    if (auto tag = std::dynamic_pointer_cast<litehtml::html_tag>(e); tag && tag->has_initial_pseudo_style())
        throw FlowUnsupported("Flow does not support ::first-letter or ::first-line");
}

} // namespace

namespace dom {

std::string keyword(const Element& element, const char* name) {
    auto tag = std::dynamic_pointer_cast<litehtml::html_tag>(element);
    return tag ? tag->flow_keyword(litehtml::_id(name)) : std::string{};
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

Style style_of(const Element& e, const Style& parent, bool inline_bg) {
    const auto& css = e->css();
    auto value = keyword(e, "text-orientation");
    if (value.empty() || value == "inherit" || value == "unset") value = parent.orientation;
    const auto color = flow_color(css.get_color());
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
    const std::uint32_t own_bg = (inline_bg && !hidden) ? flow_color(css.get_bg().m_color) : 0;
    const std::uint32_t bg = inline_bg ? ((own_bg >> 24) ? own_bg : parent.background) : 0;
    const int dl = hidden ? litehtml::text_decoration_line_none : css.get_text_decoration_line();
    std::uint8_t own_dec = DecorationNone;
    if (dl & litehtml::text_decoration_line_underline) own_dec |= DecorationUnderline;
    if (dl & litehtml::text_decoration_line_overline) own_dec |= DecorationOverline;
    if (dl & litehtml::text_decoration_line_line_through) own_dec |= DecorationLineThrough;
    const std::uint8_t dec = static_cast<std::uint8_t>(parent.decoration | own_dec);
    std::uint32_t dec_color = parent.decoration_color;
    if (own_dec) {
        const auto& dc = css.get_text_decoration_color();
        dec_color = dc.is_current_color ? color : flow_color(dc);
    }
    float baseline_shift = 0;
    if (inline_bg) {
        baseline_shift = parent.baseline_shift + static_cast<float>(css.get_vertical_align_shift());
        if (css.get_vertical_align() == litehtml::va_super) baseline_shift += parent.size * 0.35f;
        else if (css.get_vertical_align() == litehtml::va_sub) baseline_shift -= parent.size * 0.20f;
    }
    return {static_cast<std::uint32_t>(css.get_font()), color, float(css.get_font_size()),
            float(css.line_height().computed_value), value, e->language(), hyphens, ws, space_all,
            hidden, bg, dec, dec_color, baseline_shift};
}

void check_supported(const Element& e, WritingMode mode, bool allow_float) {
    check_initial_styles(e);
    if (e->css().get_column_count() > 1 || !e->css().get_column_width().is_predefined())
        throw FlowUnsupported("Flow requires columns on html or body, not nested elements");
    const auto ws = e->css().get_white_space();
    if (ws != litehtml::white_space_normal && ws != litehtml::white_space_pre &&
        ws != litehtml::white_space_pre_wrap && ws != litehtml::white_space_pre_line &&
        ws != litehtml::white_space_nowrap)
        throw FlowUnsupported("Unsupported Flow white-space value");
    if (writing(e, mode) != mode || (!allow_float && e->css().get_float() != litehtml::float_none) ||
        e->css().get_position() != litehtml::element_position_static)
        throw FlowUnsupported("Flow requires one writing mode and unpositioned text");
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

void append_span(std::vector<Span>& spans, const litehtml::el_text& text, const Style& style,
                 Combine combine, InlineRuns& runs) {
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
    if (length > 256 * 1024) throw std::length_error("Flow paragraph exceeds 256 KiB");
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

void block_style(Block& b, const Element& child, const Style& style, float width) {
    const auto& css = child->css();
    b.leading = std::max(style.leading, style.size);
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
    b.indent = css.get_text_indent().calc_percent(width);
    const auto& fm = css.get_font_metrics();
    b.x_height = fm.x_height;
    const auto sum = fm.ascent + fm.descent;
    b.ascent = sum > 0 ? style.size * fm.ascent / sum : style.size;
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

Block figure_block(const Element&, const Style&, const FlowMediaContext&);
void collect_ruby(const Element&, const Style&, WritingMode, const FlowMediaContext&, Block&, int, Combine);

void lift_prefix(Block& block, std::vector<Block>& lifted) {
    if (!block.pieces.empty()) {
        auto prefix = std::move(block.pieces);
        block.pieces.clear();
        Block fragment = block;
        fragment.pieces = std::move(prefix);
        fragment.after = fragment.pad_bottom = 0;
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

void collect(const Element& element, const Style& inherited, WritingMode mode, const FlowMediaContext& media,
             Block& block, std::vector<Block>* lifted = nullptr, Source* group = nullptr,
             bool annotation = false, int depth = 0, const LinkInfo* link = nullptr,
             Combine parent = {}, std::optional<litehtml::elements_list::const_iterator> only = {}) {
    if (depth > 128) throw std::length_error("Inline nesting limit exceeded");
    const auto combine = media.runs.vertical ?
        combination(element, depth ? parent : media.runs.body) : Combine{};
    const auto end = only ? std::next(*only) : element->children().end();
    for (auto i = only.value_or(element->children().begin()); i != end; ++i) {
        const auto& child = *i;
        if (const auto text = std::dynamic_pointer_cast<litehtml::el_text>(child)) {
            // Unlike display:none, visibility:hidden still participates in
            // shaping and line breaking. A descendant can restore visibility.
            if (inherited.hidden) {
                if (text->source_node()) media.runs.hidden_nodes.insert(text->source_node());
            } else {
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
                if (block.pieces.empty() || block.pieces.back().image || block.pieces.back().math ||
                    block.pieces.back().ruby ||
                    block.pieces.back().newline ||
                    !block.pieces.back().control.empty())
                    block.pieces.emplace_back();
                append_span(block.pieces.back().base, *text, inherited, combine, media.runs);
            }
            continue;
        }
        const auto name = tag_name(child);
        if (name == "rp") {
            skip_reading_text(child, media.runs, depth + 1);
            continue;
        }
        if (child->css().get_display() == litehtml::display_none) continue;
        if (is_note(child)) throw FlowUnsupported("Flow requires top-level footnotes");
        if (media.main_story && !annotation && !block.figure && name == "span" && print_boundary(child))
            media.runs.remember_marker(child);
        if (name == "img" || name == "svg" || name == "math" || child->css().get_float() != litehtml::float_none)
            media.runs.page_markers.pending.clear();
        if (name == "math") {
            if (group || block.figure) throw FlowUnsupported("Flow MathML inside ruby or figure");
            auto math = math_formula(child, inherited, mode, media, link);
            if (!math->display) {
                block.pieces.emplace_back().math = std::move(math);
                continue;
            }
            if (!lifted || link) throw FlowUnsupported("Flow display MathML requires a direct block parent");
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
        if (lifted && child->css().get_float() != litehtml::float_none) {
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
        check_supported(child, mode);
        const auto style = style_of(child, inherited, true);
        if ((name == "img" || name == "svg") && !group && !block.figure) {
            if (media.note_text || (link && link->footnote))
                throw FlowUnsupported("Flow requires text-only links and footnotes");
            auto img = media.image(*child, media.width);
            img.baseline_shift = style.baseline_shift;
            if (link && !link->href.empty()) {
                img.link_href = link->href;
                img.link_id = link->id;
            }
            block.pieces.emplace_back().image = std::make_shared<FlowImage>(std::move(img));
        } else if (name == "br" && !group) {
            if (!style.hidden && media.note_text && media.note_text->size() < note_preview_limit)
                *media.note_text += '\n';
            block.pieces.emplace_back().newline = true;
        } else if (name == "ruby" && !group) {
            if (link) throw FlowUnsupported("Ruby links are unsupported");
            collect_ruby(child, style, mode, media, block, depth + 1, combine);
        } else if (name == "a" || name == "span" || name == "em" || name == "strong" || name == "b" ||
                   name == "i" || name == "rb" || name == "small" || name == "bdi" || name == "bdo" ||
                   name == "code" || name == "kbd" || name == "samp" || name == "tt" || name == "cite" ||
                   name == "abbr" || name == "dfn" || name == "q" || name == "mark" || name == "var" ||
                   name == "time" || name == "del" || name == "ins" || name == "s" || name == "u" ||
                   name == "sup" || name == "sub") {
            LinkInfo info;
            const auto* active = link;
            if (name == "a") {
                if (link || group) throw FlowUnsupported("Nested Flow link or ruby link");
                info.href = child->get_attr("href", "");
                info.id = child->get_attr("id", "");
                if (info.href.size() > 65536 || info.id.size() > 65536)
                    throw std::length_error("Flow link exceeds 64 KiB");
                info.footnote = has_token(child, "epub:type", "noteref") ||
                                has_token(child, "role", "doc-noteref");
                if (info.footnote && (info.href.empty() || !media.allow_noteref || block.figure))
                    throw FlowUnsupported("Flow requires body text footnote references");
                if (!info.href.empty()) active = &info;
            }
            const bool separate = !group && child->css().get_display() == litehtml::display_block;
            if (separate && !block.pieces.empty()) block.pieces.emplace_back().newline = true;
            const auto [open, close] = controls_for(child);
            if (!group && !open.empty()) block.pieces.emplace_back().control = open;
            collect(child, style, mode, media, block, nullptr, group, annotation, depth + 1, active, combine);
            if (!group && !close.empty()) block.pieces.emplace_back().control = close;
            if (separate) block.pieces.emplace_back().newline = true;
        } else throw FlowUnsupported("Unsupported flow inline element: " + name);
    }
}

RubyAlign ruby_align(const Element& e) {
    switch (e->css().get_ruby_align()) {
    case 0: return RubyAlign::Start;
    case 1: return RubyAlign::Center;
    case 2: return RubyAlign::SpaceBetween;
    default: return RubyAlign::SpaceAround;
    }
}

void collect_ruby(const Element& ruby, const Style& style, WritingMode mode, const FlowMediaContext& media,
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
            throw std::invalid_argument("Ambiguous Flow ruby annotation spans");
        for (auto& base : bases) {
            if (base.base.empty()) {
                if (!base.annotation.empty()) throw std::invalid_argument("Missing Flow ruby base");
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
            if (is_note(child)) throw FlowUnsupported("Flow requires top-level footnotes");
        }
        if (name == "rt") {
            if (annotations >= bases.size()) throw std::invalid_argument("Unpaired Flow ruby annotation");
            auto& base = bases[annotations++];
            if (child->css().get_ruby_position() == 2)
                throw FlowUnsupported("Flow does not support inter-character ruby");
            base.ruby_under = child->css().get_ruby_position() == 1;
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

bool group_tag(const std::string& name);
bool nested_block(const Element& child);
void build_float_children(const Element& element, const Style& style,
                          const FlowMediaContext& media, std::vector<Block>& out);

Block figure_block(const Element& element, const Style& parent, const FlowMediaContext& media) {
    const auto mode = media.axes.mode;
    const bool vertical = media.axes.vertical();
    check_supported(element, mode, true);
    const auto name = tag_name(element);
    const auto& css = element->css();
    const auto style = style_of(element, parent);
    Block b;
    if (!style.hidden) {
        b.id = element->get_attr("id", "");
        b.background = flow_color(css.get_bg().m_color);
    }
    const auto& borders = css.get_borders();
    if (vertical) {
        b.inline_start_rule = flow_rule(borders.top);
        b.inline_end_rule = flow_rule(borders.bottom);
        b.top_rule = flow_rule(borders.right);
        b.bottom_rule = flow_rule(borders.left);
        if (mode == WritingMode::VerticalLr) std::swap(b.top_rule, b.bottom_rule);
    } else {
        b.inline_start_rule = flow_rule(borders.left);
        b.inline_end_rule = flow_rule(borders.right);
        b.top_rule = flow_rule(borders.top);
        b.bottom_rule = flow_rule(borders.bottom);
    }
    if (style.hidden)
        b.inline_start_rule.color = b.inline_end_rule.color = b.top_rule.color = b.bottom_rule.color = 0;
    b.clear = clear_side(css.get_clear());
    fragment_style(b, css, media.multicolumn);
    b.figure = std::make_shared<FlowFigure>();
    auto& f = *b.figure;
    f.side = float_side(css.get_float());
    const auto& margins = css.get_margins();
    f.auto_start = (vertical ? margins.top : margins.left).is_predefined();
    f.auto_end = (vertical ? margins.bottom : margins.right).is_predefined();
    f.margin = media.media_insets(margins, media.width);
    f.padding = media.media_insets(css.get_padding(), media.width);
    f.padding.left += b.inline_start_rule.size;
    f.padding.right += b.inline_end_rule.size;
    f.padding.top += b.top_rule.size;
    f.padding.bottom += b.bottom_rule.size;
    const auto available = media.width - f.margin.horizontal() - f.padding.horizontal();
    if (!(available > 0)) throw std::length_error("No space for figure");
    // A normal figure establishes a full track for its image and caption.
    // Floats with auto size instead shrink to their content.
    const auto natural = name == "figure" && f.side == FloatSide::None ? available : -1.f;
    const bool border_box = css.get_box_sizing() == litehtml::box_sizing_border_box;
    const auto& max_dim = vertical ? css.get_max_height() : css.get_max_width();
    auto maximum = flow_length(max_dim, media.width, available);
    if (border_box && !max_dim.is_predefined())
        maximum = std::max(0.f, maximum - f.padding.horizontal());
    const auto& raw_dim = vertical ? css.get_height() : css.get_width();
    auto requested = flow_length(raw_dim, media.width, natural);
    if (border_box && !raw_dim.is_predefined() && requested > 0)
        requested = std::max(0.f, requested - f.padding.horizontal());
    f.width = std::min({available, maximum, requested});
    const auto basis = f.width > 0 ? f.width : available;
    if (name == "img" || name == "svg") {
        auto img = media.image(*element, media.width);
        img.margin = {}; // The image itself owns the outer margin box.
        img.id.clear();
        f.images.push_back(std::move(img));
        // Its CSS dimensions already live on the image. Use the final
        // scaled width for the outer edge, including after a page-height fit.
        f.width = -1;
    } else if (name == "figure") {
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
                    throw std::length_error("Too many images in Flow figure");
                media_children.push_back(child);
            } else if (child_tag == "figcaption" && !caption) {
                f.caption_before = media_children.empty();
                caption = child;
            } else {
                throw FlowUnsupported("Flow expects images with an optional leading or trailing caption");
            }
        }
        if (media_children.empty()) throw std::invalid_argument("Missing figure image");
        for (const auto& child : media_children) f.images.push_back(media.image(*child, basis));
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
    } else if (name == "span" || name == "p" || group_tag(name)) {
        f.text_only = true;
        const bool has_nested = group_tag(name) && std::ranges::any_of(element->children(), nested_block);
        if (has_nested) {
            auto sub_media = media;
            sub_media.width = basis;
            sub_media.multicolumn = false;
            sub_media.allow_noteref = false;
            sub_media.main_story = false;
            build_float_children(element, style, sub_media, b.child_blocks);
            if (b.child_blocks.size() > 128)
                throw std::length_error("Floating container exceeds block limit");
            for (const auto& sub : b.child_blocks) {
                if (sub.table || sub.writing_mode ||
                    (sub.figure && sub.figure->side != FloatSide::None))
                    throw FlowUnsupported("Unsupported nested float, table, or writing mode inside float");
                for (const auto& piece : sub.pieces)
                    if (piece.math) throw FlowUnsupported("Flow MathML inside ruby or figure");
            }
        } else {
            block_style(b, element, style, basis);
            b.orphans = std::max(1, css.get_orphans());
            b.widows = std::max(1, css.get_widows());
            collect(element, style, mode, media, b);
        }
    } else throw FlowUnsupported("Unsupported flow float: " + name);
    return b;
}

} // namespace

namespace dom {

void collect_inline(const Element& element, const Style& inherited, WritingMode mode,
                    const FlowMediaContext& media, Block& b) {
    collect(element, inherited, mode, media, b);
}

} // namespace dom

namespace {

// Resolve the CSS normal-flow equation in the inline axis. Physical start
// here means left or top. Overconstraint follows the containing direction,
// independently of the paragraph's own bidi direction.
void inline_box(Block& b, const Element& child, const FlowMediaContext& media) {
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
    b.inline_start_rule = flow_rule(vertical ? borders.top : borders.left);
    b.inline_end_rule = flow_rule(vertical ? borders.bottom : borders.right);
    const auto inner_start = flow_length(vertical ? pad.top : pad.left, track) + b.inline_start_rule.size;
    const auto inner_end = flow_length(vertical ? pad.bottom : pad.right, track) + b.inline_end_rule.size;
    // A single body track can bleed into the reader's margins. Never let
    // one column cover another, or a negative edge escape the viewport.
    const bool bleed = axes.columns == 1 && media.main_story && track == axes.inline_size();
    const float low = bleed ? -(vertical ? axes.top : axes.left) : 0.f;
    const float high = bleed ? -(vertical ? axes.bottom : axes.right) : 0.f;
    const auto margin = [&](const auto& length, float bound) {
        const auto value = length.is_predefined() ? 0.f : length.calc_percent(track);
        if (!std::isfinite(value)) throw std::invalid_argument("Invalid paragraph margin");
        return std::max(value, bound);
    };
    float a = margin(start, low), z = margin(end, high);
    const auto edges = inner_start + inner_end;
    const auto extent = [&](const auto& value, float fallback) {
        if (value.is_predefined()) return fallback;
        const auto length = flow_length(value, track);
        return css.get_box_sizing() == litehtml::box_sizing_border_box ?
               std::max(edges, length) : length + edges;
    };
    const auto natural = track - a - z;
    const auto target = std::max(extent(minimum, edges),
        std::min(extent(maximum, std::numeric_limits<float>::infinity()), extent(size, natural)));
    if (!size.is_predefined() || target != natural) {
        const bool rtl = !vertical && child->parent() &&
                         child->parent()->css().get_direction() == litehtml::direction_rtl;
        const auto room = track - target;
        if (start.is_predefined() && end.is_predefined() && room >= 0) {
            a = z = room / 2;
        } else if (start.is_predefined() && room >= z) {
            a = room - z;
        } else if (end.is_predefined() && room >= a) {
            z = room - a;
        } else if (rtl) {
            // A fixed desktop size can overflow a reader track. Reflow at
            // its edge unless the author explicitly requested a bleed.
            a = std::max(std::min(0.f, a), room - z);
        } else {
            z = std::max(std::min(0.f, z), room - a);
        }
    }
    b.margins = {a, z};
    b.content = {a + inner_start, z + inner_end};
}

} // namespace

namespace dom {

Block text_block(const Element& child, const Style& style, const Axes& axes, const FlowMediaContext& media) {
    Block b;
    if (!style.hidden) {
        b.id = child->get_attr("id", "");
        b.background = flow_color(child->css().get_bg().m_color);
    }
    inline_box(b, child, media);
    if (style.hidden) b.inline_start_rule.color = b.inline_end_rule.color = 0;
    const float available = b.content.width(media.width);
    if (!(available > 0)) throw std::length_error("No inline space inside Flow paragraph");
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
        b.top_rule = flow_rule(css.get_borders().right);
        b.bottom_rule = flow_rule(css.get_borders().left);
        if (style.hidden) b.top_rule.color = b.bottom_rule.color = 0;
        b.pad_top = flow_length(css.get_padding().right, media.width) + b.top_rule.size;
        b.pad_bottom = flow_length(css.get_padding().left, media.width) + b.bottom_rule.size;
        b.empty_height = flow_length(css.get_width(), media.height);
        if (axes.mode == WritingMode::VerticalLr) {
            std::swap(b.before, b.after);
            std::swap(b.pad_top, b.pad_bottom);
            std::swap(b.top_rule, b.bottom_rule);
        }
    } else {
        b.before = margin.top.calc_percent(media.width);
        b.after = margin.bottom.calc_percent(media.width);
        const auto& css = child->css();
        b.top_rule = flow_rule(css.get_borders().top);
        b.bottom_rule = flow_rule(css.get_borders().bottom);
        if (style.hidden) b.top_rule.color = b.bottom_rule.color = 0;
        b.pad_top = flow_length(css.get_padding().top, media.width) + b.top_rule.size;
        b.pad_bottom = flow_length(css.get_padding().bottom, media.width) + b.bottom_rule.size;
        b.empty_height = flow_length(css.get_height(), media.height);
    }
    return b;
}

} // namespace dom

namespace {

struct NoteRange {
    std::size_t first, marker, end;
};

NoteRange note_blocks(std::vector<Block>& blocks, const Element& e, const Style& parent,
                      const Axes& axes, FlowMediaContext media) {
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
                throw FlowUnsupported("Flow footnotes require inline text or paragraphs");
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
            throw std::invalid_argument("Ambiguous Flow footnote target");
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
            }
        }
    }
    if (continuous || candidates.empty()) return;

    std::unordered_set<std::string_view> targets;
    for (const auto& [node, link] : model.links) {
        check_id(link.id);
        if (link.footnote && link.href.starts_with('#') && link.href.size() > 1)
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
                throw FlowUnsupported("Forced breaks in Flow footnotes are unsupported");
            note.blocks.push_back(std::move(blocks[read++]));
        }
    }
    keep_until(blocks.size());
    blocks.resize(write);
}

bool group_tag(const std::string& name) {
    return name == "div" || name == "article" || name == "section" || name == "main" ||
           name == "blockquote" || name == "header" || name == "footer" || name == "aside" ||
           name == "nav" || name == "ul" || name == "ol" || name == "li" ||
           name == "dl" || name == "dt" || name == "dd";
}

bool nested_block(const Element& child) {
    if (std::dynamic_pointer_cast<litehtml::el_text>(child) ||
        child->css().get_display() == litehtml::display_none) return false;
    const auto name = tag_name(child);
    return ((name == "img" || name == "svg") && child->css().get_display() == litehtml::display_block) ||
           group_tag(name) || name == "p" || name == "pre" || name == "hr" || heading_tag(name) ||
           name == "figure" || name == "table" ||
           (name == "span" && child->css().get_display() == litehtml::display_block);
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
void wrap_children(std::vector<Block>& blocks, std::size_t start, Block& outer, std::size_t& frames) {
    const auto translate = [&](detail::InlineInsets& inset) {
        inset.start += outer.content.start;
        inset.end += outer.content.end;
    };
    auto& head = blocks[start];
    auto& tail = blocks.back();
    take_before(head, outer);
    if (outer.force_after) tail.force_after = outer.force_after;
    tail.column_after = !tail.force_after && (tail.column_after || outer.column_after);
    tail.avoid_after = !tail.force_after && !tail.column_after && (tail.avoid_after || outer.avoid_after);
    if (outer.clear != FloatSide::None) head.clear = outer.clear;
    const auto opening = outer.pad_top + (outer.pad_top ? std::max(0.f, head.before) : 0.f);
    const auto closing = outer.pad_bottom + (outer.pad_bottom ? std::max(0.f, tail.after) : 0.f);
    head.before = outer.pad_top ? outer.before : std::max(outer.before, head.before);
    tail.after = outer.pad_bottom ? outer.after : std::max(outer.after, tail.after);
    bool first = true;
    for (auto i = start; i < blocks.size(); ++i) {
        auto& b = blocks[i];
        translate(b.content);
        translate(b.margins);
        if (b.table) b.table->x += outer.content.start;
        for (auto& frame : b.enclosures) translate(frame.margins);
        if (outer.avoid_inside) {
            b.avoid_inside = true;
            if (&b != &tail && !b.force_after && !b.column_after) b.avoid_after = true;
        }
        if (first) b.pad_top += opening;
        if (b.figure && b.figure->side != FloatSide::None) {
            if (first) b.figure->in_paragraph = true;
            continue;
        }
        if (outer.inline_start_rule.size || outer.inline_end_rule.size || (outer.background >> 24) ||
            (first && (opening || !outer.id.empty())) || (&b == &tail && closing)) {
            // Nested rules can multiply one short paragraph into many
            // fragments of decoration. Bound that cost before allocating.
            if (++frames > 524288) throw std::length_error("Flow enclosure limit exceeded");
            Enclosure frame;
            frame.margins = outer.margins;
            frame.left = outer.inline_start_rule;
            frame.right = outer.inline_end_rule;
            frame.background = outer.background;
            frame.first = first;
            if (first) {
                frame.id = std::exchange(outer.id, {});
                frame.top = outer.top_rule;
                frame.opening = opening;
            }
            if (&b == &tail) {
                frame.bottom = outer.bottom_rule;
                frame.closing = closing;
            }
            b.enclosures.push_back(frame);
        }
        first = false;
    }
    if (!outer.id.empty()) head.opening_ids.push_back(std::move(outer.id));
    tail.pad_bottom += closing;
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
        part.after = part.pad_bottom = 0;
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

struct StoryBuilder {
    std::vector<Block>& blocks;
    std::vector<NoteRange>& candidates;
    std::unordered_set<std::string>& note_ids;
    std::size_t& cells;
    std::size_t frames = 0;
    bool continuous = false;

    void append(const Element&, const Style&, const FlowMediaContext&, unsigned);
};

void StoryBuilder::append(const Element& container, const Style& parent,
                          const FlowMediaContext& media, unsigned depth) {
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
    for (auto it = container->children().begin(); it != container->children().end(); ++it) {
        const auto& child = *it;
        media.platform.check_cancelled();
        const auto text = std::dynamic_pointer_cast<litehtml::el_text>(child);
        if (!text && child->css().get_display() == litehtml::display_none) continue;
        // Whitespace between blocks does not start an anonymous paragraph.
        if (text && !anonymous && !preserve_ws && text->is_space()) continue;
        const auto name = text ? std::string{} : tag_name(child);
        const bool standalone = !text && !depth && (name == "img" || name == "svg" || name == "math" ||
            child->css().get_float() != litehtml::float_none || is_note(child) ||
            (name == "span" && child->children().empty() && print_boundary(child)));
        if (!standalone && (text || !nested_block(child))) {
            if (!anonymous) {
                anonymous.emplace();
                block_style(*anonymous, container, parent, media.width);
                anonymous->orphans = std::max(1, container->css().get_orphans());
                anonymous->widows = std::max(1, container->css().get_widows());
                if (blocks.size() != begin && depth) anonymous->indent = 0;
                run = blocks.size();
            }
            collect(container, parent, mode, media, *anonymous, &blocks, nullptr, false, 0, nullptr, {}, it);
            continue;
        }
        flush();
        if (name == "span" && child->children().empty() && print_boundary(child)) {
            media.runs.remember_marker(child);
            continue;
        }
        // A source position in the main story cannot be transferred to an
        // unrelated note, caption, table or standalone formula.
        if (is_note(child) || name == "table" || name == "figure" || name == "img" || name == "svg" ||
            name == "math" || child->css().get_float() != litehtml::float_none)
            media.runs.page_markers.pending.clear();
        if (is_note(child)) {
            if (depth) throw FlowUnsupported("Flow requires top-level footnotes");
            if (name != "aside" && name != "div" && name != "p" && name != "section")
                throw FlowUnsupported("Unsupported Flow footnote container");
            const auto range = note_blocks(blocks, child, parent, axes, media);
            const auto& id = blocks[range.marker].footnote_id;
            if (!id.empty() && !note_ids.insert(id).second)
                throw std::invalid_argument("Duplicate Flow footnote id");
            candidates.push_back(range);
            continue;
        }
        if (name == "math") {
            blocks.push_back(math_block(child, math_formula(child, parent, mode, media), media));
            continue;
        }
        if (name == "table") {
            auto table_media = media;
            table_media.allow_noteref = false;
            table_media.main_story = false;
            table_blocks(blocks, child, parent, table_media, cells);
            continue;
        }
        if (name == "figure" || name == "img" || name == "svg" || child->css().get_float() != litehtml::float_none) {
            blocks.push_back(figure_block(child, parent, media));
            continue;
        }
        const bool heading = heading_tag(name);
        const bool block_span = name == "span" && child->css().get_display() == litehtml::display_block;
        if (name != "p" && name != "pre" && name != "hr" && !group_tag(name) && !heading && !block_span)
            throw FlowUnsupported("Unsupported flow block: " + name);
        const auto child_mode = writing(child, mode);
        const bool child_vertical = child_mode != WritingMode::HorizontalTb;
        const bool orthogonal = child_vertical != axes.vertical();
        const bool independent = child_mode != mode;
        const bool has_nested = group_tag(name) && std::ranges::any_of(child->children(), nested_block);
        check_supported(child, child_mode);
        const auto style = style_of(child, parent);
        std::optional<ListMarker> item_marker;
        if (child->css().get_display() == litehtml::display_list_item) {
            if (!child->css().get_list_style_image().empty())
                throw FlowUnsupported("Flow does not support list-style-image");
            if (const auto explicit_val = parse_int_attr(*child, "value")) list_counter = *explicit_val;
            const int index = list_counter;
            list_counter += list_step;
            if (!style.hidden) {
                auto label = format_list_marker(child->css().get_list_style_type(), index);
                if (!label.empty()) {
                    item_marker = ListMarker{std::move(label), style,
                        child->css().get_list_style_position() == litehtml::list_style_position_outside};
                }
            }
        }
        auto b = text_block(child, style, axes, media);
        b.heading = heading;
        if (independent) {
            b.writing_mode = child_mode;
            // Parallel vertical flows share the inline track. inline_box has
            // already resolved height, margins, padding and box-sizing.
            if (!orthogonal) b.child_inline_size = b.content.width(media.width);
            const auto& css = child->css();
            const auto& child_inline_dim = child_vertical ? css.get_height() : css.get_width();
            if (orthogonal && !child_inline_dim.is_predefined()) {
                float dim = flow_length(child_inline_dim, media.height, -1);
                if (css.get_box_sizing() == litehtml::box_sizing_border_box && dim > 0)
                    dim = std::max(0.f, dim - b.pad_top - b.pad_bottom);
                b.child_inline_size = dim;
            }
            const float indent_basis = b.child_inline_size > 0 ? b.child_inline_size : media.height;
            b.indent = css.get_text_indent().calc_percent(indent_basis);
        }
        const auto start = blocks.size();
        auto paragraph_media = media;
        paragraph_media.width = b.content.width(media.width);
        if (has_nested && !independent) {
            if (depth >= 64) throw std::length_error("Flow block nesting limit exceeded");
            const auto previous = media.runs.body;
            if (axes.vertical()) media.runs.body = combination(child, previous);
            append(child, style, paragraph_media, depth + 1);
            media.runs.body = previous;
            if (blocks.size() > start) {
                wrap_children(blocks, start, b, frames);
                if (item_marker && !blocks[start].marker && !blocks[start].table && !blocks[start].figure)
                    blocks[start].marker = std::move(item_marker);
                continue;
            }
        } else if (independent) {
            Axes sub_axes = axes;
            sub_axes.mode = child_mode;
            sub_axes.columns = 1;
            FlowMediaContext sub_media{media.platform, media.path,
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
                if (depth >= 64) throw std::length_error("Flow block nesting limit exceeded");
                std::vector<NoteRange> sub_notes;
                std::unordered_set<std::string> sub_note_ids;
                std::size_t sub_cells = 0;
                StoryBuilder sub_builder{b.child_blocks, sub_notes, sub_note_ids, sub_cells, frames, continuous};
                sub_builder.append(child, style, sub_media, depth + 1);
                frames = sub_builder.frames;
                if (b.child_blocks.size() > 256)
                    throw std::length_error("Orthogonal container exceeds block limit");
                for (const auto& sub_block : b.child_blocks) {
                    if (sub_block.table || sub_block.figure || sub_block.writing_mode)
                        throw FlowUnsupported("Unsupported nested block inside orthogonal container");
                    for (const auto& piece : sub_block.pieces)
                        if (piece.image || piece.math)
                            throw FlowUnsupported("Unsupported media or formula inside orthogonal block");
                }
            } else {
                collect(child, style, child_mode, sub_media, b, nullptr);
                for (const auto& piece : b.pieces)
                    if (piece.image || piece.math)
                        throw FlowUnsupported("Unsupported media or formula inside orthogonal block");
            }
        } else {
            collect(child, style, mode, paragraph_media, b, &blocks);
        }
        if (item_marker) b.marker = std::move(item_marker);
        if (!continuous && b.writing_mode && !b.child_blocks.empty())
            append_mixed_fragments(blocks, std::move(b));
        else
            finish_text(blocks, start, b);
    }

    flush();
}

void build_float_children(const Element& element, const Style& style,
                          const FlowMediaContext& media, std::vector<Block>& out) {
    std::vector<NoteRange> sub_notes;
    std::unordered_set<std::string> sub_note_ids;
    std::size_t sub_cells = 0;
    std::size_t sub_frames = 0;
    StoryBuilder sub_builder{out, sub_notes, sub_note_ids, sub_cells, sub_frames};
    sub_builder.append(element, style, media, 1);
}

} // namespace

Model read_model(const Element& root, Scene& scene, Platform& platform,
                 const std::string& path, const FlowOptions& options, float width, float height) try {
    Model model;
    auto& [axes, body_id, background, blocks, notes, links, page_markers, hidden_nodes] = model;
    axes.width = width;
    axes.height = height;
    Element body;
    for (const auto& e : root->children()) if (e->is_body()) { body = e; break; }
    if (!body) throw std::invalid_argument("Missing HTML body");
    const auto mode = writing(body, writing(root, WritingMode::HorizontalTb));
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
    if (!(axes.inline_size() > 0 && axes.block_size() > 0))
        throw std::invalid_argument("No space inside flow viewport");
    resolve_columns(axes, root, body, options);
    check_initial_styles(root);
    check_initial_styles(body);
    const auto parent = style_of(body, style_of(root, {}));
    if (!parent.hidden) {
        body_id = body->get_attr("id", "");
        background = flow_color(body->css().get_bg().m_color);
    }
    if (!(background >> 24) && root->css().get_visibility() == litehtml::visibility_visible)
        background = flow_color(root->css().get_bg().m_color);
    LinkIndex index{links};
    InlineRuns runs;
    runs.vertical = axes.vertical();
    if (runs.vertical) runs.body = combination(body, combination(root, {}));
    const FlowMediaContext media{platform, path, axes.inline_size(), axes.block_size(), index, runs, axes,
                                 true, nullptr, axes.columns > 1};
    std::vector<NoteRange> candidates;
    std::unordered_set<std::string> note_ids;
    std::size_t cells = 0;
    StoryBuilder{blocks, candidates, note_ids, cells, 0, options.continuous}.append(body, parent, media, 0);
    finalize_blocks(model, candidates, note_ids, options.continuous);
    page_markers = std::move(runs.page_markers);
    hidden_nodes = std::move(runs.hidden_nodes);
    // Fallback ruby punctuation and alternate MathML encodings are never
    // selectable. Retain the ids and source offsets of all other nodes.
    if (!runs.fallback.empty())
        std::erase_if(scene.text_nodes, [&](const auto& t) { return runs.fallback.contains(t.id); });
    if (!blocks.empty() && !blocks.front().force_before)
        blocks.front().force_before = forced_break(litehtml::combine_fragmentation_break(
            root->css().get_break_before(), body->css().get_break_before()));
    if (!blocks.empty() && blocks.front().force_before) blocks.front().column_before = false;
    return model;
} catch (const FlowUnsupported& error) {
    // Rich only supports horizontal writing. Check the resolved cascade,
    // including siblings not visited before the first unsupported element.
    if (options.writing_mode && *options.writing_mode != WritingMode::HorizontalTb) throw;
    std::vector<Element> pending{root};
    while (!pending.empty()) {
        auto node = std::move(pending.back());
        pending.pop_back();
        platform.check_cancelled();
        if (writing(node, WritingMode::HorizontalTb) != WritingMode::HorizontalTb) throw;
        for (const auto& child : node->children())
            if (!std::dynamic_pointer_cast<litehtml::el_text>(child)) pending.push_back(child);
    }
    throw FlowUnsupported(error.what(), true);
}

} // namespace bookcore::html::flow
