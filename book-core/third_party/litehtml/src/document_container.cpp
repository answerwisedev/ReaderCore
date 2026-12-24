#include "utf8_strings.h"
#include "document_container.h"

const litehtml::string& litehtml::document_container::text_language() const
{
	static const string unknown = "und";
	return unknown;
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
