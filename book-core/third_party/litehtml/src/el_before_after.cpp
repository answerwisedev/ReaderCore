#include "html.h"
#include "el_before_after.h"
#include "el_text.h"
#include "el_space.h"
#include "el_image.h"
#include "css_parser.h"
#include "document.h"
#include "document_container.h"
#include <algorithm>
#include <climits>
#include <cstring>

litehtml::el_before_after_base::el_before_after_base(const std::shared_ptr<document>& doc, bool before) : html_tag(doc)
{
	m_tag = before ? __tag_before_ : __tag_after_;
}

void litehtml::content_state::reset(const element* scope, string_id name, int value)
{
	auto& stack = counters[name];
	// A later sibling starts the same counter anew.
	if (!stack.empty() && stack.back().scope == scope) stack.back().value = value;
	else
	{
		stack.push_back({scope, value});
		scopes.emplace_back(scope, name);
	}
}

void litehtml::content_state::increment(const element* scope, string_id name, int by)
{
	const auto found = counters.find(name);
	if (found == counters.end() || found->second.empty()) reset(scope, name, 0);
	auto& value = counters[name].back().value;
	const auto sum = static_cast<long long>(value) + by;
	if (sum >= INT_MIN && sum <= INT_MAX) value = static_cast<int>(sum);
}

void litehtml::content_state::leave(const element* scope)
{
	while (!scopes.empty() && scopes.back().first == scope)
	{
		counters[scopes.back().second].pop_back();
		scopes.pop_back();
	}
}

// quotes: auto, after the main and the nested pair of the CLDR.
static const char* const* language_quotes(litehtml::string language)
{
	litehtml::lcase(language);
	static const struct { const char* languages; const char* marks[4]; } table[] = {
		{";ja;zh-hant;zh-tw;zh-hk;zh-mo;", {"「", "」", "『", "』"}},
		{";fr;", {"«", "»", "«", "»"}},
		{";de-ch;", {"«", "»", "‹", "›"}},
		{";it;es;el;pt-pt;ca;", {"«", "»", "“", "”"}},
		{";ru;uk;be;", {"«", "»", "„", "“"}},
		{";no;nb;nn;", {"«", "»", "‘", "’"}},
		{";de;cs;sk;sl;is;bg;lt;", {"„", "“", "‚", "‘"}},
		{";pl;ro;", {"„", "”", "«", "»"}},
		{";hu;", {"„", "”", "»", "«"}},
		{";sv;fi;", {"”", "”", "’", "’"}},
		{";nl;", {"‘", "’", "“", "”"}},
	};
	static const char* const usual[4] = {"“", "”", "‘", "’"};
	for (;;)
	{
		for (const auto& row : table)
			if (litehtml::string(row.languages).find(";" + language + ";") != litehtml::string::npos) return row.marks;
		const auto cut = language.rfind('-');
		if (cut == litehtml::string::npos) return usual;
		language.resize(cut);
	}
}

litehtml::string litehtml::content_state::quote(bool open, const string& language)
{
	if (!open && !depth) return {};
	const auto level = open ? depth++ : --depth;
	if (!quotes)
		return language_quotes(language)[(level ? 2 : 0) + (open ? 0 : 1)];
	const auto pairs = static_cast<int>(quotes->size() / 2);
	return pairs ? (*quotes)[std::min(level, pairs - 1) * 2 + (open ? 0 : 1)] : string();
}

static litehtml::string counter_text(int value, const litehtml::css_token& style,
	const std::shared_ptr<litehtml::document>& doc)
{
	const auto type = litehtml::value_index(style.ident(), list_style_type_strings);
	return type < 0 ? std::to_string(value) :
		doc->container()->format_counter(static_cast<litehtml::list_style_type>(type), value);
}

bool litehtml::el_before_after_base::generates() const
{
	const auto& content = m_style.get_property(_content_);
	if (!content.is<css_token_vector>()) return false;
	const auto& tokens = content.get<css_token_vector>();
	return !tokens.empty() && !is_one_of(tokens[0].ident(), "none", "normal");
}

void litehtml::el_before_after_base::expand(const css_token_vector& content, content_state& state)
{
	m_children.clear();
	const auto owner = parent();
	string text;
	for (const auto& token : content)
	{
		const auto ident = token.ident();
		if (token.ch == '/') break;  // the alternative text follows
		if (token.type == STRING) text += token.str;
		else if (ident == "open-quote") text += state.quote(true, owner->language());
		else if (ident == "close-quote") text += state.quote(false, owner->language());
		else if (ident == "no-open-quote") ++state.depth;
		else if (ident == "no-close-quote") state.depth = std::max(0, state.depth - 1);
		else if (token.type == URL)
		{
			add_text(text);
			text.clear();
			add_image(token.str);
		}
		else if (token.type == CV_FUNCTION)
		{
			auto params = token.value;
			remove_whitespace(params);
			if (params.empty()) continue;
			const auto name = lowcase(token.name);
			if (name == "attr")
			{
				if (const auto* value = owner->get_attr(lowcase(params[0].name).c_str())) text += value;
			}
			else if (name == "url")
			{
				add_text(text);
				text.clear();
				add_image(params[0].str);
			}
			else
			{
				static const css_token decimal(IDENT, "decimal");
				const bool all = name == "counters";
				const std::size_t style = all ? 4 : 2;
				const auto found = state.counters.find(_id(params[0].name));
				const auto& format = params.size() > style ? params[style] : decimal;
				if (found == state.counters.end() || found->second.empty()) text += counter_text(0, format, get_document());
				else if (!all) text += counter_text(found->second.back().value, format, get_document());
				else for (std::size_t i = 0; i < found->second.size() && text.size() <= 4096; ++i)
					text += (i && params.size() > 2 ? params[2].str : "") + counter_text(found->second[i].value, format, get_document());
			}
		}
	}
	add_text(text);
}

void litehtml::el_before_after_base::add_text(const string& txt)
{
	string word;
	const auto flush = [&] {
		if (!word.empty()) appendChild(std::make_shared<el_text>(word.c_str(), get_document()));
		word.clear();
	};
	for (const auto chr : txt)
	{
		if (!isspace(static_cast<unsigned char>(chr)))
		{
			// Hosts limit one text; divide between characters.
			if (word.size() >= 4000 && (chr & 0xc0) != 0x80) flush();
			word += chr;
			continue;
		}
		flush();
		appendChild(std::make_shared<el_space>(string(1, chr).c_str(), get_document()));
	}
	flush();
}

void litehtml::el_before_after_base::add_image(const string& url)
{
	if (url.empty()) return;
	element::ptr el = std::make_shared<el_image>(get_document());
	el->set_attr("src", url.c_str());
	el->set_attr("style", "display:inline-block");
	el->set_tagName("img");
	appendChild(el);
	el->parse_attributes();
}

void litehtml::html_tag::generate_content(content_state& state)
{
	const bool generated = m_tag == __tag_before_ || m_tag == __tag_after_;
	if (generated) m_style.subst_vars(this);
	// The style attribute joins the cascade later; look at it where it matters.
	const style* look = &m_style;
	style own;
	if (const char* attr = get_attr("style");
		attr && (strstr(attr, "counter") || strstr(attr, "display") || strstr(attr, "quotes")))
	{
		own = m_style;
		own.add(attr);
		look = &own;
	}
	const auto& display = look->get_property(_display_);
	if (display.is<int>() && display.get<int>() == display_none) return;

	const auto owner = parent();
	const auto each = [&](string_id name, int fallback, const auto& apply) {
		const auto& property = look->get_property(name);
		if (!property.is<string_vector>()) return;
		const auto& tokens = property.get<string_vector>();
		for (std::size_t i = 0; i < tokens.size(); ++i)
		{
			const auto& counter = tokens[i];
			int value = fallback;
			if (i + 1 < tokens.size())
			{
				char* end = nullptr;
				const auto number = strtol(tokens[i + 1].c_str(), &end, 10);
				if (end != tokens[i + 1].c_str() && !*end)
				{
					value = static_cast<int>(std::clamp(number, -1000000000L, 1000000000L));
					++i;
				}
			}
			if (counter != "none") apply(_id(counter), value);
		}
	};
	each(_counter_reset_, 0, [&](string_id name, int value) { state.reset(owner.get(), name, value); });
	each(_counter_increment_, 1, [&](string_id name, int value) { state.increment(owner.get(), name, value); });
	const auto* outer = state.quotes;
	static const string_vector none;
	string_vector pairs;
	if (const auto& quotes = look->get_property(_quotes_); quotes.is<string_vector>())
	{
		pairs = quotes.get<string_vector>();
		state.quotes = pairs.empty() ? nullptr : pairs.size() == 1 ? &none : &pairs;
	}
	if (!generated)
	{
		for (const auto& child : m_children) child->generate_content(state);
		// Those without a content property generate no box.
		m_children.remove_if([](const element::ptr& child) {
			if (child->tag() != __tag_before_ && child->tag() != __tag_after_) return false;
			return !static_cast<el_before_after_base&>(*child).generates();
		});
	}
	else if (auto& box = static_cast<el_before_after_base&>(*this); box.generates())
		box.expand(m_style.get_property(_content_).get<css_token_vector>(), state);
	state.quotes = outer;
	state.leave(this);
}
