#include "book/core/epub_publication.h"

#include <algorithm>
#include <charconv>
#include <cctype>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace bookcore::epub {
namespace {

[[noreturn]] void fail(const std::string& message) {
    throw PublicationError(message);
}

bool ascii_equal(std::string_view left, std::string_view right) {
    if (left.size() != right.size()) return false;
    for (std::size_t i = 0; i < left.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(left[i])) !=
            std::tolower(static_cast<unsigned char>(right[i]))) return false;
    }
    return true;
}

std::string_view local_name(std::string_view name) {
    const auto separator = name.rfind(':');
    return separator == std::string_view::npos ? name : name.substr(separator + 1);
}

bool xml_space(char value) {
    return value == ' ' || value == '\t' || value == '\r' || value == '\n';
}

std::vector<std::string> tokens(std::string_view value) {
    std::vector<std::string> output;
    for (std::size_t start = 0; start < value.size();) {
        while (start < value.size() && xml_space(value[start])) ++start;
        auto end = start;
        while (end < value.size() && !xml_space(value[end])) ++end;
        if (end > start) output.emplace_back(value.substr(start, end - start));
        start = end;
    }
    return output;
}

bool has_token(const std::vector<std::string>& values, std::string_view expected) {
    return std::any_of(values.begin(), values.end(), [&](const auto& value) {
        return ascii_equal(value, expected);
    });
}

void append_utf8(std::string& output, std::uint32_t scalar) {
    if (scalar > 0x10ffff || scalar == 0 || (scalar >= 0xd800 && scalar <= 0xdfff))
        fail("Invalid XML character reference");
    if (scalar <= 0x7f) output.push_back(static_cast<char>(scalar));
    else if (scalar <= 0x7ff) {
        output.push_back(static_cast<char>(0xc0 | (scalar >> 6)));
        output.push_back(static_cast<char>(0x80 | (scalar & 0x3f)));
    } else if (scalar <= 0xffff) {
        output.push_back(static_cast<char>(0xe0 | (scalar >> 12)));
        output.push_back(static_cast<char>(0x80 | ((scalar >> 6) & 0x3f)));
        output.push_back(static_cast<char>(0x80 | (scalar & 0x3f)));
    } else {
        output.push_back(static_cast<char>(0xf0 | (scalar >> 18)));
        output.push_back(static_cast<char>(0x80 | ((scalar >> 12) & 0x3f)));
        output.push_back(static_cast<char>(0x80 | ((scalar >> 6) & 0x3f)));
        output.push_back(static_cast<char>(0x80 | (scalar & 0x3f)));
    }
}

std::string decode_entities(std::string_view value) {
    std::string output;
    output.reserve(value.size());
    for (std::size_t index = 0; index < value.size();) {
        if (value[index] != '&') {
            output.push_back(value[index++]);
            continue;
        }
        const auto end = value.find(';', index + 1);
        if (end == std::string_view::npos || end - index > 32) {
            output.push_back(value[index++]);
            continue;
        }
        const auto entity = value.substr(index + 1, end - index - 1);
        if (entity == "amp") output.push_back('&');
        else if (entity == "lt") output.push_back('<');
        else if (entity == "gt") output.push_back('>');
        else if (entity == "quot") output.push_back('"');
        else if (entity == "apos") output.push_back('\'');
        else if (entity == "nbsp") append_utf8(output, 0xa0);
        else if (!entity.empty() && entity.front() == '#') {
            std::uint32_t scalar = 0;
            const bool hexadecimal = entity.size() > 1 &&
                (entity[1] == 'x' || entity[1] == 'X');
            const auto digits = entity.substr(hexadecimal ? 2 : 1);
            const auto result = std::from_chars(
                digits.data(), digits.data() + digits.size(), scalar,
                hexadecimal ? 16 : 10);
            if (digits.empty() || result.ec != std::errc{} ||
                result.ptr != digits.data() + digits.size())
                fail("Invalid XML character reference");
            append_utf8(output, scalar);
        } else {
            // XHTML navigation documents sometimes reference a DTD entity.
            // BookCore never fetches that DTD; preserve the literal safely.
            output.append(value.substr(index, end - index + 1));
        }
        index = end + 1;
    }
    return output;
}

struct Attribute {
    std::string name;
    std::string value;
};

struct XmlContent {
    static constexpr std::size_t text = std::numeric_limits<std::size_t>::max();
    std::size_t child = text;
    std::string value;
};

struct XmlNode {
    std::string name;
    std::vector<Attribute> attributes;
    std::vector<std::size_t> children;
    std::vector<XmlContent> content;
    std::size_t source_begin = 0;
    std::size_t start_tag_end = 0;
    std::size_t end_tag_begin = 0;
    std::size_t source_end = 0;
    bool self_closing = false;
};

class XmlDocument {
public:
    XmlDocument(std::string_view source, const PublicationLimits& limits)
        : source_(source), limits_(limits) {
        nodes_.push_back({"#document", {}, {}, {}, 0, 0, source.size(), source.size(), false});
        stack_.push_back(0);
        parse();
    }

    const XmlNode& node(std::size_t index) const { return nodes_.at(index); }
    const std::vector<std::size_t>& roots() const { return nodes_.front().children; }

    bool is_named(std::size_t index, std::string_view name, std::string_view uri) const {
        const auto& qualified = node(index).name;
        const auto separator = qualified.find(':');
        if (local_name(qualified) != name) return false;
        const auto key = separator == std::string::npos ? std::string("xmlns")
            : "xmlns:" + qualified.substr(0, separator);
        for (auto current = index; current; current = parents_.at(current)) {
            for (const auto& item : node(current).attributes)
                if (item.name == key) return item.value == uri;
        }
        return uri.empty();
    }

    std::string_view attribute(std::size_t index, std::string_view name) const {
        for (const auto& value : node(index).attributes)
            if (ascii_equal(value.name, name)) return value.value;
        return {};
    }

    std::string_view attribute_local(std::size_t index, std::string_view name) const {
        for (const auto& value : node(index).attributes)
            if (ascii_equal(local_name(value.name), name)) return value.value;
        return {};
    }

    std::vector<std::size_t> children(std::size_t parent, std::string_view name) const {
        std::vector<std::size_t> output;
        for (const auto child : node(parent).children)
            if (ascii_equal(local_name(node(child).name), name)) output.push_back(child);
        return output;
    }

    std::optional<std::size_t> first_child(
        std::size_t parent, std::string_view name) const {
        for (const auto child : node(parent).children)
            if (ascii_equal(local_name(node(child).name), name)) return child;
        return std::nullopt;
    }

    std::optional<std::size_t> first_descendant(
        std::size_t parent, std::string_view name) const {
        std::vector<std::size_t> pending{parent};
        while (!pending.empty()) {
            const auto current = pending.back();
            pending.pop_back();
            for (const auto child : node(current).children) {
                if (ascii_equal(local_name(node(child).name), name)) return child;
                pending.push_back(child);
            }
        }
        return std::nullopt;
    }

    std::vector<std::size_t> descendants(
        std::size_t parent, std::string_view name) const {
        std::vector<std::size_t> output;
        const auto visit = [&](const auto& self, std::size_t current) -> void {
            for (const auto child : node(current).children) {
                if (ascii_equal(local_name(node(child).name), name)) output.push_back(child);
                self(self, child);
            }
        };
        visit(visit, parent);
        return output;
    }

    std::string text_content(std::size_t parent, std::size_t maximum) const {
        std::string raw;
        const auto append = [&](const auto& self, std::size_t current) -> void {
            for (const auto& part : node(current).content) {
                if (part.child != XmlContent::text) self(self, part.child);
                else {
                    if (part.value.size() > maximum - std::min(maximum, raw.size()))
                        fail("EPUB navigation title exceeds limit");
                    raw += part.value;
                }
            }
        };
        append(append, parent);
        std::string output;
        output.reserve(raw.size());
        bool separated = true;
        for (const auto value : raw) {
            if (xml_space(value)) {
                if (!separated) output.push_back(' ');
                separated = true;
            } else {
                output.push_back(value);
                separated = false;
            }
        }
        if (!output.empty() && output.back() == ' ') output.pop_back();
        return output;
    }

private:
    bool starts(std::string_view value) const {
        return source_.substr(position_, value.size()) == value;
    }

    void require_available(std::size_t count, const char* message) const {
        if (count > source_.size() - std::min(position_, source_.size())) fail(message);
    }

    void skip_space() {
        while (position_ < source_.size() && xml_space(source_[position_])) ++position_;
    }

    std::string parse_name() {
        const auto begin = position_;
        while (position_ < source_.size()) {
            const auto value = static_cast<unsigned char>(source_[position_]);
            if (!(std::isalnum(value) || value == '_' || value == ':' ||
                  value == '-' || value == '.')) break;
            ++position_;
        }
        if (position_ == begin) fail("Expected XML name");
        return std::string(source_.substr(begin, position_ - begin));
    }

    void skip_until(std::string_view terminator, const char* message) {
        const auto found = source_.find(terminator, position_);
        if (found == std::string_view::npos) fail(message);
        position_ = found + terminator.size();
    }

    void skip_doctype() {
        std::size_t subset_depth = 0;
        char quote = 0;
        while (position_ < source_.size()) {
            const auto value = source_[position_++];
            if (quote) {
                if (value == quote) quote = 0;
            } else if (value == '\'' || value == '"') quote = value;
            else if (value == '[') ++subset_depth;
            else if (value == ']' && subset_depth) --subset_depth;
            else if (value == '>' && subset_depth == 0) return;
        }
        fail("Unterminated XML doctype");
    }

    void append_text(std::string_view text) {
        if (stack_.size() <= 1 || text.empty()) return;
        auto decoded = decode_entities(text);
        if (decoded.empty()) return;
        auto& content = nodes_[stack_.back()].content;
        if (!content.empty() && content.back().child == XmlContent::text)
            content.back().value += std::move(decoded);
        else content.push_back({XmlContent::text, std::move(decoded)});
    }

    void parse_start_tag() {
        const auto source_begin = position_ - 1;
        const auto name = parse_name();
        if (nodes_.size() >= limits_.maximum_xml_nodes) fail("XML node count exceeds limit");
        if (stack_.size() > limits_.maximum_xml_depth) fail("XML depth exceeds limit");
        XmlNode node{name, {}, {}, {}, source_begin, 0, 0, 0, false};
        bool self_closing = false;
        while (true) {
            skip_space();
            require_available(1, "Unterminated XML start tag");
            if (source_[position_] == '>') {
                ++position_;
                break;
            }
            if (source_[position_] == '/' && position_ + 1 < source_.size() &&
                source_[position_ + 1] == '>') {
                position_ += 2;
                self_closing = true;
                break;
            }
            if (node.attributes.size() >= limits_.maximum_attributes_per_node)
                fail("XML attribute count exceeds limit");
            auto attribute_name = parse_name();
            skip_space();
            require_available(1, "Invalid XML attribute");
            if (source_[position_++] != '=') fail("Invalid XML attribute assignment");
            skip_space();
            require_available(1, "Invalid XML attribute value");
            const auto quote = source_[position_++];
            if (quote != '\'' && quote != '"') fail("XML attribute must be quoted");
            const auto end = source_.find(quote, position_);
            if (end == std::string_view::npos) fail("Unterminated XML attribute");
            auto value = decode_entities(source_.substr(position_, end - position_));
            position_ = end + 1;
            node.attributes.push_back({std::move(attribute_name), std::move(value)});
        }
        node.start_tag_end = position_;
        node.end_tag_begin = position_;
        node.source_end = position_;
        node.self_closing = self_closing;
        const auto index = nodes_.size();
        nodes_.push_back(std::move(node));
        parents_.push_back(stack_.back());
        nodes_[stack_.back()].children.push_back(index);
        nodes_[stack_.back()].content.push_back({index, {}});
        if (!self_closing) stack_.push_back(index);
    }

    void parse_close_tag() {
        const auto end_tag_begin = position_;
        position_ += 2;
        skip_space();
        const auto name = parse_name();
        skip_space();
        require_available(1, "Unterminated XML close tag");
        if (source_[position_++] != '>') fail("Invalid XML close tag");
        if (stack_.size() <= 1 || nodes_[stack_.back()].name != name)
            fail("Mismatched XML close tag");
        auto& node = nodes_[stack_.back()];
        node.end_tag_begin = end_tag_begin;
        node.source_end = position_;
        stack_.pop_back();
    }

    void parse() {
        if (source_.starts_with("\xEF\xBB\xBF")) position_ = 3;
        while (position_ < source_.size()) {
            if (source_[position_] != '<') {
                const auto end = source_.find('<', position_);
                const auto actual_end = end == std::string_view::npos ? source_.size() : end;
                append_text(source_.substr(position_, actual_end - position_));
                position_ = actual_end;
                continue;
            }
            if (starts("<!--")) {
                position_ += 4;
                skip_until("-->", "Unterminated XML comment");
            } else if (starts("<?")) {
                position_ += 2;
                skip_until("?>", "Unterminated XML processing instruction");
            } else if (starts("<![CDATA[")) {
                position_ += 9;
                const auto end = source_.find("]]>", position_);
                if (end == std::string_view::npos) fail("Unterminated XML CDATA");
                append_text(source_.substr(position_, end - position_));
                position_ = end + 3;
            } else if (starts("<!DOCTYPE") || starts("<!doctype")) {
                position_ += 9;
                skip_doctype();
            } else if (starts("</")) parse_close_tag();
            else if (starts("<!")) fail("Unsupported XML declaration");
            else {
                ++position_;
                parse_start_tag();
            }
        }
        if (stack_.size() != 1) fail("Unterminated XML element");
    }

    std::string_view source_;
    const PublicationLimits& limits_;
    std::size_t position_ = 0;
    std::vector<XmlNode> nodes_;
    std::vector<std::size_t> parents_{0};
    std::vector<std::size_t> stack_;
};

std::string read_resource(ResourceProvider& resources, std::string_view href,
                          std::size_t maximum) {
    const auto info = resources.describe(href);
    if (info && info->byte_size > maximum)
        fail("EPUB metadata resource exceeds limit: " + std::string(href));
    std::string output;
    output.reserve(info
        ? std::min<std::size_t>(maximum, static_cast<std::size_t>(info->byte_size))
        : 0);
    bool overflow = false;
    const auto completed = resources.read(href, [&](ResourceChunk chunk) {
        if (chunk.size() > maximum - std::min(maximum, output.size())) {
            overflow = true;
            return false;
        }
        output.append(reinterpret_cast<const char*>(chunk.data()), chunk.size());
        return true;
    });
    if (overflow) fail("EPUB metadata resource exceeds limit: " + std::string(href));
    if (!completed) fail("Could not read EPUB metadata resource: " + std::string(href));
    return output;
}

int hex_value(char value) {
    if (value >= '0' && value <= '9') return value - '0';
    if (value >= 'a' && value <= 'f') return value - 'a' + 10;
    if (value >= 'A' && value <= 'F') return value - 'A' + 10;
    return -1;
}

std::string decode_path(std::string_view value) {
    std::string output;
    output.reserve(value.size());
    for (std::size_t index = 0; index < value.size(); ++index) {
        if (value[index] != '%') {
            output.push_back(value[index]);
            continue;
        }
        if (index + 2 >= value.size()) fail("Invalid percent-encoded EPUB href");
        const auto high = hex_value(value[index + 1]);
        const auto low = hex_value(value[index + 2]);
        if (high < 0 || low < 0) fail("Invalid percent-encoded EPUB href");
        output.push_back(static_cast<char>((high << 4) | low));
        index += 2;
    }
    return output;
}

std::optional<std::string> resolve_href(std::string_view reference,
                                        std::string_view base,
                                        bool clamp_to_container_root = false) {
    auto path = reference.substr(0, reference.find_first_of("?#"));
    const bool self_reference = path.empty();
    if (self_reference) path = base;
    const auto colon = path.find(':');
    const auto slash = path.find('/');
    if ((colon != std::string_view::npos &&
         (slash == std::string_view::npos || colon < slash)) ||
        path.starts_with("//")) return std::nullopt;
    const bool root_absolute = path.starts_with('/');
    if (root_absolute && !clamp_to_container_root) return std::nullopt;
    const auto decoded = decode_path(path);
    std::vector<std::string> segments;
    if (!self_reference && !root_absolute) {
        const auto base_end = base.rfind('/');
        if (base_end != std::string_view::npos) {
            std::string_view base_directory = base.substr(0, base_end);
            for (std::size_t start = 0; start <= base_directory.size();) {
                const auto end = base_directory.find('/', start);
                const auto actual = end == std::string_view::npos ? base_directory.size() : end;
                if (actual > start) segments.emplace_back(base_directory.substr(start, actual - start));
                if (end == std::string_view::npos) break;
                start = end + 1;
            }
        }
    }
    for (std::size_t start = 0; start <= decoded.size();) {
        const auto end = decoded.find('/', start);
        const auto actual = end == std::string::npos ? decoded.size() : end;
        const auto segment = std::string_view(decoded).substr(start, actual - start);
        if (segment.empty() || segment == ".") {}
        else if (segment == "..") {
            if (segments.empty()) {
                if (!clamp_to_container_root) return std::nullopt;
            } else segments.pop_back();
        } else {
            if (segment.find('\\') != std::string_view::npos ||
                segment.find('\0') != std::string_view::npos)
                return std::nullopt;
            segments.emplace_back(segment);
        }
        if (end == std::string::npos) break;
        start = end + 1;
    }
    if (segments.empty()) return std::nullopt;
    std::string output;
    for (const auto& segment : segments) {
        if (!output.empty()) output.push_back('/');
        output += segment;
    }
    return output;
}

std::string require_href(std::string_view reference, std::string_view base,
                         const char* purpose,
                         bool clamp_to_container_root = false) {
    const auto resolved = resolve_href(reference, base, clamp_to_container_root);
    if (!resolved) fail(std::string("Invalid EPUB ") + purpose + " href");
    return *resolved;
}

std::string title(const XmlDocument& document, std::size_t node,
                  const PublicationLimits& limits, std::string fallback = {}) {
    auto value = document.text_content(node, limits.maximum_title_bytes);
    return value.empty() ? std::move(fallback) : value;
}

std::vector<NavigationNode> parse_navigation_list(
    const XmlDocument& document, std::size_t list, std::string_view navigation_href,
    const PublicationLimits& limits, std::size_t depth, std::size_t& count) {
    if (depth > limits.maximum_xml_depth) fail("EPUB navigation depth exceeds limit");
    std::vector<NavigationNode> output;
    for (const auto item : document.children(list, "li")) {
        if (++count > limits.maximum_xml_nodes) fail("EPUB navigation node count exceeds limit");
        std::optional<std::size_t> label;
        std::optional<std::size_t> child_list;
        for (const auto child : document.node(item).children) {
            const auto name = local_name(document.node(child).name);
            if (!label && (ascii_equal(name, "a") || ascii_equal(name, "span"))) label = child;
            if (!child_list && (ascii_equal(name, "ol") || ascii_equal(name, "ul")))
                child_list = child;
        }
        auto children = child_list ? parse_navigation_list(
            document, *child_list, navigation_href, limits, depth + 1, count) :
            std::vector<NavigationNode>{};
        if (!label && children.empty()) continue;
        NavigationNode result;
        result.title = label ? title(document, *label, limits, "Untitled section")
                             : "Untitled section";
        if (label && ascii_equal(local_name(document.node(*label).name), "a")) {
            const auto reference = document.attribute(*label, "href");
            if (!reference.empty()) if (const auto path = resolve_href(reference, navigation_href)) {
                const auto fragment_at = reference.find('#');
                result.href = *path + (fragment_at == std::string_view::npos ? "" :
                    std::string(reference.substr(fragment_at)));
            }
        }
        result.children = std::move(children);
        output.push_back(std::move(result));
    }
    return output;
}

std::vector<NavigationNode> parse_navigation(
    ResourceProvider& resources, std::string_view href,
    const PublicationLimits& limits) {
    const auto source = read_resource(resources, href, limits.maximum_navigation_bytes);
    const XmlDocument document(source, limits);
    std::optional<std::size_t> toc;
    for (const auto root : document.roots()) {
        for (const auto nav : document.descendants(root, "nav")) {
            const auto type = document.attribute(nav, "epub:type");
            const auto fallback_type = document.attribute(nav, "type");
            const auto role = document.attribute(nav, "role");
            if (has_token(tokens(type), "toc") || has_token(tokens(fallback_type), "toc") ||
                has_token(tokens(role), "doc-toc")) {
                toc = nav;
                break;
            }
        }
        if (toc) break;
    }
    if (!toc) return {};
    std::optional<std::size_t> list;
    for (const auto child : document.node(*toc).children) {
        const auto name = local_name(document.node(child).name);
        if (ascii_equal(name, "ol") || ascii_equal(name, "ul")) {
            list = child;
            break;
        }
    }
    if (!list) return {};
    std::size_t count = 0;
    return parse_navigation_list(document, *list, href, limits, 1, count);
}

std::vector<NavigationNode> parse_ncx_points(
    const XmlDocument& document, std::size_t parent, std::string_view ncx_href,
    const PublicationLimits& limits, std::size_t depth, std::size_t& count) {
    if (depth > limits.maximum_xml_depth) fail("EPUB NCX depth exceeds limit");
    std::vector<NavigationNode> output;
    for (const auto point : document.children(parent, "navPoint")) {
        if (++count > limits.maximum_xml_nodes) fail("EPUB NCX node count exceeds limit");
        NavigationNode result;
        const auto nav_label = document.first_child(point, "navLabel");
        const auto text = nav_label ? document.first_descendant(*nav_label, "text") : std::nullopt;
        result.title = text ? title(document, *text, limits, "Untitled section") :
                              "Untitled section";
        if (const auto content = document.first_child(point, "content")) {
            const auto reference = document.attribute(*content, "src");
            if (!reference.empty()) if (const auto path = resolve_href(reference, ncx_href)) {
                const auto fragment_at = reference.find('#');
                result.href = *path + (fragment_at == std::string_view::npos ? "" :
                    std::string(reference.substr(fragment_at)));
            }
        }
        result.children = parse_ncx_points(
            document, point, ncx_href, limits, depth + 1, count);
        output.push_back(std::move(result));
    }
    return output;
}

std::vector<NavigationNode> parse_ncx(
    ResourceProvider& resources, std::string_view href,
    const PublicationLimits& limits) {
    const auto source = read_resource(resources, href, limits.maximum_navigation_bytes);
    const XmlDocument document(source, limits);
    for (const auto root : document.roots()) {
        if (const auto nav_map = document.first_descendant(root, "navMap")) {
            std::size_t count = 0;
            return parse_ncx_points(document, *nav_map, href, limits, 1, count);
        }
    }
    return {};
}

struct SourcePatch {
    std::size_t begin = 0;
    std::size_t end = 0;
    std::string replacement;
};

std::string escape_xml_text(std::string_view value) {
    std::string output;
    output.reserve(value.size());
    for (const auto raw : value) {
        const auto byte = static_cast<unsigned char>(raw);
        if (byte < 0x20 && raw != '\t' && raw != '\n' && raw != '\r')
            fail("EPUB metadata contains an invalid XML character");
        switch (raw) {
            case '&': output += "&amp;"; break;
            case '<': output += "&lt;"; break;
            case '>': output += "&gt;"; break;
            default: output.push_back(raw); break;
        }
    }
    return output;
}

bool is_dublin_core_name(std::string_view name) {
    return ascii_equal(name, "title") || ascii_equal(name, "language") ||
           ascii_equal(name, "identifier") || ascii_equal(name, "creator") ||
           ascii_equal(name, "contributor") || ascii_equal(name, "publisher") ||
           ascii_equal(name, "subject") || ascii_equal(name, "description") ||
           ascii_equal(name, "date") || ascii_equal(name, "type") ||
           ascii_equal(name, "format") || ascii_equal(name, "source") ||
           ascii_equal(name, "relation") || ascii_equal(name, "coverage") ||
           ascii_equal(name, "rights");
}

std::string metadata_element_name(const XmlDocument& document, std::size_t metadata,
                                  std::string_view requested) {
    for (const auto child : document.node(metadata).children) {
        const auto& name = document.node(child).name;
        if (ascii_equal(local_name(name), requested)) return name;
    }
    for (const auto child : document.node(metadata).children) {
        const auto& name = document.node(child).name;
        if (!is_dublin_core_name(local_name(name))) continue;
        const auto separator = name.rfind(':');
        return separator == std::string::npos
            ? std::string(requested)
            : name.substr(0, separator + 1) + std::string(requested);
    }
    return std::string(requested);
}

std::string rewritten_self_closing_node(std::string_view source, const XmlNode& node,
                                        std::string_view escaped_value) {
    auto slash = node.start_tag_end;
    while (slash > node.source_begin && source[slash - 1] != '/') --slash;
    if (slash <= node.source_begin) fail("Invalid self-closing EPUB metadata element");
    auto prefix_end = slash - 1;
    while (prefix_end > node.source_begin && xml_space(source[prefix_end - 1])) --prefix_end;
    std::string output(source.substr(node.source_begin, prefix_end - node.source_begin));
    output.push_back('>');
    output.append(escaped_value);
    output += "</";
    output += node.name;
    output.push_back('>');
    return output;
}

void append_metadata_patches(const XmlDocument& document, std::string_view source,
                             std::size_t metadata, std::string_view local,
                             const std::optional<std::vector<std::string>>& replacement,
                             const PublicationLimits& limits,
                             std::vector<SourcePatch>& patches,
                             std::vector<std::pair<std::string, std::string>>& additions,
                             std::size_t& generated_bytes) {
    if (!replacement) return;
    if (replacement->size() > limits.maximum_xml_nodes)
        fail("EPUB metadata replacement count exceeds limit");
    const auto existing = document.children(metadata, local);
    const auto shared = std::min(existing.size(), replacement->size());
    for (std::size_t index = 0; index < shared; ++index) {
        const auto& value = (*replacement)[index];
        if (value.size() > limits.maximum_title_bytes)
            fail("EPUB metadata replacement exceeds value limit");
        const auto escaped = escape_xml_text(value);
        if (escaped.size() > limits.maximum_package_bytes -
                std::min(limits.maximum_package_bytes, generated_bytes))
            fail("EPUB metadata replacements exceed package limit");
        generated_bytes += escaped.size();
        const auto& node = document.node(existing[index]);
        if (node.self_closing) {
            patches.push_back({node.source_begin, node.source_end,
                rewritten_self_closing_node(source, node, escaped)});
        } else {
            patches.push_back({node.start_tag_end, node.end_tag_begin, escaped});
        }
    }
    for (std::size_t index = shared; index < existing.size(); ++index) {
        const auto& node = document.node(existing[index]);
        patches.push_back({node.source_begin, node.source_end, {}});
    }
    const auto qualified_name = metadata_element_name(document, metadata, local);
    for (std::size_t index = shared; index < replacement->size(); ++index) {
        const auto& value = (*replacement)[index];
        if (value.size() > limits.maximum_title_bytes)
            fail("EPUB metadata replacement exceeds value limit");
        auto escaped = escape_xml_text(value);
        const auto markup_bytes = qualified_name.size() * 2U + 5U;
        if (markup_bytes > limits.maximum_package_bytes -
                std::min(limits.maximum_package_bytes, generated_bytes) ||
            escaped.size() > limits.maximum_package_bytes - generated_bytes - markup_bytes)
            fail("EPUB metadata replacements exceed package limit");
        generated_bytes += markup_bytes + escaped.size();
        additions.emplace_back(qualified_name, std::move(escaped));
    }
}

}  // namespace

Publication open_publication(ResourceProvider& resources,
                             std::string_view container_href,
                             const PublicationLimits& limits,
                             const PublicationOpenOptions& options) {
    if (limits.maximum_container_bytes == 0 || limits.maximum_package_bytes == 0 ||
        limits.maximum_navigation_bytes == 0 || limits.maximum_xml_nodes < 2 ||
        limits.maximum_xml_depth == 0 || limits.maximum_attributes_per_node == 0 ||
        limits.maximum_title_bytes == 0)
        fail("Invalid EPUB publication limits");
    const auto normalized_container = require_href(container_href, "", "container");
    const auto container_source = read_resource(
        resources, normalized_container, limits.maximum_container_bytes);
    const XmlDocument container(container_source, limits);
    std::optional<std::size_t> rootfile;
    for (const auto root : container.roots()) {
        rootfile = container.first_descendant(root, "rootfile");
        if (rootfile) break;
    }
    if (!rootfile) fail("EPUB container has no rootfile");
    const auto package_reference = container.attribute(*rootfile, "full-path");
    if (package_reference.empty()) fail("EPUB container rootfile has no full-path");
    const auto package_href = require_href(package_reference, "", "package");
    const auto package_source = read_resource(
        resources, package_href, limits.maximum_package_bytes);
    const XmlDocument package(package_source, limits);
    std::optional<std::size_t> package_node;
    for (const auto root : package.roots()) {
        if (ascii_equal(local_name(package.node(root).name), "package")) package_node = root;
        else package_node = package.first_descendant(root, "package");
        if (package_node) break;
    }
    if (!package_node) fail("EPUB package document has no package element");

    Publication output;
    output.package_href = package_href;
    std::optional<std::size_t> metadata_node;
    if (const auto metadata = package.first_child(*package_node, "metadata")) {
        metadata_node = metadata;
        const auto read_metadata = [&](std::string_view name) {
            std::vector<std::string> values;
            for (const auto node : package.children(*metadata, name)) {
                auto value = title(package, node, limits, "");
                if (!value.empty()) values.push_back(std::move(value));
            }
            return values;
        };
        output.titles = read_metadata("title");
        output.languages = read_metadata("language");
        output.authors = read_metadata("creator");
        output.publishers = read_metadata("publisher");
        output.subjects = read_metadata("subject");
        output.descriptions = read_metadata("description");
        if (!output.titles.empty()) output.metadata.title = output.titles.front();
        if (!output.languages.empty()) output.metadata.language = output.languages.front();
        if (!output.authors.empty()) output.metadata.author = output.authors.front();
        const auto unique_identifier = package.attribute(*package_node, "unique-identifier");
        for (const auto identifier : package.descendants(*metadata, "identifier")) {
            if (unique_identifier.empty() ||
                package.attribute(identifier, "id") == unique_identifier) {
                output.metadata.identifier = title(package, identifier, limits);
                if (!output.metadata.identifier.empty()) break;
            }
        }
    }

    const auto manifest_node = package.first_child(*package_node, "manifest");
    const auto spine_node = package.first_child(*package_node, "spine");
    if (!manifest_node || !spine_node) fail("EPUB package is missing manifest or spine");
    std::unordered_map<std::string, std::size_t> manifest_by_id;
    for (const auto item : package.children(*manifest_node, "item")) {
        ManifestItem manifest;
        manifest.id = std::string(package.attribute(item, "id"));
        const auto href = package.attribute(item, "href");
        manifest.media_type = std::string(package.attribute(item, "media-type"));
        manifest.properties = tokens(package.attribute(item, "properties"));
        if (const auto fallback = package.attribute(item, "fallback"); !fallback.empty())
            manifest.fallback_id = std::string(fallback);
        if (const auto overlay = package.attribute(item, "media-overlay"); !overlay.empty())
            manifest.media_overlay_id = std::string(overlay);
        if (manifest.id.empty() || href.empty()) continue;
        // OCF URLs have a virtual root. A leading slash and excessive `..`
        // clamp to that root; the platform ResourceProvider still confines the
        // normalized result to the extracted publication directory.
        manifest.href = require_href(href, package_href, "manifest item", true);
        if (!manifest_by_id.emplace(manifest.id, output.manifest.size()).second)
            fail("Duplicate EPUB manifest id: " + manifest.id);
        output.manifest.push_back(std::move(manifest));
    }
    if (output.manifest.empty()) fail("EPUB manifest is empty");

    // Cover discovery is metadata only. Keep the normalized href even when the
    // platform has not decoded the image yet, so cover loading stays lazy.
    for (const auto& item : output.manifest) {
        if (has_token(item.properties, "cover-image")) {
            output.cover_href = item.href;
            break;
        }
    }
    if (!output.cover_href && metadata_node) {
        for (const auto meta : package.children(*metadata_node, "meta")) {
            if (!ascii_equal(package.attribute(meta, "name"), "cover")) continue;
            const auto cover_id = std::string(package.attribute(meta, "content"));
            const auto found = manifest_by_id.find(cover_id);
            if (found != manifest_by_id.end()) {
                output.cover_href = output.manifest[found->second].href;
                break;
            }
        }
    }
    if (!output.cover_href) {
        if (const auto guide = package.first_child(*package_node, "guide")) {
            for (const auto reference : package.children(*guide, "reference")) {
                if (!has_token(tokens(package.attribute(reference, "type")), "cover")) continue;
                if (const auto href = resolve_href(
                        package.attribute(reference, "href"), package_href, true)) {
                    output.cover_href = *href;
                    break;
                }
            }
        }
    }
    output.page_progression = ascii_equal(
        package.attribute(*spine_node, "page-progression-direction"), "rtl")
        ? PageProgression::RightToLeft : PageProgression::LeftToRight;
    for (const auto itemref : package.children(*spine_node, "itemref")) {
        const auto idref = std::string(package.attribute(itemref, "idref"));
        const auto found = manifest_by_id.find(idref);
        if (idref.empty() || found == manifest_by_id.end())
            fail("EPUB spine references a missing manifest item");
        const auto& manifest = output.manifest[found->second];
        output.spine.push_back({
            idref, manifest.href, manifest.media_type,
            tokens(package.attribute(itemref, "properties")),
            !ascii_equal(package.attribute(itemref, "linear"), "no"),
        });
    }
    if (output.spine.empty()) fail("EPUB spine is empty");

    if (!options.read_navigation) return output;

    const ManifestItem* navigation = nullptr;
    for (const auto& item : output.manifest)
        if (has_token(item.properties, "nav")) { navigation = &item; break; }
    if (navigation) {
        output.table_of_contents = parse_navigation(resources, navigation->href, limits);
        output.navigation_href = navigation->href;
    }
    if (output.table_of_contents.empty()) {
        const auto toc_id = package.attribute(*spine_node, "toc");
        const ManifestItem* ncx = nullptr;
        if (!toc_id.empty()) {
            const auto found = manifest_by_id.find(std::string(toc_id));
            if (found != manifest_by_id.end()) ncx = &output.manifest[found->second];
        }
        if (!ncx) for (const auto& item : output.manifest)
            if (ascii_equal(item.media_type, "application/x-dtbncx+xml")) {
                ncx = &item;
                break;
            }
        if (ncx) {
            output.table_of_contents = parse_ncx(resources, ncx->href, limits);
            output.navigation_href = ncx->href;
        }
    }
    return output;
}

std::vector<EncryptedFontResource> read_encrypted_font_resources(
    ResourceProvider& resources, const PublicationLimits& limits) {
    constexpr std::string_view ocf = "urn:oasis:names:tc:opendocument:xmlns:container";
    constexpr std::string_view enc = "http://www.w3.org/2001/04/xmlenc#";
    constexpr std::string_view opf = "http://www.idpf.org/2007/opf";
    constexpr std::string_view dc = "http://purl.org/dc/elements/1.1/";
    if (!resources.describe("META-INF/encryption.xml")) return {};
    const auto source = read_resource(resources, "META-INF/encryption.xml", 1024 * 1024);
    const XmlDocument document(source, limits);
    if (document.roots().size() != 1 || !document.is_named(document.roots().front(), "encryption", ocf))
        fail("Invalid EPUB encryption manifest");
    std::vector<EncryptedFontResource> output;
    for (auto entry : document.node(document.roots().front()).children) {
        if (!document.is_named(entry, "EncryptedData", enc)) continue;
        if (output.size() >= 4096) fail("EPUB encryption entry limit exceeded");
        std::optional<std::size_t> method, cipher, reference;
        for (auto child : document.node(entry).children) {
            if (document.is_named(child, "EncryptionMethod", enc)) {
                if (method) fail("Duplicate encryption method"); method = child;
            } else if (document.is_named(child, "CipherData", enc)) {
                if (cipher) fail("Duplicate cipher data"); cipher = child;
            }
        }
        if (cipher) for (auto child : document.node(*cipher).children)
            if (document.is_named(child, "CipherReference", enc)) {
                if (reference) fail("Duplicate cipher reference"); reference = child;
            }
        if (!method || !reference) fail("Incomplete EPUB encryption entry");
        auto uri = document.attribute(*reference, "URI");
        if (uri.empty() || uri.find_first_of("?#") != std::string_view::npos)
            fail("Invalid encrypted font URI");
        auto href = resolve_href(uri, "");
        if (!href || href->empty()) fail("Invalid encrypted font path");
        for (const auto& previous : output) if (previous.href == *href) fail("Duplicate encrypted font path");
        output.push_back({*href, std::string(document.attribute(*method, "Algorithm")), {}});
    }
    if (output.empty()) return output;
    PublicationOpenOptions options; options.read_navigation = false;
    auto publication = open_publication(resources, "META-INF/container.xml", limits, options);
    const auto package_source = read_resource(resources, publication.package_href, limits.maximum_package_bytes);
    const XmlDocument package(package_source, limits);
    if (package.roots().size() != 1 || !package.is_named(package.roots().front(), "package", opf))
        fail("Invalid EPUB font package");
    const auto root = package.roots().front();
    const auto unique_id = package.attribute(root, "unique-identifier");
    std::string unique, uuid;
    for (auto metadata : package.node(root).children) {
        if (!package.is_named(metadata, "metadata", opf)) continue;
        for (auto identifier : package.node(metadata).children) {
            if (!package.is_named(identifier, "identifier", dc)) continue;
            const auto text = package.text_content(identifier, limits.maximum_title_bytes);
            if (!unique_id.empty() && package.attribute(identifier, "id") == unique_id) {
                if (!unique.empty()) fail("Duplicate EPUB unique identifier"); unique = text;
            }
            if (uuid.empty() && text.starts_with("urn:uuid:")) uuid = text;
        }
    }
    for (auto& resource : output)
        resource.identifier = resource.algorithm == "http://www.idpf.org/2008/embedding" ? unique : uuid;
    return output;
}

std::string rewrite_package_metadata(std::string_view package_source,
                                     const PublicationMetadataEdit& edit,
                                     const PublicationLimits& limits) {
    if (limits.maximum_package_bytes == 0 || limits.maximum_xml_nodes < 2 ||
        limits.maximum_xml_depth == 0 || limits.maximum_attributes_per_node == 0 ||
        limits.maximum_title_bytes == 0 ||
        package_source.size() > limits.maximum_package_bytes)
        fail("Invalid or oversized EPUB package metadata edit");

    const XmlDocument package(package_source, limits);
    std::optional<std::size_t> package_node;
    for (const auto root : package.roots()) {
        if (ascii_equal(local_name(package.node(root).name), "package")) package_node = root;
        else package_node = package.first_descendant(root, "package");
        if (package_node) break;
    }
    if (!package_node) fail("EPUB package document has no package element");
    const auto metadata = package.first_child(*package_node, "metadata");
    if (!metadata) fail("EPUB package document has no metadata element");
    const auto& metadata_node = package.node(*metadata);
    if (metadata_node.self_closing)
        fail("Self-closing EPUB metadata element cannot be edited safely");

    std::vector<SourcePatch> patches;
    std::vector<std::pair<std::string, std::string>> additions;
    std::size_t generated_bytes = 0;
    append_metadata_patches(package, package_source, *metadata, "title",
        edit.titles, limits, patches, additions, generated_bytes);
    append_metadata_patches(package, package_source, *metadata, "creator",
        edit.authors, limits, patches, additions, generated_bytes);
    append_metadata_patches(package, package_source, *metadata, "publisher",
        edit.publishers, limits, patches, additions, generated_bytes);
    append_metadata_patches(package, package_source, *metadata, "description",
        edit.descriptions, limits, patches, additions, generated_bytes);

    if (!additions.empty()) {
        auto whitespace_begin = metadata_node.end_tag_begin;
        while (whitespace_begin > metadata_node.start_tag_end &&
               xml_space(package_source[whitespace_begin - 1])) --whitespace_begin;
        const auto closing_whitespace = package_source.substr(
            whitespace_begin, metadata_node.end_tag_begin - whitespace_begin);
        std::string closing_indent;
        const auto newline = closing_whitespace.rfind('\n');
        if (newline != std::string_view::npos)
            closing_indent = std::string(closing_whitespace.substr(newline + 1));
        const auto child_indent = closing_indent + "  ";
        std::string inserted;
        for (const auto& [name, value] : additions) {
            inserted.push_back('\n');
            inserted += child_indent;
            inserted.push_back('<');
            inserted += name;
            inserted.push_back('>');
            inserted += value;
            inserted += "</";
            inserted += name;
            inserted.push_back('>');
        }
        inserted.append(closing_whitespace);
        patches.push_back({whitespace_begin, metadata_node.end_tag_begin, std::move(inserted)});
    }

    std::sort(patches.begin(), patches.end(), [](const auto& left, const auto& right) {
        if (left.begin != right.begin) return left.begin > right.begin;
        return left.end > right.end;
    });
    std::size_t previous_begin = package_source.size();
    std::string output(package_source);
    for (const auto& patch : patches) {
        if (patch.begin > patch.end || patch.end > previous_begin)
            fail("Overlapping EPUB metadata edits");
        output.replace(patch.begin, patch.end - patch.begin, patch.replacement);
        previous_begin = patch.begin;
        if (output.size() > limits.maximum_package_bytes)
            fail("Edited EPUB package document exceeds limit");
    }
    return output;
}

ManifestFallbackResolution resolve_manifest_fallback(
    const Publication& publication,
    std::string_view manifest_id,
    const ManifestItemSupport& supports) {
    ManifestFallbackResolution result;
    if (!supports) return result;

    std::unordered_map<std::string_view, std::size_t> by_id;
    by_id.reserve(publication.manifest.size());
    for (std::size_t index = 0; index < publication.manifest.size(); ++index)
        by_id.emplace(publication.manifest[index].id, index);

    auto found = by_id.find(manifest_id);
    if (found == by_id.end()) {
        result.status = ManifestFallbackStatus::MissingTarget;
        return result;
    }
    std::vector<bool> visited(publication.manifest.size(), false);
    auto index = found->second;
    while (true) {
        if (visited[index]) {
            result.status = ManifestFallbackStatus::Cycle;
            return result;
        }
        visited[index] = true;
        result.chain.push_back(index);
        const auto& item = publication.manifest[index];
        if (supports(item)) {
            result.status = ManifestFallbackStatus::Resolved;
            result.manifest_index = index;
            return result;
        }
        if (!item.fallback_id) {
            result.status = ManifestFallbackStatus::Unsupported;
            return result;
        }
        found = by_id.find(*item.fallback_id);
        if (found == by_id.end()) {
            result.status = ManifestFallbackStatus::MissingTarget;
            return result;
        }
        index = found->second;
    }
}

}  // namespace bookcore::epub
