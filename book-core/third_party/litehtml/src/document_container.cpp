#include "utf8_strings.h"
#include "document_container.h"

const litehtml::string& litehtml::document_container::text_language() const
{
	static const string unknown = "und";
	return unknown;
}

void litehtml::document_container::split_text(const char* text, const std::function<void(const char*)>& on_word, const std::function<void(const char*)>& on_space)
{
	std::u32string str;
	std::u32string str_in = (const char32_t*)utf8_to_utf32(text);
	for (auto c : str_in)
	{
		if (c <= ' ' && (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'))
		{
			if (!str.empty())
			{
				on_word(utf32_to_utf8(str));
				str.clear();
			}
			str += c;
			on_space(utf32_to_utf8(str));
			str.clear();
		}
		// CJK character range
		else if (c >= 0x4E00 && c <= 0x9FCC)
		{
			if (!str.empty())
			{
				on_word(utf32_to_utf8(str));
				str.clear();
			}
			str += c;
			on_word(utf32_to_utf8(str));
			str.clear();
		}
		else
		{
			str += c;
		}
	}
	if (!str.empty())
	{
		on_word(utf32_to_utf8(str));
	}
}

std::vector<litehtml::string> litehtml::document_container::grapheme_clusters(const string& text)
{
	std::vector<string> result;
	std::u32string input = (const char32_t*) utf8_to_utf32(text.c_str());
	for (char32_t codepoint : input)
	{
		std::u32string one(1, codepoint);
		result.emplace_back(utf32_to_utf8(one));
	}
	return result;
}
