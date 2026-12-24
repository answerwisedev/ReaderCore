#include "html_page_list.h"
#include <litehtml/element.h>
#include <litehtml/num_cvt.h>
#include <algorithm>
#include <utility>

namespace bookcore::html::typeset {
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

ListMarker::Shape list_marker_shape(litehtml::list_style_type type) {
    switch (type) {
    case litehtml::list_style_type_disc: return ListMarker::Shape::Disc;
    case litehtml::list_style_type_circle: return ListMarker::Shape::Circle;
    case litehtml::list_style_type_square: return ListMarker::Shape::Square;
    default: return ListMarker::Shape::None;
    }
}

std::string format_counter(litehtml::list_style_type type, int index) {
    namespace cvt = litehtml::num_cvt;
    // Counters without a representation are decimal (CSS Counter Styles 3).
    const auto counter = [&](const std::string& value) { return value.empty() ? std::to_string(index) : value; };
    const bool roman = index > 0 && index < 4000;
    switch (type) {
    case litehtml::list_style_type_none: return {};
    case litehtml::list_style_type_disc: return "\u2022";
    case litehtml::list_style_type_circle: return "\u25e6";
    case litehtml::list_style_type_square: return "\u25aa";
    case litehtml::list_style_type_decimal_leading_zero:
        return counter(index > -10 && index < 10 ? (index < 0 ? "-0" : "0") + std::to_string(std::abs(index)) : "");
    case litehtml::list_style_type_lower_alpha:
    case litehtml::list_style_type_lower_latin: return counter(index > 0 ? cvt::to_latin_lower(index) : "");
    case litehtml::list_style_type_upper_alpha:
    case litehtml::list_style_type_upper_latin: return counter(index > 0 ? cvt::to_latin_upper(index) : "");
    case litehtml::list_style_type_lower_greek: return counter(index > 0 ? cvt::to_greek_lower(index) : "");
    case litehtml::list_style_type_lower_roman: return counter(roman ? cvt::to_roman_lower(index) : "");
    case litehtml::list_style_type_upper_roman: return counter(roman ? cvt::to_roman_upper(index) : "");
    case litehtml::list_style_type_armenian: return counter(cvt::to_armenian(index));
    case litehtml::list_style_type_georgian: return counter(cvt::to_georgian(index));
    case litehtml::list_style_type_hebrew: return counter(cvt::to_hebrew(index));
    case litehtml::list_style_type_hiragana: return counter(cvt::to_hiragana(index));
    case litehtml::list_style_type_hiragana_iroha: return counter(cvt::to_hiragana_iroha(index));
    case litehtml::list_style_type_katakana: return counter(cvt::to_katakana(index));
    case litehtml::list_style_type_katakana_iroha: return counter(cvt::to_katakana_iroha(index));
    case litehtml::list_style_type_cjk_ideographic: return counter(cvt::to_cjk_ideographic(index));
    default: return counter("");
    }
}

std::string format_list_marker(litehtml::list_style_type type, int index) {
    if (type == litehtml::list_style_type_none || list_marker_shape(type) != ListMarker::Shape::None) return {};
    return format_counter(type, index) + (type == litehtml::list_style_type_cjk_ideographic ? "\u3001" : ".");
}

} // namespace bookcore::html::typeset
