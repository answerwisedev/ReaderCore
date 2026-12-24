#include "html_markup.h"

#include <algorithm>
#include <array>
#include <vector>

namespace bookcore::html::detail {
namespace {

constexpr std::string_view spaces = " \t\r\n\f";

char lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }

bool same(std::string_view a, std::string_view b) {
    return std::ranges::equal(a, b, [](char x, char y) { return lower(x) == lower(y); });
}

bool void_element(std::string_view name) {
    static constexpr std::array<std::string_view, 20> names{
        "area", "base", "basefont", "bgsound", "br", "col", "command", "embed", "frame", "hr",
        "img", "input", "keygen", "link", "meta", "param", "source", "track", "wbr", "image"};
    return std::ranges::any_of(names, [&](auto n) { return same(n, name); });
}

// The parser reads these up to their end tag, without markup inside.
bool raw_element(std::string_view name) {
    return same(name, "style") || same(name, "script") || same(name, "title") || same(name, "textarea") ||
           same(name, "iframe") || same(name, "noembed") || same(name, "noframes") || same(name, "xmp");
}

bool xhtml(std::string_view source, std::string_view path) {
    if (path.size() >= 6 && same(path.substr(path.size() - 6), ".xhtml")) return true;
    auto head = source.substr(0, 4096);
    if (head.starts_with("\xef\xbb\xbf")) head.remove_prefix(3);
    head.remove_prefix(std::min(head.find_first_not_of(spaces), head.size()));
    return head.starts_with("<?xml") || head.find("http://www.w3.org/1999/xhtml\"") != head.npos ||
           head.find("http://www.w3.org/1999/xhtml'") != head.npos;
}

// Prefixes of the vocabularies the parser knows by their local names.
std::vector<std::string_view> known_prefixes(std::string_view source) {
    std::vector<std::string_view> out;
    for (auto at = source.find("xmlns:"); at != source.npos && out.size() < 16; at = source.find("xmlns:", at + 6)) {
        const auto begin = at + 6, end = source.find_first_of("= \t\r\n<>", begin);
        if (end == source.npos || end == begin || end - begin > 32) continue;
        const auto quote = source.find_first_not_of("= \t\r\n", end);
        if (quote == source.npos || (source[quote] != '"' && source[quote] != '\'')) continue;
        const auto close = source.find(source[quote], quote + 1);
        if (close == source.npos) continue;
        const auto uri = source.substr(quote + 1, close - quote - 1);
        if (uri != "http://www.w3.org/1999/xhtml" && uri != "http://www.w3.org/2000/svg" &&
            uri != "http://www.w3.org/1998/Math/MathML") continue;
        const auto prefix = source.substr(begin, end - begin);
        if (std::ranges::find(out, prefix) == out.end()) out.push_back(prefix);
    }
    return out;
}

struct Rewriter {
    std::string_view source;
    std::vector<std::string_view> prefixes;
    std::string out;
    std::size_t copied = 0; // Everything before is in out.
    bool changed = false;

    void replace(std::size_t begin, std::size_t end, std::string_view text) {
        if (!changed) out.reserve(source.size() + source.size() / 16);
        changed = true;
        out.append(source.substr(copied, begin - copied));
        out.append(text);
        copied = end;
    }

    // The local name, dropping a known prefix from the tag at begin.
    std::string_view name(std::size_t begin, std::size_t end) {
        const auto full = source.substr(begin, end - begin);
        const auto colon = full.find(':');
        if (colon == full.npos || std::ranges::find(prefixes, full.substr(0, colon)) == prefixes.end()) return full;
        replace(begin, begin + colon + 1, "");
        return full.substr(colon + 1);
    }

    static void escape(std::string& to, std::string_view text) {
        for (const char c : text) {
            if (c == '&') to += "&amp;";
            else if (c == '<') to += "&lt;";
            else if (c == '>') to += "&gt;";
            else to += c;
        }
    }

    // A style sheet is ordinary XML text: "&gt;" is a combinator there.
    void style(std::size_t begin, std::size_t end) {
        const auto text = source.substr(begin, end - begin);
        if (text.find('&') == text.npos && text.find("<![CDATA[") == text.npos) return;
        static constexpr std::array<std::pair<std::string_view, char>, 5> escapes{{
            {"&gt;", '>'}, {"&lt;", '<'}, {"&amp;", '&'}, {"&quot;", '"'}, {"&apos;", '\''}}};
        std::string css;
        bool verbatim = false;
        for (std::size_t i = 0; i < text.size();) {
            const auto rest = text.substr(i);
            if (rest.starts_with("<![CDATA[")) { verbatim = true; i += 9; continue; }
            if (verbatim && rest.starts_with("]]>")) { verbatim = false; i += 3; continue; }
            const auto known = verbatim || rest.front() != '&' ? escapes.end() :
                std::ranges::find_if(escapes, [&](const auto& e) { return rest.starts_with(e.first); });
            if (known != escapes.end()) { css += known->second; i += known->first.size(); }
            else { css += rest.front(); ++i; }
        }
        // Decoded text must not close the element in the HTML syntax.
        if (css.find("</") == css.npos) replace(begin, end, css);
    }

    std::size_t after(std::string_view text, std::size_t from) const {
        const auto at = source.find(text, from);
        return at == source.npos ? source.size() : at + text.size();
    }

    std::optional<std::string> run() {
        unsigned foreign = 0;
        for (auto i = source.find('<'); i != source.npos; i = source.find('<', i)) {
            const auto rest = source.substr(i);
            if (rest.starts_with("<!--")) { i = after("-->", i + 4); continue; }
            if (rest.starts_with("<?")) { i = after("?>", i + 2); continue; }
            if (rest.starts_with("<![CDATA[")) {
                const auto end = source.find("]]>", i + 9);
                if (end == source.npos) break;
                std::string text;
                escape(text, source.substr(i + 9, end - i - 9));
                replace(i, end + 3, text);
                i = end + 3;
                continue;
            }
            if (rest.starts_with("<!")) {
                const auto mark = source.find_first_of("[>", i);
                if (mark == source.npos) break;
                if (source[mark] == '[') {
                    // Quoted entity values can contain brackets.
                    auto end = mark + 1;
                    for (char quote = 0; end < source.size() && (quote || source[end] != ']'); ++end) {
                        if (quote) { if (source[end] == quote) quote = 0; }
                        else if (source[end] == '"' || source[end] == '\'') quote = source[end];
                    }
                    end = source.find('>', end);
                    if (end == source.npos) break;
                    replace(mark, end, "");
                    i = end + 1;
                } else i = mark + 1;
                continue;
            }
            const bool closing = rest.starts_with("</");
            const auto begin = i + 1 + closing;
            const auto stop = std::min(source.find_first_of(" \t\r\n\f/>", begin), source.size());
            if (stop == begin) { ++i; continue; }
            // Find the end of the tag outside of quoted values.
            auto end = stop;
            for (char quote = 0; end < source.size() && (quote || source[end] != '>'); ++end) {
                if (quote) { if (source[end] == quote) quote = 0; }
                else if (source[end] == '"' || source[end] == '\'') quote = source[end];
            }
            if (end == source.size()) break;
            const auto after_tag = end + 1;
            if (closing) {
                // <br></br> is one break in XML and two in HTML.
                if (same(source.substr(begin, stop - begin), "br")) replace(i, after_tag, "");
                else if (const auto n = name(begin, stop); foreign && (same(n, "svg") || same(n, "math"))) --foreign;
                i = after_tag;
                continue;
            }
            const bool closed = source[end - 1] == '/';
            const auto local = name(begin, stop);
            const bool root = same(local, "svg") || same(local, "math");
            if (closed) {
                if (!foreign && !root && !void_element(local))
                    replace(end - 1, after_tag, "></" + std::string(local) + ">");
            } else if (root) ++foreign;
            else if (!foreign && raw_element(local)) {
                // Skip to the end tag.
                const auto full = source.substr(begin, stop - begin);
                auto close = source.find("</", after_tag);
                while (close != source.npos && !same(source.substr(close + 2, full.size()), full))
                    close = source.find("</", close + 2);
                if (close == source.npos) break;
                if (same(local, "style")) style(after_tag, close);
                i = close;
                continue;
            }
            i = after_tag;
        }
        if (!changed) return std::nullopt;
        out.append(source.substr(copied));
        return std::move(out);
    }
};

} // namespace

std::optional<std::string> html_from_xhtml(std::string_view source, std::string_view path) {
    if (!xhtml(source, path)) return std::nullopt;
    return Rewriter{source, known_prefixes(source), {}}.run();
}

} // namespace bookcore::html::detail
