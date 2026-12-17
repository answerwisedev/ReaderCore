#include "epub_svg_styles.h"
#include "epub_xml.h"
#include "utf8_validation.h"

#include <litehtml/css_tokenizer.h>

#include <unordered_set>

namespace bookcore::epub::detail {
namespace {
using View = std::string_view;
constexpr std::size_t max_size = 4 * 1024 * 1024;

// Parse one leading import with the same URL and string tokenizer used
// by the chapter renderer. Bound each directive before tokenization.
View take_rule(View& css) {
    char quote = 0;
    unsigned depth = 0;
    for (std::size_t i = 0; i < css.size() && i < 8192; ++i) {
        auto ch = css[i];
        if (ch == '\\') ++i;
        else if (quote) {
            if (ch == quote) quote = 0;
        } else if (ch == '\'' || ch == '"') quote = ch;
        else if (ch == '/' && css.substr(i, 2) == "/*") {
            auto end = css.find("*/", i + 2);
            if (end == View::npos) break;
            i = end + 1;
        } else if (ch == '{') return {};
        else if (ch == '(') ++depth;
        else if (ch == ')' && depth) --depth;
        else if (!depth && ch == ';') {
            auto rule = css.substr(0, i);
            css.remove_prefix(i + 1);
            return rule;
        }
    }
    if (!quote && !depth && css.size() <= 8192) {
        const auto last = css;
        css = {};
        return last;
    }
    return {};
}

std::optional<std::string> reference(View rule) {
    using namespace litehtml;
    const auto tokens = tokenize(std::string(rule));
    std::size_t i = 0;
    const auto take = [&](css_token_type type) {
        while (i < tokens.size() && tokens[i].type == WHITESPACE) ++i;
        if (i == tokens.size() || tokens[i].type != type) return false;
        ++i;
        return true;
    };
    if (!take(AT_KEYWORD) || !xml::ascii_equal(tokens[i-1].name, "import")) return {};
    std::string path;
    if (take(STRING) || take(URL)) path = tokens[i-1].str;
    else if (take(FUNCTION) && xml::ascii_equal(tokens[i-1].name, "url") && take(STRING)) {
        path = tokens[i-1].str;
        if (!take(RIGHT_PAREN)) return {};
    } else return {};
    if (take(IDENT)) {
        const auto& media = tokens[i-1].name;
        if (!xml::ascii_equal(media, "screen") && !xml::ascii_equal(media, "all")) return {};
        while (i < tokens.size() && tokens[i].type == WHITESPACE) ++i;
    }
    if (i != tokens.size()) return {};
    return path;
}

struct Styles {
    html::Platform& platform;
    std::vector<std::string>& warnings;
    std::unordered_set<std::string> active;
    std::size_t imports = 0, remaining = max_size;
    std::string result;

    void add(View value) {
        if (value.size() > max_size - result.size()) throw PublicationError("Expanded SVG exceeds limit");
        result.append(value);
    }
    void escaped(View value) {
        for (std::size_t pos = 0; pos < value.size();) {
            const auto end = value.find_first_of("&<>", pos);
            if (end == View::npos) { add(value.substr(pos)); return; }
            add(value.substr(pos, end-pos));
            add(value[end] == '<' ? "&lt;" : value[end] == '>' ? "&gt;" : "&amp;");
            pos = end + 1;
        }
    }
    void expand(View css, const std::string& base, unsigned depth) {
        if (css.starts_with("\xef\xbb\xbf")) css.remove_prefix(3);
        for (;;) {
            while (!css.empty() && xml::xml_space(css.front())) css.remove_prefix(1);
            if (css.starts_with("/*")) {
                const auto end = css.find("*/", 2);
                if (end == View::npos) break;
                css.remove_prefix(end + 2);
                continue;
            }
            const bool charset = xml::ascii_equal(css.substr(0, 8), "@charset");
            if (!charset && !xml::ascii_equal(css.substr(0, 7), "@import")) break;
            if (depth >= 16 || ++imports > 128) throw PublicationError("SVG stylesheet import limit exceeded");
            const auto rule = take_rule(css);
            if (rule.empty()) break;
            if (charset) continue;
            platform.check_cancelled();
            const auto url = reference(rule);
            auto target = url ? resolve_navigation_href(*url, base) : std::nullopt;
            if (!target || !target->fragment.empty() || target->resource.size() > 4096 ||
                target->resource.find(':') != View::npos || !active.insert(target->resource).second) {
                warnings.emplace_back("Skipped unsupported or recursive SVG stylesheet import");
                continue;
            }
            const auto next = platform.read_css(target->resource);
            if (next.size() > remaining) throw PublicationError("SVG stylesheet bytes exceed limit");
            remaining -= next.size();
            if (next.empty() || !encoding::valid_utf8(next) || next.find('\0') != View::npos)
                warnings.emplace_back("Empty or unavailable SVG stylesheet");
            else expand(next, target->resource, depth + 1);
            active.erase(target->resource);
        }
        escaped(css);
        add("\n");
    }
};
} // namespace

std::string svg_styles(const std::string& source, const std::string& href, html::Platform& platform,
                       const PublicationLimits& limits, std::vector<std::string>& warnings) {
    if (source.find('@') == std::string::npos && source.find("media") == std::string::npos) return source;
    const xml::XmlDocument doc(source, limits);
    Styles styles{platform, warnings, {href}, 0, max_size, {}};
    std::size_t pos = 0;
    for (auto index : doc.descendants(0, "style")) {
        const auto& node = doc.node(index);
        if (!node.children.empty() || node.self_closing ||
            (!doc.is_named(index, "style", "http://www.w3.org/2000/svg") &&
             !doc.is_named(index, "style", ""))) continue;
        const auto media = xml::trim(doc.attribute(index, "media"));
        if (!media.empty() && !xml::ascii_equal(media, "screen") && !xml::ascii_equal(media, "all")) {
            styles.add(View(source).substr(pos, node.start_tag_end-pos));
            pos = node.end_tag_begin;
            continue;
        }
        std::string css;
        for (const auto& part : node.content) css += part.value;
        if (css.find('@') == std::string::npos) continue;
        styles.add(View(source).substr(pos, node.start_tag_end-pos));
        styles.expand(css, href, 0);
        pos = node.end_tag_begin;
    }
    if (!pos) return source;
    styles.add(View(source).substr(pos));
    return std::move(styles.result);
}
} // namespace bookcore::epub::detail
