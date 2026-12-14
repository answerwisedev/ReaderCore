#include "hyphenation.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <unordered_map>

namespace bookcore::html::data {
std::string_view en_us_patterns();
std::string_view en_us_exceptions();
}

namespace bookcore::html {
namespace {

int alphabet_index(char value)
{
    if (value == '.') return 0;
    if (value >= 'a' && value <= 'z') return value - 'a' + 1;
    return -1;
}

struct PatternNode {
    std::array<std::int32_t, 27> children{};
    std::vector<unsigned char> weights;
    PatternNode() { children.fill(-1); }
};

class EnglishPatterns {
public:
    EnglishPatterns()
    {
        nodes.emplace_back();
        parse_patterns(data::en_us_patterns());
        parse_exceptions(data::en_us_exceptions());
    }

    std::vector<std::size_t> breaks(const std::string& word) const
    {
        const auto exception = exceptions.find(word);
        if (exception != exceptions.end()) return exception->second;

        std::string padded = "." + word + ".";
        std::vector<unsigned char> scores(padded.size() + 1, 0);
        for (std::size_t start = 0; start < padded.size(); ++start)
        {
            std::int32_t node = 0;
            for (std::size_t cursor = start; cursor < padded.size(); ++cursor)
            {
                const int code = alphabet_index(padded[cursor]);
                if (code < 0) break;
                node = nodes[static_cast<std::size_t>(node)].children[static_cast<std::size_t>(code)];
                if (node < 0) break;
                const auto& weights = nodes[static_cast<std::size_t>(node)].weights;
                for (std::size_t i = 0; i < weights.size() && start + i < scores.size(); ++i)
                    scores[start + i] = std::max(scores[start + i], weights[i]);
            }
        }

        std::vector<std::size_t> result;
        // en-US declares left=2/right=3. In the padded word, the score at
        // index i+1 describes the boundary after i original letters.
        for (std::size_t i = 2; i + 3 <= word.size(); ++i)
            if ((scores[i + 1] & 1u) != 0) result.push_back(i);
        return result;
    }

private:
    std::vector<PatternNode> nodes;
    std::unordered_map<std::string, std::vector<std::size_t>> exceptions;

    void parse_patterns(std::string_view source)
    {
        std::size_t cursor = 0;
        while (cursor < source.size())
        {
            const auto end = source.find('\n', cursor);
            auto line = source.substr(cursor, end == std::string_view::npos ? source.size() - cursor : end - cursor);
            cursor = end == std::string_view::npos ? source.size() : end + 1;
            while (!line.empty() && (line.back() == '\r' || std::isspace(static_cast<unsigned char>(line.back()))))
                line.remove_suffix(1);
            while (!line.empty() && std::isspace(static_cast<unsigned char>(line.front())))
                line.remove_prefix(1);
            if (line.empty() || line.front() == '%') continue;

            std::int32_t node = 0;
            std::vector<unsigned char> weights(1, 0);
            for (char raw : line)
            {
                if (raw >= '0' && raw <= '9')
                {
                    weights.back() = static_cast<unsigned char>(raw - '0');
                    continue;
                }
                const char ch = static_cast<char>(std::tolower(static_cast<unsigned char>(raw)));
                const int code = alphabet_index(ch);
                if (code < 0) { node = -1; break; }
                auto& child = nodes[static_cast<std::size_t>(node)].children[static_cast<std::size_t>(code)];
                if (child < 0)
                {
                    const auto new_node = static_cast<std::int32_t>(nodes.size());
                    child = new_node;
                    nodes.emplace_back();
                    node = new_node;
                }
                else node = child;
                weights.push_back(0);
            }
            if (node >= 0) nodes[static_cast<std::size_t>(node)].weights = std::move(weights);
        }
    }

    void parse_exceptions(std::string_view source)
    {
        std::size_t cursor = 0;
        while (cursor < source.size())
        {
            const auto end = source.find('\n', cursor);
            auto line = source.substr(cursor, end == std::string_view::npos ? source.size() - cursor : end - cursor);
            cursor = end == std::string_view::npos ? source.size() : end + 1;
            std::string word;
            std::vector<std::size_t> points;
            for (char raw : line)
            {
                if (raw == '-') points.push_back(word.size());
                else if (raw >= 'A' && raw <= 'Z') word.push_back(static_cast<char>(raw - 'A' + 'a'));
                else if (raw >= 'a' && raw <= 'z') word.push_back(raw);
            }
            if (!word.empty()) exceptions.emplace(std::move(word), std::move(points));
        }
    }
};

const EnglishPatterns& english_patterns()
{
    static const EnglishPatterns patterns;
    return patterns;
}

bool english_language(const std::string& language)
{
    if (language.size() < 2) return false;
    const auto first = static_cast<char>(std::tolower(static_cast<unsigned char>(language[0])));
    const auto second = static_cast<char>(std::tolower(static_cast<unsigned char>(language[1])));
    return first == 'e' && second == 'n' &&
        (language.size() == 2 || language[2] == '-' || language[2] == '_');
}

}

std::vector<unsigned char> automatic_hyphen_breaks(
    const std::string& text, const std::string& language)
{
    std::vector<unsigned char> result(text.size(), 0);
    if (!english_language(language) || text.empty()) return result;

    std::size_t cursor = 0;
    while (cursor < text.size())
    {
        while (cursor < text.size() && !std::isalpha(static_cast<unsigned char>(text[cursor]))) ++cursor;
        const auto start = cursor;
        std::string word;
        std::vector<std::size_t> letter_ends;
        bool has_lowercase = false;
        while (cursor < text.size())
        {
            const auto ch = static_cast<unsigned char>(text[cursor]);
            if (std::isalpha(ch))
            {
                has_lowercase = has_lowercase || std::islower(ch);
                word.push_back(static_cast<char>(std::tolower(ch)));
                letter_ends.push_back(cursor);
                ++cursor;
            }
            else if (cursor + 1 < text.size() && ch == 0xc2 &&
                static_cast<unsigned char>(text[cursor + 1]) == 0xad)
            {
                cursor += 2; // Conditional SHY does not enter the dictionary word.
            }
            else break;
        }
        if (word.empty()) { cursor = std::max(cursor, start + 1); continue; }
        // Chromium/WebView deliberately leaves all-uppercase words intact.
        // Besides matching the platform reference this avoids surprising breaks
        // in headings and acronyms, while mixed/title case still uses the same
        // language patterns as lowercase prose.
        if (!has_lowercase) continue;
        for (const auto point : english_patterns().breaks(word))
        {
            if (point == 0 || point > letter_ends.size()) continue;
            result[letter_ends[point - 1]] = 1;
        }
    }
    return result;
}

}
