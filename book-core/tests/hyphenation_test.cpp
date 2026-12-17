#include "../src/hyphenation.h"

#include <cassert>
#include <string>
#include <thread>
#include <vector>

namespace {

using bookcore::html::automatic_hyphen_breaks;

// '|' specifies a break after the preceding UTF-8 byte. Checking the full mask
// also catches stray opportunities inside a code point or combining sequence.
void check(const std::string& language, const std::string& marked)
{
    std::vector<unsigned char> expected;
    std::string source;
    for (const char byte : marked) {
        if (byte == '|') {
            assert(!expected.empty());
            expected.back() = 1;
        } else {
            source += byte;
            expected.push_back(0);
        }
    }
    const auto actual = automatic_hyphen_breaks(source, language);
    assert(actual == expected);
}

}

int main()
{
    // Concurrent first access to the same and different language tables.
    std::vector<std::thread> threads;
    for (int i = 0; i < 4; ++i) {
        threads.emplace_back([] { check("DE_de", "Do|nau|dampf|schiff|fahrts|ge|sell|schaft"); });
        threads.emplace_back([] { check("pt-BR", "in|for|ma|ção"); });
    }
    for (auto& thread : threads) thread.join();

    check("en", "hy|phen|ation, Pre|lim|i|nary!");
    check("EN-us", "as|so|ciate oblig|a|tory ta|ble");
    check("en-Latn-US", "present presents project projects");
    check("en_GB", "ex|tra|or|di|nary");
    check("de-1996", "Stra|ßen|bahn Stra|ẞen|bahn Sil|ben|tren|nung");
    check("fr-CA", "L’Élec|tri|ci|té l'élec|tri|ci|té œno|lo|gie fran|çais");
    check("es-MX", "in|for|ma|ción ex|tra|or|di|na|rio ma|ña|na");
    check("it", "il|lu|stra|zio|ne l’im|pe|ra|to|re cit|tà");
    check("pt-PT", "por|tu|guês or|ga|ni|za|ção soft|ware hard|ware");
    check("pt", "gato casa"); // Portuguese 2/3 minima suppress these splits.

    check("de", "👨‍👩‍👧‍👦Bü|cher|re|gal—Bu\u0308|cher|re|gal!");
    check("de", "Bü|ro Bu\u0308|ro");
    check("fr", "dé|ve|lop|pe|ment de\u0301|ve|lop|pe|ment");
    check("es", "es|pa|ñol es|pa|n\u0303ol");
    check("pt", "in|for|ma|c\u0327a\u0303o");
    check("fr", "ré\u0301volutionnaire"); // Unsupported mark sequence stays intact.
    check("de", "BÜCHERREGAL EBOOK Silbentrennung123 Silbentrennung_Editor");
    check("en", "ex\u00adtraordinary hy|phen|ation"); // SHY is author-controlled.
    check("en", "hyphenation3 hyphenation_test");
    check("en", "");
    check("en", "a");
    for (const auto* locale : {"", "und", "eng", "deutsch", "zh-Hans", "x-en"})
        check(locale, "hyphenation Silbentrennung");

    // Reject malformed input before handing it to Unicode segmentation.
    for (const auto* bad : {"\x80", "\xc0\xaf", "\xed\xa0\x80", "\xf4\x90\x80\x80",
                             "\xe2\x28\xa1", "\xe2\x82", "\xf0"})
        check("en", std::string("hyphenation ") + bad);
    check("de", std::string(256, 'a') + " Sil|ben|tren|nung");
    check("de", std::string(4096, 'a') + "Silbentrennung Bü|cher|re|gal");
}
