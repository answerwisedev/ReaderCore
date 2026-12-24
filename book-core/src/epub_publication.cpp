#include "book/core/epub_publication.h"
#include "epub_fixed_input.h"
#include "epub_xml.h"
#include "utf8_validation.h"

#include <algorithm>
#include <charconv>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <limits>
#include <locale>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace bookcore::epub {
namespace {

using namespace xml;

// EPUB RS 3.3 property expansion: an explicit mapping on package takes
// precedence over a reserved prefix. XML namespace declarations are separate.
class PackageVocabulary {
public:
    explicit PackageVocabulary(std::string_view declarations) {
        prefixes_["rendition"] = rendition_url;
        prefixes_["media"] = media_url;
        const auto next = [&]() {
            const auto token = declarations.substr(0, declarations.find_first_of(" \r\n\t"));
            declarations.remove_prefix(token.size());
            while (!declarations.empty() && xml_space(declarations.front()))
                declarations.remove_prefix(1);
            return token;
        };
        declarations = trim(declarations);
        while (!declarations.empty()) {
            const auto key = next();
            if (key.size() > 1 && key.back() == ':' && !declarations.empty())
                prefixes_[key.substr(0, key.size() - 1)] = next();
        }
    }

    std::string_view reference(std::string_view property, bool itemref, bool media = false) const {
        property = trim(property);
        const auto colon = property.find(':');
        if (colon == std::string_view::npos)
            return itemref && property.starts_with("page-spread-") ? property : std::string_view{};
        const auto found = prefixes_.find(property.substr(0, colon));
        if (found == prefixes_.end()) return {};
        const auto name = property.substr(colon + 1);
        if (media) return found->second == media_url ? name : std::string_view{};
        if (found->second == rendition_url ||
            (itemref && found->second == "http://idpf.org/epub/vocab/package/itemref/#" &&
             name.starts_with("page-spread-"))) return name;
        return {};
    }

private:
    static constexpr std::string_view rendition_url = "http://www.idpf.org/vocab/rendition/#";
    static constexpr std::string_view media_url = "http://www.idpf.org/epub/vocab/overlays/#";
    std::unordered_map<std::string_view, std::string_view> prefixes_;
};

void set_rendition(Rendition& result, std::string_view name, std::string_view value) {
    if (name == "layout") {
        if (value == "pre-paginated") result.layout = RenditionLayout::PrePaginated;
        else if (value == "reflowable") result.layout = RenditionLayout::Reflowable;
    } else if (name == "orientation") {
        if (value == "auto") result.orientation = RenditionOrientation::Auto;
        else if (value == "portrait") result.orientation = RenditionOrientation::Portrait;
        else if (value == "landscape") result.orientation = RenditionOrientation::Landscape;
    } else if (name == "spread") {
        if (value == "auto") result.spread = RenditionSpread::Auto;
        else if (value == "none") result.spread = RenditionSpread::None;
        else if (value == "landscape") result.spread = RenditionSpread::Landscape;
        // EPUB RS 3.3 §8.1.1.3 treats the deprecated portrait spread as both.
        else if (value == "both" || value == "portrait") result.spread = RenditionSpread::Both;
    }
}

void apply_item_overrides(SpineItem& item, const PackageVocabulary& vocabulary) {
    // Prefer the first valid declaration per group in a malformed itemref.
    auto& result = item.rendition;
    for (auto it = item.properties.rbegin(); it != item.properties.rend(); ++it) {
        const auto ref = vocabulary.reference(*it, true);
        if (ref == "page-spread-left") result.side = PageSpread::Left;
        else if (ref == "page-spread-right") result.side = PageSpread::Right;
        else if (ref == "page-spread-center") result.side = PageSpread::Center;
        else if (const auto separator = ref.find('-'); separator != std::string_view::npos)
            set_rendition(result, ref.substr(0, separator), ref.substr(separator + 1));
    }
    if (result.side == PageSpread::Center) result.spread = RenditionSpread::None;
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
    // Base paths came from the manifest and have already been decoded.
    const auto decoded = self_reference ? std::string(path) : decode_path(path);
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

// One budget for all three lists and the optional NCX fallback. A short
// relative link can expand to a long path after normalization.
struct NavigationBudget {
    const PublicationLimits& limits;
    std::size_t bytes;
    std::size_t nodes = 0;

    void charge(std::size_t count) {
        if (count > bytes) fail("EPUB navigation output exceeds limit");
        bytes -= count;
    }

    void enter(std::size_t depth) {
        if (depth > limits.maximum_xml_depth || ++nodes > limits.maximum_xml_nodes)
            fail("EPUB navigation structure exceeds limit");
    }

    void finish(NavigationNode& node, std::string_view reference, std::string_view base) {
        charge(node.title.size());
        reference = trim(reference);
        node.target = resolve_navigation_href(reference, base);
        if (!node.target) return;
        const auto split = reference.find('#');
        const auto suffix = split == std::string_view::npos ? std::string_view{} : reference.substr(split);
        charge(node.target->resource.size());
        charge(node.target->fragment.size());
        charge(node.target->resource.size());
        charge(suffix.size());
        node.href = node.target->resource;
        node.href->append(suffix);
    }

    std::vector<std::string> labels(std::string_view input) {
        if (input.size() > limits.maximum_title_bytes) fail("EPUB navigation tokens exceed limit");
        auto values = tokens(input);
        charge(input.size());
        for (const auto& value : values) charge(sizeof(value));
        return values;
    }
};

std::string navigation_label(const XmlDocument& doc, std::size_t label,
                             const PublicationLimits& limits) {
    auto value = trim(doc.attribute(label, "aria-label"));
    if (value.empty()) {
        auto text = doc.text_content(label, limits.maximum_title_bytes);
        if (!text.empty()) return text;
        value = trim(doc.attribute(label, "title"));
        if (value.empty()) {
            if (const auto image = doc.first_descendant(label, "img"))
                value = trim(doc.attribute(*image, "alt"));
        }
    }
    if (value.size() > limits.maximum_title_bytes) fail("EPUB navigation label exceeds limit");
    return value.empty() ? "Untitled section" : std::string(value);
}

std::vector<NavigationNode> parse_navigation_list(
    const XmlDocument& document, std::size_t list, std::string_view navigation_href,
    NavigationBudget& budget, std::size_t depth) {
    std::vector<NavigationNode> output;
    for (const auto item : document.children(list, "li")) {
        budget.enter(depth);
        std::optional<std::size_t> label;
        std::optional<std::size_t> child_list;
        for (const auto child : document.node(item).children) {
            const auto name = local_name(document.node(child).name);
            if (!label && (ascii_equal(name, "a") || ascii_equal(name, "span"))) label = child;
            if (!child_list && (ascii_equal(name, "ol") || ascii_equal(name, "ul")))
                child_list = child;
        }
        NavigationNode result;
        if (child_list) result.children = parse_navigation_list(
            document, *child_list, navigation_href, budget, depth + 1);
        if (!label && result.children.empty()) continue;
        std::string_view reference;
        if (label) {
            result.title = navigation_label(document, *label, budget.limits);
            result.types = budget.labels(document.epub_type(*label));
            result.roles = budget.labels(document.attribute(*label, "role"));
            if (ascii_equal(local_name(document.node(*label).name), "a"))
                reference = document.attribute(*label, "href");
        } else result.title = "Untitled section";
        budget.finish(result, reference, navigation_href);
        output.push_back(std::move(result));
    }
    return output;
}

void parse_navigation(ResourceProvider& resources, std::string_view href,
                      NavigationBudget& budget, Publication& book) {
    const auto source = read_resource(resources, href, budget.limits.maximum_navigation_bytes);
    const XmlDocument document(source, budget.limits);
    for (const auto root : document.roots()) {
        for (const auto nav : document.descendants(root, "nav")) {
            const auto type = document.epub_type(nav);
            const auto kinds = budget.labels(type.empty() ? document.attribute(nav, "type") : type);
            const auto roles = budget.labels(document.attribute(nav, "role"));
            std::vector<NavigationNode>* dest = nullptr;
            if (has_token(kinds, "toc")) dest = &book.table_of_contents;
            else if (has_token(kinds, "page-list")) dest = &book.page_list;
            else if (has_token(kinds, "landmarks")) dest = &book.landmarks;
            else if (has_token(roles, "doc-toc")) dest = &book.table_of_contents;
            else if (has_token(roles, "doc-pagelist")) dest = &book.page_list;
            if (!dest || !dest->empty()) continue;
            for (const auto child : document.node(nav).children) {
                const auto name = local_name(document.node(child).name);
                if (ascii_equal(name, "ol") || ascii_equal(name, "ul")) {
                    *dest = parse_navigation_list(document, child, href, budget, 1);
                    break;
                }
            }
        }
    }
}

std::vector<NavigationNode> parse_ncx_points(
    const XmlDocument& document, std::size_t parent, std::string_view ncx_href,
    NavigationBudget& budget, std::size_t depth, bool pages = false) {
    std::vector<NavigationNode> output;
    for (const auto point : document.children(parent, pages ? "pageTarget" : "navPoint")) {
        budget.enter(depth);
        NavigationNode result;
        const auto nav_label = document.first_child(point, "navLabel");
        const auto text = nav_label ? document.first_descendant(*nav_label, "text") : std::nullopt;
        result.title = text ? title(document, *text, budget.limits, "Untitled section") :
                              "Untitled section";
        const auto content = document.first_child(point, "content");
        budget.finish(result, content ? document.attribute(*content, "src") : std::string_view{}, ncx_href);
        if (!pages) result.children = parse_ncx_points(document, point, ncx_href, budget, depth + 1);
        output.push_back(std::move(result));
    }
    return output;
}

void parse_ncx(ResourceProvider& resources, std::string_view href,
               NavigationBudget& budget, Publication& book) {
    const auto source = read_resource(resources, href, budget.limits.maximum_navigation_bytes);
    const XmlDocument document(source, budget.limits);
    for (const auto root : document.roots()) {
        if (book.table_of_contents.empty()) {
            if (const auto map = document.first_descendant(root, "navMap"))
                book.table_of_contents = parse_ncx_points(document, *map, href, budget, 1);
        }
        if (book.page_list.empty()) {
            if (const auto pages = document.first_descendant(root, "pageList"))
                book.page_list = parse_ncx_points(document, *pages, href, budget, 1, true);
        }
    }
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

// Read a decimal prefix, leaving the suffix for the caller's grammar. Use
// the classic locale even when the host formats decimals with a comma.
float viewport_number(std::string_view& input) {
    auto rest = input;
    if (rest.starts_with('+') || rest.starts_with('-')) rest.remove_prefix(1);
    const auto digits = [](std::string_view& part) {
        const auto original = part.size();
        while (!part.empty() && part.front() >= '0' && part.front() <= '9')
            part.remove_prefix(1);
        return part.size() != original;
    };
    bool number = digits(rest);
    if (rest.starts_with('.')) {
        rest.remove_prefix(1);
        number = digits(rest) || number;
    }
    if (!number) fail("Invalid fixed-layout viewport number");
    if (rest.starts_with('e') || rest.starts_with('E')) {
        auto exponent = rest.substr(1);
        if (exponent.starts_with('+') || exponent.starts_with('-')) exponent.remove_prefix(1);
        if (digits(exponent)) rest = exponent;
    }
    const auto length = input.size() - rest.size();
    if (length > 64) fail("Fixed-layout viewport number exceeds limit");
    std::istringstream stream(std::string(input.substr(0, length)));
    stream.imbue(std::locale::classic());
    float result = 0;
    if (!(stream >> result) || !std::isfinite(result)) fail("Invalid fixed-layout viewport number");
    input = rest;
    return result;
}

// Strict callers need two positive numbers. Otherwise a device-relative or
// malformed length stays 0 for the layout to choose.
FixedViewport xhtml_viewport(std::string_view content, bool strict) {
    FixedViewport size;
    bool seen_width = false, seen_height = false;
    const auto length = [&](std::string_view& value) {
        if (strict) return viewport_number(value);
        try { return std::max(0.f, viewport_number(value)); }
        catch (const PublicationError&) { return 0.f; }
    };
    // Accept common malformed separators as well as comma-separated pairs.
    // An invalid first definition must not be repaired by a later duplicate.
    while (!content.empty()) {
        const auto start = content.find_first_not_of(" \t\r\n,;");
        if (start == std::string_view::npos) break;
        content.remove_prefix(start);
        const auto key = content.substr(0, content.find_first_of(" \t\r\n,;=:"));
        content.remove_prefix(key.size());
        while (!content.empty() && xml_space(content.front())) content.remove_prefix(1);
        if (!content.starts_with('=') && !content.starts_with(':')) continue;
        content.remove_prefix(1);
        while (!content.empty() && xml_space(content.front())) content.remove_prefix(1);
        auto value = content.substr(0, content.find_first_of(" \t\r\n,;"));
        content.remove_prefix(value.size());
        if (!seen_width && ascii_equal(key, "width")) {
            size.width = length(value);
            if (strict && size.width <= 0) fail("Invalid fixed-layout viewport width");
            seen_width = true;
        } else if (!seen_height && ascii_equal(key, "height")) {
            size.height = length(value);
            if (strict && size.height <= 0) fail("Invalid fixed-layout viewport height");
            seen_height = true;
        }
        if (size.width > 0 && size.height > 0) return size;
    }
    if (strict) fail("Missing fixed-layout viewport dimensions");
    return size;
}

FixedViewport svg_viewport(std::string_view view_box) {
    view_box = trim(view_box);
    float coordinates[4]{};
    for (unsigned i = 0; i < 4; ++i) {
        if (i > 0) {
            if (view_box.empty() || (!xml_space(view_box.front()) && view_box.front() != ','))
                fail("Expected SVG viewBox separator");
            view_box = trim(view_box);
            if (view_box.starts_with(',')) view_box = trim(view_box.substr(1));
        }
        coordinates[i] = viewport_number(view_box);
    }
    if (!view_box.empty() || coordinates[2] <= 0 || coordinates[3] <= 0)
        fail("Invalid SVG viewBox dimensions");
    // min-x and min-y belong to the SVG renderer's viewBox transform.
    return {coordinates[2], coordinates[3]};
}

}  // namespace

std::optional<NavigationTarget> resolve_navigation_href(
    std::string_view reference, std::string_view document_href) {
    reference = trim(reference);
    if (reference.empty()) return std::nullopt;
    try {
        auto resource = resolve_href(reference, document_href);
        if (!resource || !encoding::valid_utf8(*resource)) return std::nullopt;
        const auto hash = reference.find('#');
        auto id = hash == std::string_view::npos ? std::string{} : decode_path(reference.substr(hash + 1));
        if (id.find('\0') != std::string::npos || !encoding::valid_utf8(id)) return std::nullopt;
        return NavigationTarget{std::move(*resource), std::move(id)};
    } catch (const PublicationError&) {
        // One malformed escape should not discard the other navigation entries.
        return std::nullopt;
    }
}

NavigationIndex::NavigationIndex(const Publication& publication) {
    for (std::size_t i = 0; i < publication.spine.size(); ++i)
        indices_[publication.spine[i].href].push_back(i);
}

std::span<const std::size_t> NavigationIndex::spine_indices(const NavigationTarget& target) const & {
    const auto it = indices_.find(target.resource);
    if (it == indices_.end()) return {};
    return it->second;
}

std::optional<FixedDocumentType> fixed_document_type(std::string_view media_type) {
    media_type = trim(media_type.substr(0, media_type.find(';')));
    if (ascii_equal(media_type, "image/svg+xml")) return FixedDocumentType::Svg;
    if (ascii_equal(media_type, "application/xhtml+xml")) return FixedDocumentType::Xhtml;
    return std::nullopt;
}

FixedViewport fixed_viewport(std::string_view source, std::string_view media_type,
                             const PublicationLimits& limits) {
    const auto type = fixed_document_type(media_type);
    if (!type) fail("Unsupported EPUB fixed-layout media type");
    return detail::fixed_input(source, *type, limits, nullptr);
}

static detail::SvgAlternative svg_name(const XmlDocument& doc, std::size_t root, bool fragments = false) {
    detail::SvgAlternative result;
    const auto role = trim(doc.attribute(root, "role"));
    result.hidden = role == "presentation" || role == "none" ||
                    ascii_equal(trim(doc.attribute(root, "aria-hidden")), "true");
    if (result.hidden) return result;
    result.id = doc.attribute(root, "id");
    result.language = doc.attribute(root, "xml:lang");
    if (result.language.empty()) result.language = doc.attribute(root, "lang");
    result.label = trim(doc.attribute(root, "aria-label"));
    if (result.label.empty()) {
        for (const auto kind : {"title", "desc"}) {
            if (const auto child = doc.first_child(root, kind)) {
                const auto value = doc.text_content(*child, 65536);
                if (value.empty() || result.label == value) continue;
                if (!result.label.empty()) result.label += ' ';
                result.label += value;
            }
        }
    }
    if (!fragments) return result;
    // Only address painted SVG content. IDs in defs, paint servers, metadata
    // or hidden subtrees do not identify independent regions on the sheet.
    std::unordered_set<std::string_view> ids;
    ids.insert(result.id);
    const auto visit = [&](auto&& self, std::size_t index, std::uint32_t parent) -> void {
        const auto tag = local_name(doc.node(index).name);
        if (tag != "g" && tag != "svg" && tag != "a" && tag != "use" && tag != "text" &&
            tag != "image" && tag != "rect" && tag != "circle" && tag != "ellipse" &&
            tag != "line" && tag != "path" && tag != "polygon" && tag != "polyline") return;
        if (ascii_equal(trim(doc.attribute(index, "aria-hidden")), "true")) return;
        const auto id = doc.attribute(index, "id");
        const auto role = trim(doc.attribute(index, "role"));
        if (!id.empty() && role != "none" && role != "presentation" && ids.insert(id).second) {
            if (result.parts.size() >= 65535 || id.size() > 65536)
                fail("SVG reading targets exceed limit");
            const auto label = trim(doc.attribute(index, "aria-label"));
            if (label.size() > 65536) fail("SVG reading label exceeds limit");
            result.parts.push_back({std::string(id), std::string(label), parent});
            parent = static_cast<std::uint32_t>(result.parts.size());
        }
        for (const auto child : doc.node(index).children) self(self, child, parent);
    };
    for (const auto child : doc.node(root).children) visit(visit, child, 0);
    return result;
}

detail::SvgAlternative detail::svg_alternative(std::string_view source) {
    PublicationLimits limits;
    const XmlDocument doc(source, limits);
    if (doc.roots().size() != 1) return {};
    return svg_name(doc, doc.roots().front());
}

FixedViewport detail::fixed_input(std::string_view source, FixedDocumentType type,
                                  const PublicationLimits& limits, std::string* normalized,
                                  SvgAlternative* alternative, FixedHint* hint) {
    if (source.size() > limits.maximum_fixed_document_bytes)
        fail("EPUB fixed-layout document exceeds limit");
    const bool svg = type == FixedDocumentType::Svg;
    const XmlDocument document(source, limits);
    if (document.roots().size() != 1) fail("Expected one fixed-layout document root");
    const auto root = document.roots().front();
    // Use parsed tag positions rather than searching through ordinary
    // text, comments, attributes and CSS. Moving the local name left and
    // padding *inside* each tag keeps all original text offsets stable.
    if (normalized) {
        const auto visit = [&](auto&& self, std::size_t index) -> void {
            const auto& n = document.node(index);
            const auto local = local_name(n.name);
            if (local.size() != n.name.size() && !local.empty() &&
                (document.is_named(index, local, "http://www.w3.org/1999/xhtml") ||
                 document.is_named(index, local, "http://www.w3.org/2000/svg") ||
                 document.is_named(index, local, "http://www.w3.org/1998/Math/MathML"))) {
                if (normalized->empty()) normalized->assign(source);
                const auto replace = [&](std::size_t pos) {
                    while (xml_space(source[pos])) ++pos;
                    std::copy(local.begin(), local.end(), normalized->data() + pos);
                    std::fill(normalized->data() + pos + local.size(), normalized->data() + pos + n.name.size(), ' ');
                };
                replace(n.source_begin + 1);
                if (!n.self_closing) replace(n.end_tag_begin + 2);
            }
            for (const auto child : n.children) self(self, child);
        };
        visit(visit, root);
    }
    const auto named = [&](std::size_t index, std::string_view name) {
        const auto uri = svg ? "http://www.w3.org/2000/svg" : "http://www.w3.org/1999/xhtml";
        return document.is_named(index, name, uri) ||
            (document.node(index).name == name && document.is_named(index, name, ""));
    };
    if (svg) {
        if (!named(root, "svg")) fail("Expected SVG document root");
        if (alternative) *alternative = svg_name(document, root, true);
        const auto box = document.attribute(root, "viewBox");
        if (!hint) return svg_viewport(box);
        try { return svg_viewport(box); }
        catch (const PublicationError&) {
            // A picture without a viewBox is as large as its own dimensions.
            const auto side = [&](std::string_view name) {
                auto value = trim(document.attribute(root, name));
                try {
                    const auto n = viewport_number(value);
                    return value.starts_with('%') ? 0.f : std::max(0.f, n);
                } catch (const PublicationError&) { return 0.f; }
            };
            return {side("width"), side("height")};
        }
    }
    if (!named(root, "html")) fail("Expected XHTML document root");
    FixedViewport size;
    for (auto head : document.node(root).children) {
        if (!named(head, "head")) continue;
        for (auto meta : document.node(head).children) {
            if (named(meta, "meta") && ascii_equal(trim(document.attribute(meta, "name")), "viewport"))
                size = xhtml_viewport(document.attribute(meta, "content"), !hint);
            if (size.width > 0 && size.height > 0) return size;
        }
        break;
    }
    if (!hint) fail("Missing EPUB fixed-layout viewport meta element");
    if (size.width > 0 || size.height > 0) return size;
    std::size_t pictures = 0;
    const auto visit = [&](auto&& self, std::size_t index) -> void {
        if (named(index, "img")) {
            ++pictures;
            hint->image = document.attribute(index, "src");
        }
        for (const auto child : document.node(index).children) self(self, child);
    };
    visit(visit, root);
    if (pictures != 1) hint->image.clear();
    return size;
}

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
    const PackageVocabulary vocabulary(package.attribute(*package_node, "prefix"));
    std::optional<std::size_t> metadata_node;
    if (const auto metadata = package.first_child(*package_node, "metadata")) {
        metadata_node = metadata;
        const auto declarations = package.children(*metadata, "meta");
        for (auto meta : declarations) {
            const auto key = vocabulary.reference(package.attribute(meta, "property"), false, true);
            if (key != "duration" && key != "active-class" && key != "playback-active-class" &&
                key != "narrator") continue;
            if (!package.is_named(meta, "meta", "http://www.idpf.org/2007/opf") &&
                !(package.node(meta).name == "meta" && package.is_named(meta, "meta", ""))) continue;
            const auto ref = trim(package.attribute(meta, "refines"));
            auto& media = output.media_overlays;
            auto value = package.text_content(meta, limits.maximum_title_bytes);
            if (ref.empty()) {
                if (key == "duration") media.duration = std::move(value);
                else if (key == "active-class") media.active_class = std::move(value);
                else if (key == "playback-active-class") media.playback_active_class = std::move(value);
                else media.narrators.push_back(std::move(value));
            } else if (key == "duration" && ref.starts_with('#')) {
                // Only a same-package fragment refines a SMIL manifest item.
                const auto target = resolve_navigation_href(ref, "package.opf");
                if (target && !target->fragment.empty()) media.durations.emplace(target->fragment, std::move(value));
            }
        }
        for (auto it = declarations.rbegin(); it != declarations.rend(); ++it) {
            if (!package.attribute(*it, "refines").empty()) continue;
            const auto ref = vocabulary.reference(package.attribute(*it, "property"), false);
            if (ref != "layout" && ref != "orientation" && ref != "spread") continue;
            if (!package.is_named(*it, "meta", "http://www.idpf.org/2007/opf") &&
                !(package.node(*it).name == "meta" && package.is_named(*it, "meta", ""))) continue;
            set_rendition(output.rendition, ref, package.text_content(*it, limits.maximum_title_bytes));
        }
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
        // Exporters repeat whole items. As with ids in HTML the first one
        // counts; a different resource stays available by its href.
        if (const auto [first, added] = manifest_by_id.emplace(manifest.id, output.manifest.size());
            !added && output.manifest[first->second].href == manifest.href) continue;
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
        SpineItem item{
            idref, manifest.href, manifest.media_type,
            tokens(package.attribute(itemref, "properties")),
            !ascii_equal(package.attribute(itemref, "linear"), "no"),
            output.rendition,
        };
        apply_item_overrides(item, vocabulary);
        output.spine.push_back(std::move(item));
    }
    if (output.spine.empty()) fail("EPUB spine is empty");

    if (!options.read_navigation) return output;

    NavigationBudget budget{limits, limits.maximum_navigation_output_bytes};
    const ManifestItem* navigation = nullptr;
    for (const auto& item : output.manifest)
        if (has_token(item.properties, "nav")) { navigation = &item; break; }
    if (navigation) {
        parse_navigation(resources, navigation->href, budget, output);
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
            parse_ncx(resources, ncx->href, budget, output);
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
