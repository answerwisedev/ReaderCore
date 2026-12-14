#if defined(NDEBUG)
#error "Unicode range tests require assertions"
#endif
#include "../src/html_fonts.h"
#include <cassert>
#include <string>

int main() {
    using bookcore::html::parse_unicode_ranges;
    using bookcore::UnicodeRange;
    const auto merged = parse_unicode_ranges(" u+0050-0069, U+69, U+30??, U+3000-3100, U+20000-2A6DF ");
    assert(merged);
    const std::vector<UnicodeRange> expected{{0x50, 0x69}, {0x3000, 0x3100}, {0x20000, 0x2a6df}};
    assert(*merged == expected && bookcore::valid_unicode_ranges(*merged));
    assert(bookcore::unicode_contains(*merged, U'W'));
    assert(bookcore::unicode_contains(*merged, char32_t{0x20000}));
    assert(!bookcore::unicode_contains(*merged, U'A'));
    assert(!bookcore::unicode_contains(*merged, char32_t{0x3101}));
    assert(parse_unicode_ranges("U+?????")->front().last == 0xfffff);
    assert(parse_unicode_ranges("U+10????")->front().last == 0x10ffff);
    for (const auto css : {"", "U+", "U+6?9", "U+??????", "U+11????", "U+110000", "U+57-56",
        "U+0-110000", "U +57", "U+ 57", "U+57,", "U+57,U+oops", "U+0000057", "U+57-", "U+-57"})
        assert(!parse_unicode_ranges(css));
    std::string bounded;
    for (int i = 0; i < 256; ++i) bounded += (i ? ",U+57" : "U+57");
    assert(parse_unicode_ranges(bounded));
    assert(!parse_unicode_ranges(bounded + ",U+57"));
    bool limited = false;
    assert(!parse_unicode_ranges(bounded + ",U+57", &limited) && limited);
    assert(!parse_unicode_ranges("U+oops", &limited) && !limited);
    assert(!bookcore::valid_unicode_ranges(std::vector<UnicodeRange>{{0, 0x7f}, {0x80, 0xff}}));
}
