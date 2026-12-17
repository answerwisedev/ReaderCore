#include "html_flow_list.h"
#include "html_flow_model.h"
#include <litehtml/element.h>
#include <algorithm>
#include <array>
#include <utility>

namespace bookcore::html::flow {
namespace {

struct MarkerFallback {
    std::string_view primary;
    struct Candidate {
        std::uint32_t codepoint;
        std::string_view utf8;
    };
    std::array<Candidate, 4> chain;
};

constexpr std::array<MarkerFallback, 3> bullet_fallbacks{{
    {"\u2022", {{{0x2022, "\u2022"}, {0x25CF, "\u25CF"}, {'*', "*"}, {'-', "-"}}}},
    {"\u25E6", {{{0x25E6, "\u25E6"}, {0x25CB, "\u25CB"}, {'o', "o"}, {'-', "-"}}}},
    {"\u25AA", {{{0x25AA, "\u25AA"}, {0x25A0, "\u25A0"}, {0x2022, "\u2022"}, {'-', "-"}}}},
}};

std::string format_alpha(int n, char base) {
    if (n <= 0) return std::to_string(n) + ".";
    std::string s;
    while (n > 0) {
        --n;
        s.push_back(static_cast<char>(base + (n % 26)));
        n /= 26;
    }
    std::reverse(s.begin(), s.end());
    s.push_back('.');
    return s;
}

std::string format_roman(int n, bool upper) {
    if (n <= 0 || n >= 4000) return std::to_string(n) + ".";
    static constexpr std::pair<int, const char*> table[] = {
        {1000, "m"}, {900, "cm"}, {500, "d"}, {400, "cd"}, {100, "c"}, {90, "xc"},
        {50, "l"}, {40, "xl"}, {10, "x"}, {9, "ix"}, {5, "v"}, {4, "iv"}, {1, "i"}
    };
    std::string out;
    for (const auto& [val, sym] : table) {
        while (n >= val) { out += sym; n -= val; }
    }
    if (upper) for (char& c : out) c = static_cast<char>(c - 'a' + 'A');
    out.push_back('.');
    return out;
}

std::string format_cjk(int n) {
    if (n <= 0 || n > 9999) return std::to_string(n) + "\u3001";
    static constexpr const char* digits[] = {
        "", "\u4e00", "\u4e8c", "\u4e09", "\u56db",
        "\u4e94", "\u516d", "\u4e03", "\u516b", "\u4e5d"
    };
    static constexpr const char* units[] = {"", "\u5341", "\u767e", "\u5343"};
    static constexpr int divisors[] = {1000, 100, 10, 1};
    std::string out;
    for (int i = 0; i < 4; ++i) {
        const int d = (n / divisors[i]) % 10;
        if (!d) continue;
        if (!(d == 1 && i == 2 && out.empty())) out += digits[d];
        out += units[3 - i];
    }
    out += "\u3001";
    return out;
}

} // namespace

std::optional<int> parse_int_attr(const litehtml::element& el, const char* attr) {
    const auto* raw = el.get_attr(attr);
    if (!raw) return std::nullopt;
    std::string_view sv(raw);
    while (!sv.empty() && whitespace(sv.substr(0, 1))) sv.remove_prefix(1);
    if (sv.empty()) return std::nullopt;
    bool neg = false;
    if (sv.front() == '-' || sv.front() == '+') {
        neg = sv.front() == '-';
        sv.remove_prefix(1);
    }
    if (sv.empty() || sv.front() < '0' || sv.front() > '9') return std::nullopt;
    long long value = 0;
    while (!sv.empty() && sv.front() >= '0' && sv.front() <= '9') {
        value = std::min(1000000000LL, value * 10 + (sv.front() - '0'));
        sv.remove_prefix(1);
    }
    return static_cast<int>(neg ? -value : value);
}

std::string format_list_marker(litehtml::list_style_type type, int index) {
    switch (type) {
    case litehtml::list_style_type_none: return {};
    case litehtml::list_style_type_disc: return "\u2022";
    case litehtml::list_style_type_circle: return "\u25E6";
    case litehtml::list_style_type_square: return "\u25AA";
    case litehtml::list_style_type_decimal_leading_zero:
        return (index >= 0 && index < 10 ? "0" : "") + std::to_string(index) + ".";
    case litehtml::list_style_type_lower_alpha:
    case litehtml::list_style_type_lower_latin: return format_alpha(index, 'a');
    case litehtml::list_style_type_upper_alpha:
    case litehtml::list_style_type_upper_latin: return format_alpha(index, 'A');
    case litehtml::list_style_type_lower_roman: return format_roman(index, false);
    case litehtml::list_style_type_upper_roman: return format_roman(index, true);
    case litehtml::list_style_type_cjk_ideographic: return format_cjk(index);
    default: return std::to_string(index) + ".";
    }
}

void register_list_marker_fallbacks(std::string_view marker,
                                    std::unordered_set<std::string_view>& allowed) {
    if (marker.empty()) return;
    allowed.insert(marker);
    for (const auto& entry : bullet_fallbacks) {
        if (entry.primary != marker) continue;
        for (const auto& c : entry.chain) allowed.insert(c.utf8);
        return;
    }
}

std::string_view resolve_list_marker_glyph(std::string_view marker,
                                           std::span<const text::FontFace> faces) {
    for (const auto& entry : bullet_fallbacks) {
        if (entry.primary != marker) continue;
        for (const auto& c : entry.chain) {
            if (std::ranges::any_of(faces, [cp = c.codepoint](const auto& f) {
                    return f.has_glyph(cp);
                }))
                return c.utf8;
        }
        return entry.chain.back().utf8;
    }
    return marker;
}

} // namespace bookcore::html::flow
