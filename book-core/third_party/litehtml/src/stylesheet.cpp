#include "html.h"
#include "stylesheet.h"
#include "css_parser.h"
#include "document.h"
#include "document_container.h"

namespace litehtml
{

namespace
{
css_selector::ptr clone_selector_template(const css_selector::ptr& source)
{
	if (!source) return nullptr;
	auto clone = make_shared<css_selector>(*source);
	clone->m_left = clone_selector_template(source->m_left);
	clone->m_style.reset();
	clone->m_media_query.reset();
	for (std::size_t index = 0; index < clone->m_right.m_attrs.size(); ++index)
	{
		auto& target_list = clone->m_right.m_attrs[index].selector_list;
		const auto& source_list = source->m_right.m_attrs[index].selector_list;
		target_list.clear();
		target_list.reserve(source_list.size());
		for (const auto& nested : source_list)
			target_list.push_back(clone_selector_template(nested));
	}
	return clone;
}

css_selector::vector clone_selector_templates(const css_selector::vector& templates)
{
	css_selector::vector clones;
	clones.reserve(templates.size());
	for (const auto& selector : templates)
		clones.push_back(clone_selector_template(selector));
	return clones;
}
}


// Conditions nested deeper than this do not hold.
static constexpr int supports_depth = 32;
static bool supports_condition(css_token_vector tokens, const document::ptr& doc, int depth);

// One term: (condition), (property: value) or selector(...).
static bool supports_term(const css_token& term, const document::ptr& doc, int depth)
{
	if (term.type == CV_FUNCTION)
		return lowcase(term.name) == "selector" &&
			!parse_selector_list(term.value, strict_mode, doc ? doc->mode() : no_quirks_mode).empty();
	if (term.type != ROUND_BLOCK || depth >= supports_depth) return false;
	auto inner = term.value;
	remove_whitespace(inner);
	if (inner.size() < 2 || inner[0].type != IDENT || inner[1].ch != ':') return supports_condition(inner, doc, depth + 1);
	bool nested = false;
	style probe;
	probe.add(style::compile_declarations(term.value, nested));
	return !nested && !probe.empty();
}

static bool supports_condition(css_token_vector tokens, const document::ptr& doc, int depth)
{
	remove_whitespace(tokens);
	if (tokens.size() == 2 && lowcase(tokens[0].ident()) == "not") return !supports_term(tokens[1], doc, depth);
	if (tokens.size() % 2 == 0) return false;
	const auto joint = tokens.size() > 1 ? lowcase(tokens[1].ident()) : "and";
	if (joint != "and" && joint != "or") return false;
	bool result = joint == "and";
	for (std::size_t i = 0; i < tokens.size(); ++i)
	{
		if (i % 2)
		{
			if (lowcase(tokens[i].ident()) != joint) return false;
			continue;
		}
		const bool term = supports_term(tokens[i], doc, depth);
		result = joint == "and" ? result && term : result || term;
	}
	return result;
}

// https://www.w3.org/TR/css-syntax-3/#parse-a-css-stylesheet
template<class Input> // Input == string or css_token_vector
void css::parse_css_stylesheet(const Input& input, string baseurl, document::ptr doc, media_query_list_list::ptr media, bool top_level)
{
	if (doc && media)
		doc->add_media_list(media);

	// To parse a CSS stylesheet, first parse a stylesheet.
	auto rules = css_parser::parse_stylesheet(input, top_level);
	bool import_allowed = top_level;

	// Interpret all of the resulting top-level qualified rules as style rules, defined below.
	// If any style rule is invalid, or any at-rule is not recognized or is invalid according
	// to its grammar or context, it's a parse error. Discard that rule.
	for (auto rule : rules)
	{
		if (rule->type == raw_rule::qualified)
		{
			if (parse_style_rule(rule, baseurl, doc, media))
				import_allowed = false;
			continue;
		}

		// Otherwise: at-rule
		// BookCore extension. This backend constructs a fresh document on each
		// viewport layout, so media activation is evaluated for this document.
		if (lowcase(rule->name) == "font-face")
		{
			import_allowed = false;
			if (!doc || rule->block.type != CURLY_BLOCK) continue;
			auto prelude = rule->prelude;
			remove_whitespace(prelude);
			if (!prelude.empty()) continue;
			if (media)
			{
				media_features features;
				doc->container()->get_media_features(features);
				media->apply_media_features(features);
				if (!media->is_used()) continue;
			}
			doc->container()->font_face(rule->block.value, baseurl);
			continue;
		}
		// https://www.w3.org/TR/css-conditional-3/#at-supports
		// A layer is read in place: its order among the others is not kept.
		if (const auto name = lowcase(rule->name); (name == "supports" || name == "layer") && rule->block.type == CURLY_BLOCK)
		{
			if (name == "layer" || supports_condition(rule->prelude, doc, 0))
				parse_css_stylesheet(rule->block.value, baseurl, doc, media, false);
			import_allowed = false;
			continue;
		}
		switch (_id(lowcase(rule->name)))
		{
		case _charset_: // ignored  https://www.w3.org/TR/css-syntax-3/#charset-rule
			break;

		case _import_:
			if (import_allowed)
				parse_import_rule(rule, baseurl, doc, media);
			else
				css_parse_error("incorrect placement of @import rule");
			break;

		// https://www.w3.org/TR/css-conditional-3/#at-media
		// @media <media-query-list> { <stylesheet> }
		case _media_:
		{
			if (rule->block.type != CURLY_BLOCK) break;
			auto new_media = media;
			auto mq_list = parse_media_query_list(rule->prelude, doc);
			// An empty media query list evaluates to true.  https://drafts.csswg.org/mediaqueries-5/#example-6f06ee45
			if (!mq_list.empty())
			{
				new_media = make_shared<media_query_list_list>(media ? *media : media_query_list_list());
				new_media->add(mq_list);
			}
			parse_css_stylesheet(rule->block.value, baseurl, doc, new_media, false);
			import_allowed = false;
			break;
		}

		default:
			css_parse_error("unrecognized rule @" + rule->name);
		}
	}
}

// https://drafts.csswg.org/css-cascade-5/#at-import
// `layer` and `supports` are not supported
// @import [ <url> | <string> ] <media-query-list>?
void css::parse_import_rule(raw_rule::ptr rule, string baseurl, document::ptr doc, media_query_list_list::ptr media)
{
	auto tokens = rule->prelude;
	int index = 0;
	skip_whitespace(tokens, index);
	auto tok = at(tokens, index);
	string url;
	auto parse_string = [](const css_token& tok, string& str)
	{
		if (tok.type != STRING) return false;
		str = tok.str;
		return true;
	};
	bool ok = parse_url(tok, url) || parse_string(tok, url);
	if (!ok) {
		css_parse_error("invalid @import rule");
		return;
	}
	document_container* container = doc->container();
	string css_text;
	string css_baseurl = baseurl;
	container->import_css(css_text, url, css_baseurl);

	auto new_media = media;
	tokens = slice(tokens, index + 1);
	auto mq_list = parse_media_query_list(tokens, doc);
	if (!mq_list.empty())
	{
		new_media = make_shared<media_query_list_list>(media ? *media : media_query_list_list());
		new_media->add(mq_list);
	}

	parse_css_stylesheet(css_text, css_baseurl, doc, new_media, true);
}

// https://www.w3.org/TR/css-syntax-3/#style-rules
bool css::parse_style_rule(raw_rule::ptr rule, string baseurl, document::ptr doc, media_query_list_list::ptr media)
{
	// Selector grammar depends on quirks mode, but not on a particular
	// document instance. Cache one immutable template per mode and deep-clone
	// before attaching per-document style/media/order state.
	const auto mode_index = static_cast<std::size_t>(doc->mode());
	std::call_once(rule->selector_once[mode_index], [&]
	{
		auto templates = parse_selector_list(rule->prelude, strict_mode, doc->mode());
		for (const auto& selector : templates) selector->calc_specificity();
		rule->selector_templates[mode_index] = std::move(templates);
	});
	auto list = clone_selector_templates(rule->selector_templates[mode_index]);
	if (list.empty())
	{
		css_parse_error("invalid selector");
		return false;
	}

	// Declaration token grammar and whitespace normalization are likewise
	// document-neutral. Semantic conversion still runs below for every
	// document so base URLs, system colors and warning reporting stay local.
	std::call_once(rule->declarations_once, [&]
	{
		rule->declarations = style::compile_declarations(
			rule->block.value, rule->declarations_have_nested_rules);
	});
	if (rule->declarations_have_nested_rules)
		css_parse_error("rule inside a style block");
	style::ptr style = make_shared<litehtml::style>(); // style block
	// The content of the qualified rule's block is parsed as a style block's contents.
	style->add(rule->declarations, baseurl, doc->container());

	for (auto sel : list)
	{
		sel->m_style = style;
		sel->m_media_query = media;
		add_selector(sel);
	}
	return true;
}

void css::sort_selectors()
{
	std::sort(m_selectors.begin(), m_selectors.end(),
		 [](const css_selector::ptr& v1, const css_selector::ptr& v2)
		 {
			 return (*v1) < (*v2);
		 }
	);

	// Only index mandatory tests on the element itself. Ancestors and
	// alternatives inside :is(), :not(), etc. cannot exclude a match here.
	m_indexed = false;
	m_tags.clear();
	m_ids.clear();
	m_classes.clear();
	m_general.clear();
	if (m_selectors.size() < 32) return;
	for (std::size_t i = 0; i < m_selectors.size(); ++i)
	{
		const auto& right = m_selectors[i]->m_right;
		string_id key = empty_id;
		buckets* index = nullptr;
		for (const auto& attr : right.m_attrs)
		{
			if (attr.type == select_id) { index = &m_ids; key = attr.name; break; }
			if (!index && attr.type == select_class) { index = &m_classes; key = attr.name; }
		}
		if (index) (*index)[key].push_back(i);
		else if (right.m_tag != star_id) m_tags[right.m_tag].push_back(i);
		else m_general.push_back(i);
	}
	m_indexed = true;
}

bool css::candidates(string_id tag, string_id id, const vector<string_id>& classes, offsets& out) const
{
	if (!m_indexed) return false;
	const auto limit = m_selectors.size() / 2;
	if (m_general.size() >= limit || (!m_classes.empty() && classes.size() >= limit)) return false;
	out = m_general;
	const auto append = [&](const buckets& index, string_id key) {
		const auto it = index.find(key);
		if (it == index.end()) return true;
		const auto& group = it->second;
		if (group.size() > limit - out.size()) return false;
		out.insert(out.end(), group.begin(), group.end());
		return true;
	};
	if (!append(m_tags, tag) || !append(m_ids, id)) return false;
	if (!m_classes.empty())
		for (const auto name : classes)
			if (!append(m_classes, name)) return false;
	// Offsets refer to the sorted cascade, never to hash table order.
	// The same class can appear more than once in an HTML attribute.
	std::sort(out.begin(), out.end());
	out.erase(std::unique(out.begin(), out.end()), out.end());
	return true;
}

} // namespace litehtml
