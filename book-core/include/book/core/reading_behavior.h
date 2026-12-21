#pragma once

#include <algorithm>
#include <cstdint>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace bookcore::reading {

// Page numbers are zero-based in reading order. The canvas mirrors slots
// for RTL. The leading slot is empty when the spine starts on the other side.
struct Spread {
    int first, slot, previous, next;
};
inline Spread spread(int page, int count, int columns = 2, int leading = 0) {
    if (count < 1 || count > 10000000 || page < 0 || page >= count ||
        columns < 1 || columns > 2 || leading < 0 || leading >= columns)
        throw std::invalid_argument("Invalid spread");
    const int slot = (page + leading) % columns;
    const int base = page - slot;
    const int first = std::max(0, base);
    return {first, slot, first ? std::max(0, base-columns) : -1,
            base+columns < count ? base+columns : -1};
}

// Half-open UTF-16 offsets. Sentence grouping does not change DOM text;
// applications map these offsets to UTF-8 anchors and choose a local voice.
struct Utterance { std::size_t start, end; };

inline std::vector<Utterance> utterances(std::u16string_view text, std::size_t limit = 220) {
    if (limit < 2 || limit > 1500) throw std::invalid_argument("Invalid speech limit");
    constexpr std::u16string_view stops = u"。！？!?\n\r";
    constexpr std::u16string_view quotes = u"\"”’」』）)]";
    constexpr std::u16string_view clauses = u"，,；;：";
    const auto space = [](char16_t c) {
        return (c >= 9 && c <= 13) || c == 32 || c == 160 || c == 0x1680 ||
               (c >= 0x2000 && c <= 0x200a) || c == 0x2028 || c == 0x2029 ||
               c == 0x202f || c == 0x205f || c == 0x3000 || c == 0xfeff;
    };
    const auto digit = [](char16_t c) { return c >= u'0' && c <= u'9'; };
    std::vector<Utterance> result;
    for (std::size_t start = 0; start < text.size();) {
        while (start < text.size() && space(text[start])) ++start;
        if (start == text.size()) break;
        auto end = start, clause = start, word = start;
        bool terminated = false;
        while (end < text.size() && end - start < limit) {
            const auto c = text[end];
            const bool pair = c >= 0xd800 && c <= 0xdbff && end+1 < text.size() &&
                              text[end+1] >= 0xdc00 && text[end+1] <= 0xdfff;
            if (pair && end+2-start > limit) break;
            end += pair ? 2 : 1;
            const bool numeric = c == u',' && end > 1 && end < text.size() &&
                                 digit(text[end-2]) && digit(text[end]);
            if (!numeric && clauses.find(c) != clauses.npos) clause = end;
            if (space(c)) word = end;
            if (stops.find(c) != stops.npos || (c == u'.' && (end == text.size() ||
                    space(text[end]) || quotes.find(text[end]) != quotes.npos))) {
                terminated = true;
                while (end < text.size() && end-start < limit &&
                       (quotes.find(text[end]) != quotes.npos ||
                        (stops.find(text[end]) != stops.npos && !space(text[end])))) ++end;
                break;
            }
        }
        if (!terminated && end < text.size()) {
            if (clause > start) end = clause;
            else if (word > start) end = word;
        }
        auto trimmed = end;
        while (trimmed > start && space(text[trimmed-1])) --trimmed;
        if (trimmed > start) {
            if (result.size() == 100000) throw std::length_error("Too many speech ranges");
            result.push_back({start, trimmed});
        }
        start = end;
    }
    return result;
}
} // namespace bookcore::reading
