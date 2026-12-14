#include "num_cvt.h"
#include "utf8_strings.h"
#include <utility>
#include <vector>

static std::vector<char> latin_lower = { 'a', 'b', 'c', 'd', 'e', 'f', 'g', 'h', 'i', 'j', 'k', 'l', 'm', 'n', 'o', 'p', 'q', 'r', 's', 't', 'u', 'v', 'w', 'x', 'y', 'z' };
static std::vector<char> latin_upper = { 'A', 'B', 'C', 'D', 'E', 'F', 'G', 'H', 'I', 'J', 'K', 'L', 'M', 'N', 'O', 'P', 'Q', 'R', 'S', 'T', 'U', 'V', 'W', 'X', 'Y', 'Z' };
static std::vector<std::u32string> greek_lower = { U"α", U"β", U"γ", U"δ", U"ε", U"ζ", U"η", U"θ", U"ι", U"κ", U"λ", U"μ", U"ν", U"ξ", U"ο", U"π", U"ρ", U"σ", U"τ", U"υ", U"φ", U"χ", U"ψ", U"ω" };
static const std::vector<std::u32string> hiragana = {
	U"あ", U"い", U"う", U"え", U"お", U"か", U"き", U"く", U"け", U"こ", U"さ", U"し",
	U"す", U"せ", U"そ", U"た", U"ち", U"つ", U"て", U"と", U"な", U"に", U"ぬ", U"ね",
	U"の", U"は", U"ひ", U"ふ", U"へ", U"ほ", U"ま", U"み", U"む", U"め", U"も", U"や",
	U"ゆ", U"よ", U"ら", U"り", U"る", U"れ", U"ろ", U"わ", U"ゐ", U"ゑ", U"を", U"ん"
};
static const std::vector<std::u32string> hiragana_iroha = {
	U"い", U"ろ", U"は", U"に", U"ほ", U"へ", U"と", U"ち", U"り", U"ぬ", U"る", U"を",
	U"わ", U"か", U"よ", U"た", U"れ", U"そ", U"つ", U"ね", U"な", U"ら", U"む", U"う",
	U"ゐ", U"の", U"お", U"く", U"や", U"ま", U"け", U"ふ", U"こ", U"え", U"て", U"あ",
	U"さ", U"き", U"ゆ", U"め", U"み", U"し", U"ゑ", U"ひ", U"も", U"せ", U"す"
};
static const std::vector<std::u32string> katakana = {
	U"ア", U"イ", U"ウ", U"エ", U"オ", U"カ", U"キ", U"ク", U"ケ", U"コ", U"サ", U"シ",
	U"ス", U"セ", U"ソ", U"タ", U"チ", U"ツ", U"テ", U"ト", U"ナ", U"ニ", U"ヌ", U"ネ",
	U"ノ", U"ハ", U"ヒ", U"フ", U"ヘ", U"ホ", U"マ", U"ミ", U"ム", U"メ", U"モ", U"ヤ",
	U"ユ", U"ヨ", U"ラ", U"リ", U"ル", U"レ", U"ロ", U"ワ", U"ヰ", U"ヱ", U"ヲ", U"ン"
};
static const std::vector<std::u32string> katakana_iroha = {
	U"イ", U"ロ", U"ハ", U"ニ", U"ホ", U"ヘ", U"ト", U"チ", U"リ", U"ヌ", U"ル", U"ヲ",
	U"ワ", U"カ", U"ヨ", U"タ", U"レ", U"ソ", U"ツ", U"ネ", U"ナ", U"ラ", U"ム", U"ウ",
	U"ヰ", U"ノ", U"オ", U"ク", U"ヤ", U"マ", U"ケ", U"フ", U"コ", U"エ", U"テ", U"ア",
	U"サ", U"キ", U"ユ", U"メ", U"ミ", U"シ", U"ヱ", U"ヒ", U"モ", U"セ", U"ス"
};

static litehtml::string to_mapped_alpha(int num, const std::vector<char>& map)
{
	int dividend = num;
	litehtml::string out;
	int modulo;

	while (dividend > 0)
	{
		modulo = (dividend - 1) % map.size();
		out = map[modulo] + out;
		dividend = (int)((dividend - modulo) / map.size());
	}

	return out;
}

static litehtml::string to_mapped_alpha(int num, const std::vector<std::u32string>& map)
{
	int dividend = num;
	litehtml::string out;
	int modulo;

	while (dividend > 0)
	{
		modulo = (dividend - 1) % map.size();
		out = litehtml_from_utf32(map[modulo]).c_str() + out;
		dividend = (int)((dividend - modulo) / map.size());
	}

	return out;
}

static litehtml::string to_additive(int value, int lower, int upper,
	const std::vector<std::pair<int, const char*>>& symbols)
{
	if(value < lower || value > upper) return "";
	litehtml::string out;
	for(const auto& [weight, symbol] : symbols)
	{
		while(value >= weight)
		{
			out += symbol;
			value -= weight;
		}
	}
	return value == 0 ? out : "";
}

litehtml::string litehtml::num_cvt::to_latin_lower(int val)
{
	return to_mapped_alpha(val, latin_lower);
}

litehtml::string litehtml::num_cvt::to_latin_upper(int val)
{
	return to_mapped_alpha(val, latin_upper);
}

litehtml::string litehtml::num_cvt::to_greek_lower(int val)
{
	return to_mapped_alpha(val, greek_lower);
}

litehtml::string litehtml::num_cvt::to_roman_lower(int value)
{
	struct romandata_t { int value; const char* numeral; };
	const struct romandata_t romandata[] =
	{
		{ 1000, "m" }, { 900, "cm" },
		{ 500, "d" }, { 400, "cd" },
		{ 100, "c" }, { 90, "xc" },
		{ 50, "l" }, { 40, "xl" },
		{ 10, "x" }, { 9, "ix" },
		{ 5, "v" }, { 4, "iv" },
		{ 1, "i" },
		{ 0, nullptr } // end marker
	};

	litehtml::string result;
	for (const romandata_t* current = romandata; current->value > 0; ++current)
	{
		while (value >= current->value)
		{
			result += current->numeral;
			value -= current->value;
		}
	}
	return result;
}

litehtml::string litehtml::num_cvt::to_roman_upper(int value)
{
	struct romandata_t { int value; const char* numeral; };
	const struct romandata_t romandata[] =
	{
		{ 1000, "M" }, { 900, "CM" },
		{ 500, "D" }, { 400, "CD" },
		{ 100, "C" }, { 90, "XC" },
		{ 50, "L" }, { 40, "XL" },
		{ 10, "X" }, { 9, "IX" },
		{ 5, "V" }, { 4, "IV" },
		{ 1, "I" },
		{ 0, nullptr } // end marker
	};

	litehtml::string result;
	for (const romandata_t* current = romandata; current->value > 0; ++current)
	{
		while (value >= current->value)
		{
			result += current->numeral;
			value -= current->value;
		}
	}
	return result;
}

litehtml::string litehtml::num_cvt::to_cjk_ideographic(int value)
{
	// Legacy CSS cjk-ideographic is the informal ideographic counter used by
	// browsers for this range. Outside it the predefined style falls back to
	// decimal rather than emitting an unbounded additive representation.
	if(value < -9999 || value > 9999) return "";
	if(value == 0) return "\u96F6";
	string result;
	if(value < 0)
	{
		result = "\u8D1F";
		value = -value;
	}
	const char* digits[] = {"", "\u4E00", "\u4E8C", "\u4E09", "\u56DB",
		"\u4E94", "\u516D", "\u4E03", "\u516B", "\u4E5D"};
	const char* units[] = {"\u5343", "\u767E", "\u5341", ""};
	const int divisors[] = {1000, 100, 10, 1};
	bool emitted = false;
	bool pending_zero = false;
	for(int i = 0; i < 4; ++i)
	{
		const int digit = value / divisors[i] % 10;
		if(digit == 0)
		{
			if(emitted && value % divisors[i] != 0) pending_zero = true;
			continue;
		}
		if(pending_zero) { result += "\u96F6"; pending_zero = false; }
		// 10..19 omit the leading one: 十, 十一, ...
		if(!(i == 2 && digit == 1 && !emitted)) result += digits[digit];
		result += units[i];
		emitted = true;
	}
	return result;
}

litehtml::string litehtml::num_cvt::to_armenian(int value)
{
	static const std::vector<std::pair<int, const char*>> symbols = {
		{9000, "\u0554"}, {8000, "\u0553"}, {7000, "\u0552"}, {6000, "\u0551"},
		{5000, "\u0550"}, {4000, "\u054f"}, {3000, "\u054e"}, {2000, "\u054d"},
		{1000, "\u054c"}, {900, "\u054b"}, {800, "\u054a"}, {700, "\u0549"},
		{600, "\u0548"}, {500, "\u0547"}, {400, "\u0546"}, {300, "\u0545"},
		{200, "\u0544"}, {100, "\u0543"}, {90, "\u0542"}, {80, "\u0541"},
		{70, "\u0540"}, {60, "\u053f"}, {50, "\u053e"}, {40, "\u053d"},
		{30, "\u053c"}, {20, "\u053b"}, {10, "\u053a"}, {9, "\u0539"},
		{8, "\u0538"}, {7, "\u0537"}, {6, "\u0536"}, {5, "\u0535"},
		{4, "\u0534"}, {3, "\u0533"}, {2, "\u0532"}, {1, "\u0531"}
	};
	return to_additive(value, 1, 9999, symbols);
}

litehtml::string litehtml::num_cvt::to_georgian(int value)
{
	static const std::vector<std::pair<int, const char*>> symbols = {
		{10000, "\u10f5"}, {9000, "\u10f0"}, {8000, "\u10ef"}, {7000, "\u10f4"},
		{6000, "\u10ee"}, {5000, "\u10ed"}, {4000, "\u10ec"}, {3000, "\u10eb"},
		{2000, "\u10ea"}, {1000, "\u10e9"}, {900, "\u10e8"}, {800, "\u10e7"},
		{700, "\u10e6"}, {600, "\u10e5"}, {500, "\u10e4"}, {400, "\u10f3"},
		{300, "\u10e2"}, {200, "\u10e1"}, {100, "\u10e0"}, {90, "\u10df"},
		{80, "\u10de"}, {70, "\u10dd"}, {60, "\u10f2"}, {50, "\u10dc"},
		{40, "\u10db"}, {30, "\u10da"}, {20, "\u10d9"}, {10, "\u10d8"},
		{9, "\u10d7"}, {8, "\u10f1"}, {7, "\u10d6"}, {6, "\u10d5"},
		{5, "\u10d4"}, {4, "\u10d3"}, {3, "\u10d2"}, {2, "\u10d1"}, {1, "\u10d0"}
	};
	return to_additive(value, 1, 19999, symbols);
}

litehtml::string litehtml::num_cvt::to_hebrew(int value)
{
	static const std::vector<std::pair<int, const char*>> symbols = {
		{10000, "\u05d9\u05f3"}, {9000, "\u05d8\u05f3"}, {8000, "\u05d7\u05f3"},
		{7000, "\u05d6\u05f3"}, {6000, "\u05d5\u05f3"}, {5000, "\u05d4\u05f3"},
		{4000, "\u05d3\u05f3"}, {3000, "\u05d2\u05f3"}, {2000, "\u05d1\u05f3"},
		{1000, "\u05d0\u05f3"}, {400, "\u05ea"}, {300, "\u05e9"}, {200, "\u05e8"},
		{100, "\u05e7"}, {90, "\u05e6"}, {80, "\u05e4"}, {70, "\u05e2"},
		{60, "\u05e1"}, {50, "\u05e0"}, {40, "\u05de"}, {30, "\u05dc"},
		{20, "\u05db"}, {19, "\u05d9\u05d8"}, {18, "\u05d9\u05d7"},
		{17, "\u05d9\u05d6"}, {16, "\u05d8\u05d6"}, {15, "\u05d8\u05d5"},
		{10, "\u05d9"}, {9, "\u05d8"}, {8, "\u05d7"}, {7, "\u05d6"},
		{6, "\u05d5"}, {5, "\u05d4"}, {4, "\u05d3"}, {3, "\u05d2"},
		{2, "\u05d1"}, {1, "\u05d0"}
	};
	return to_additive(value, 1, 10999, symbols);
}

litehtml::string litehtml::num_cvt::to_hiragana(int value)
{
	return value > 0 ? to_mapped_alpha(value, hiragana) : "";
}

litehtml::string litehtml::num_cvt::to_hiragana_iroha(int value)
{
	return value > 0 ? to_mapped_alpha(value, hiragana_iroha) : "";
}

litehtml::string litehtml::num_cvt::to_katakana(int value)
{
	return value > 0 ? to_mapped_alpha(value, katakana) : "";
}

litehtml::string litehtml::num_cvt::to_katakana_iroha(int value)
{
	return value > 0 ? to_mapped_alpha(value, katakana_iroha) : "";
}
