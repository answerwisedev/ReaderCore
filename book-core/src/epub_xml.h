#pragma once

#include "book/core/epub_publication.h"

#include <algorithm>
#include <charconv>
#include <cctype>
#include <cstdint>
#include <limits>
#include <utility>

// Shared bounded XML reader for EPUB packages, navigation and SMIL.
namespace bookcore::epub::xml {

[[noreturn]] inline void fail(const std::string& message) {
    throw PublicationError(message);
}

inline bool ascii_equal(std::string_view left, std::string_view right) {
    if (left.size() != right.size()) return false;
    for (std::size_t i = 0; i < left.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(left[i])) !=
            std::tolower(static_cast<unsigned char>(right[i]))) return false;
    }
    return true;
}

inline std::string_view local_name(std::string_view name) {
    const auto separator = name.rfind(':');
    return separator == std::string_view::npos ? name : name.substr(separator + 1);
}

inline bool xml_space(char value) {
    return value == ' ' || value == '\t' || value == '\r' || value == '\n';
}

inline std::string_view trim(std::string_view value) {
    while (!value.empty() && xml_space(value.front())) value.remove_prefix(1);
    while (!value.empty() && xml_space(value.back())) value.remove_suffix(1);
    return value;
}

inline std::vector<std::string> tokens(std::string_view value) {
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

inline bool has_token(const std::vector<std::string>& values, std::string_view expected) {
    return std::any_of(values.begin(), values.end(), [&](const auto& value) {
        return ascii_equal(value, expected);
    });
}

inline void append_utf8(std::string& output, std::uint32_t scalar) {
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

inline std::string decode_entities(std::string_view value) {
    std::string output;
    output.reserve(value.size());
    for (std::size_t index = 0; index < value.size();) {
        if (value[index] != '&') {
            output.push_back(value[index++]);
            continue;
        }
        // Bound the search itself, including on long runs of bare ampersands.
        const auto length = value.substr(index + 1, 32).find(';');
        if (length == std::string_view::npos) {
            output.push_back(value[index++]);
            continue;
        }
        const auto end = index + 1 + length;
        const auto entity = value.substr(index + 1, length);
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

    std::string_view epub_attribute(std::size_t index, std::string_view name) const {
        for (const auto& attr : node(index).attributes) {
            const auto colon = attr.name.find(':');
            if (colon == std::string::npos || local_name(attr.name) != name) continue;
            const auto prefix = attr.name.substr(0, colon);
            const auto key = "xmlns:" + prefix;
            bool declared = false;
            for (auto i = index; i && !declared; i = parents_.at(i)) {
                for (const auto& declaration : node(i).attributes) {
                    if (declaration.name != key) continue;
                    if (declaration.value == "http://www.idpf.org/2007/ops") return attr.value;
                    declared = true;
                    break;
                }
            }
            // Existing books sometimes omit the conventional declaration.
            if (!declared && prefix == "epub") return attr.value;
        }
        return {};
    }

    std::string_view epub_type(std::size_t index) const {
        return epub_attribute(index, "type");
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

inline std::string read_resource(ResourceProvider& resources, std::string_view href,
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

} // namespace bookcore::epub::xml
