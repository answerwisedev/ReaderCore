#include "html.h"
#include "css_length.h"
#include "css_parser.h"
#include <cmath>
#include <optional>

namespace litehtml
{

bool css_calc::has_percentage() const
{
	if (op == leaf) return units == css_units_percentage;
	return std::any_of(args.begin(), args.end(), [](const auto& arg) { return arg.has_percentage(); });
}

float css_calc::evaluate(float basis) const
{
	if (op == leaf) return factor * (units == css_units_percentage ? basis * value / 100 : value);
	float result = args[0].evaluate(basis);
	for (std::size_t i = 1; i < args.size(); ++i)
	{
		const float next = args[i].evaluate(basis);
		result = op == sum ? result + next : op == least ? std::min(result, next) : std::max(result, next);
	}
	return factor * result;
}

// https://www.w3.org/TR/css-values-4/#math
static bool is_math_function(const css_token& token)
{
	return token.type == CV_FUNCTION &&
		is_one_of(lowcase(token.name), "calc", "-webkit-calc", "-moz-calc", "min", "max", "clamp");
}

static std::optional<css_calc> combine(css_calc::operation op, vector<css_calc> args)
{
	if (args.empty()) return {};
	for (const auto& arg : args) if (arg.is_number() != args[0].is_number()) return {};
	if (args.size() == 1) return args[0];
	css_calc result;
	result.op = op;
	result.args = std::move(args);
	if (!result.args[0].is_number()) return result;
	css_calc number;
	number.value = result.evaluate(0);
	return number;
}

static std::optional<css_calc> parse_math(const css_token& token, int depth);

// A sum of products. White space is gone: the tokenizer has already told the
// operator in "1em - 2px" from the sign in "1em -2px".
static std::optional<css_calc> parse_sum(css_token_vector tokens, int depth)
{
	remove_whitespace(tokens);
	vector<css_calc> terms;
	for (std::size_t i = 0; i < tokens.size();)
	{
		float sign = 1;
		if (i)
		{
			if (tokens[i].ch != '+' && tokens[i].ch != '-') return {};
			if (tokens[i].ch == '-') sign = -1;
			if (++i == tokens.size()) return {};
		}
		auto product = parse_math(tokens[i++], depth);
		while (product && i < tokens.size() && (tokens[i].ch == '*' || tokens[i].ch == '/'))
		{
			const bool divide = tokens[i].ch == '/';
			if (++i == tokens.size()) return {};
			auto next = parse_math(tokens[i++], depth);
			if (!next) return {};
			if (!divide && product->is_number()) std::swap(product, next);
			if (!next->is_number() || (divide && next->value == 0)) return {};
			const float by = divide ? 1 / next->value : next->value;
			(product->op == css_calc::leaf ? product->value : product->factor) *= by;
		}
		if (!product) return {};
		(product->op == css_calc::leaf ? product->value : product->factor) *= sign;
		terms.push_back(std::move(*product));
	}
	return combine(css_calc::sum, std::move(terms));
}

static std::optional<css_calc> parse_math(const css_token& token, int depth)
{
	if (depth > 32) return {};
	css_calc value;
	switch (token.type)
	{
	case NUMBER:
		value.value = token.n.number;
		return value;
	case PERCENTAGE:
	case DIMENSION:
	{
		css_length length;
		if (!length.from_token(token, f_length_percentage)) return {};
		value.value = length.val();
		value.units = length.units();
		return value;
	}
	case ROUND_BLOCK: return parse_sum(token.value, depth + 1);
	case CV_FUNCTION: break;
	default: return {};
	}
	if (!is_math_function(token)) return {};
	const auto name = lowcase(token.name);
	if (!is_one_of(name, "min", "max", "clamp")) return parse_sum(token.value, depth + 1);
	vector<css_calc> args;
	for (const auto& tokens : parse_comma_separated_list(token.value))
	{
		auto arg = parse_sum(tokens, depth + 1);
		if (!arg) return {};
		args.push_back(std::move(*arg));
	}
	if (name != "clamp") return combine(name == "min" ? css_calc::least : css_calc::greatest, std::move(args));
	if (args.size() != 3) return {};
	auto upper = combine(css_calc::least, {args[1], args[2]});
	return upper ? combine(css_calc::greatest, {args[0], std::move(*upper)}) : upper;
}

void css_length::resolve_formula(const std::function<float(float, css_units)>& to_pixels)
{
	if (!m_calc) return;
	auto formula = *m_calc;
	const std::function<void(css_calc&)> resolve = [&](css_calc& at) {
		for (auto& arg : at.args) resolve(arg);
		if (at.op != css_calc::leaf || at.units == css_units_percentage) return;
		at.value = to_pixels(at.value, at.units);
		at.units = css_units_px;
	};
	resolve(formula);
	if (formula.has_percentage()) m_calc = std::make_shared<const css_calc>(std::move(formula));
	else set_value(formula.evaluate(0), css_units_px);
}

bool css_length::from_token(const css_token& token, int options, const string& keywords)
{
	m_calc.reset();
	if (is_math_function(token))
	{
		auto formula = parse_math(token, 0);
		if (!formula) return false;
		const bool percentage = formula->has_percentage();
		if (formula->is_number() ? !(options & (f_number | f_integer)) :
			!(options & (percentage ? f_percentage : f_length))) return false;
		if (formula->op == css_calc::leaf)
		{
			// Out of range results are clamped, not refused.
			float value = formula->value;
			if (!std::isfinite(value)) return false;
			if (formula->is_number() && !(options & f_number)) value = std::round(value);
			set_value(options & f_positive ? std::max(0.f, value) : value, formula->units);
			return true;
		}
		if (options & f_positive)
		{
			css_calc zero;
			zero.units = css_units_px;
			formula = combine(css_calc::greatest, {zero, std::move(*formula)});
		}
		set_value(0, percentage ? css_units_percentage : css_units_px);
		m_calc = std::make_shared<const css_calc>(std::move(*formula));
		return true;
	}

	if ((options & f_positive) && is_one_of(token.type, NUMBER, DIMENSION, PERCENTAGE) && token.n.number < 0)
		return false;

	if (token.type == IDENT)
	{
		int idx = value_index(lowcase(token.name), keywords);
		if (idx == -1) return false;
		m_predef = idx;
		m_is_predefined = true;
		return true;
	}
	else if (token.type == DIMENSION)
	{
		if (!(options & f_length)) return false;

		int idx = value_index(lowcase(token.unit), css_units_strings);
		// note: 1none and 1\% are invalid
		if (idx == -1 || idx == css_units_none || idx == css_units_percentage)
			return false;
		
		m_value = token.n.number;
		m_units = (css_units)idx;
		m_is_predefined = false;
		return true;
	}
	else if (token.type == PERCENTAGE)
	{
		if (!(options & f_percentage)) return false;

		m_value = token.n.number;
		m_units = css_units_percentage;
		m_is_predefined = false;
		return true;
	}
	else if (token.type == NUMBER)
	{
		// if token is a nonzero number and neither f_number nor f_integer is specified in the options
		if (!(options & (f_number | f_integer)) && token.n.number != 0)
			return false;
		// if token is a zero number and neither of f_number, f_integer or f_length are specified in the options
		if (!(options & (f_number | f_integer | f_length)) && token.n.number == 0)
			return false;
		if ((options & f_integer) && token.n.number_type != css_number_integer)
			return false;
		
		m_value = token.n.number;
		m_units = css_units_none;
		m_is_predefined = false;
		return true;
	}
	return false;
}

string css_length::to_string() const
{
	if(m_is_predefined)
	{
		return "def(" + std::to_string(m_predef) + ")";
	}
	return std::to_string(m_value) + "{" + index_value(m_units, css_units_strings) + "}";
}

css_length css_length::predef_value(int val)
{
	css_length len;
	len.predef(val);
	return len;
}

} // namespace litehtml