#include "html_fonts.h"
#include <litehtml/css_parser.h>
#include <litehtml/style.h>
#include <litehtml/html.h>
#include <cmath>
#include <algorithm>
#include <string_view>

namespace bookcore::html {
namespace {
std::string family_name(litehtml::css_token_vector tokens) {
    using namespace litehtml;
    remove_whitespace(tokens);
    if (tokens.size() == 1 && tokens[0].type == STRING) return tokens[0].str;
    std::string name;
    for (const auto& t : tokens) {
        if (t.type != IDENT) return {};
        if (!name.empty()) name += ' ';
        name += t.name;
    }
    return name;
}
std::optional<double> descriptor_weight(const litehtml::css_token& token) {
    if (token.type == litehtml::NUMBER && std::isfinite(token.n.number) &&
        token.n.number >= 1 && token.n.number <= 1000) return token.n.number;
    if (token.ident() == "normal") return 400;
    if (token.ident() == "bold") return 700;
    return std::nullopt;
}
std::optional<double> descriptor_width(const litehtml::css_token& token) {
    if (token.type == litehtml::PERCENTAGE && std::isfinite(token.n.number) &&
        token.n.number >= 0) return token.n.number;
    const auto name = token.ident();
    if (name == "normal") return 100;
    if (name == "ultra-condensed") return 50;
    if (name == "extra-condensed") return 62.5;
    if (name == "condensed") return 75;
    if (name == "semi-condensed") return 87.5;
    if (name == "semi-expanded") return 112.5;
    if (name == "expanded") return 125;
    if (name == "extra-expanded") return 150;
    if (name == "ultra-expanded") return 200;
    return std::nullopt;
}
}

std::optional<std::vector<UnicodeRange>> parse_unicode_ranges(const std::string& css, bool* limited) {
    if (limited) *limited = false;
    std::vector<UnicodeRange> ranges;
    std::size_t begin = 0;
    const auto whitespace = [](char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'; };
    const auto hex = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    while (begin <= css.size()) {
        if (ranges.size() == 256) { if (limited) *limited = true; return std::nullopt; }
        auto end = css.find(',', begin);
        if (end == std::string::npos) end = css.size();
        auto part = std::string_view(css).substr(begin, end - begin);
        while (!part.empty() && whitespace(part.front())) part.remove_prefix(1);
        while (!part.empty() && whitespace(part.back())) part.remove_suffix(1);
        if (part.size() < 3 || (part[0] != 'u' && part[0] != 'U') || part[1] != '+') return std::nullopt;
        part.remove_prefix(2);
        std::uint32_t first = 0, last = 0;
        std::size_t digits = 0;
        while (digits < part.size() && hex(part[digits]) >= 0) {
            if (digits == 6) return std::nullopt;
            first = first * 16 + static_cast<unsigned>(hex(part[digits++]));
        }
        last = first;
        auto at = digits;
        while (at < part.size() && part[at] == '?') {
            if (at == 6) return std::nullopt;
            first *= 16; last = last * 16 + 15; ++at;
        }
        if (at == 0) return std::nullopt;
        if (at < part.size()) {
            if (at != digits || part[at++] != '-') return std::nullopt;
            const auto start = at;
            last = 0;
            while (at < part.size() && hex(part[at]) >= 0) {
                if (at - start == 6) return std::nullopt;
                last = last * 16 + static_cast<unsigned>(hex(part[at++]));
            }
            if (at == start) return std::nullopt;
        }
        if (at != part.size() || first > last || last > 0x10ffff) return std::nullopt;
        ranges.push_back({first, last});
        if (end == css.size()) break;
        begin = end + 1;
    }
    std::sort(ranges.begin(), ranges.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    std::vector<UnicodeRange> normalized;
    for (const auto& range : ranges) {
        if (!normalized.empty() && range.first <= normalized.back().last + 1)
            normalized.back().last = std::max(normalized.back().last, range.last);
        else normalized.push_back(range);
    }
    return normalized;
}

std::vector<std::string> font_families(const std::string& css) {
    using namespace litehtml;
    std::vector<std::string> result;
    const auto tokens = normalize(css, f_componentize | f_remove_whitespace);
    for (const auto& part : parse_comma_separated_list(tokens)) {
        auto name = family_name(part);
        if (!name.empty()) result.push_back(std::move(name));
    }
    if (result.empty()) result.push_back("serif");
    return result;
}

std::optional<FontFace> parse_font_face(const litehtml::css_token_vector& tokens,
    const std::string& base, Platform& platform,
    const std::function<void(const std::string&)>& warn) {
    using namespace litehtml;
    raw_declaration::vector declarations;
    raw_rule::vector rules;
    css_parser(tokens).consume_style_block_contents(declarations, rules);
    FontFace face;
    // Descriptor cascade is last-valid-value wins. Defer unsupported warnings
    // until the block's effective values are known; an earlier pending value
    // must not poison a later supported override of that same descriptor.
    int weight_pending = 0; // 1: range, 2: fractional scalar; neither is silently rounded.
    bool style_pending = false;
    bool stretch_pending = false, unicode_pending = false;
    std::string stretch_descriptor = "font-stretch";
    for (const auto& d : declarations) {
        if (d.important) continue; // !important is invalid in font descriptors.
        auto value = d.value;
        remove_whitespace(value);
        const auto name = lowcase(d.name);
        if (name == "font-family") {
            const auto family = family_name(value);
            if (!family.empty()) face.family = family;
        } else if (name == "font-weight") {
            if (value.empty() || value.size() > 2) continue;
            const auto first = descriptor_weight(value[0]);
            if (!first || (value.size() == 2 && !descriptor_weight(value[1]))) continue;
            if (value.size() == 2) { weight_pending = 1; continue; }
            if (std::floor(*first) != *first) { weight_pending = 2; continue; }
            face.weight = static_cast<int>(*first);
            weight_pending = 0;
        } else if (name == "font-style" && !value.empty()) {
            const auto style = value[0].ident();
            if (style == "normal" && value.size() == 1) { face.italic = false; style_pending = false; }
            else if (style == "italic" && value.size() == 1) { face.italic = true; style_pending = false; }
            else if (style == "oblique") {
                if (value.size() > 3) continue;
                bool valid = true;
                for (std::size_t i = 1; i < value.size(); ++i) {
                    float angle = 0;
                    if (!parse_angle(value[i], angle) || !std::isfinite(angle) || angle < -90 || angle > 90)
                        valid = false;
                }
                if (!valid) continue;
                style_pending = true;
            }
        } else if (name == "unicode-range") {
            bool limited = false;
            std::string representation;
            for (const auto& token : d.value) {
                if (token.preceded_comment) representation += ' ';
                representation += token.get_repr();
            }
            if (const auto ranges = parse_unicode_ranges(representation, &limited)) {
                face.unicode_ranges = *ranges; unicode_pending = false;
            } else if (limited) unicode_pending = true;
        } else if (name == "font-stretch" || name == "font-width") {
            if (value.empty() || value.size() > 2) continue;
            const auto first = descriptor_width(value[0]);
            if (!first || (value.size() == 2 && !descriptor_width(value[1]))) continue;
            stretch_pending = *first != 100 || (value.size() == 2 && *descriptor_width(value[1]) != 100);
            stretch_descriptor = name;
        } else if (name == "src") {
            std::vector<FontSource> sources;
            for (const auto& entry : parse_comma_separated_list(value)) {
                if (entry.empty()) continue;
                if (sources.size() >= 64) { warn("Font source count limit reached"); break; }
                const auto& first = entry[0];
                if (first.type == CV_FUNCTION && lowcase(first.name) == "local" && entry.size() == 1) {
                    auto local = family_name(first.value);
                    if (!local.empty()) sources.push_back({std::move(local), true});
                    continue;
                }
                std::string url;
                if (!parse_url(first, url)) continue;
                bool supported = entry.size() == 1;
                if (entry.size() == 2 && entry[1].type == CV_FUNCTION && lowcase(entry[1].name) == "format") {
                    for (const auto& format : parse_comma_separated_list(entry[1].value)) {
                        if (format.size() == 1 && (format[0].type == STRING || format[0].type == IDENT)) {
                            const auto hint = lowcase(format[0].str);
                            if (hint == "truetype" || hint == "opentype" || hint == "woff" || hint == "woff2") supported = true;
                        }
                    }
                }
                if (!supported) { warn("Font format/technology pending"); continue; }
                // Collection/SVG fragments must not silently load a different face.
                if (url.find('#') != std::string::npos) { warn("Font URL fragment pending"); continue; }
                auto path = platform.resolve(url, base);
                if (!path.empty()) sources.push_back({std::move(path), false});
            }
            face.sources = std::move(sources);
        }
    }
    if (weight_pending == 1) warn("Variable font weight ranges pending");
    if (weight_pending == 2) warn("Fractional font weight descriptor pending");
    if (style_pending) warn("Distinct oblique font faces pending");
    if (unicode_pending) warn("Font Unicode range count limit reached");
    if (stretch_pending) warn("Font descriptor pending: " + stretch_descriptor);
    if (weight_pending || style_pending || unicode_pending || stretch_pending || face.family.empty())
        return std::nullopt;
    // Even an unavailable face shadows a same-named system family.
    return face;
}
}
