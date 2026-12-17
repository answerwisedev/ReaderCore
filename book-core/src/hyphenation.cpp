#include "hyphenation.h"

#include <graphemebreak.h>
#include <wordbreak.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <map>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace bookcore::html::data {
using Sources = std::pair<std::string_view, std::string_view>;
Sources en_us();
Sources de_1996();
Sources fr();
Sources es();
Sources it();
Sources pt();
}

namespace bookcore::html {
namespace {

// Validate before passing text to libunibreak, which expects complete UTF-8
// sequences. Use the same scalar decoder on original text and pattern files.
constexpr char32_t invalid = 0x110000;
char32_t next_scalar(std::string_view text, std::size_t& i)
{
    const auto first = static_cast<unsigned char>(text[i++]);
    if (first < 0x80) return first;
    if (first < 0xc2 || first > 0xf4) return invalid;
    const auto extra = first < 0xe0 ? 1u : first < 0xf0 ? 2u : 3u;
    if (extra > text.size() - i) return invalid;
    char32_t cp = first & (0x3fu >> extra);
    for (unsigned n = 0; n < extra; ++n) {
        const auto byte = static_cast<unsigned char>(text[i++]);
        if ((byte & 0xc0) != 0x80) return invalid;
        cp = (cp << 6) | (byte & 0x3f);
    }
    if ((extra == 2 && cp < 0x800) || (extra == 3 && cp < 0x10000) ||
        (cp >= 0xd800 && cp <= 0xdfff) || cp > 0x10ffff) return invalid;
    return cp;
}

// Only fold letters from the supported Latin alphabets. In particular, sharp
// s is a single dictionary character. Never expand it to two source positions.
char32_t lower(char32_t c)
{
    if ((c >= 'A' && c <= 'Z') || (c >= 0xc0 && c <= 0xde && c != 0xd7)) return c + 32;
    if (c == 0x178) return 0xff;   // Y with diaeresis
    if (c == 0x152) return 0x153;  // OE
    if (c == 0x1e9e) return 0xdf;  // capital sharp s
    return c;
}

bool latin(char32_t c)
{
    return (c >= 'a' && c <= 'z') || (c >= 0xdf && c <= 0xff && c != 0xf7) || c == 0x153;
}

// All decomposable characters in these pattern alphabets consist of a single
// ASCII base and one mark. Reject other combinations as a unit rather than
// dropping a mark or breaking on either side of it.
char32_t compose(char32_t base, char32_t mark)
{
    struct Pair { char32_t base, mark, composed; };
    static constexpr Pair pairs[] = {
        {'a', 0x300, 0xe0}, {'a', 0x301, 0xe1}, {'a', 0x302, 0xe2},
        {'a', 0x303, 0xe3}, {'a', 0x308, 0xe4}, {'a', 0x30a, 0xe5},
        {'c', 0x327, 0xe7}, {'e', 0x300, 0xe8}, {'e', 0x301, 0xe9},
        {'e', 0x302, 0xea}, {'e', 0x308, 0xeb}, {'i', 0x300, 0xec},
        {'i', 0x301, 0xed}, {'i', 0x302, 0xee}, {'i', 0x308, 0xef},
        {'n', 0x303, 0xf1}, {'o', 0x300, 0xf2}, {'o', 0x301, 0xf3},
        {'o', 0x302, 0xf4}, {'o', 0x303, 0xf5}, {'o', 0x308, 0xf6},
        {'u', 0x300, 0xf9}, {'u', 0x301, 0xfa}, {'u', 0x302, 0xfb},
        {'u', 0x308, 0xfc}, {'y', 0x301, 0xfd}, {'y', 0x308, 0xff},
    };
    for (const auto& p : pairs) if (p.base == base && p.mark == mark) return p.composed;
    return invalid;
}

constexpr std::size_t max_letters = 256;
constexpr std::size_t min_left = 2;

struct Word {
    // Two padding dots anchor start/end patterns, e.g. ".ab" and "ab.".
    std::array<char32_t, max_letters + 2> padded;
    std::array<std::size_t, max_letters> byte_ends;
    std::size_t size = 0;

    bool read(std::string_view text, const std::vector<char>& graphemes,
              std::size_t begin, std::size_t end, bool apostrophes)
    {
        bool has_lower = false;
        size = 0;
        padded[0] = '.';
        while (begin < end) {
            if (size == max_letters) return false;
            const auto cp = next_scalar(text, begin);
            auto c = lower(cp);
            if (latin(c)) {
                has_lower |= cp == c;
                if (graphemes[begin - 1] != GRAPHEMEBREAK_BREAK) {
                    if (begin >= end) return false;
                    c = compose(c, next_scalar(text, begin));
                    if (c == invalid) return false;
                }
            } else if (!apostrophes || (c != '\'' && c != 0x2019)) {
                // Includes explicit SHY, mixed-script words and identifiers.
                return false;
            }
            if (graphemes[begin - 1] != GRAPHEMEBREAK_BREAK) return false;
            byte_ends[size++] = begin - 1;
            padded[size] = c;
        }
        padded[size + 1] = '.';
        return has_lower;
    }
};

// Sparse child/sibling indexes and a shared weights arena avoid allocating a
// vector or an alphabet-sized child table per node. Zero is the root/sentinel.
struct Node {
    char32_t scalar;
    std::uint32_t child = 0, sibling = 0, weights = 0;
};

class Dictionary {
    std::vector<Node> nodes{{0}};
    std::vector<unsigned char> weights{0};
    std::map<std::u32string, std::vector<std::size_t>, std::less<>> exceptions;

    std::uint32_t find(std::uint32_t parent, char32_t cp) const
    {
        auto n = nodes[parent].child;
        while (n && nodes[n].scalar != cp) n = nodes[n].sibling;
        return n;
    }

    static std::string_view line(std::string_view& source)
    {
        const auto end = source.find('\n');
        auto result = source.substr(0, end);
        source.remove_prefix(result.size() + (end != std::string_view::npos));
        if (result.ends_with('\r')) result.remove_suffix(1);
        return result;
    }

    void pattern(std::string_view value)
    {
        std::array<unsigned char, 64> scores{};
        std::size_t length = 1;
        std::uint32_t n = 0;
        for (std::size_t i = 0; i < value.size();) {
            const auto c = next_scalar(value, i);
            if (c >= '0' && c <= '9') {
                scores[length - 1] = static_cast<unsigned char>(c - '0');
                continue;
            }
            if (c == invalid || ++length > scores.size())
                throw std::logic_error("Invalid bundled hyphenation pattern");
            auto child = find(n, c);
            if (!child) {
                child = static_cast<std::uint32_t>(nodes.size());
                nodes.push_back({c, 0, nodes[n].child});
                nodes[n].child = child;
            }
            n = child;
        }
        nodes[n].weights = static_cast<std::uint32_t>(weights.size());
        weights.push_back(static_cast<unsigned char>(length));
        weights.insert(weights.end(), scores.begin(), scores.begin() + length);
    }

public:
    explicit Dictionary(data::Sources source)
    {
        auto [patterns, overrides] = source;
        while (!patterns.empty()) {
            const auto value = line(patterns);
            if (!value.empty()) pattern(value);
        }
        while (!overrides.empty()) {
            const auto value = line(overrides);
            std::u32string key;
            std::vector<std::size_t> points;
            for (std::size_t i = 0; i < value.size();) {
                const auto c = next_scalar(value, i);
                if (c == '-') points.push_back(key.size());
                else key.push_back(lower(c));
            }
            if (!key.empty()) exceptions.emplace(std::move(key), std::move(points));
        }
    }

    void mark(const Word& word, std::size_t min_right, std::vector<unsigned char>& result) const
    {
        const std::u32string_view key(word.padded.data() + 1, word.size);
        if (const auto it = exceptions.find(key); it != exceptions.end()) {
            // An exception with no hyphens explicitly prohibits all breaks.
            for (const auto point : it->second)
                if (point >= min_left && point + min_right <= word.size)
                    result[word.byte_ends[point - 1]] = 1;
            return;
        }
        std::array<unsigned char, max_letters + 3> scores{};
        for (std::size_t start = 0; start < word.size + 2; ++start) {
            std::uint32_t n = 0;
            for (auto i = start; i < word.size + 2; ++i) {
                n = find(n, word.padded[i]);
                if (!n) break;
                const auto offset = nodes[n].weights;
                for (std::size_t j = 0; j < weights[offset]; ++j) {
                    auto& score = scores[start + j];
                    score = std::max(score, weights[offset + 1 + j]);
                }
            }
        }
        for (auto i = min_left; i + min_right <= word.size; ++i)
            if (scores[i + 1] & 1u) result[word.byte_ends[i - 1]] = 1;
    }
};

template <auto source>
const Dictionary& dictionary()
{
    // Thread-safe on first use. No other language's trie is constructed.
    static const Dictionary value(source());
    return value;
}

struct Language {
    std::string_view tag;
    const Dictionary& (*load)();
    std::size_t right;
    bool apostrophes;
};

const Language* lookup(std::string_view language)
{
    static constexpr Language languages[] = {
        {"en", dictionary<data::en_us>, 3, false},
        {"de", dictionary<data::de_1996>, 2, false},
        {"fr", dictionary<data::fr>, 2, true},
        {"es", dictionary<data::es>, 2, false},
        {"it", dictionary<data::it>, 2, true},
        {"pt", dictionary<data::pt>, 3, false},
    };
    if (language.size() < 2 || (language.size() > 2 && language[2] != '-' && language[2] != '_'))
        return nullptr;
    for (const auto& l : languages)
        if (lower(static_cast<unsigned char>(language[0])) == static_cast<char32_t>(l.tag[0]) &&
            lower(static_cast<unsigned char>(language[1])) == static_cast<char32_t>(l.tag[1])) return &l;
    return nullptr;
}

}

std::vector<unsigned char> automatic_hyphen_breaks(
    const std::string& text, const std::string& language)
{
    std::vector<unsigned char> result(text.size(), 0);
    const auto* lang = lookup(language);
    if (!lang || text.size() < min_left + lang->right) return result;
    for (std::size_t i = 0; i < text.size();)
        if (next_scalar(text, i) == invalid) return result;

    const auto* input = reinterpret_cast<const utf8_t*>(text.data());
    std::vector<char> words(text.size()), graphemes(text.size());
    set_wordbreaks_utf8(input, text.size(), nullptr, words.data());
    set_graphemebreaks_utf8(input, text.size(), nullptr, graphemes.data());
    Word word;
    std::size_t begin = 0;
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (words[i] != WORDBREAK_BREAK || graphemes[i] != GRAPHEMEBREAK_BREAK) continue;
        if (i + 1 - begin >= min_left + lang->right &&
            word.read(text, graphemes, begin, i + 1, lang->apostrophes) &&
            word.size >= min_left + lang->right)
            lang->load().mark(word, lang->right, result);
        begin = i + 1;
    }
    return result;
}

}
