#include "html.h"
#include "style.h"
#include "css_parser.h"
#include "internal.h"
#include <array>
#include <map>
#include <set>
#include <cmath>
#include "html_tag.h"
#include "document.h"
#include "document_container.h"
#include <cstdint>


// All functions here assume that whitespace have been removed.

namespace litehtml
{

bool parse_bg_image(const css_token& token, image& bg_image, document_container* container);
bool parse_bg_position_size(const css_token_vector& tokens, int& index, css_length& x, css_length& y, css_size& size);
bool parse_bg_size(const css_token_vector& tokens, int& index, css_size& size);
bool parse_two_lengths(const css_token_vector& tokens, css_length len[2], int options);
template<class T, class... Args>
int parse_1234_values(const css_token_vector& tokens, T result[4], bool (*func)(const css_token&, T&, Args...), Args... args);
int parse_1234_lengths(const css_token_vector& tokens, css_length len[4], int options, string keywords = "");
bool parse_border_width(const css_token& tok, css_length& width);
bool parse_border_helper(const css_token_vector&, document_container*, css_length&, border_style&, web_color&);
bool parse_font_family(const css_token_vector& tokens, string& font_family);
bool parse_font_weight(const css_token& tok, css_length& weight);

static bool parse_font_style_value(const css_token_vector& tokens, int& index, font_style_value& value)
{
	font_style_value result;
	if (index >= (int)tokens.size() || !parse_keyword(tokens[index], result.style, font_style_strings))
		return false;
	int next = index + 1;
	if (result.style == font_style_oblique) {
		result.angle = 14; // CSS Fonts default, not a reader/browser calibration.
		// A length here can be the font shorthand's font-size, not an angle.
		if (next < (int)tokens.size() && tokens[next].type == DIMENSION &&
			is_one_of(lowcase(tokens[next].unit), "deg", "grad", "rad", "turn")) {
			if (!parse_angle(tokens[next], result.angle) || !std::isfinite(result.angle) ||
				result.angle < -90 || result.angle > 90) return false;
			++next;
		}
	}
	value = result;
	index = next;
	return true;
}

static bool parse_text_emphasis_style_value(const css_token_vector& tokens, string& result)
{
	if (tokens.size() == 1 && tokens[0].type == STRING)
	{
		if (tokens[0].str.empty() || tokens[0].str.size() > 64) return false;
		result = "\"" + tokens[0].str + "\"";
		return true;
	}
	if (tokens.empty() || tokens.size() > 2) return false;
	bool fill = false, shape = false;
	string fill_value, shape_value;
	for (const auto& token : tokens)
	{
		if (token.type != IDENT) return false;
		const auto ident = token.ident();
		if (ident == "none")
		{
			if (tokens.size() != 1) return false;
			result = "none";
			return true;
		}
		if (ident == "filled" || ident == "open")
		{
			if (fill) return false;
			fill = true; fill_value = ident;
		}
		else if (value_in_list(ident, "dot;circle;double-circle;triangle;sesame"))
		{
			if (shape) return false;
			shape = true; shape_value = ident;
		}
		else return false;
	}
	result = fill_value;
	if (shape) result += (result.empty() ? "" : " ") + shape_value;
	return !result.empty();
}

// Declarations with parts nobody here can generate are dropped, so that a
// simpler one before them applies.
static bool valid_content(css_token_vector tokens)
{
	remove_whitespace(tokens);
	if (tokens.size() == 1 && is_one_of(tokens[0].ident(), "none", "normal")) return true;
	for (const auto& token : tokens)
	{
		if (token.ch == '/') return &token != &tokens[0];
		if (token.type == STRING || token.type == URL ||
			is_one_of(token.ident(), "open-quote", "close-quote", "no-open-quote", "no-close-quote")) continue;
		if (token.type != CV_FUNCTION) return false;
		auto params = token.value;
		remove_whitespace(params);
		if (params.empty()) return false;
		const auto name = lowcase(token.name);
		if (name == "url" ? params[0].type != STRING : params[0].type != IDENT) return false;
		if (!is_one_of(name, "attr", "url", "counter", "counters")) return false;
		if (name == "counters" && (params.size() < 3 || params[1].ch != ',' || params[2].type != STRING)) return false;
	}
	return !tokens.empty();
}

static bool parse_font_variant_numeric_value(const css_token_vector& tokens, string& result)
{
	if (tokens.size() == 1 && tokens[0].ident() == "normal")
	{
		result = "normal";
		return true;
	}
	static const char* const groups[] = {"lining-nums;oldstyle-nums", "proportional-nums;tabular-nums",
		"diagonal-fractions;stacked-fractions", "ordinal", "slashed-zero"};
	bool used[std::size(groups)] = {};
	result.clear();
	for (const auto& token : tokens)
	{
		const auto ident = token.ident();
		std::size_t group = 0;
		while (group < std::size(groups) && (ident.empty() || value_index(ident, groups[group]) < 0)) ++group;
		if (group == std::size(groups) || used[group]) return false;
		used[group] = true;
		if (!result.empty()) result += ' ';
		result += ident;
	}
	return !result.empty();
}

static bool parse_font_variant_ligatures_value(const css_token_vector& tokens, string& result)
{
	if (tokens.size() == 1 && is_one_of(tokens[0].ident(), "normal", "none"))
	{
		result = tokens[0].ident();
		return true;
	}
	bool common = false, discretionary = false, historical = false, contextual = false;
	result.clear();
	for (const auto& token : tokens)
	{
		const auto ident = token.ident();
		bool* group = nullptr;
		if (is_one_of(ident, "common-ligatures", "no-common-ligatures")) group = &common;
		else if (is_one_of(ident, "discretionary-ligatures", "no-discretionary-ligatures")) group = &discretionary;
		else if (is_one_of(ident, "historical-ligatures", "no-historical-ligatures")) group = &historical;
		else if (is_one_of(ident, "contextual", "no-contextual")) group = &contextual;
		else return false;
		if (*group) return false;
		*group = true;
		if (!result.empty()) result += ' ';
		result += ident;
	}
	return !result.empty();
}

// Store a compact, already validated sequence for computed-style inheritance.
// Each entry is exactly four ASCII bytes, ':', an unsigned decimal value, ';'.
static bool parse_font_feature_settings_value(const css_token_vector& tokens, string& result)
{
	if (tokens.size() == 1 && tokens[0].ident() == "normal")
	{
		result = "normal";
		return true;
	}
	result.clear();
	std::size_t feature_count = 0;
	for (size_t index = 0; index < tokens.size();)
	{
		if (++feature_count > 256) return false;
		const auto& tag = tokens[index++];
		if (tag.type != STRING || tag.str.size() != 4 ||
			!std::all_of(tag.str.begin(), tag.str.end(), [](unsigned char ch) {
				return ch >= 0x20 && ch <= 0x7e;
			})) return false;
		std::uint32_t setting = 1;
		if (index < tokens.size() && tokens[index].type != COMMA)
		{
			const auto& value = tokens[index++];
			if (value.ident() == "on") setting = 1;
			else if (value.ident() == "off") setting = 0;
			else if (value.type == NUMBER && value.n.number_type == css_number_integer &&
				value.n.number >= 0 && static_cast<double>(value.n.number) <= 4294967295.0)
				setting = static_cast<std::uint32_t>(value.n.number);
			else return false;
		}
		result += tag.str;
		result += ':';
		result += std::to_string(setting);
		result += ';';
		if (index == tokens.size()) break;
		if (tokens[index++].type != COMMA || index == tokens.size()) return false;
	}
	return !result.empty();
}

std::map<string_id, string> style::m_valid_values =
{
	{ _display_, style_display_strings },
	{ _ruby_align_, "start;center;space-between;space-around" },
	{ _ruby_position_, "over;under;inter-character" },
	{ _ruby_overhang_, "auto;none" },
	{ _visibility_, visibility_strings },
	{ _position_, element_position_strings },
	{ _float_, element_float_strings },
	{ _clear_, element_clear_strings },
	{ _overflow_x_, overflow_strings },
	{ _overflow_y_, overflow_strings },
	{ _appearance_, appearance_strings },
	{ _box_sizing_, box_sizing_strings },

	{ _text_align_, text_align_strings },
	{ _text_justify_, text_justify_strings },
	{ _direction_, css_direction_strings },
	{ _bookcore_direction_auto_, "no;yes" },
	{ _unicode_bidi_, unicode_bidi_strings },
	{ _text_transform_, text_transform_strings },
	{ _white_space_, white_space_strings },
	{ _word_break_, word_break_strings },
	{ _line_break_, line_break_strings },
	{ _hyphens_, hyphens_strings },
	{ _overflow_wrap_, overflow_wrap_strings },
	{ _word_wrap_, overflow_wrap_strings },

	{ _font_style_, font_style_strings },
	{ _font_variant_, font_variant_strings },
	{ _font_kerning_, font_kerning_strings },
	{ _font_weight_, font_weight_strings },

	{ _list_style_type_, list_style_type_strings },
	{ _list_style_position_, list_style_position_strings },

	{ _border_left_style_, border_style_strings },
	{ _border_right_style_, border_style_strings },
	{ _border_top_style_, border_style_strings },
	{ _border_bottom_style_, border_style_strings },
	{ _border_collapse_, border_collapse_strings },
	{ _column_rule_style_, border_style_strings },

	// these 4 properties are comma-separated lists of keywords, see parse_keyword_comma_list
	{ _background_attachment_, background_attachment_strings },
	{ _background_repeat_, background_repeat_strings },
	{ _background_clip_, background_box_strings },
	{ _background_origin_, background_box_strings },

	{ _flex_direction_, flex_direction_strings },
	{ _flex_wrap_, flex_wrap_strings },
	{ _justify_content_, flex_justify_content_strings },
	{ _align_content_, flex_align_content_strings },
	{ _align_items_, flex_align_items_strings },
	{ _align_self_, flex_align_items_strings },

	{ _caption_side_, caption_side_strings },
	{ _table_layout_, table_layout_strings },

	{ _text_decoration_style_, style_text_decoration_style_strings },
	{ _text_decoration_skip_ink_, style_text_decoration_skip_ink_strings },
	{ _text_underline_position_, style_text_underline_position_strings },
	{ _text_emphasis_position_, style_text_emphasis_position_strings },
};

std::map<string_id, vector<string_id>> shorthands =
{
	{ _overflow_, {_overflow_x_, _overflow_y_}},
	{ _font_, {_font_style_, _font_variant_, _font_variant_ligatures_, _font_variant_numeric_, _font_kerning_,
		_font_feature_settings_, _font_weight_, _font_size_, _line_height_, _font_family_}},
	// Synthesis controls are independent of the `font` shorthand.
	{ _font_synthesis_, {_font_synthesis_weight_, _font_synthesis_style_,
		_font_synthesis_small_caps_, _font_synthesis_position_}},

	{ _background_, {
		_background_color_,
		_background_position_x_,
		_background_position_y_,
		_background_repeat_,
		_background_attachment_,
		_background_image_,
		_background_image_baseurl_,
		_background_size_,
		_background_origin_,
		_background_clip_
	} },

	{ _list_style_, {_list_style_image_, _list_style_image_baseurl_, _list_style_position_, _list_style_type_}},

	{ _margin_, {_margin_top_, _margin_right_, _margin_bottom_, _margin_left_}},
	{ _padding_, {_padding_top_, _padding_right_, _padding_bottom_, _padding_left_}},

	{ _border_width_, {_border_top_width_, _border_right_width_, _border_bottom_width_, _border_left_width_}},
	{ _outline_, {_outline_width_, _outline_style_, _outline_color_}},
	{ _border_style_, {_border_top_style_, _border_right_style_, _border_bottom_style_, _border_left_style_}},
	{ _border_color_, {_border_top_color_, _border_right_color_, _border_bottom_color_, _border_left_color_}},
	{ _border_top_, {_border_top_width_, _border_top_style_, _border_top_color_}},
	{ _border_right_, {_border_right_width_, _border_right_style_, _border_right_color_}},
	{ _border_bottom_, {_border_bottom_width_, _border_bottom_style_, _border_bottom_color_}},
	{ _border_left_, {_border_left_width_, _border_left_style_, _border_left_color_}},
	{ _border_, {
		_border_top_width_, _border_right_width_, _border_bottom_width_, _border_left_width_,
		_border_top_style_, _border_right_style_, _border_bottom_style_, _border_left_style_,
		_border_top_color_, _border_right_color_, _border_bottom_color_, _border_left_color_,
		_border_image_source_, _border_image_source_baseurl_, _border_image_slice_,
		_border_image_width_, _border_image_outset_, _border_image_repeat_,
		__litehtml_border_image_fill_
	} },
	{ _border_image_, {_border_image_source_, _border_image_source_baseurl_,
		_border_image_slice_, _border_image_width_, _border_image_outset_,
		_border_image_repeat_, __litehtml_border_image_fill_} },
	{ _column_rule_, {_column_rule_width_, _column_rule_style_, _column_rule_color_} },

	{ _flex_, {_flex_grow_, _flex_shrink_, _flex_basis_}},
	{ _flex_flow_, {_flex_direction_, _flex_wrap_}},

	{ _text_decoration_, {_text_decoration_color_, _text_decoration_line_, _text_decoration_style_, _text_decoration_thickness_}},
	{ _text_emphasis_, {_text_emphasis_style_, _text_emphasis_color_}},
};

void style::add(const string& txt, const string& baseurl, document_container* container)
{
	auto tokens = normalize(txt, f_componentize);
	add(tokens, baseurl, container);
}

compiled_declaration::vector style::compile_declarations(
	const css_token_vector& tokens, bool& has_nested_rules)
{
	raw_declaration::vector decls;
	raw_rule::vector rules;
	css_parser(tokens).consume_style_block_contents(decls, rules);
	has_nested_rules = !rules.empty();

	compiled_declaration::vector compiled;
	compiled.reserve(decls.size());
	for (auto& decl : decls)
	{
		remove_whitespace(decl.value);
		// Custom property names are case-sensitive; ordinary CSS properties are
		// ASCII case-insensitive and can be interned once for every document.
		string name = decl.name.substr(0, 2) == "--" ? decl.name : lowcase(decl.name);
		compiled.push_back({_id(name), std::move(decl.value), decl.important});
	}
	return compiled;
}

void style::add(const css_token_vector& tokens, const string& baseurl, document_container* container)
{
	bool has_nested_rules = false;
	auto declarations = compile_declarations(tokens, has_nested_rules);
	if (has_nested_rules) css_parse_error("rule inside a style block");
	add(declarations, baseurl, container);
}

void style::add(const compiled_declaration::vector& declarations,
	const string& baseurl, document_container* container)
{
	if (declarations.empty()) return;

	// Parse each declaration
	for (const auto& declaration : declarations)
	{
		// Values are already componentized and whitespace-normalized by the
		// document-neutral compiler. An empty value remains valid for a custom
		// property and is rejected normally for ordinary properties.
		add_property(declaration.name, declaration.value, baseurl,
			declaration.important, container);
	}
}

bool has_var(const css_token_vector& tokens)
{
	for (auto& tok : tokens)
	{
		if (tok.type == CV_FUNCTION && lowcase(tok.name) == "var")
			return true;
		if (tok.is_component_value() && has_var(tok.value))
			return true;
	}
	return false;
}

void style::inherit_property(string_id name, bool important)
{
	auto atomic_properties = at(shorthands, name);
	if (!atomic_properties.empty())
	{
		for (auto atomic : atomic_properties)
			add_parsed_property(atomic, property_value(inherit(), important));
	}
	else
		add_parsed_property(name, property_value(inherit(), important));
}

void style::add_length_property(string_id name, css_token val, string keywords, int options, bool important)
{
	css_length length;
	if (length.from_token(val, options, keywords))
		add_parsed_property(name, property_value(length, important));
}

// Resolve a single component of a column shorthand. Validate the *whole*
// declaration before setting either longhand, including after var() expansion.
static property_value column_component(string_id name, const css_token_vector& value, bool important)
{
	if (value.empty() || value.size() > 2) return {};
	const auto ident = value.size() == 1 ? value.front().ident() : string{};
	if (ident == "inherit") return property_value(inherit(), important);
	const bool reset = ident == "unset" || ident == "initial";
	css_length length = css_length::predef_value(0);
	if (name == _column_gap_)
	{
		// gap: <row-gap> <column-gap>. A single value sets both axes.
		if (!reset) for (const auto& token : value)
			if (!length.from_token(token, f_length_percentage | f_positive, "normal")) return {};
		return property_value(length, important);
	}
	int count = 0;
	if (!reset) for (const auto& token : value)
	{
		if (token.ident() == "auto") continue;
		if (!count && token.type == NUMBER && token.n.number_type == css_number_integer && token.n.number >= 1)
			count = token.n.number >= 64 ? 64 : (int) token.n.number;
		else if (!length.is_predefined() || !length.from_token(token, f_length | f_positive))
			return {};
	}
	if (name == _column_count_) return property_value(count, important);
	return property_value(length, important);
}

// `value` is a list of component values with all whitespace tokens removed, including those inside component values
void style::add_property(string_id name, const css_token_vector& value, const string& baseurl, bool important, document_container* container)
{
	// Note: empty value is a valid value for a custom property.
	if (value.empty() && _s(name).substr(0, 2) != "--")
		return;
	// Canonicalize legacy aliases before cascade keywords or var() are
	// processed so both spellings participate in one computed property.
	if (name == _word_wrap_) name = _overflow_wrap_;
	const auto raw_name = _s(name);
	if (add_logical_property(raw_name, value, baseurl, important, container)) return;
	// Duokan/MiReader EPUB extensions found in the production corpus.  These
	// are direct aliases of standard properties, not reader-style overrides.
	if (raw_name == "duokan-text-indent") name = _text_indent_;
	else if (raw_name == "duokan-text-decoration-width") name = _text_decoration_thickness_;
	else if (raw_name == "duokan-text-decoration-color") name = _text_decoration_color_;
	// CSS2 page-break aliases compute to the CSS Fragmentation properties.
	// Continuous geometry is unchanged; BookCore consumes the values only when
	// deriving a page map from the completed render tree.
	else if (raw_name == "page-break-before") name = _break_before_;
	else if (raw_name == "page-break-after") name = _break_after_;
	else if (raw_name == "page-break-inside") name = _break_inside_;
	// EPUB 2/early EPUB 3 stylesheets commonly carry WebKit and Gecko aliases
	// next to the unprefixed multi-column declaration.  Treat them as the same
	// cascade property so source order and !important work as authors expect.
	else if (raw_name == "-webkit-column-count" || raw_name == "-moz-column-count") name = _column_count_;
	else if (raw_name == "-webkit-column-width" || raw_name == "-moz-column-width") name = _column_width_;
	else if (raw_name == "-webkit-column-gap" || raw_name == "-moz-column-gap") name = _column_gap_;
	else if (raw_name == "-webkit-column-rule" || raw_name == "-moz-column-rule") name = _column_rule_;
	else if (raw_name == "-webkit-column-rule-width" || raw_name == "-moz-column-rule-width") name = _column_rule_width_;
	else if (raw_name == "-webkit-column-rule-style" || raw_name == "-moz-column-rule-style") name = _column_rule_style_;
	else if (raw_name == "-webkit-column-rule-color" || raw_name == "-moz-column-rule-color") name = _column_rule_color_;
	else if (raw_name == "-webkit-text-decoration-style" || raw_name == "-moz-text-decoration-style") name = _text_decoration_style_;
	else if (raw_name == "-webkit-text-decoration-skip-ink") name = _text_decoration_skip_ink_;
	else if (raw_name == "-webkit-text-underline-position" || raw_name == "-epub-text-underline-position") name = _text_underline_position_;
	else if (raw_name == "-webkit-text-underline-offset" || raw_name == "-epub-text-underline-offset") name = _text_underline_offset_;
	else if (raw_name == "-webkit-text-emphasis") name = _text_emphasis_;
	else if (raw_name == "-webkit-text-emphasis-style") name = _text_emphasis_style_;
	else if (raw_name == "-webkit-text-emphasis-color") name = _text_emphasis_color_;
	else if (raw_name == "-webkit-text-emphasis-position") name = _text_emphasis_position_;
	// EPUB 3 retains these prefixed properties for existing global-language
	// content and defines them as aliases of the unprefixed CSS properties.
	// Canonicalize before cascade processing so mixed prefixed/unprefixed
	// declarations share source order, inheritance and !important semantics.
	else if (raw_name == "-epub-text-emphasis") name = _text_emphasis_;
	else if (raw_name == "-epub-text-emphasis-style") name = _text_emphasis_style_;
	else if (raw_name == "-epub-text-emphasis-color") name = _text_emphasis_color_;
	else if (raw_name == "-epub-text-emphasis-position") name = _text_emphasis_position_;
	else if (raw_name == "-webkit-word-break" || raw_name == "-epub-word-break") name = _word_break_;
	else if (raw_name == "-webkit-line-break" || raw_name == "-epub-line-break") name = _line_break_;
	else if (raw_name == "-webkit-hyphens" || raw_name == "-epub-hyphens") name = _hyphens_;
	else if (raw_name == "-webkit-font-kerning") name = _font_kerning_;
	else if (raw_name == "font-variant-caps") name = _font_variant_;
	else if (raw_name == "-webkit-font-variant-ligatures") name = _font_variant_ligatures_;
	else if (raw_name == "-webkit-font-feature-settings" || raw_name == "-moz-font-feature-settings")
		name = _font_feature_settings_;

	const bool deferred = has_var(value);
	if ((raw_name == "columns" || raw_name == "-webkit-columns" ||
	             raw_name == "-moz-columns" || raw_name == "gap"))
	{
		// Reserve each longhand's place in the cascade now. Resolving the
		// shorthand later must not overwrite a subsequent count/width/gap.
		const auto component = [&](string_id key) {
			if (deferred)
			{
				property_value pending(value, important, true);
				pending.m_syntax = property_value::pending_syntax::column_shorthand;
				add_parsed_property(key, pending);
			}
			else
			{
				auto prop = column_component(key, value, important);
				if (!prop.is<invalid>()) add_parsed_property(key, prop);
			}
		};
		if (raw_name == "gap") component(_column_gap_);
		else { component(_column_count_); component(_column_width_); }
		return;
	}
	const bool fill = (raw_name == "column-fill" || raw_name == "-webkit-column-fill" ||
	                           raw_name == "-moz-column-fill");
	if (fill) name = _id("column-fill");
	// One cascade slot for contemporary and EPUB-era spellings.
	const bool legacy_combine = raw_name == "-webkit-text-combine" || raw_name == "-epub-text-combine";
	const bool combine = (legacy_combine || raw_name == "text-combine-upright" ||
	                             raw_name == "-webkit-text-combine-upright" ||
	                             raw_name == "-epub-text-combine-upright");
	if (combine) name = _id("text-combine-upright");
	if ((raw_name == "-webkit-ruby-position" || raw_name == "-epub-ruby-position"))
		name = _ruby_position_;
	if ((raw_name == "-webkit-ruby-align" || raw_name == "-epub-ruby-align"))
		name = _ruby_align_;
	if (deferred)
	{
		property_value pending(value, important, true);
		if (combine && legacy_combine) pending.m_syntax = property_value::pending_syntax::legacy_combine;
		return add_parsed_property(name, pending);
	}

	// valid only if value contains a single token
	css_token val = value.size() == 1 ? value[0] : css_token();
	// nonempty if value is a single identifier
	string ident = val.ident();
	if (raw_name == "text-spacing-trim")
	{
		if (is_one_of(ident, "normal", "space-all", "inherit", "initial", "unset"))
			add_parsed_property(name, property_value(ident, important));
		return;
	}
	if (combine)
	{
		if (legacy_combine && ident == "horizontal") ident = "all";
		if (ident == "digits") ident = "digits 2";
		else if (value.size() == 2 && value[0].ident() == "digits" &&
		         value[1].type == NUMBER && value[1].n.number_type == css_number_integer &&
		         value[1].n.number >= 2 && value[1].n.number <= 4)
			ident = "digits " + std::to_string(static_cast<int>(value[1].n.number));
		else if (!is_one_of(ident, "none", "all", "inherit", "initial", "unset"))
			return;
		return add_parsed_property(name, property_value(ident, important));
	}
	if (name == _ruby_position_ || name == _ruby_align_)
	{
		if (ident == "unset" || ident == "inherit") return inherit_property(name, important);
		if (ident == "initial")
			return add_parsed_property(name, property_value(name == _ruby_position_ ? 0 : 3, important));
		if (name == _ruby_position_ && (ident == "before" || ident == "after"))
			ident = ident == "before" ? "over" : "under";
	}
	if (fill)
	{
		if (is_one_of(ident, "auto", "balance", "balance-all", "inherit", "initial", "unset"))
			add_parsed_property(name, property_value(ident, important));
		return;
	}
	if ((ident == "initial" || ident == "unset") &&
	    is_one_of(name, _column_count_, _column_width_, _column_gap_))
		return add_parsed_property(name, column_component(name, value, important));
    // Preserve the author's writing direction in the cascade. The layout
    // consumes the resolved keyword.
    if (raw_name == "writing-mode" || raw_name == "-webkit-writing-mode" ||
        raw_name == "-epub-writing-mode")
    {
        if (ident == "horizontal-tb" || ident == "vertical-rl" || ident == "vertical-lr" ||
            ident == "initial" || ident == "unset" || ident == "inherit")
            add_parsed_property(_id("writing-mode"), property_value(ident, important));
        if (ident == "horizontal-tb" || ident == "initial" || ident == "unset" || ident == "inherit") return;
        if (container)
            container->report_layout_warning("Unsupported CSS value: " + raw_name + ": " +
                (ident.empty() ? get_repr(value, 0, -1, true) : ident));
        return;
    }
    {
        const auto keywords = raw_name == "object-fit" ? "fill;contain;cover;none;scale-down" :
            raw_name == "text-align-last" ? "auto;start;end;left;right;center;justify" :
            raw_name == "text-wrap" || raw_name == "text-wrap-style" ? "wrap;auto;balance;pretty;stable" : nullptr;
        if (keywords && !ident.empty() &&
            (value_in_list(ident, keywords) || is_one_of(ident, "inherit", "unset", "initial")))
            return add_parsed_property(raw_name == "text-wrap-style" ? _id("text-wrap") : name,
                property_value(ident, important));
    }
    if (raw_name == "text-orientation" &&
        (ident == "mixed" || ident == "upright" || ident == "sideways" ||
         ident == "inherit" || ident == "unset" || ident == "initial")) {
        return add_parsed_property(name, property_value(ident, important));
    }
	if (name == _text_shadow_ || name == _box_shadow_)
	{
		const bool box = name == _box_shadow_;
		if (ident == "inherit" || (!box && ident == "unset")) return inherit_property(name, important);
		if (ident == "none" || ident == "initial" || (box && ident == "unset"))
			return add_parsed_property(name, property_value(text_shadow_list{}, important));
		text_shadow_list shadows;
		for (const auto& layer : parse_comma_separated_list(value)) {
			css_shadow shadow;
			css_length lengths[4];
			int count = 0;
			bool has_color = false, lengths_ended = false;
			for (const auto& token : layer) {
				css_length length;
				web_color color;
				if (parse_length(token, length, f_length)) {
					if (lengths_ended || count == (box ? 4 : 3) || !std::isfinite(length.val())) return;
					lengths[count++] = length;
				} else if (!has_color && parse_color(token, color, container)) {
					shadow.color = color; has_color = true;
					if (count) lengths_ended = true;
				} else if (box && !shadow.inset && token.ident() == "inset") {
					shadow.inset = true;
					if (count) lengths_ended = true;
				} else return;
			}
			if (count < 2 || (count >= 3 && lengths[2].val() < 0)) return;
			shadow.x = lengths[0]; shadow.y = lengths[1];
			if (count >= 3) shadow.blur = lengths[2];
			if (count == 4) shadow.spread = lengths[3];
			shadows.push_back(shadow);
		}
		return add_parsed_property(name, property_value(shadows, important));
	}
	if (name == _vertical_align_ && (ident == "initial" || ident == "unset"))
		return add_parsed_property(name, property_value(css_length::predef_value(va_baseline), important));
	if (name == _letter_spacing_ || name == _word_spacing_)
	{
		if (ident == "unset") return inherit_property(name, important);
		if (ident == "initial") return add_parsed_property(name, property_value(css_length(0), important));
	}
	if ((ident == "initial" || ident == "unset") &&
		(name == _border_image_ || name == _border_image_source_ ||
		 name == _border_image_slice_ || name == _border_image_width_ ||
		 name == _border_image_outset_ || name == _border_image_repeat_))
	{
		if (name == _border_image_ || name == _border_image_source_) {
			add_parsed_property(_border_image_source_, property_value(string(), important));
			add_parsed_property(_border_image_source_baseurl_, property_value(string(), important));
		}
		if (name == _border_image_ || name == _border_image_slice_) {
			add_parsed_property(_border_image_slice_, property_value(
				length_vector(4, css_length(100, css_units_percentage)), important));
			add_parsed_property(__litehtml_border_image_fill_, property_value(0, important));
		}
		if (name == _border_image_ || name == _border_image_width_)
			add_parsed_property(_border_image_width_, property_value(
				length_vector(4, css_length(1, css_units_none)), important));
		if (name == _border_image_ || name == _border_image_outset_)
			add_parsed_property(_border_image_outset_, property_value(
				length_vector(4, css_length(0, css_units_none)), important));
		if (name == _border_image_ || name == _border_image_repeat_)
			add_parsed_property(_border_image_repeat_, property_value(
				int_vector{border_image_stretch, border_image_stretch}, important));
		return;
	}
	if (name == _text_emphasis_ || name == _text_emphasis_style_ ||
		name == _text_emphasis_color_ || name == _text_emphasis_position_)
	{
		if (ident == "inherit" && name == _text_emphasis_) {
			inherit_property(_text_emphasis_style_, important);
			inherit_property(_text_emphasis_color_, important);
			return;
		}
		if (ident == "unset") {
			if (name == _text_emphasis_) {
				inherit_property(_text_emphasis_style_, important);
				inherit_property(_text_emphasis_color_, important);
			} else inherit_property(name, important);
			return;
		}
		if (ident == "initial") {
			if (name == _text_emphasis_ || name == _text_emphasis_style_)
				add_parsed_property(_text_emphasis_style_, property_value(string("none"), important));
			if (name == _text_emphasis_ || name == _text_emphasis_color_)
				add_parsed_property(_text_emphasis_color_, property_value(web_color::current_color, important));
			if (name == _text_emphasis_position_)
				add_parsed_property(name, property_value(int(text_emphasis_position_over), important));
			return;
		}
	}

	// Outline has its own non-inherited longhands. The shorthand deliberately
	// does not reset outline-offset. Do not reinterpret it as a layout border.
	if ((ident == "initial" || ident == "unset") &&
		(name == _outline_ || name == _outline_width_ || name == _outline_style_ ||
		 name == _outline_color_ || name == _outline_offset_))
	{
		if (name == _outline_ || name == _outline_width_)
			add_parsed_property(_outline_width_, property_value(css_length(border_width_medium_value), important));
		if (name == _outline_ || name == _outline_style_)
			add_parsed_property(_outline_style_, property_value(int(border_style_none), important));
		if (name == _outline_ || name == _outline_color_)
			add_parsed_property(_outline_color_, property_value(web_color::current_color, important));
		if (name == _outline_offset_)
			add_parsed_property(name, property_value(css_length(0), important));
		return;
	}

	if (ident == "inherit")
		return inherit_property(name, important);
	if (is_one_of(name, _break_before_, _break_after_, _break_inside_))
	{
		if (ident == "avoid-column")
			return add_parsed_property(name, property_value(int(fragmentation_break_avoid_column), important));
		if (name != _break_inside_ && ident == "column")
			return add_parsed_property(name, property_value(int(fragmentation_break_column), important));
		if (ident == "initial" || ident == "unset" || ident == "auto")
			return add_parsed_property(name, property_value(int(fragmentation_break_auto), important));
		if (ident == "avoid" || ident == "avoid-page")
			return add_parsed_property(name, property_value(int(fragmentation_break_avoid), important));
		if (name != _break_inside_ && (ident == "page" || ident == "always"))
			return add_parsed_property(name, property_value(int(fragmentation_break_force), important));
		if (name != _break_inside_ && ident == "left")
			return add_parsed_property(name, property_value(int(fragmentation_break_force_left), important));
		if (name != _break_inside_ && ident == "right")
			return add_parsed_property(name, property_value(int(fragmentation_break_force_right), important));
		if (name != _break_inside_ && ident == "recto")
			return add_parsed_property(name, property_value(int(fragmentation_break_force_recto), important));
		if (name != _break_inside_ && ident == "verso")
			return add_parsed_property(name, property_value(int(fragmentation_break_force_verso), important));
		if (container)
			container->report_layout_warning("Unsupported CSS value: " + raw_name + ": " + ident);
		return;
	}
	if (name == _widows_ || name == _orphans_)
	{
		if (ident == "unset") return inherit_property(name, important);
		if (ident == "initial")
			return add_parsed_property(name, property_value(2, important));
		if (val.type == NUMBER && val.n.number_type == css_number_integer &&
			val.n.number >= 1 && val.n.number <= 1000)
			return add_parsed_property(name, property_value((int) val.n.number, important));
		if (container)
			container->report_layout_warning("Unsupported CSS value: " + raw_name + ": " + ident);
		return;
	}
	if (name == _table_layout_ && (ident == "initial" || ident == "unset"))
		return add_parsed_property(name, property_value((int)table_layout_auto, important));

	if (name == _text_align_)
	{
		if (ident == "unset") return inherit_property(name, important);
		if (ident == "initial")
			return add_parsed_property(name, property_value((int) text_align_start, important));
	}
	if (is_one_of(name, _font_synthesis_, _font_synthesis_weight_, _font_synthesis_style_,
		_font_synthesis_small_caps_, _font_synthesis_position_))
	{
		if (ident == "unset") return inherit_property(name, important);
		if (name != _font_synthesis_) {
			int mode = 0;
			if (ident == "initial" || (value.size() == 1 && parse_keyword(value[0], mode,
				name == _font_synthesis_style_ ? "auto;none;oblique-only" : "auto;none")))
				add_parsed_property(name, property_value(mode, important));
			return;
		}
		unsigned enabled = 0;
		if (ident == "initial") enabled = 15;
		else if (ident != "none") {
			if (value.empty() || value.size() > 4) return;
			for (const auto& token : value) {
				int keyword;
				if (!parse_keyword(token, keyword, "weight;style;small-caps;position") ||
					(enabled & (1U << keyword))) return;
				enabled |= 1U << keyword;
			}
		}
		const string_id longhands[] = {_font_synthesis_weight_, _font_synthesis_style_,
			_font_synthesis_small_caps_, _font_synthesis_position_};
		for (unsigned i = 0; i < 4; ++i)
			add_parsed_property(longhands[i], property_value((enabled & (1U << i)) ? 0 : 1, important));
		return;
	}
	if (name == _text_underline_position_ && ident == "unset")
		return inherit_property(name, important);
	if (name == _text_underline_position_ && ident == "initial")
		return add_parsed_property(name, property_value(int(text_underline_position_auto), important));
	if (name == _text_underline_offset_ && ident == "unset")
		return inherit_property(name, important);
	if (name == _text_underline_offset_ && ident == "initial")
		return add_parsed_property(name, property_value(css_length::predef_value(), important));
	if (name == _text_decoration_skip_ink_ && ident == "unset")
		return inherit_property(name, important);
	if (name == _text_decoration_skip_ink_ && ident == "initial")
		return add_parsed_property(name, property_value(int(text_decoration_skip_ink_auto), important));
	if (ident == "unset" && is_one_of(name, _font_kerning_, _font_variant_ligatures_, _font_variant_numeric_,
		_font_feature_settings_))
		return inherit_property(name, important);
	if (ident == "initial" && is_one_of(name, _font_kerning_, _font_variant_ligatures_, _font_variant_numeric_,
		_font_feature_settings_))
	{
		if (name == _font_kerning_)
			return add_parsed_property(name, property_value(int(font_kerning_auto), important));
		return add_parsed_property(name, property_value(string("normal"), important));
	}

	if (name == _font_style_) {
		if (ident == "unset") return inherit_property(name, important);
		if (ident == "initial")
			return add_parsed_property(name, property_value(font_style_value{}, important));
		int index = 0;
		font_style_value result;
		if (parse_font_style_value(value, index, result) && index == (int)value.size())
			add_parsed_property(name, property_value(result, important));
		else if (container && value.size() > 1 && value[1].type == CV_FUNCTION)
			container->report_layout_warning("Unsupported CSS value: font-style angle expression");
		return;
	}

	int idx[4];
	web_color clr[4];
	css_length len[4];
	string str;

	switch (name)
	{
	case _outline_:
	{
		auto tokens = value;
		// UA choice for auto is a solid outline, not a focus interaction engine.
		for (auto& token : tokens) {
			if (token.ident() == "hidden") return;
			if (token.ident() == "auto") token.name = "solid";
		}
		css_length width;
		border_style pattern;
		web_color color;
		if (parse_border_helper(tokens, container, width, pattern, color)) {
			add_parsed_property(_outline_width_, property_value(width, important));
			add_parsed_property(_outline_style_, property_value(int(pattern), important));
			add_parsed_property(_outline_color_, property_value(color, important));
		}
		break;
	}
	case _outline_style_:
	{
		int pattern = ident == "auto" ? border_style_solid : value_index(ident, border_style_strings);
		if (pattern >= 0 && pattern != border_style_hidden)
			add_parsed_property(name, property_value(pattern, important));
		break;
	}
	case _outline_offset_:
		return add_length_property(name, val, "", f_length, important);
	case _text_justify_:
	{
		int index = value_index(ident, text_justify_strings);
		// Historical EPUB generators use values from early CSS Text drafts and
		// Microsoft implementations. inter-ideograph and inter-cluster open the
		// gaps of scripts without word spaces, never those between the letters
		// of a word, as auto does. distribute is the older inter-character.
		if (ident == "inter-ideograph" || ident == "inter-cluster")
			index = text_justify_auto;
		if (ident == "distribute")
			index = text_justify_inter_character;
		if (index >= 0)
			add_parsed_property(name, property_value(index, important));
		else if (container)
			container->report_layout_warning("Unsupported CSS value: text-justify: " + ident);
		break;
	}
	case _overflow_:
	{
		if (value.size() < 1 || value.size() > 2) break;
		const auto first = value[0];
		const auto second = value.size() == 2 ? value[1] : first;
		if (first.type != IDENT || second.type != IDENT) break;
		const int ox = value_index(first.ident(), overflow_strings, -1);
		const int oy = value_index(second.ident(), overflow_strings, -1);
		if (ox < 0 || oy < 0) break;
		add_parsed_property(_overflow_x_, property_value(ox, important));
		add_parsed_property(_overflow_y_, property_value(oy, important));
		break;
	}
	//  =============================  SINGLE KEYWORD  =============================

	case _display_:
	case _ruby_align_:
	case _ruby_position_:
	case _ruby_overhang_:
	case _visibility_:
	case _position_:
	case _float_:
	case _clear_:
	case _appearance_:
	case _box_sizing_:
	case _overflow_x_:
	case _overflow_y_:

	case _text_align_:
	case _direction_:
	case _bookcore_direction_auto_:
	case _unicode_bidi_:
	case _text_transform_:
	case _white_space_:
	case _word_break_:
	case _line_break_:
	case _hyphens_:
	case _overflow_wrap_:

	case _font_variant_:
	case _font_kerning_:
	case _text_decoration_style_:
	case _text_decoration_skip_ink_:

	case _list_style_type_:
	case _list_style_position_:

	case _border_top_style_:
	case _border_bottom_style_:
	case _border_left_style_:
	case _border_right_style_:
	case _border_collapse_:
	case _column_rule_style_:

	case _flex_direction_:
	case _flex_wrap_:
	case _justify_content_:
	case _align_content_:

	case _caption_side_:
	case _table_layout_:

		if (int index = value_index(ident, m_valid_values[name]); index >= 0)
			add_parsed_property(name, property_value(index, important));
		break;

	//  =============================  LENGTH  =============================

	// auto | <integer>  https://developer.mozilla.org/en-US/docs/Web/CSS/z-index#formal_syntax
	case _z_index_:
		return add_length_property(name, val, "auto", f_integer, important);
	case _column_count_:
		if (ident == "auto") add_parsed_property(name, property_value(0, important));
		else if (val.type == NUMBER && val.n.number_type == css_number_integer && val.n.number >= 1)
			add_parsed_property(name, property_value(val.n.number >= 64 ? 64 : (int) val.n.number, important));
		break;
	case _column_width_:
		return add_length_property(name, val, "auto", f_length | f_positive, important);
	case _column_gap_:
		return add_length_property(name, val, "normal", f_length_percentage | f_positive, important);

	// <length-percentage>  https://developer.mozilla.org/en-US/docs/Web/CSS/text-indent#formal_syntax
	case _text_indent_:
		return add_length_property(name, val, "", f_length_percentage, important);
	case _vertical_align_:
		return add_length_property(name, val, vertical_align_strings, f_length_percentage, important);
	case _letter_spacing_:
	case _word_spacing_:
		return add_length_property(name, val, "normal", f_length, important);

	// <length-percentage [0,∞]>  https://developer.mozilla.org/en-US/docs/Web/CSS/padding-left
	case _padding_left_:
	case _padding_right_:
	case _padding_top_:
	case _padding_bottom_:
		return add_length_property(name, val, "", f_length_percentage|f_positive, important);

	// auto | <length-percentage>  https://developer.mozilla.org/en-US/docs/Web/CSS/left
	case _left_:
	case _right_:
	case _top_:
	case _bottom_:
	case _margin_left_:
	case _margin_right_:
	case _margin_top_:
	case _margin_bottom_:
		return add_length_property(name, val, "auto", f_length_percentage, important);

	// auto | min-content | max-content | fit-content | <length-percentage [0,∞]>   https://developer.mozilla.org/en-US/docs/Web/CSS/width#formal_syntax
	case _width_:
	case _height_:
	case _min_width_:
	case _min_height_:
		return add_length_property(name, val, "auto", f_length_percentage|f_positive, important);

	// none | min-content | max-content | fit-content | <length-percentage [0,∞]>   https://developer.mozilla.org/en-US/docs/Web/CSS/max-width#formal_syntax
	case _max_width_:
	case _max_height_:
		return add_length_property(name, val, "none", f_length_percentage|f_positive, important);

	//  normal | <number [0,∞]> | <length-percentage [0,∞]>   https://developer.mozilla.org/en-US/docs/Web/CSS/line-height#formal_syntax
	case _line_height_:
		return add_length_property(name, val, "normal", f_number|f_length_percentage|f_positive, important);

	// font-size = <absolute-size> | <relative-size> | <length-percentage [0,∞]>   https://developer.mozilla.org/en-US/docs/Web/CSS/font-size#formal_syntax
	case _font_size_:
		return add_length_property(name, val, font_size_strings, f_length_percentage|f_positive, important);

	case _margin_:
		if (int n = parse_1234_lengths(value, len, f_length_percentage, "auto"))
			add_four_properties(_margin_top_, len, n, important);
		break;

	case _padding_:
		if (int n = parse_1234_lengths(value, len, f_length_percentage | f_positive))
			add_four_properties(_padding_top_, len, n, important);
		break;

	//  =============================  COLOR  =============================

	case _color_:
		if (ident == "currentcolor") return inherit_property(name, important);
		// fallthrough
	case _background_color_:
	case _border_top_color_:
	case _border_bottom_color_:
	case _border_left_color_:
	case _border_right_color_:
	case _outline_color_:
	case _column_rule_color_:
		if (parse_color(val, *clr, container))
			add_parsed_property(name, property_value(*clr, important));
		break;

	//  =============================  BACKGROUND  =============================

	case _background_:
		parse_background(value, baseurl, important, container);
		break;

	case _background_image_:
		parse_background_image(value, baseurl, important, container);
		break;

	case _background_position_:
		parse_background_position(value, important);
		break;

	case _background_size_:
		parse_background_size(value, important);
		break;

	case _background_repeat_:
	case _background_attachment_:
	case _background_origin_:
	case _background_clip_:
		parse_keyword_comma_list(name, value, important);
		break;

	//  =============================  BORDER  =============================

	case _border_:
		parse_border(value, important, container);
		break;

	case _border_left_:
	case _border_right_:
	case _border_top_:
	case _border_bottom_:
		parse_border_side(name, value, important, container);
		break;

	case _border_width_:
		if (int n = parse_1234_values(value, len, parse_border_width))
			add_four_properties(_border_top_width_, len, n, important);
		break;
	case _border_style_:
		if (int n = parse_1234_values(value, idx, parse_keyword, (string)border_style_strings, 0))
			add_four_properties(_border_top_style_, idx, n, important);
		break;
	case _border_color_:
		if (int n = parse_1234_values(value, clr, parse_color, container))
			add_four_properties(_border_top_color_, clr, n, important);
		break;

	case _border_top_width_:
	case _border_bottom_width_:
	case _border_left_width_:
	case _border_right_width_:
	case _outline_width_:
	case _column_rule_width_:
		if (parse_border_width(val, *len))
			add_parsed_property(name, property_value(*len, important));
		break;

	// border-bottom-left-radius = <length-percentage [0,∞]>{1,2}  https://developer.mozilla.org/en-US/docs/Web/CSS/border-bottom-left-radius
	case _border_bottom_left_radius_:
	case _border_bottom_right_radius_:
	case _border_top_right_radius_:
	case _border_top_left_radius_:
		if (parse_two_lengths(value, len, f_length_percentage | f_positive))
		{
			add_parsed_property(_id(_s(name) + "-x"), property_value(len[0], important));
			add_parsed_property(_id(_s(name) + "-y"), property_value(len[1], important));
		}
		break;

	case _border_radius_x_:
	case _border_radius_y_:
	{
		string_id top_left = name == _border_radius_x_ ?
			_border_top_left_radius_x_ :
			_border_top_left_radius_y_;

		if (int n = parse_1234_lengths(value, len, f_length_percentage | f_positive))
			add_four_properties(top_left, len, n, important);
		break;
	}

	case _border_radius_:
		parse_border_radius(value, important);
		break;

	case _border_image_:
		parse_border_image(value, baseurl, important);
		break;

	case _border_image_source_:
		if (ident == "none") {
			add_parsed_property(name, property_value(string(), important));
			add_parsed_property(_border_image_source_baseurl_, property_value(baseurl, important));
		} else if (string url; parse_url(val, url)) {
			add_parsed_property(name, property_value(url, important));
			add_parsed_property(_border_image_source_baseurl_, property_value(baseurl, important));
		}
		break;

	case _border_image_slice_:
		parse_border_image_slice(value, important);
		break;

	case _border_image_width_:
		parse_border_image_width(value, important);
		break;

	case _border_image_outset_:
		parse_border_image_outset(value, important);
		break;

	case _border_image_repeat_:
		parse_border_image_repeat(value, important);
		break;

	case _column_rule_:
	{
		css_length width; border_style pattern; web_color color;
		if (parse_border_helper(value, container, width, pattern, color)) {
			add_parsed_property(_column_rule_width_, property_value(width, important));
			add_parsed_property(_column_rule_style_, property_value((int) pattern, important));
			add_parsed_property(_column_rule_color_, property_value(color, important));
		}
		break;
	}

	// border-spacing = <length>{1,2}  https://developer.mozilla.org/en-US/docs/Web/CSS/border-spacing
	// Lengths may not be negative.  https://drafts.csswg.org/css2/#separated-borders
	case _border_spacing_:
		if (parse_two_lengths(value, len, f_length | f_positive))
		{
			add_parsed_property(__litehtml_border_spacing_x_, property_value(len[0], important));
			add_parsed_property(__litehtml_border_spacing_y_, property_value(len[1], important));
		}
		break;

	//  =============================  LIST  =============================

	case _list_style_image_:
		if (string url; parse_list_style_image(val, url))
		{
			add_parsed_property(_list_style_image_,			property_value(url,     important));
			add_parsed_property(_list_style_image_baseurl_, property_value(baseurl, important));
		}
		break;

	case _list_style_:
		parse_list_style(value, baseurl, important);
		break;

	//  =============================  FONT  =============================

	case _font_:
		parse_font(value, important);
		break;

	case _font_family_:
		if (parse_font_family(value, str))
			add_parsed_property(name, property_value(str, important));
		break;

	case _font_weight_:
		if (parse_font_weight(val, *len))
			add_parsed_property(name, property_value(*len, important));
		break;

	case _font_variant_ligatures_:
		if (parse_font_variant_ligatures_value(value, str))
			add_parsed_property(name, property_value(str, important));
		break;

	case _font_variant_numeric_:
		if (parse_font_variant_numeric_value(value, str))
			add_parsed_property(name, property_value(str, important));
		break;

	case _font_feature_settings_:
		if (parse_font_feature_settings_value(value, str))
			add_parsed_property(name, property_value(str, important));
		break;

	case _text_decoration_:
		parse_text_decoration(value, important, container);
		break;

	case _text_decoration_thickness_:
		add_length_property(name, val, style_text_decoration_thickness_strings, f_length_percentage|f_positive, important);
		break;

	case _text_decoration_color_:
		parse_text_decoration_color(val, important, container);
		break;

	case _text_decoration_line_:
		parse_text_decoration_line(value, important);
		break;

	case _text_underline_position_:
		parse_text_underline_position(value, important);
		break;

	case _text_underline_offset_:
		add_length_property(name, val, "auto", f_length_percentage, important);
		break;

	case _text_emphasis_:
		parse_text_emphasis(value, important, container);
		break;

	case _text_emphasis_style_:
		if (parse_text_emphasis_style_value(value, str))
			add_parsed_property(name, property_value(str, important));
		break;

	case _text_emphasis_color_:
		parse_text_emphasis_color(val, important, container);
		break;

	case _text_emphasis_position_:
		parse_text_emphasis_position(value, important);
		break;

	//  =============================  FLEX  =============================

	case _flex_:
		parse_flex(value, important);
		break;

	case _flex_grow_:   // <number [0,∞]>
	case _flex_shrink_:
		if (val.type == NUMBER && val.n.number >= 0)
			add_parsed_property(name, property_value(val.n.number, important));
		break;

	case _opacity_:
		if (ident == "initial" || ident == "unset")
			add_parsed_property(name, property_value(1.f, important));
		else if (val.type == NUMBER && std::isfinite(val.n.number))
			add_parsed_property(name, property_value((float) val.n.number, important));
		else if (val.type == PERCENTAGE && std::isfinite(val.n.number))
			add_parsed_property(name, property_value((float) val.n.number / 100.f, important));
		break;

	case _flex_basis_:
		add_length_property(name, val, flex_basis_strings, f_length_percentage|f_positive, important);
		break;

	case _flex_flow_:
		parse_flex_flow(value, important);
		break;

	case _align_items_:
	case _align_self_:
		parse_align_self(name, value, important);
		break;

	case _order_: // <integer>
		if (val.type == NUMBER && val.n.number_type == css_number_integer)
			add_parsed_property(name, property_value((int)val.n.number, important));
		break;

	//  =============================  COUNTER, CONTENT  =============================

	case _counter_increment_:
	case _counter_reset_:
	{
		// TODO: parse it properly here
		string_vector strings;
		for (const auto& tok : value) strings.push_back(tok.get_repr(true));
		add_parsed_property(name, property_value(strings, important));
		break;
	}

	case _content_:
		if (valid_content(value)) add_parsed_property(name, property_value(value, important));
		break;

	case _quotes_: // auto | none | [<string> <string>]+
	{
		string_vector marks;  // empty: auto, one: none
		if (ident == "none") marks.push_back(ident);
		else if (ident != "auto" && ident != "initial")
		{
			for (const auto& tok : value)
			{
				if (tok.type != STRING) return;
				marks.push_back(tok.str);
			}
			if (marks.empty() || marks.size() % 2) return;
		}
		add_parsed_property(name, property_value(marks, important));
		break;
	}

	//  ==================================  OTHER  ==================================

	case _cursor_:
		str = get_repr(value, 0, -1, true);
		add_parsed_property(name, property_value(str, important));
		break;

	//  =============================  CUSTOM PROPERTY  =============================

	// https://drafts.csswg.org/css-variables-2/#defining-variables
	default:
		if (_s(name).substr(0, 2) == "--" && _s(name).size() >= 3 &&
			(value.empty() || is_declaration_value(value)))
			add_parsed_property(name, property_value(value, important));
		else if (container && _s(name).rfind("-litehtml-", 0) != 0)
			container->report_layout_warning("Unsupported CSS property: " + raw_name);
	}
}

void style::add_property(string_id name, const string& value, const string& baseurl, bool important, document_container* container)
{
	auto tokens = normalize(value, f_componentize | f_remove_whitespace);
	add_property(name, tokens, baseurl, important, container);
}

// This should be the same as parse_bg_image, but list-style-image is currently a string (not an image).
bool style::parse_list_style_image(const css_token& tok, string& url)
{
	if (tok.ident() == "none")
	{
		url = "";
		return true;
	}

	return parse_url(tok, url);
}

// https://drafts.csswg.org/css-lists/#list-style-property
// <'list-style-position'> || <'list-style-image'> || <'list-style-type'>
void style::parse_list_style(const css_token_vector& tokens, string baseurl, bool important)
{
	// initial values:  https://developer.mozilla.org/en-US/docs/Web/CSS/list-style#formal_definition
	int type     = list_style_type_disc;
	int position = list_style_position_outside;
	string image = ""; // none

	bool type_found = false;
	bool position_found = false;
	bool image_found = false;
	int none_count = 0;

	for (const auto& token : tokens)
	{
		// "...none is a valid value for both list-style-image and list-style-type. To resolve this ambiguity,
		// a value of none ... must be applied to whichever of the two properties aren’t otherwise set by the shorthand."
		if (token.ident() == "none") {
			none_count++;
			continue;
		}
		if (!type_found && parse_keyword(token, type, list_style_type_strings))
			type_found = true;
		else if (!position_found && parse_keyword(token, position, list_style_position_strings))
			position_found = true;
		else if (!image_found && parse_list_style_image(token, image))
			image_found = true;
		else
			return; // syntax error
	}

	switch (none_count)
	{
	case 0:
		break;
	case 1:
		if (type_found && image_found) return;
		if (!type_found) type = list_style_type_none;
		break;
	case 2:
		if (type_found || image_found) return;
		type = list_style_type_none;
		break;
	default:
		return; // syntax error
	}

	add_parsed_property(_list_style_type_,			property_value(type,	 important));
	add_parsed_property(_list_style_position_,		property_value(position, important));
	add_parsed_property(_list_style_image_,			property_value(image,	 important));
	add_parsed_property(_list_style_image_baseurl_,	property_value(baseurl,	 important));
}

// https://developer.mozilla.org/en-US/docs/Web/CSS/border-radius
// border-radius = <length-percentage [0,∞]>{1,4} [ / <length-percentage [0,∞]>{1,4} ]?
void style::parse_border_radius(const css_token_vector& tokens, bool important)
{
	int i;
	for (i = 0; i < (int)tokens.size() && tokens[i].ch != '/'; i++) {}

	if (i == (int)tokens.size()) // no '/'
	{
		css_length len[4];
		if (int n = parse_1234_lengths(tokens, len, f_length_percentage | f_positive))
		{
			add_four_properties(_border_top_left_radius_x_, len, n, important);
			add_four_properties(_border_top_left_radius_y_, len, n, important);
		}
	}
	else
	{
		auto raduis_x = slice(tokens, 0, i);
		auto raduis_y = slice(tokens, i + 1);

		css_length rx[4], ry[4];
		int n = parse_1234_lengths(raduis_x, rx, f_length_percentage | f_positive);
		int m = parse_1234_lengths(raduis_y, ry, f_length_percentage | f_positive);

		if (n && m)
		{
			add_four_properties(_border_top_left_radius_x_, rx, n, important);
			add_four_properties(_border_top_left_radius_y_, ry, m, important);
		}
	}
}

bool parse_border_width(const css_token& token, css_length& w)
{
	css_length width;
	if (!width.from_token(token, f_length | f_positive, border_width_strings))
		return false;

	if (width.is_predefined())
		width.set_value(border_width_values[width.predef()], css_units_px);

	w = width;
	return true;
}

// https://drafts.csswg.org/css-backgrounds/#propdef-border
// <line-width> || <line-style> || <color>
// <line-width> = <length [0,∞]> | thin | medium | thick
// <line-style> = none | hidden | dotted | dashed | solid | double | groove | ridge | inset | outset
bool parse_border_helper(const css_token_vector& tokens, document_container* container,
	css_length& width, border_style& style, web_color& color)
{
	// initial values:  https://developer.mozilla.org/en-US/docs/Web/CSS/border#formal_definition
	css_length   _width = border_width_medium_value;
	border_style _style = border_style_none;
	web_color    _color = web_color::current_color;

	bool width_found = false;
	bool style_found = false;
	bool color_found = false;

	for (const auto& token : tokens)
	{
		if (!width_found && parse_border_width(token, _width))
			width_found = true;
		else if (!style_found && parse_keyword(token, _style, border_style_strings))
			style_found = true;
		else if (!color_found && parse_color(token, _color, container))
			color_found = true;
		else
			return false;
	}

	width = _width;
	style = _style;
	color = _color;
	return true;
}

void style::parse_border(const css_token_vector& tokens, bool important, document_container* container)
{
	css_length width;
	border_style style;
	web_color color;

	if (!parse_border_helper(tokens, container, width, style, color))
		return;

	for (auto name : {_border_left_width_, _border_right_width_, _border_top_width_, _border_bottom_width_})
		add_parsed_property(name, property_value(width, important));

	for (auto name : {_border_left_style_, _border_right_style_, _border_top_style_, _border_bottom_style_})
		add_parsed_property(name, property_value(style, important));

	for (auto name : {_border_left_color_, _border_right_color_, _border_top_color_, _border_bottom_color_})
		add_parsed_property(name, property_value(color, important));

	// Per CSS Backgrounds and Borders, the border shorthand also resets every
	// border-image longhand even though border-image is not syntactically part
	// of that shorthand.
	add_parsed_property(_border_image_source_, property_value(string(), important));
	add_parsed_property(_border_image_source_baseurl_, property_value(string(), important));
	add_parsed_property(_border_image_slice_, property_value(
		length_vector(4, css_length(100, css_units_percentage)), important));
	add_parsed_property(_border_image_width_, property_value(
		length_vector(4, css_length(1, css_units_none)), important));
	add_parsed_property(_border_image_outset_, property_value(
		length_vector(4, css_length(0, css_units_none)), important));
	add_parsed_property(_border_image_repeat_, property_value(
		int_vector{border_image_stretch, border_image_stretch}, important));
	add_parsed_property(__litehtml_border_image_fill_, property_value(0, important));
}

static bool parse_border_image_repeat_keyword(const css_token& token, int& value)
{
	const auto ident = token.ident();
	if (ident == "stretch") value = border_image_stretch;
	else if (ident == "repeat") value = border_image_repeat_tile;
	else if (ident == "round") value = border_image_round;
	else if (ident == "space") value = border_image_space;
	else return false;
	return true;
}

void style::parse_border_image_slice(const css_token_vector& tokens, bool important)
{
	css_length parsed[4];
	int count = 0;
	bool fill = false;
	for (const auto& token : tokens)
	{
		if (token.ident() == "fill" && !fill) { fill = true; continue; }
		if (count == 4 || !parsed[count].from_token(token, f_number | f_percentage | f_positive)) return;
		count++;
	}
	if (!count) return;
	length_vector slices(4);
	slices[0] = parsed[0];
	slices[1] = parsed[count > 1];
	slices[2] = parsed[count / 3 * 2];
	slices[3] = parsed[count / 2 + count / 4];
	add_parsed_property(_border_image_slice_, property_value(slices, important));
	add_parsed_property(__litehtml_border_image_fill_, property_value(int(fill), important));
}

static bool parse_border_image_1234(const css_token_vector& tokens, int options,
	const char* keywords, length_vector& values)
{
	if (tokens.empty() || tokens.size() > 4) return false;
	css_length parsed[4];
	int count = 0;
	for (const auto& token : tokens) {
		if (!parsed[count].from_token(token, options, keywords)) return false;
		++count;
	}
	values.resize(4);
	values[0] = parsed[0];
	values[1] = parsed[count > 1];
	values[2] = parsed[count / 3 * 2];
	values[3] = parsed[count / 2 + count / 4];
	return true;
}

void style::parse_border_image_width(const css_token_vector& tokens, bool important)
{
	length_vector widths;
	if (parse_border_image_1234(tokens,
		f_length_percentage | f_number | f_positive, "auto", widths))
		add_parsed_property(_border_image_width_, property_value(widths, important));
}

void style::parse_border_image_outset(const css_token_vector& tokens, bool important)
{
	length_vector outsets;
	if (parse_border_image_1234(tokens, f_length | f_number | f_positive, "", outsets))
		add_parsed_property(_border_image_outset_, property_value(outsets, important));
}

void style::parse_border_image_repeat(const css_token_vector& tokens, bool important)
{
	if (tokens.empty() || tokens.size() > 2) return;
	int x, y;
	if (!parse_border_image_repeat_keyword(tokens[0], x)) return;
	if (tokens.size() == 2) {
		if (!parse_border_image_repeat_keyword(tokens[1], y)) return;
	} else y = x;
	add_parsed_property(_border_image_repeat_, property_value(int_vector{x, y}, important));
}

// border-image = <source> || <slice> [ / <width> | / <width>? / <outset> ]? || <repeat>
void style::parse_border_image(const css_token_vector& tokens, const string& baseurl, bool important)
{
	string source;
	css_token_vector structural, slices, widths, outsets, repeats;
	// Repeat keywords may legally occur on either side of the slash group. Pull
	// them out first so the remaining token sequence has unambiguous sections.
	for (const auto& token : tokens) {
		int repeat;
		if (parse_border_image_repeat_keyword(token, repeat)) {
			if (repeats.size() == 2) return;
			repeats.push_back(token);
		} else structural.push_back(token);
	}
	int section = 0;
	for (const auto& token : structural) {
		if (token.ch == '/') {
			if (++section > 2) return;
			continue;
		}
		if (section == 0) slices.push_back(token);
		else if (section == 1) widths.push_back(token);
		else outsets.push_back(token);
	}
	if ((section == 1 && widths.empty()) || (section == 2 && outsets.empty())) return;

	css_token_vector slice_values;
	bool fill = false;
	bool source_seen = false;
	for (const auto& token : slices)
	{
		string url;
		if (!source_seen && parse_url(token, url)) { source = url; source_seen = true; continue; }
		if (!source_seen && token.ident() == "none") { source_seen = true; continue; }
		if (token.ident() == "fill" && !fill) { fill = true; slice_values.push_back(token); continue; }
		if (token.type == NUMBER || token.type == PERCENTAGE) { slice_values.push_back(token); continue; }
		return;
	}
	const auto numeric_slice_count = std::count_if(slice_values.begin(), slice_values.end(),
		[](const css_token& token) { return token.type == NUMBER || token.type == PERCENTAGE; });
	// A slash group is only legal after an explicit slice. `fill` is a modifier
	// of that slice, never a slice value by itself.
	if ((section > 0 || fill) && numeric_slice_count == 0) return;
	if (slice_values.empty()) slice_values.push_back(css_token(PERCENTAGE, 100));
	if (slice_values.size() > 5) return;
	length_vector parsed_widths, parsed_outsets;
	if (!widths.empty() && !parse_border_image_1234(widths,
		f_length_percentage | f_number | f_positive, "auto", parsed_widths)) return;
	if (!outsets.empty() && !parse_border_image_1234(outsets,
		f_length | f_number | f_positive, "", parsed_outsets)) return;

	parse_border_image_slice(slice_values, important);
	add_parsed_property(_border_image_width_, property_value(widths.empty() ?
		length_vector(4, css_length(1, css_units_none)) : parsed_widths, important));
	add_parsed_property(_border_image_outset_, property_value(outsets.empty() ?
		length_vector(4, css_length(0, css_units_none)) : parsed_outsets, important));
	if (!repeats.empty()) parse_border_image_repeat(repeats, important);
	else add_parsed_property(_border_image_repeat_, property_value(int_vector{border_image_stretch, border_image_stretch}, important));
	add_parsed_property(_border_image_source_, property_value(source, important));
	add_parsed_property(_border_image_source_baseurl_, property_value(baseurl, important));
}

// https://drafts.csswg.org/css-backgrounds/#border-shorthands
// border-top, border-right, border-bottom, border-left
void style::parse_border_side(string_id name, const css_token_vector& tokens, bool important, document_container* container)
{
	css_length width;
	border_style style;
	web_color color;

	if (!parse_border_helper(tokens, container, width, style, color))
		return;

	add_parsed_property(_id(_s(name) + "-width"), property_value(width, important));
	add_parsed_property(_id(_s(name) + "-style"), property_value(style, important));
	add_parsed_property(_id(_s(name) + "-color"), property_value(color, important));
}

bool parse_length(const css_token& tok, css_length& length, int options, string keywords)
{
	return length.from_token(tok, options, keywords);
}

// parses 1 or 2 lengths, but always returns 2 lengths
bool parse_two_lengths(const css_token_vector& tokens, css_length len[2], int options)
{
	auto n = tokens.size();
	if (n != 1 && n != 2) return false;

	css_length a, b;
	if (!a.from_token(tokens[0], options)) return false;
	if (n == 1) b = a;

	if (n == 2 && !b.from_token(tokens[1], options)) return false;

	len[0] = a;
	len[1] = b;
	return true;
}

// parses 1,2,3 or 4 tokens, returns number of tokens parsed or 0 if error
template<class T, class... Args>
int parse_1234_values(const css_token_vector& tokens, T result[4], bool (*parse)(const css_token&, T&, Args...), Args... args)
{
	if (tokens.size() > 4)
		return 0;

	for (size_t i = 0; i < tokens.size(); i++)
	{
		if (!parse(tokens[i], result[i], args...))
			return 0;
	}
	return (int)tokens.size();
}

int parse_1234_lengths(const css_token_vector& tokens, css_length len[4], int options, string keywords)
{
	return parse_1234_values(tokens, len, parse_length, options, keywords);
}

// This function implements the logic of the kind "if two values are specified, the first one applies to
// top and bottom, the second one to left and right". Works in conjunction with parse_1234_values.
template<class T>
void style::add_four_properties(string_id top_name, T val[4], int n, bool important)
{
	// These always go in trbl order, see comment for "CSS property names" in string_id.
	string_id top    = top_name; // top-left for corners
	string_id right  = string_id(top_name + 1);
	string_id bottom = string_id(top_name + 2);
	string_id left   = string_id(top_name + 3);

	// n      4 3 2 1
	// top    0 0 0 0  0
	// right  1 1 1 0  n>1
	// bottom 2 2 0 0  n/3*2
	// left   3 1 1 0  n/2+n/4

	add_parsed_property(top,    property_value(val[0], important));
	add_parsed_property(right,  property_value(val[n>1], important));
	add_parsed_property(bottom, property_value(val[n/3*2], important));
	add_parsed_property(left,   property_value(val[n/2+n/4], important));
}

void style::parse_background(const css_token_vector& tokens, const string& baseurl, bool important, document_container* container)
{
	auto layers = parse_comma_separated_list(tokens);
	if (layers.empty()) return;

	web_color color;
	std::vector<image> images;
	length_vector x_positions, y_positions;
	size_vector sizes;
	int_vector repeats, attachments, origins, clips;

	for (size_t i = 0; i < layers.size(); i++)
	{
		background bg;
		if (!parse_bg_layer(layers[i], container, bg, i == layers.size() - 1))
			return;

		color = bg.m_color;
		images.push_back(bg.m_image[0]);
		x_positions.push_back(bg.m_position_x[0]);
		y_positions.push_back(bg.m_position_y[0]);
		sizes.push_back(bg.m_size[0]);
		repeats.push_back(bg.m_repeat[0]);
		attachments.push_back(bg.m_attachment[0]);
		origins.push_back(bg.m_origin[0]);
		clips.push_back(bg.m_clip[0]);
	}

	add_parsed_property(_background_color_,			property_value(color,		important));
	add_parsed_property(_background_image_,			property_value(images,		important));
	add_parsed_property(_background_image_baseurl_, property_value(baseurl,		important));
	add_parsed_property(_background_position_x_,	property_value(x_positions, important));
	add_parsed_property(_background_position_y_,	property_value(y_positions, important));
	add_parsed_property(_background_size_,			property_value(sizes,		important));
	add_parsed_property(_background_repeat_,		property_value(repeats,		important));
	add_parsed_property(_background_attachment_,	property_value(attachments, important));
	add_parsed_property(_background_origin_,		property_value(origins,		important));
	add_parsed_property(_background_clip_,			property_value(clips,		important));
}

// https://drafts.csswg.org/css-backgrounds/#typedef-bg-layer
// <bg-layer> = <bg-image> || <bg-position> [ / <bg-size> ]? || <repeat-style> || <attachment> || <visual-box> || <visual-box>
// <final-bg-layer> =  <bg-layer> || <'background-color'>
bool style::parse_bg_layer(const css_token_vector& tokens, document_container* container, background& bg, bool final_layer)
{
	bg.m_color = web_color::transparent;
	bg.m_image = {{}};
	bg.m_position_x = { css_length(0, css_units_percentage) };
	bg.m_position_y = { css_length(0, css_units_percentage) };
	bg.m_size = { css_size(css_length::predef_value(background_size_auto), css_length::predef_value(background_size_auto)) };
	bg.m_repeat = { background_repeat_repeat };
	bg.m_attachment = { background_attachment_scroll };
	bg.m_origin = { background_box_padding };
	bg.m_clip = { background_box_border };

	bool color_found = false;
	bool image_found = false;
	bool position_found = false;
	bool repeat_found = false;
	bool attachment_found = false;
	bool origin_found = false;
	bool clip_found = false;

	for (int i = 0; i < (int)tokens.size(); i++)
	{
		if (!color_found && final_layer && parse_color(tokens[i], bg.m_color, container))
			color_found = true;
		else if (!image_found && parse_bg_image(tokens[i], bg.m_image[0], container))
			image_found = true;
		else if (!position_found && parse_bg_position_size(tokens, i, bg.m_position_x[0], bg.m_position_y[0], bg.m_size[0]))
			position_found = true, i--;
		// Note: double keyword <repeat-style> values are not supported yet.
		else if (!repeat_found && parse_keyword(tokens[i], bg.m_repeat[0], background_repeat_strings))
			repeat_found = true;
		else if (!attachment_found && parse_keyword(tokens[i], bg.m_attachment[0], background_attachment_strings))
			attachment_found = true;
		// If one <visual-box> value is present then it sets both background-origin and background-clip to that value.
		// If two values are present, then the first sets background-origin and the second background-clip.
		else if (!origin_found && parse_keyword(tokens[i], bg.m_origin[0], background_box_strings))
			origin_found = true, bg.m_clip[0] = bg.m_origin[0];
		else if (!clip_found && parse_keyword(tokens[i], bg.m_clip[0], background_box_strings))
			clip_found = true;
		else
			return false;
	}
	return true;
}

// <bg-position> [ / <bg-size> ]?
bool parse_bg_position_size(const css_token_vector& tokens, int& index, css_length& x, css_length& y, css_size& size)
{
	if (!parse_bg_position(tokens, index, x, y, true))
		return false;

	if (at(tokens, index).ch != '/')
		return true; // no [ / <bg-size> ]

	if (!parse_bg_size(tokens, ++index, size))
	{
		index--; // restore index to point to '/'
		return false; // has '/', but <bg-size> failed to parse
	}

	return true; // both <bg-position> and <bg-size> parsed successfully
}

// https://drafts.csswg.org/css-backgrounds/#typedef-bg-size
// <bg-size> = [ <length-percentage [0,∞]> | auto ]{1,2} | cover | contain
bool parse_bg_size(const css_token_vector& tokens, int& index, css_size& size)
{
	css_length a, b;

	if (!a.from_token(at(tokens, index), f_length_percentage | f_positive, background_size_strings))
		return false;

	// cover | contain
	if (a.is_predefined() && a.predef() != background_size_auto)
	{
		size.width = size.height = a;
		index++;
		return true;
	}

	if (b.from_token(at(tokens, index + 1), f_length_percentage | f_positive, "auto"))
		index += 2;
	else
	{
		b.predef(background_size_auto); // If only one value is given the second is assumed to be auto.
		index++;
	}

	size.width = a;
	size.height = b;
	return true;
}

bool is_one_of_predef(const css_length& x, int idx1, int idx2)
{
	return x.is_predefined() && is_one_of(x.predef(), idx1, idx2);
}

// https://drafts.csswg.org/css-backgrounds/#typedef-bg-position
// https://www.w3.org/TR/css-values-4/#position
// <bg-position> = [ left | center | right | top | bottom | <length-percentage> ] |
//   [ left | center | right | <length-percentage> ]  [ top | center | bottom | <length-percentage> ]
// Side-relative values (like bottom 10%) are not supported, so only 1 or 2 values are parsed (not 3 or 4).
bool parse_bg_position(const css_token_vector& tokens, int& index, css_length& x, css_length& y, bool convert_keywords_to_percents)
{
	enum {
		left   = background_position_left,
		right  = background_position_right,
		top    = background_position_top,
		bottom = background_position_bottom,
		center = background_position_center
	};

	css_length a, b;

	if (!a.from_token(at(tokens, index), f_length_percentage, background_position_strings))
		return false;

	if (!b.from_token(at(tokens, index + 1), f_length_percentage, background_position_strings))
	{
		// If only one value is specified, the second value is assumed to be center.
		b.predef(center);

		// fix wrong order
		if (is_one_of_predef(a, top, bottom))
			swap(a, b);

		index++;
	}
	else // two values
	{
		// try to fix wrong order
		// A pair of keywords can be reordered, while a combination of keyword and length or percentage cannot.
		if ((is_one_of_predef(a, top, bottom) && b.is_predefined()) ||
			(a.is_predefined() && is_one_of_predef(b, left, right)))
			swap(a, b);

		// check for wrong order
		if (is_one_of_predef(a, top, bottom) || is_one_of_predef(b, left, right))
			return false;

		index += 2;
	}

	if (convert_keywords_to_percents)
	{
		if (a.is_predefined())
			a.set_value(background_position_percentages[a.predef()], css_units_percentage);
		if (b.is_predefined())
			b.set_value(background_position_percentages[b.predef()], css_units_percentage);
	}

	x = a;
	y = b;
	return true;
}

void style::parse_background_image(const css_token_vector& tokens, const string& baseurl, bool important, document_container* container)
{
	auto layers = parse_comma_separated_list(tokens);
	if (layers.empty()) return;

	std::vector<image> images;

	for (const auto& layer : layers)
	{
		image image;
		if (layer.size() != 1)
			return;
		if (!parse_bg_image(layer[0], image, container))
			return;
		images.push_back(image);
	}

	add_parsed_property(_background_image_,			property_value(images, important));
	add_parsed_property(_background_image_baseurl_, property_value(baseurl, important));
}

// <bg-image> = <image> | none
// <image> = <url> | <gradient>
bool parse_bg_image(const css_token& tok, image& bg_image, document_container* container)
{
	if (tok.ident() == "none")
	{
		bg_image.type = image::type_none;
		return true;
	}

	string url;
	if (parse_url(tok, url))
	{
		bg_image.type = image::type_url;
		bg_image.url = url;
		return true;
	}

	if (parse_gradient(tok, bg_image.m_gradient, container))
	{
		bg_image.type = image::type_gradient;
		return true;
	}

	return false;
}

// https://drafts.csswg.org/css-values-4/#urls
bool parse_url(const css_token& tok, string& url)
{
	if (tok.type == URL) // legacy syntax without quotes: url(x.com)
	{
		url = trim(tok.str);
		return true;
	}

	if (tok.type == CV_FUNCTION && is_one_of(lowcase(tok.name), "url", "src") &&
		// note: relying on whitespace having been removed from tok.value
		tok.value.size() == 1 && tok.value[0].type == STRING)
	{
		url = trim(tok.value[0].str);
		return true;
	}

	return false;
}

void style::parse_keyword_comma_list(string_id name, const css_token_vector& tokens, bool important)
{
	auto layers = parse_comma_separated_list(tokens);
	if (layers.empty()) return;

	int_vector vec;

	for (const auto& layer : layers)
	{
		int idx;
		if (layer.size() != 1) return;
		if (!parse_keyword(layer[0], idx, m_valid_values[name])) return;
		vec.push_back(idx);
	}

	add_parsed_property(name, property_value(vec, important));
}

void style::parse_background_position(const css_token_vector& tokens, bool important)
{
	auto layers = parse_comma_separated_list(tokens);
	if (layers.empty()) return;

	length_vector x_positions, y_positions;

	for (const auto& layer : layers)
	{
		css_length x, y;
		int index = 0;
		if (!parse_bg_position(layer, index, x, y, true) || index != (int)layer.size())
			return;

		x_positions.push_back(x);
		y_positions.push_back(y);
	}

	add_parsed_property(_background_position_x_, property_value(x_positions, important));
	add_parsed_property(_background_position_y_, property_value(y_positions, important));
}

void style::parse_background_size(const css_token_vector& tokens, bool important)
{
	auto layers = parse_comma_separated_list(tokens);
	if (layers.empty()) return;

	size_vector sizes;

	for (const auto& layer : layers)
	{
		css_size size;
		int index = 0;
		if (!parse_bg_size(layer, index, size) || index != (int)layer.size())
			return;

		sizes.push_back(size);
	}

	add_parsed_property(_background_size_, property_value(sizes, important));
}

bool parse_font_weight(const css_token& tok, css_length& weight)
{
	if (int idx = value_index(tok.ident(), font_weight_strings); idx >= 0)
	{
		weight.predef(idx);
		return true;
	}

	// https://drafts.csswg.org/css-fonts/#font-weight-absolute-values
	// Note: fractional values are allowed.
	if (tok.type == NUMBER && tok.n.number >= 1 && tok.n.number <= 1000)
	{
		weight.set_value(tok.n.number, css_units_none);
		return true;
	}

	return false;
}

// <font-style> || <font-variant-css2> || <font-weight>
// None of the allowed values intersect with <font-size>, it cannot consume <font-size>.
// Note: <font-weight> can be a number >=1, but <font-size> inside <font> is <length-percentage>,
// so it can be only 0 number. <font-size> as a standalone property does allow <number>s in quirks mode.
bool parse_font_style_variant_weight(const css_token_vector& tokens, int& index,
	font_style_value& style, int& variant, css_length& weight)
{
	bool style_found = false;
	bool variant_found = false;
	bool weight_found = false;
	bool res = false;

	int i = index, count = 0;
	while (i < (int)tokens.size() && count++ < 3)
	{
		const auto& tok = tokens[i++];
		// All three properties can have value "normal", and it changes nothing because initial
		// values of all three properties are "normal".
		if (tok.ident() == "normal")
		{
			index++;
			res = true;
		} else if (!style_found && tok.ident() == "oblique")
		{
			int next = i - 1;
			if (!parse_font_style_value(tokens, next, style)) return false;
			style_found = true;
			index = i = next;
			res = true;
		}
		else if (!style_found && tok.ident() == "italic")
		{
			style = {font_style_italic, 0};
			style_found = true;
			index++;
			res = true;
		}
		else if (!variant_found && parse_keyword(tok, variant, font_variant_strings))
		{
			variant_found = true;
			index++;
			res = true;
		}
		else if (!weight_found && parse_font_weight(tok, weight))
		{
			weight_found = true;
			index++;
			res = true;
		} else break;
	}
	return res;
}

// https://www.w3.org/TR/css-values-4/#custom-idents
bool is_custom_ident(const css_token& tok)
{
	if (tok.type != IDENT) return false;
	// Custom identifiers are case-sensitive, but they should not case-insensitively match any of
	// CSS-wide keywords or "default".
	return !is_one_of(lowcase(tok.name), "default", "initial", "inherit", "unset");
}

// https://drafts.csswg.org/css-fonts/#propdef-font-family
// font-family = [ <family-name> | <generic-family> ]#
// <family-name> = <string> | <custom-ident>+
// <generic-family> = generic( <custom-ident>+ ) | <string> | <custom-ident>+
bool parse_font_family(const css_token_vector& tokens, string& font_family)
{
	auto list = parse_comma_separated_list(tokens);
	if (list.empty()) return false;

	string result;
	for (const auto& name : list)
	{
		if (name.size() == 1 && name[0].type == STRING)
		{
			//result.push_back(name[0].str);
			// Retain CSS quoting/escapes: a family name can contain a comma.
			result += name[0].get_repr() + ',';
			continue;
		}

		// Otherwise: name must be a list of <custom-ident>s
		// Note: generic( <custom-ident>+ ) is not supported
		string str;
		for (const auto& tok : name)
		{
			if (!is_custom_ident(tok)) return false;
			str += tok.name + ' ';
		}
		//result.push_back(trim(str));
		result += trim(str) + ',';
	}
	result.resize(result.size() - 1); // remove last ','
	font_family = result;
	return true;
}

// https://developer.mozilla.org/en-US/docs/Web/CSS/font
// https://drafts.csswg.org/css-fonts/#font-prop
// font = <font-style-weight>? <font-size> [ / <line-height> ]? <font-family>
// font = <system-family-name*>
// <font-style-weight> = <font-style> || <font-variant-css2> || <font-weight> || <font-width-css3*>
// values marked * are not supported
void style::parse_font(css_token_vector tokens, bool important)
{
	// initial values
	font_style_value style;
	int variant = font_variant_normal;
	css_length weight      = css_length::predef_value(font_weight_normal);
	css_length size        = css_length::predef_value(font_size_medium);
	css_length line_height = css_length::predef_value(line_height_normal);
	string font_family; // this argument is mandatory, no need to set initial value

	if(tokens.size() == 1 && (tokens[0].type == STRING || tokens[0].type == IDENT) && value_in_list(tokens[0].str, font_system_family_name_strings))
	{
		font_family = tokens[0].str;
	} else
	{
		int index = 0;
		parse_font_style_variant_weight(tokens, index, style, variant, weight);

		// font-size = <absolute-size> | <relative-size> | <length-percentage [0,∞]> | math
		if (!size.from_token(at(tokens, index), f_length_percentage | f_positive, font_size_strings))
			return;
		index++;

		if (at(tokens, index).ch == '/')
		{
			index++;
			// https://drafts.csswg.org/css2/#propdef-line-height
			// line-height = normal | <number> | <length> | <percentage>
			if (!line_height.from_token(at(tokens, index), f_number | f_length_percentage, line_height_strings))
				return;
			index++;
		}

		remove(tokens, 0, index);
		if (!parse_font_family(tokens, font_family))
			return;
	}
	add_parsed_property(_font_style_,   property_value(style,       important));
	add_parsed_property(_font_variant_, property_value(variant,     important));
	// The font shorthand resets every font subproperty that it does not expose
	// in its grammar. Otherwise inherited OpenType controls would incorrectly
	// leak through an author declaration such as `font: 16px serif`.
	add_parsed_property(_font_variant_ligatures_, property_value(string("normal"), important));
	add_parsed_property(_font_variant_numeric_, property_value(string("normal"), important));
	add_parsed_property(_font_kerning_, property_value(int(font_kerning_auto), important));
	add_parsed_property(_font_feature_settings_, property_value(string("normal"), important));
	add_parsed_property(_font_weight_,  property_value(weight,      important));
	add_parsed_property(_font_size_,    property_value(size,        important));
	add_parsed_property(_line_height_,  property_value(line_height, important));
	add_parsed_property(_font_family_,  property_value(font_family, important));
}

void style::parse_text_decoration(const css_token_vector& tokens, bool important, document_container* container)
{
	css_length thickness = css_length::predef_value(text_decoration_thickness_auto);
	web_color decoration_color = web_color::current_color;
	int decoration_style = text_decoration_style_solid;
	int decoration_line = text_decoration_line_none;
	bool has_thickness = false, has_color = false, has_style = false, has_none = false;
	for(const auto& token : tokens)
	{
		web_color parsed_color;
		const bool current = token.type == IDENT && token.ident() == "currentcolor";
		if(!has_color && (parse_color(token, parsed_color, container) || current))
		{
			decoration_color = current ? web_color::current_color : parsed_color;
			has_color = true;
			continue;
		}
		css_length parsed_thickness;
		if(!has_thickness && parse_length(token, parsed_thickness,
			f_length_percentage|f_positive, style_text_decoration_thickness_strings))
		{
			thickness = parsed_thickness;
			has_thickness = true;
			continue;
		}
		if(token.type != IDENT) return;
		const int style_value = value_index(token.ident(), style_text_decoration_style_strings);
		if(style_value >= 0)
		{
			if(has_style) return;
			decoration_style = style_value;
			has_style = true;
			continue;
		}
		const int line_value = value_index(token.ident(), style_text_decoration_line_strings);
		if(line_value < 0) return;
		if(line_value == 0)
		{
			if(has_none || decoration_line != text_decoration_line_none) return;
			has_none = true;
		}
		else
		{
			if(has_none) return;
			const int bit = 1 << (line_value - 1);
			if(decoration_line & bit) return;
			decoration_line |= bit;
		}
	}
	add_parsed_property(_text_decoration_line_, property_value(decoration_line, important));
	add_parsed_property(_text_decoration_style_, property_value(decoration_style, important));
	add_parsed_property(_text_decoration_color_, property_value(decoration_color, important));
	add_parsed_property(_text_decoration_thickness_, property_value(thickness, important));
}

bool style::parse_text_decoration_color(const css_token& token, bool important, document_container* container)
{
	web_color _color;
	if(parse_color(token, _color, container))
	{
		add_parsed_property(_text_decoration_color_, property_value(_color, important));
		return true;
	}
	if(token.type == IDENT && value_in_list(token.ident(), "auto;currentcolor"))
	{
		add_parsed_property(_text_decoration_color_, property_value(web_color::current_color, important));
		return true;
	}
	return false;
}

bool style::parse_text_decoration_line(const css_token_vector& tokens, bool important)
{
	if(tokens.empty()) return false;
	int val = 0;
	bool none = false;
	for(const auto& token : tokens)
	{
		if(token.type != IDENT) return false;
		const int idx = value_index(token.ident(), style_text_decoration_line_strings);
		if(idx < 0) return false;
		if(idx == 0)
		{
			if(none || val != 0) return false;
			none = true;
			continue;
		}
		if(none) return false;
		const int bit = 1 << (idx - 1);
		if(val & bit) return false;
		val |= bit;
	}
	add_parsed_property(_text_decoration_line_, property_value(val, important));
	return true;
}

void style::parse_text_underline_position(const css_token_vector& tokens, bool important)
{
	if (tokens.size() == 1 && tokens.front().ident() == "auto")
	{
		add_parsed_property(_text_underline_position_,
			property_value(int(text_underline_position_auto), important));
		return;
	}
	if (tokens.size() == 1 && tokens.front().ident() == "from-font")
	{
		add_parsed_property(_text_underline_position_,
			property_value(int(text_underline_position_from_font), important));
		return;
	}
	int val = text_underline_position_auto;
	bool block_side = false, inline_side = false;
	for (const auto& token : tokens)
	{
		if (token.type != IDENT) return;
		const int idx = value_index(token.ident(), style_text_underline_position_strings);
		if (idx == 1)
		{
			if (block_side) return;
			block_side = true;
			val |= text_underline_position_under;
		}
		else if (idx == 2 || idx == 3)
		{
			if (inline_side) return;
			inline_side = true;
			val |= idx == 2 ? text_underline_position_left : text_underline_position_right;
		}
		else return;
	}
	if (!block_side && !inline_side) return;
	add_parsed_property(_text_underline_position_, property_value(val, important));
}

void style::parse_text_emphasis(const css_token_vector& tokens, bool important, document_container *container) {
	css_token_vector style_tokens;
	web_color emphasis_color = web_color::current_color;
	bool has_color = false;
	for (const auto& token : tokens)
	{
		web_color parsed;
		const bool current = token.type == IDENT && value_in_list(token.ident(), "auto;currentcolor");
		if (!has_color && (parse_color(token, parsed, container) || current))
		{
			emphasis_color = current ? web_color::current_color : parsed;
			has_color = true;
		}
		else style_tokens.push_back(token);
	}
	string emphasis_style;
	if (!style_tokens.empty() && !parse_text_emphasis_style_value(style_tokens, emphasis_style)) return;
	add_parsed_property(_text_emphasis_style_, property_value(
		style_tokens.empty() ? string("none") : emphasis_style, important));
	add_parsed_property(_text_emphasis_color_, property_value(emphasis_color, important));
}

bool style::parse_text_emphasis_color(const css_token &token, bool important, document_container *container)
{
	web_color _color;
	if(parse_color(token, _color, container))
	{
		add_parsed_property(_text_emphasis_color_, property_value(_color, important));
		return true;
	}
	if(token.type == IDENT && value_in_list(token.ident(), "auto;currentcolor"))
	{
		add_parsed_property(_text_emphasis_color_, property_value(web_color::current_color, important));
		return true;
	}
	return false;
}

void style::parse_text_emphasis_position(const css_token_vector &tokens, bool important)
{
	int val = text_emphasis_position_over;
	bool block_side = false, inline_side = false;
	for(const auto& token : tokens)
	{
		if(token.type != IDENT) return;
		int idx = value_index(token.ident(), style_text_emphasis_position_strings);
		if(idx == 0 || idx == 1) {
			if (block_side) return;
			block_side = true;
			if (idx == 1) val |= text_emphasis_position_under;
		} else if(idx == 2 || idx == 3) {
			if (inline_side) return;
			inline_side = true;
			val |= idx == 2 ? text_emphasis_position_left : text_emphasis_position_right;
		} else return;
	}
	if (!block_side) return;
	add_parsed_property(_text_emphasis_position_, property_value(val, important));
}

// https://developer.mozilla.org/en-US/docs/Web/CSS/flex
// https://drafts.csswg.org/css-flexbox/#flex-property
// flex = none | [ <'flex-grow'> <'flex-shrink'>? || <'flex-basis'> ]
void style::parse_flex(const css_token_vector& tokens, bool important)
{
	auto n = tokens.size();
	if (n > 3) return;

	const auto& a = at(tokens, 0);
	const auto& b = at(tokens, 1);
	const auto& c = at(tokens, 2);

	struct flex
	{
		float m_grow = 1; // flex-grow is set to 1 when omitted
		float m_shrink = 1;
		css_length m_basis = 0;

		bool grow(const css_token& tok)
		{
			if (tok.type != NUMBER || tok.n.number < 0) return false;
			m_grow = tok.n.number;
			return true;
		}
		bool shrink(const css_token& tok)
		{
			if (tok.type != NUMBER || tok.n.number < 0) return false;
			m_shrink = tok.n.number;
			return true;
		}
		// unitless_zero_allowed enforces the rule "A unitless zero that is not already preceded by two flex factors must be interpreted as a flex factor."
		bool basis(const css_token& tok, bool unitless_zero_allowed = false)
		{
			if (!unitless_zero_allowed and tok.type == NUMBER and tok.n.number == 0)
				return false;
			return m_basis.from_token(tok, f_length_percentage | f_positive, flex_basis_strings);
		}
	};
	flex flex;

	if (n == 1)
	{
		string_id ident = _id(a.ident());
		if (is_one_of(ident, _initial_, _auto_, _none_))
		{
			css_length _auto = css_length::predef_value(flex_basis_auto);

			switch (ident)
			{
			case _initial_: flex = {0, 1, _auto}; break;
			case _auto_:    flex = {1, 1, _auto}; break; // can be handled by else
			case _none_:    flex = {0, 0, _auto}; break;
			default:;
			}
		}
		else
		{
			bool ok = flex.grow(a) || flex.basis(a);
			if (!ok) return;
		}
	}
	else if (n == 2)
	{
		// <number> <number>
		// <number> <basis>
		// <basis> <number>
		bool ok =
			(flex.grow(a) && (flex.shrink(b) || flex.basis(b))) ||
			(flex.basis(a) && flex.grow(b));

		if (!ok) return;
	}
	else // n == 3
	{
		// <number> <number> <basis>
		// <basis> <number> <number>
		bool ok =
			(flex.grow(a) && flex.shrink(b) && flex.basis(c, true)) ||
			(flex.basis(a) && flex.grow(b) && flex.shrink(c));

		if (!ok) return;
	}

	add_parsed_property(_flex_grow_,	property_value(flex.m_grow, important));
	add_parsed_property(_flex_shrink_,	property_value(flex.m_shrink, important));
	add_parsed_property(_flex_basis_,	property_value(flex.m_basis, important));
}

// flex-flow = <'flex-direction'> || <'flex-wrap'>
void style::parse_flex_flow(const css_token_vector& tokens, bool important)
{
	// initial values:  https://developer.mozilla.org/en-US/docs/Web/CSS/flex-flow#formal_definition
	int flex_direction = flex_direction_row;
	int flex_wrap      = flex_wrap_nowrap;

	bool direction_found = false;
	bool wrap_found = false;

	for (const auto& token : tokens)
	{
		if (!direction_found && parse_keyword(token, flex_direction, flex_direction_strings))
			direction_found = true;
		else if (!wrap_found && parse_keyword(token, flex_wrap, flex_wrap_strings))
			wrap_found = true;
		else
			return;
	}

	add_parsed_property(_flex_direction_, property_value(flex_direction, important));
	add_parsed_property(_flex_wrap_,      property_value(flex_wrap,      important));
}

// https://www.w3.org/TR/css-align/#align-self-property
// value = auto | normal | stretch |  [ [first | last]? && baseline ]  |  [safe | unsafe]? <self-position>
// <self-position> = center | start | end | self-start | self-end | flex-start | flex-end
// https://www.w3.org/TR/css-align/#align-items-property
// same as align-self, except auto is not allowed
void style::parse_align_self(string_id name, const css_token_vector& tokens, bool important)
{
	auto n = tokens.size();
	if (n > 2)
		return;
	if (tokens[0].type != IDENT || (n == 2 && tokens[1].type != IDENT))
		return;

	string a = tokens[0].ident();

	if (name == _align_items_ && a == "auto")
		return;

	if (n == 1)
	{
		int idx = value_index(a, flex_align_items_strings);
		if (idx >= 0)
			add_parsed_property(name, property_value(idx, important));
		return;
	}

	// Otherwise: n == 2

	string b = tokens[1].ident();

	if (a == "baseline") swap(a, b);
	if (b == "baseline" && is_one_of(a, "first", "last"))
	{
		int idx = flex_align_items_baseline | (a == "first" ? flex_align_items_first : flex_align_items_last);
		add_parsed_property(name, property_value(idx, important));
		return;
	}

	// <overflow-position> <self-position>
	int idx = value_index(b, self_position_strings);
	if (idx >= 0 && is_one_of(a, "safe", "unsafe"))
	{
		idx |= (a == "safe" ? flex_align_items_safe : flex_align_items_unsafe);
		add_parsed_property(name, property_value(idx, important));
	}
}

void style::add_parsed_property( string_id name, const property_value& propval )
{
	const auto order = m_fixed_order ? *m_fixed_order : m_next_order++;
	auto prop = m_properties.find(name);
	if (prop == m_properties.end())
		prop = m_properties.emplace(name, propval).first;
	else if (!prop->second.m_important || propval.m_important)
		prop->second = propval;
	else
		return;
	prop->second.m_order = order;
}

namespace
{
// The four sides of a box property, clockwise from the top, and the same
// property by side of the text flow: inline start and end, block start and end.
struct box_sides
{
	string_id physical[4];
	string_id logical[4];
};

const std::vector<box_sides>& box_properties()
{
	static const auto list = [] {
		std::vector<box_sides> all;
		const auto add = [&](const string& before, const string& logical_before, const string& after) {
			box_sides sides;
			const char* physical[] = {"top", "right", "bottom", "left"};
			const char* logical[] = {"inline-start", "inline-end", "block-start", "block-end"};
			for (int i = 0; i < 4; i++)
			{
				sides.physical[i] = _id(before + physical[i] + after);
				sides.logical[i] = _id(logical_before + logical[i] + after);
			}
			all.push_back(sides);
		};
		add("margin-", "margin-", "");
		add("padding-", "padding-", "");
		add("", "inset-", "");
		add("border-", "border-", "-width");
		add("border-", "border-", "-style");
		add("border-", "border-", "-color");
		return all;
	}();
	return list;
}

// Sizes: horizontal, vertical, inline, block.
const std::vector<std::array<string_id, 4>>& size_properties()
{
	static const std::vector<std::array<string_id, 4>> list{
		{_width_, _height_, _id("inline-size"), _id("block-size")},
		{_min_width_, _min_height_, _id("min-inline-size"), _id("min-block-size")},
		{_max_width_, _max_height_, _id("max-inline-size"), _id("max-block-size")}};
	return list;
}

// A logical longhand and the physical property with the same syntax.
const std::map<string, std::pair<string_id, string_id>>& logical_longhands()
{
	static const auto map = [] {
		std::map<string, std::pair<string_id, string_id>> all;
		for (const auto& sides : box_properties())
			for (const auto id : sides.logical) all[_s(id)] = {id, sides.physical[0]};
		for (const auto& size : size_properties())
			for (int i = 2; i < 4; i++) all[_s(size[i])] = {size[i], size[0]};
		// WebKit names from the time of EPUB 3.
		for (const string box : {"margin-", "padding-"})
			for (const string prefix : {"", "-webkit-"})
			{
				all[prefix + box + "start"] = all[box + "inline-start"];
				all[prefix + box + "end"] = all[box + "inline-end"];
				all[prefix + box + "before"] = all[box + "block-start"];
				all[prefix + box + "after"] = all[box + "block-end"];
			}
		return all;
	}();
	return map;
}
} // namespace

bool style::add_logical_property(const string& name, const css_token_vector& value, const string& baseurl, bool important, document_container* container)
{
	if (name.find("inline") == string::npos && name.find("block") == string::npos && name.find("inset") == string::npos &&
		name.find("margin-") == string::npos && name.find("padding-") == string::npos)
		return false;
	const auto store = [&](string_id id, const property_value& parsed) {
		m_has_logical = true;
		add_parsed_property(id, parsed);
	};
	const auto& longhands = logical_longhands();
	if (const auto known = longhands.find(name); known != longhands.end())
	{
		const auto [id, physical] = known->second;
		if (has_var(value))
		{
			store(id, property_value(value, important, true));
			return true;
		}
		style parsed;
		parsed.add_property(physical, value, baseurl, important, container);
		if (const auto& result = parsed.get_property(physical); !result.is<invalid>()) store(id, result);
		return true;
	}

	const bool border = name == "border-inline" || name == "border-block";
	const bool border_side = name == "border-inline-start" || name == "border-inline-end" ||
		name == "border-block-start" || name == "border-block-end";
	const bool pair = is_one_of(name, "margin-inline", "margin-block", "padding-inline", "padding-block", "inset-inline", "inset-block",
		"border-inline-width", "border-inline-style", "border-inline-color", "border-block-width", "border-block-style", "border-block-color");
	if (!border && !border_side && !pair && name != "inset") return false;
	if (has_var(value))
	{
		add_parsed_property(_id(name), property_value(value, important, true));
		return true;
	}
	if (border || border_side)
	{
		style parsed;
		parsed.add_property(_border_left_, value, baseurl, important, container);
		for (const string part : {"-width", "-style", "-color"})
		{
			const auto& result = parsed.get_property(_id("border-left" + part));
			if (result.is<invalid>()) continue;
			if (border_side) store(_id(name + part), result);
			else for (const string end : {"-start", "-end"}) store(_id(name + end + part), result);
		}
		return true;
	}
	if (name == "inset")
	{
		if (value.size() > 4) return true;
		const string_id sides[] = {_top_, _right_, _bottom_, _left_};
		for (size_t i = 0; i < 4; i++)
		{
			const size_t from = i < value.size() ? i : i == 3 && value.size() > 1 ? 1 : i == 2 || value.size() == 1 ? 0 : i % value.size();
			add_property(sides[i], css_token_vector{value[from]}, baseurl, important, container);
		}
		return true;
	}
	if (value.size() > 2) return true;
	// "margin-inline", "border-inline-width": the side follows the axis.
	const auto axis = name.find("inline") != string::npos ? name.find("inline") + 6 : name.find("block") + 5;
	add_property(_id(name.substr(0, axis) + "-start" + name.substr(axis)), css_token_vector{value.front()}, baseurl, important, container);
	add_property(_id(name.substr(0, axis) + "-end" + name.substr(axis)), css_token_vector{value.back()}, baseurl, important, container);
	return true;
}

void style::resolve_logical(css_direction direction, writing_mode mode)
{
	if (!m_has_logical) return;
	const auto apply = [&](string_id physical, string_id logical) {
		const auto from = m_properties.find(logical);
		if (from == m_properties.end()) return;
		const auto to = m_properties.find(physical);
		if (to != m_properties.end())
		{
			const auto &a = to->second, &b = from->second;
			if (a.m_important != b.m_important ? a.m_important : a.m_order > b.m_order) return;
		}
		m_properties[physical] = from->second;
	};
	const bool vertical = mode != writing_mode_horizontal_tb;
	const bool rtl = direction == direction_rtl;
	enum { top, right, bottom, left };
	const int start = vertical ? (rtl ? bottom : top) : (rtl ? right : left);
	const int before = !vertical ? top : mode == writing_mode_vertical_rl ? right : left;
	const int flow[4] = {start, (start + 2) % 4, before, (before + 2) % 4};
	for (const auto& sides : box_properties())
		for (int i = 0; i < 4; i++) apply(sides.physical[flow[i]], sides.logical[i]);
	for (const auto& size : size_properties())
	{
		apply(size[vertical ? 1 : 0], size[2]);
		apply(size[vertical ? 0 : 1], size[3]);
	}
}

void style::remove_property( string_id name, bool important )
{
	auto prop = m_properties.find(name);
	if(prop != m_properties.end())
	{
		if( !prop->second.m_important || (important && prop->second.m_important) )
		{
			m_properties.erase(prop);
		}
	}
}

void style::combine(const style& src)
{
	const auto base = m_next_order;
	for (const auto& property : src.m_properties)
	{
		const auto order = base + property.second.m_order;
		m_fixed_order = &order;
		add_parsed_property(property.first, property.second);
	}
	m_fixed_order = nullptr;
	m_next_order = base + src.m_next_order;
	m_has_logical |= src.m_has_logical;
}

const property_value& style::get_property(string_id name) const
{
	auto it = m_properties.find(name);
	if (it != m_properties.end())
	{
		return it->second;
	}
	static property_value dummy;
	return dummy;
}

// var( <custom-property-name> , <declaration-value>? )
bool check_var_syntax(const css_token_vector& args)
{
	if (args.empty()) return false;

	string name = args[0].ident();
	if (name.substr(0, 2) != "--" || name.size() <= 2)
		return false;

	if (args.size() > 1 && args[1].ch != ',')
		return false;
	if (args.size() > 2 && !is_declaration_value(args, 2))
		return false;

	return true;
}

// https://drafts.csswg.org/css-variables/#using-variables
// var( <custom-property-name> , <declaration-value>? )
// returns true if one var() was substituted
// returns true if there was error or var() was not found
bool subst_var(css_token_vector& tokens, const html_tag* el, std::set<string_id>& used_vars)
{
	for (int i = 0; i < (int)tokens.size(); i++)
	{
		auto& tok = tokens[i];
		if (tok.type == CV_FUNCTION && lowcase(tok.name) == "var")
		{
			auto args = tok.value; // copy is intentional
			if (!check_var_syntax(args)) return false;

			auto name = _id(args[0].name);
			if (name in used_vars) return false; // dependency cycle  https://drafts.csswg.org/css-variables/#cycles
			used_vars.insert(name);

			css_token_vector value;
			if (el->get_custom_property(name, value))
			{
				remove(tokens, i);
				insert(tokens, i, value);
			}
			else // custom property not defined
			{
				if (args.size() == 1) return false; // default value not provided
				remove(args, 0, 2);
				remove(tokens, i);
				insert(tokens, i, args);
			}
			return true;
		}
		if (tok.is_component_value() && subst_var(tok.value, el, used_vars))
			return true;
	}
	return false;
}

void subst_vars_(string_id name, css_token_vector& tokens, const html_tag* el)
{
	std::set<string_id> used_vars = {name};
	while (subst_var(tokens, el, used_vars));
}

void style::subst_vars(const html_tag* el)
{
	for (auto& prop : m_properties)
	{
		if (prop.second.m_has_var)
		{
			// The result keeps its place in the cascade.
			const auto order = prop.second.m_order;
			struct fixed { const unsigned*& at; ~fixed() { at = nullptr; } } keep{m_fixed_order};
			m_fixed_order = &order;
			auto& value = prop.second.get<css_token_vector>();
			subst_vars_(prop.first, value, el);
			if (prop.second.m_syntax == property_value::pending_syntax::column_shorthand)
			{
				prop.second = column_component(prop.first, value, prop.second.m_important);
				continue;
			}
			if (prop.second.m_syntax == property_value::pending_syntax::legacy_combine &&
			    value.size() == 1 && value.front().ident() == "horizontal")
			{
				prop.second = property_value(string("all"), prop.second.m_important);
				continue;
			}
			// re-adding the same property
			// if it is a custom property it will be re-added as a css_token_vector
			// if it is a standard css property it will be parsed and properly added as typed property
			add_property(prop.first, value, "", prop.second.m_important, el->get_document()->container());
		}
	}
}

} // namespace litehtml
