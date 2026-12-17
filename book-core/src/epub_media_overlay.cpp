#include "book/core/epub_media_overlay.h"
#include "epub_xml.h"
#include "utf8_validation.h"

#include <unordered_set>

namespace bookcore::epub {
namespace {
using namespace xml;
using View = std::string_view;
using Count = MediaTime::rep;

bool decimal(View digits, Count& value) {
    if (digits.empty() || digits.front() < '0' || digits.front() > '9') return false;
    const auto last = digits.data() + digits.size();
    const auto parsed = std::from_chars(digits.data(), last, value);
    return parsed.ec == std::errc{} && parsed.ptr == last;
}

// Multiply decimal digits from right to left. Keep only the integral
// carry and the most significant discarded digit. No floating point
// conversion or intermediate power of ten can disturb adjacent clips.
bool fraction(View digits, Count scale, Count& value) {
    if (digits.empty()) return false;
    Count carry = 0, remainder = 0;
    for (auto i = digits.size(); i-- > 0;) {
        if (digits[i] < '0' || digits[i] > '9') return false;
        const auto product = (digits[i] - '0') * scale + carry;
        carry = product / 10;
        remainder = product % 10;
    }
    value = carry + (remainder >= 5);
    return true;
}

constexpr View smil_uri = "http://www.w3.org/ns/SMIL";
constexpr std::size_t field_limit = 65536;

View media_type(View value) {
    return trim(value.substr(0, value.find(';')));
}

struct OverlayReader {
    const XmlDocument& doc;
    const MediaOverlayLimits& limits;
    MediaOverlay overlay;
    std::unordered_map<View, const ManifestItem*> resources;
    std::unordered_set<View> ids;
    std::size_t remaining;
    View ns = smil_uri;

    OverlayReader(const XmlDocument& input, const MediaOverlayLimits& options,
                  const Publication& book, const ManifestItem& smil)
        : doc(input), limits(options), remaining(options.maximum_output_bytes) {
        charge(smil.href.size());
        if (smil.href.size() > field_limit) fail("SMIL resource path too long");
        overlay.href = smil.href;
        for (const auto& item : book.manifest) {
            if (!resources.try_emplace(item.href, &item).second) resources[item.href] = nullptr;
        }
    }

    void charge(std::size_t count) {
        if (count > remaining) fail("SMIL expanded data exceeds limit");
        remaining -= count;
    }

    // Exact names distinguish an omitted clip offset from an empty one.
    std::optional<View> attribute(std::size_t node, View name) const {
        for (const auto& a : doc.node(node).attributes) if (a.name == name) return a.value;
        return std::nullopt;
    }

    void inspect(std::size_t node, bool leaf = false, bool metadata = false) {
        const auto& item = doc.node(node);
        if (ns.empty() && item.name.find(':') != View::npos && !metadata)
            fail("Invalid prefix in unqualified SMIL");
        if (leaf && !item.children.empty()) fail("SMIL text and audio must be empty elements");
        if (!metadata) {
            for (const auto& part : item.content)
                if (part.child == XmlContent::text && !trim(part.value).empty()) fail("Unexpected SMIL text");
        }
        std::unordered_set<View> keys;
        for (const auto& a : item.attributes) {
            if (a.name.size() > 512 || a.value.size() > field_limit) fail("SMIL attribute too long");
            if (!keys.emplace(a.name).second) fail("Duplicate SMIL attribute");
            if (a.name == "id" && (a.value.empty() || a.value.find_first_of(" \t\r\n") != View::npos ||
                                    !ids.emplace(a.value).second)) fail("Invalid or duplicate SMIL id");
            if (a.name == "xml:base") fail("SMIL xml:base is not supported");
        }
    }

    // Resolve only package-local URLs. The platform receives a decoded
    // book path and never has to dereference an external SMIL URL.
    NavigationTarget target(View src, bool audio = false) {
        src = trim(src);
        if (src.empty() || src.size() > field_limit || src.front() == '#' ||
            (audio && src.find('#') != View::npos)) fail("Invalid SMIL source");
        auto resolved = resolve_navigation_href(src, overlay.href);
        if (!resolved || resolved->resource.size() > field_limit ||
            resolved->fragment.size() > field_limit) fail("Invalid SMIL resource URL");
        charge(resolved->resource.size() + resolved->fragment.size());
        const auto found = resources.find(resolved->resource);
        if (found == resources.end() || !found->second) fail("Missing or ambiguous SMIL resource");
        const auto& item = *found->second;
        if (audio) {
            const auto type = media_type(item.media_type);
            if (type.size() <= 6 || !ascii_equal(type.substr(0, 6), "audio/") ||
                type.substr(6).find_first_of("/ \t\r\n") != View::npos)
                fail("SMIL audio target is not audio");
        } else if (!fixed_document_type(item.media_type) ||
                   !item.media_overlay_id || *item.media_overlay_id != overlay_id) {
            fail("SMIL text target does not reference this overlay");
        }
        return std::move(*resolved);
    }

    View overlay_id;
    void identity(std::size_t node, std::string& id, std::vector<std::string>& types) {
        const auto raw = attribute(node, "id").value_or("");
        charge(raw.size());
        id = raw;
        auto list = doc.epub_type(node);
        while (!(list = trim(list)).empty()) {
            const auto value = list.substr(0, list.find_first_of(" \t\r\n"));
            charge(sizeof(std::string) + value.size());
            types.emplace_back(value);
            list.remove_prefix(value.size());
        }
    }

    MediaClip clip(std::size_t node) {
        auto result = MediaClip{target(attribute(node, "src").value_or(""), true).resource, {}, {}};
        if (auto value = attribute(node, "clipBegin")) {
            auto time = parse_media_clock(*value);
            if (!time) fail("Invalid SMIL clipBegin");
            result.begin = *time;
        }
        if (auto value = attribute(node, "clipEnd")) {
            result.end = parse_media_clock(*value);
            if (!result.end || *result.end <= result.begin) fail("Invalid SMIL clipEnd");
        }
        return result;
    }

    void cue(std::size_t node, std::size_t group) {
        inspect(node);
        if (overlay.cues.size() >= limits.maximum_cues) fail("SMIL cue count exceeds limit");
        charge(sizeof(OverlayCue));
        auto& out = overlay.cues.emplace_back();
        out.group = group;
        identity(node, out.id, out.types);
        for (auto child : doc.node(node).children) {
            inspect(child, true);
            if (doc.is_named(child, "text", ns) && out.text.resource.empty())
                out.text = target(attribute(child, "src").value_or(""));
            else if (doc.is_named(child, "audio", ns) && !out.audio) out.audio = clip(child);
            else fail("Unexpected or duplicate SMIL par child");
        }
        if (out.text.resource.empty()) fail("SMIL par requires a text target");
    }

    void sequence(std::size_t node, std::optional<std::size_t> parent, unsigned depth) {
        if (depth > 256) fail("SMIL sequence nesting too deep");
        inspect(node);
        charge(sizeof(OverlayGroup));
        const auto number = overlay.groups.size();
        auto& out = overlay.groups.emplace_back();
        identity(node, out.id, out.types);
        out.first = overlay.cues.size();
        out.parent = parent;
        if (auto ref = doc.epub_attribute(node, "textref"); !ref.empty())
            out.text = target(ref);
        if (doc.node(node).children.empty()) fail("Empty SMIL sequence");
        for (auto child : doc.node(node).children) {
            if (doc.is_named(child, "par", ns)) cue(child, number);
            else if (doc.is_named(child, "seq", ns)) sequence(child, number, depth + 1);
            else fail("Invalid SMIL sequence child");
        }
        overlay.groups[number].last = overlay.cues.size();
    }

    MediaOverlay read(const ManifestItem& smil, View requested) {
        overlay_id = smil.id;
        if (doc.roots().size() != 1) fail("Expected one SMIL document element");
        const auto root = doc.roots().front();
        inspect(root);
        if (doc.node(root).name == "smil" && doc.is_named(root, "smil", "")) ns = {};
        if (!doc.is_named(root, "smil", ns)) fail("Expected an EPUB SMIL document");
        if (const auto v = attribute(root, "version"); v && *v != "3.0")
            fail("Unsupported SMIL version");
        const auto& children = doc.node(root).children;
        if (children.empty() || children.size() > 2 ||
            (children.size() == 2 && !doc.is_named(children.front(), "head", ns)) ||
            !doc.is_named(children.back(), "body", ns)) fail("Invalid SMIL body");
        if (children.size() == 2) {
            std::vector<std::size_t> pending{children.front()};
            while (!pending.empty()) {
                const auto node = pending.back();
                pending.pop_back();
                inspect(node, false, true);
                const auto& nested = doc.node(node).children;
                pending.insert(pending.end(), nested.begin(), nested.end());
            }
        }
        sequence(children.back(), std::nullopt, 1);
        if (std::ranges::none_of(overlay.cues, [&](const auto& cue) { return cue.text.resource == requested; }))
            fail("The SMIL document does not address the requested chapter");
        return std::move(overlay);
    }
};
} // namespace

std::optional<MediaTime> parse_media_clock(std::string_view value) {
    value = trim(value);
    constexpr Count second = 1'000'000, minute = second * 60, hour = minute * 60;
    Count total = 0;
    const auto add = [&](Count amount, Count scale) {
        if (amount > (MediaTime::max().count() - total) / scale) return false;
        total += amount * scale;
        return true;
    };
    Count unit = second;
    const auto colon = value.find(':');
    const bool clock = colon != View::npos;
    if (clock) {
        if (value.find(':', colon + 1) != View::npos) {
            Count hours;
            if (!decimal(value.substr(0, colon), hours) || !add(hours, hour)) return std::nullopt;
            value.remove_prefix(colon + 1);
        }
        Count minutes;
        if (value.size() < 5 || value[2] != ':' || !decimal(value.substr(0, 2), minutes) ||
            minutes >= 60 || !add(minutes, minute)) return std::nullopt;
        value.remove_prefix(3);
    } else {
        const auto suffix = [&](View s) {
            if (!value.ends_with(s)) return false;
            value.remove_suffix(s.size());
            return true;
        };
        if (suffix("ms")) unit = 1000;
        else if (suffix("min")) unit = minute;
        else if (suffix("h")) unit = hour;
        else (void)suffix("s");
    }
    const auto point = value.find('.');
    const auto integer = value.substr(0, point);
    Count whole;
    if (!decimal(integer, whole) || (clock && (integer.size() != 2 || whole >= 60)) ||
        !add(whole, unit)) return std::nullopt;
    if (point != View::npos) {
        Count partial;
        if (!fraction(value.substr(point + 1), unit, partial) || !add(partial, 1)) return std::nullopt;
    }
    return MediaTime(total);
}

std::optional<MediaOverlay> read_media_overlay(ResourceProvider& resources, const Publication& book,
                                               std::size_t spine_index, const MediaOverlayLimits& limits) {
    if (spine_index >= book.spine.size()) throw std::out_of_range("Invalid overlay spine index");
    const auto& item = book.spine[spine_index];
    const ManifestItem* owner = nullptr;
    for (const auto& candidate : book.manifest) if (candidate.id == item.idref) {
        if (owner) fail("Duplicate SMIL owner id");
        owner = &candidate;
    }
    if (!owner || owner->href != item.href) fail("Missing SMIL owner in manifest");
    if (!owner->media_overlay_id) return std::nullopt;
    const ManifestItem* smil = nullptr;
    for (const auto& candidate : book.manifest) if (candidate.id == *owner->media_overlay_id) {
        if (smil) fail("Duplicate SMIL manifest id");
        smil = &candidate;
    }
    if (!smil || smil->href.empty() || !ascii_equal(media_type(smil->media_type), "application/smil+xml"))
        fail("Invalid media overlay manifest binding");
    const auto source = read_resource(resources, smil->href, limits.maximum_document_bytes);
    if (source.find('\0') != View::npos || !encoding::valid_utf8(source)) fail("Invalid SMIL encoding");
    const XmlDocument document(source, limits.xml);
    return OverlayReader(document, limits, book, *smil).read(*smil, item.href);
}
} // namespace bookcore::epub
