#pragma once
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>
namespace bookcore::plaintext {
inline constexpr int chapter_rules_version = 1;
struct Chapter { std::string title, href, html; };
struct Limits { std::size_t source_bytes=64*1024*1024, chapter_bytes=64*1024*1024, total_bytes=128*1024*1024, chapters=10000; };
// Input is decoded UTF-8. Hosts retain ownership of the original TXT and choose
// its charset; generated XHTML is a disposable render cache, not an EPUB import.
// Matches Android PlainTextPublication and Harmony PlainTextMaterializer v1.
std::vector<Chapter> materialize(std::string_view utf8,const Limits& limits = {});
bool whitespace(char32_t value);
}
