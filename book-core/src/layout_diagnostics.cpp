#include "book/core/layout_diagnostics.h"

#include <string_view>

namespace bookcore::html {
namespace {
bool starts_with(std::string_view text, std::string_view prefix) {
    return text.substr(0, prefix.size()) == prefix;
}
bool contains(std::string_view text, std::string_view part) {
    return text.find(part) != std::string_view::npos;
}
// "Unsupported CSS value: text-justify: inter-word" -> "text-justify"
std::string property_after(std::string_view text, std::string_view prefix) {
    auto rest = text.substr(prefix.size());
    const auto colon = rest.find(':');
    if (colon != std::string_view::npos) rest = rest.substr(0, colon);
    while (!rest.empty() && rest.front() == ' ') rest.remove_prefix(1);
    while (!rest.empty() && rest.back() == ' ') rest.remove_suffix(1);
    return std::string(rest);
}
} // namespace

LayoutDiagnostic classify_warning(const std::string& warning) {
    LayoutDiagnostic result;
    result.message = warning;
    const std::string_view text = warning;
    constexpr std::string_view property = "Unsupported CSS property: ";
    constexpr std::string_view value = "Unsupported CSS value: ";
    if (starts_with(text, property)) {
        result.code = DiagnosticCode::StyleIgnored;
        result.handling = DiagnosticHandling::Ignored;
        result.subject = property_after(text, property);
    } else if (starts_with(text, value)) {
        result.code = DiagnosticCode::StyleIgnored;
        result.handling = DiagnosticHandling::Ignored;
        result.subject = property_after(text, value);
    } else if (contains(text, "budget exceeded") || contains(text, "limit reached") ||
               contains(text, "resource budget")) {
        result.code = DiagnosticCode::LimitReached;
        result.handling = DiagnosticHandling::Approximated;
    } else if ((starts_with(text, "Missing ") && contains(text, "image: ")) || contains(text, "stylesheet is empty or unavailable") ||
               contains(text, "unavailable SVG stylesheet") || contains(text, "CSS import skipped") ||
               contains(text, "SVG stylesheet import")) {
        result.code = DiagnosticCode::ResourceUnavailable;
        result.handling = DiagnosticHandling::Ignored;
    } else if (starts_with(text, "Font ") || contains(text, "font faces pending") ||
               contains(text, "font weight")) {
        result.code = DiagnosticCode::StyleApproximated;
        result.handling = DiagnosticHandling::Approximated;
        result.subject = "@font-face";
    } else {
        result.code = DiagnosticCode::StyleApproximated;
        result.handling = DiagnosticHandling::Approximated;
    }
    return result;
}

} // namespace bookcore::html
