#include "html_reading_input.h"
#include "epub_fixed_input.h"

#include <litehtml.h>
#include <litehtml/el_text.h>

#include <algorithm>
#include <charconv>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>

namespace bookcore::html::detail {
namespace {
using Role = ReadingRole;
using Element = litehtml::element;
using View = std::string_view;
constexpr View spaces = " \r\n\t\f";

View attr(const Element& e, const char* key) { return e.get_attr(key, ""); }
View tag(const Element& e) {
    const auto* value = e.get_tagName();
    // The alternative text of a missing picture still stands for the picture.
    return !value ? View() : View(value) == "-tag-alt" ? View("img") : View(value);
}
View trim(View value) {
    const auto first = value.find_first_not_of(spaces);
    if (first == View::npos) return {};
    return value.substr(first, value.find_last_not_of(spaces) - first + 1);
}
View pop(View& value) {
    value = trim(value);
    const auto item = value.substr(0, value.find_first_of(spaces));
    value.remove_prefix(item.size());
    return item;
}
bool token(View list, View name) {
    while (!list.empty()) if (pop(list) == name) return true;
    return false;
}
bool yes(View value) {
    value = trim(value);
    return value.size() == 4 && litehtml::lowcase(std::string(value)) == "true";
}
bool suppressed(const Element& e) {
    const auto name = tag(e);
    return name == "script" || name == "style" || name == "template" || name == "head" ||
        name == "rp" || name == "annotation" || name == "annotation-xml" ||
        e.get_attr("hidden") || e.get_attr("inert") || yes(attr(e, "aria-hidden")) ||
        e.css().get_display() == litehtml::display_none;
}
bool presentational(View roles) {
    return token(roles, "none") || token(roles, "presentation");
}

Role role_for(const Element& e) {
    const auto name = tag(e), roles = attr(e, "role"), type = attr(e, "epub:type");
    if (token(type, "pagebreak") || token(roles, "doc-pagebreak")) return Role::PageBreak;
    if (token(type, "noteref") || token(roles, "doc-noteref")) return Role::NoteReference;
    if (token(type, "backlink") || token(roles, "doc-backlink")) return Role::Backlink;
    if (token(type, "footnote") || token(type, "endnote") ||
        token(type, "footnotes") || token(type, "endnotes") ||
        token(roles, "doc-footnote") || token(roles, "doc-endnote") ||
        token(roles, "doc-endnotes") || token(roles, "note")) return Role::Note;
    if (presentational(roles)) return Role::Group;
    if (name == "img" || name == "svg" || token(roles, "img")) return Role::Image;
    if (name == "math" || token(roles, "math")) return Role::Math;
    if (name == "ruby") return Role::Ruby;
    if (name == "rt" || name == "rtc") return Role::RubyText;
    if (name == "audio") return Role::Audio;
    if (name == "video") return Role::Video;
    if (name == "br") return Role::Break;
    if (token(roles, "heading") || (name.size() == 2 && name[0] == 'h' &&
        name[1] >= '1' && name[1] <= '6')) return Role::Heading;
    if ((name == "a" && !attr(e, "href").empty()) || token(roles, "link")) return Role::Link;
    if (name == "p" || token(roles, "paragraph")) return Role::Paragraph;
    if (name == "blockquote" || name == "q") return Role::Quote;
    if (name == "figure" || token(roles, "figure")) return Role::Figure;
    if (name == "figcaption" || name == "caption") return Role::Caption;
    if (name == "ol" || name == "ul" || name == "dl" || token(roles, "list")) return Role::List;
    if (name == "li" || name == "dt" || name == "dd" || token(roles, "listitem")) return Role::ListItem;
    if (name == "table" || token(roles, "table")) return Role::Table;
    if (name == "tr" || token(roles, "row")) return Role::Row;
    if (token(roles, "rowheader") || (name == "th" &&
        (attr(e, "scope") == "row" || attr(e, "scope") == "rowgroup"))) return Role::RowHeader;
    if (name == "th" || token(roles, "columnheader")) return Role::ColumnHeader;
    if (name == "td" || token(roles, "cell")) return Role::Cell;
    if (name == "section" || name == "article" || name == "main" ||
        name == "nav" || name == "aside" || token(roles, "region")) return Role::Section;
    return Role::Group;
}

std::uint32_t heading_level(const Element& e) {
    const auto level = trim(attr(e, "aria-level"));
    if (!level.empty()) {
        std::uint32_t value = 0;
        const auto end = level.data() + level.size();
        const auto [p, ec] = std::from_chars(level.data(), end, value);
        if (ec == std::errc() && p == end && value) return value;
    }
    const auto name = tag(e);
    return name.size() == 2 && name[0] == 'h' && name[1] >= '1' && name[1] <= '6'
        ? static_cast<std::uint32_t>(name[1] - '0') : 2;
}

struct Builder {
    Builder(Platform& host, const Scene& input, const std::string& base)
        : platform(host), scene(input), path(base) {}
    Platform& platform;
    const Scene& scene;
    const std::string& path;
    std::unordered_map<const Element*, const SvgResource*> artwork;
    ReadingOrder order;
    std::unordered_map<View, const Element*> ids;
    std::unordered_map<std::uint32_t, View> sources;
    std::size_t bytes = 0, work = 0;
    bool pending_space = false;

    void tick(unsigned depth) {
        if (++work % 256 == 0) platform.check_cancelled();
        if (depth > 252 || work > 8000000) throw std::length_error("Reading traversal limit exceeded");
    }
    static void append(std::string& out, View value) {
        if (value.size() > max_reading_field - out.size()) throw std::length_error("Reading label too long");
        out.append(value);
    }
    std::uint32_t add(ReadingNode n) {
        if (order.nodes.size() >= max_reading_nodes) throw std::length_error("Reading node limit exceeded");
        for (const auto* v : {&n.id, &n.language, &n.label, &n.href}) {
            if (v->size() > max_reading_field || v->size() > max_reading_bytes - bytes)
                throw std::length_error("Reading data limit exceeded");
            bytes += v->size();
        }
        order.nodes.push_back(std::move(n));
        return static_cast<std::uint32_t>(order.nodes.size());
    }

    // Resolve name references against the document including hidden labels.
    // Only follow one IDREF chain. This also bounds self references and cycles.
    void scan(const Element& e, unsigned depth) {
        tick(depth);
        if (e.is_text()) return;
        if (tag(e) == "svg" && artwork.size() < scene.svgs.size())
            artwork.emplace(&e, &scene.svgs[artwork.size()]);
        if (auto id = attr(e, "id"); !id.empty()) {
            ids.try_emplace(id, &e);
            if (ids.size() > max_reading_nodes) throw std::length_error("Too many reading targets");
        }
        for (const auto& child : e.children()) scan(*child, depth + 1);
    }
    // Keep mathematical structure when the author supplied no alternative.
    // This is linear notation. Hosts can localize detailed operand navigation
    // through MathNavigator without deriving it from this string.
    void math_text(const Element& e, std::string& out, bool hidden, unsigned depth) {
        tick(depth);
        if (const auto* t = dynamic_cast<const litehtml::el_text*>(&e)) {
            std::string part;
            t->get_text(part);
            append(out, part);
            return;
        }
        const auto type = tag(e);
        if (type == "annotation" || type == "annotation-xml" || type == "script" ||
            type == "style" || type == "template" ||
            (!hidden && (suppressed(e) || e.css().get_visibility() != litehtml::visibility_visible))) return;
        for (auto key : {"aria-label", "alttext"}) {
            if (const auto label = trim(attr(e, key)); !label.empty()) {
                append(out, label);
                return;
            }
        }
        const bool fraction = type == "mfrac", power = type == "msup",
                   sub = type == "msub", both = type == "msubsup";
        const bool token = type == "mi" || type == "mn" || type == "mtext" || type == "mo";
        const bool root = type == "mroot", square = type == "msqrt";
        const bool matrix = type == "mtable" || type == "mtr";
        unsigned count = 0;
        for (const auto& child : e.children()) {
            std::string part;
            math_text(*child, part, hidden, depth + 1);
            if (token) { append(out, part); continue; }
            const auto operand = trim(part);
            if (operand.empty()) continue;
            if (!count) {
                if (fraction || power || sub || both || root) append(out, "(");
                if (square) append(out, "√(");
                if (matrix) append(out, "[");
            } else if (fraction && count == 1) append(out, ") / (");
            else if ((power && count == 1) || (both && count == 2)) append(out, ") ^ (");
            else if ((sub || both) && count == 1) append(out, ") _ (");
            else if (root && count == 1) append(out, ") ^ (1 / (");
            else append(out, matrix ? ", " : " ");
            append(out, operand);
            ++count;
        }
        if (count && (fraction || power || sub || both || square || root)) append(out, ")");
        if (root && count > 1) append(out, ")");
        if (matrix && count) append(out, "]");
    }
    void name_text(const Element& e, std::string& out, bool hidden, unsigned depth) {
        tick(depth);
        if (const auto* t = dynamic_cast<const litehtml::el_text*>(&e)) {
            std::string part;
            t->get_text(part);
            append(out, part);
            return;
        }
        if (tag(e) == "style" || tag(e) == "script" || tag(e) == "template" ||
            tag(e) == "annotation" || tag(e) == "annotation-xml" ||
            (!hidden && (suppressed(e) || e.css().get_visibility() != litehtml::visibility_visible))) return;
        const auto role = role_for(e);
        if (role == Role::RubyText || role == Role::Backlink || role == Role::PageBreak ||
            tag(e) == "rp") return;
        if (e.is_block_box() || role == Role::Break) append(out, " ");
        if (auto label = trim(attr(e, "aria-label")); !label.empty()) append(out, label);
        else if (tag(e) == "math") math_text(e, out, hidden, depth);
        else if (tag(e) == "img") append(out, attr(e, "alt"));
        else for (const auto& child : e.children()) name_text(*child, out, hidden, depth + 1);
        if (e.is_block_box()) append(out, " ");
    }
    std::string name(const Element& e, Role role) {
        auto refs = attr(e, "aria-labelledby");
        std::string result;
        std::unordered_set<const Element*> used;
        if (refs.size() > max_reading_field) throw std::length_error("Reading references too long");
        while (!refs.empty()) {
            tick(0);
            const auto found = ids.find(pop(refs));
            if (found == ids.end() || !used.insert(found->second).second) continue;
            const auto& source = *found->second;
            if (!result.empty()) append(result, " ");
            name_text(source, result, suppressed(source) ||
                      source.css().get_visibility() != litehtml::visibility_visible, 0);
        }
        if (const auto value = trim(result); !value.empty()) return std::string(value);
        auto label = trim(attr(e, "aria-label"));
        if (label.empty() && role == Role::Image) label = trim(attr(e, "alt"));
        if (label.empty() && role == Role::Math) label = trim(attr(e, "alttext"));
        if (label.empty() && tag(e) == "math" && role == Role::Math) {
            result.clear();
            math_text(e, result, false, 0);
            return std::string(trim(result));
        }
        if (label.empty() && (role == Role::PageBreak || role == Role::Audio ||
             role == Role::Video || (role == Role::Image && !e.get_attr("alt"))))
            label = trim(attr(e, "title"));
        if (label.size() > max_reading_field) throw std::length_error("Reading label too long");
        return std::string(label);
    }

    void visit(const Element& e, std::uint32_t parent, View language, bool visible, unsigned depth) {
        tick(depth);
        if (const auto* t = dynamic_cast<const litehtml::el_text*>(&e)) {
            if (!visible || !t->source_node()) return;
            const auto it = sources.find(t->source_node());
            if (it == sources.end()) return;
            // The original source owns the text once.
            const auto value = it->second;
            sources.erase(it);
            const auto first = value.find_first_not_of(spaces);
            if (first == View::npos) {
                if (!value.empty()) pending_space = true;
                return;
            }
            const auto end = value.find_last_not_of(spaces) + 1;
            add({Role::Text, parent, 0, {}, std::string(language), {}, {},
                 {{t->source_node(), static_cast<std::uint32_t>(first)},
                  {t->source_node(), static_cast<std::uint32_t>(end)}}, false, pending_space});
            pending_space = false;
            return;
        }
        if (suppressed(e)) return;
        const auto role = role_for(e);
        const auto element = tag(e);
        visible = e.css().get_visibility() == litehtml::visibility_visible;
        if (element == "img" && presentational(attr(e, "role"))) return;
        const auto id = attr(e, "id");
        const bool block = e.is_block_box() && !e.is_body();
        if (visible && (role != Role::Group || block || !id.empty() || e.get_attr("aria-label") ||
                        e.get_attr("aria-labelledby"))) {
            auto label = name(e, role);
            if (role == Role::Image && label.empty() && e.get_attr("alt") && trim(attr(e, "alt")).empty()) return;
            const auto href = attr(e, "href");
            if (id.size() > max_reading_field || href.size() > max_reading_field)
                throw std::length_error("Reading attribute too long");
            std::string target(href);
            if (role == Role::Image && element == "img" && !attr(e, "src").empty()) {
                target = platform.resolve(std::string(trim(attr(e, "src"))), path);
            } else if (const auto svg = artwork.find(&e); svg != artwork.end()) {
                target = svg->second->key;
                if (label.empty()) {
                    try { label = epub::detail::svg_alternative(svg->second->source).label; }
                    catch (const epub::PublicationError&) {
                        // The HTML parser can recover XML that lacks a usable alternative.
                    }
                }
            }
            parent = add({role, parent, role == Role::Heading ? heading_level(e) : 0,
                          std::string(id), e.language(), std::move(label), std::move(target), {}, block});
        }
        if (role == Role::Image || role == Role::Audio || role == Role::Video || role == Role::Break) return;
        for (const auto& child : e.children()) visit(*child, parent, e.language(), visible, depth + 1);
    }
};
} // namespace

void collect_reading_order(const std::shared_ptr<litehtml::element>& root, Scene& scene,
                           Platform& platform, const std::string& path) {
    if (!root || !platform.wants_reading_order()) return;
    platform.check_cancelled();
    Builder builder(platform, scene, path);
    builder.scan(*root, 0);
    for (const auto& text : scene.text_nodes) builder.sources.emplace(text.id, text.text);
    const auto doc = builder.add({Role::Document, 0, 0, std::string(attr(*root, "id")),
                                  root->language(), builder.name(*root, Role::Document), {}});
    if (!suppressed(*root)) {
        for (const auto& child : root->children())
            if (child->is_body()) builder.visit(*child, doc, root->language(), true, 1);
    }
    validate_reading_order(builder.order, scene);
    scene.reading_order = std::make_shared<const ReadingOrder>(std::move(builder.order));
    platform.check_cancelled();
}
} // namespace bookcore::html::detail
