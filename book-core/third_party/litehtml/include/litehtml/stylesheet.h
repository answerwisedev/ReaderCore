#ifndef LH_STYLESHEET_H
#define LH_STYLESHEET_H

#include "css_selector.h"
#include "css_tokenizer.h"
#include <array>
#include <mutex>
#include <unordered_map>

namespace litehtml
{

// https://www.w3.org/TR/cssom-1/#css-declarations
struct raw_declaration
{
	using vector = std::vector<raw_declaration>;

	string name; // property name
	css_token_vector value = {}; // default value is specified here to get rid of gcc warning "missing initializer for member"
	bool important = false;

	operator bool() const { return name != ""; }
};

// intermediate half-parsed rule that is used internally by the parser
class raw_rule
{
public:
	using ptr = shared_ptr<raw_rule>;
	using vector = std::vector<ptr>;

	enum rule_type { qualified, at };

	raw_rule(rule_type type, string name = "") : type(type), name(name) {}

	rule_type type;
	// An at-rule has a name, a prelude consisting of a list of component values, and an optional block consisting of a simple {} block.
	string name;
	// https://www.w3.org/TR/css-syntax-3/#qualified-rule
	// A qualified rule has a prelude consisting of a list of component values, and a block consisting of a simple {} block.
	// Note: Most qualified rules will be style rules, where the prelude is a selector and the block a list of declarations.
	css_token_vector prelude;
	css_token block;

	// Lazily compiled, document-neutral pieces of a qualified rule. The raw
	// rule itself is shared by BookCore's bounded stylesheet syntax cache, so
	// these results naturally share the same lifetime and eviction boundary.
	mutable std::array<std::once_flag, 3> selector_once;
	mutable std::array<css_selector::vector, 3> selector_templates;
	mutable std::once_flag declarations_once;
	mutable compiled_declaration::vector declarations;
	mutable bool declarations_have_nested_rules = false;
};

class css
{
	css_selector::vector	m_selectors;
	using offsets = std::vector<std::size_t>;
	using buckets = std::unordered_map<string_id, offsets>;
	buckets m_tags, m_ids, m_classes;
	offsets m_general;
	bool m_indexed = false;
public:

	const css_selector::vector& selectors() const
	{
		return m_selectors;
	}

	template<class Input>
	void	parse_css_stylesheet(const Input& input, string baseurl, shared_ptr<document> doc, media_query_list_list::ptr media = nullptr, bool top_level = true);

	void	sort_selectors();

	// True means out contains all possible matches in cascade order.
	// False requests the ordinary linear scan for small or dense sheets.
	bool candidates(string_id tag, string_id id, const vector<string_id>& classes, offsets& out) const;

private:
	bool	parse_style_rule(raw_rule::ptr rule, string baseurl, shared_ptr<document> doc, media_query_list_list::ptr media);
	void	parse_import_rule(raw_rule::ptr rule, string baseurl, shared_ptr<document> doc, media_query_list_list::ptr media);
	void	add_selector(const css_selector::ptr& selector);
};

inline void css::add_selector(const css_selector::ptr& selector)
{
	m_indexed = false;
	selector->m_order = (int)m_selectors.size();
	m_selectors.push_back(selector);
}


} // namespace litehtml

#endif  // LH_STYLESHEET_H
