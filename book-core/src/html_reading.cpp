#include "book/core/html_reading.h"
#include "utf8_validation.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <mutex>
#include <stdexcept>
#include <unordered_map>

namespace bookcore::html {
namespace {
using Role = ReadingRole;
constexpr std::array<std::string_view, 28> names{
    "document", "section", "heading", "paragraph", "quote", "list", "list-item",
    "table", "row", "column-header", "row-header", "cell", "figure", "caption",
    "image", "link", "note-reference", "note", "backlink", "page-break", "ruby",
    "ruby-text", "math", "audio", "video", "break", "group", "text"
};
static_assert(names.size() == 1 + static_cast<std::size_t>(Role::Text));

[[noreturn]] void invalid() { throw std::invalid_argument("Invalid reading order"); }

void check_field(const std::string& value, std::size_t& bytes, std::size_t limit = max_reading_field) {
    if (value.size() > limit || value.size() > max_reading_bytes - bytes ||
        value.find('\0') != std::string::npos || !encoding::valid_utf8(value)) invalid();
    bytes += value.size();
}

// Walk normalized speech once in Unicode scalars. The same iterator
// produces the utterance and translates native speech callbacks.
struct SpeechCursor {
    std::uint32_t raw = 0, utf8 = 0, utf16 = 0;
    std::uint32_t units(SpeechUnit unit) const {
        return unit == SpeechUnit::Utf8Bytes ? utf8 : utf16;
    }
    struct Symbol {
        std::string_view value;
        std::uint32_t first = 0, last = 0;
    };
    Symbol next(std::string_view text) {
        std::optional<std::uint32_t> space;
        while (raw < text.size()) {
            const auto c = static_cast<unsigned char>(text[raw]);
            if (c == ' ' || c == '\r' || c == '\n' || c == '\t' || c == '\f') {
                if (!space) space = raw;
                ++raw;
                continue;
            }
            if (c == 0xc2 && raw + 1 < text.size() && text[raw + 1] == '\xad') { raw += 2; continue; }
            if (space && utf8) {
                ++utf8;
                ++utf16;
                return {" ", *space, raw};
            }
            const auto first = raw;
            // Validation has already ruled out malformed UTF-8.
            const unsigned count = c < 0x80 ? 1 : c < 0xe0 ? 2 : c < 0xf0 ? 3 : 4;
            raw += count;
            utf8 += count;
            utf16 += count == 4 ? 2 : 1;
            return {text.substr(first, count), first, raw};
        }
        return {};
    }
};

std::string spoken(std::string_view input) {
    std::string out;
    out.reserve(input.size());
    SpeechCursor cursor;
    while (cursor.raw < input.size()) out.append(cursor.next(input).value);
    return out;
}

// Reused illustrations may occur thousands of times in a chapter, in
// horizontal rows or vertical columns. Search the narrower center interval.
struct Illustrations {
    std::vector<const Command*> by_x, by_y;
    static float x(const Command* c) { return c->box.x + c->box.width / 2; }
    static float y(const Command* c) { return c->box.y + c->box.height / 2; }

    void prepare() {
        if (by_x.size() <= 1) return;
        by_y = by_x;
        std::ranges::sort(by_x, {}, x);
        std::ranges::sort(by_y, {}, y);
    }

    const Command* within(const Box& a) const {
        if (!(a.width > 0 && a.height > 0) ||
            !std::isfinite(a.x + a.width) || !std::isfinite(a.y + a.height)) return nullptr;
        auto first = by_x.begin(), last = by_x.end();
        if (by_x.size() > 1) {
            first = std::ranges::lower_bound(by_x, a.x, {}, x);
            last = std::ranges::lower_bound(by_x, a.x + a.width, {}, x);
            auto top = std::ranges::lower_bound(by_y, a.y, {}, y);
            auto bottom = std::ranges::lower_bound(by_y, a.y + a.height, {}, y);
            if (bottom - top < last - first) { first = top; last = bottom; }
        }
        const Command* hit = nullptr;
        for (; first != last; ++first) {
            const auto cx = x(*first), cy = y(*first);
            if (!(cx >= a.x && cx < a.x + a.width && cy >= a.y && cy < a.y + a.height)) continue;
            if (hit) return nullptr;
            hit = *first;
        }
        return hit;
    }
};
} // namespace

std::string_view reading_role_name(ReadingRole role) {
    const auto index = static_cast<std::size_t>(role);
    if (index >= names.size()) invalid();
    return names[index];
}

void validate_reading_order(const ReadingOrder& order, const Scene& scene) {
    if (order.nodes.empty() || order.nodes.size() > max_reading_nodes) invalid();
    std::unordered_map<std::uint32_t, std::string_view> sources;
    sources.reserve(scene.text_nodes.size());
    for (const auto& text : scene.text_nodes)
        if (!text.id || !sources.emplace(text.id, text.text).second) invalid();
    std::size_t bytes = 0;
    std::vector<std::uint32_t> ancestors;
    std::uint32_t number = 0;
    for (const auto& item : order.nodes) {
        ++number;
        if (item.role > Role::Text || (number == 1) != (item.role == Role::Document) ||
            (number == 1) != !item.parent || (item.role == Role::Heading) != !!item.level) invalid();
        while (!ancestors.empty() && ancestors.back() != item.parent) ancestors.pop_back();
        if ((item.parent && ancestors.empty()) || ancestors.size() >= 256) invalid();
        check_field(item.id, bytes);
        check_field(item.language, bytes, max_reading_language);
        check_field(item.label, bytes);
        check_field(item.href, bytes);
        if (item.role != Role::Text) {
            if (item.source != TextRange{} || item.space_before) invalid();
            ancestors.push_back(number);
            continue;
        }
        const auto [start, end] = item.source;
        const auto source = sources.find(start.node);
        if (item.block || !item.label.empty() || !item.href.empty() || !item.id.empty() || start.node != end.node ||
            source == sources.end() || start.offset >= end.offset || end.offset > source->second.size() ||
            !encoding::valid_utf8(source->second.substr(start.offset, end.offset - start.offset))) invalid();
        // Each DOM text node has one owner, even after first-letter splitting
        // and tokenization. This bounds all emitted speech by the input size.
        sources.erase(source);
    }
}

struct ReadingIndex::Impl {
    const Scene& scene;
    const std::vector<ReadingNode>& nodes;
    std::vector<std::uint32_t> ends;
    std::vector<std::uint32_t> blocks;
    std::unordered_map<std::string_view, std::uint32_t> ids;
    std::unordered_map<std::uint32_t, std::uint32_t> owners;
    std::unordered_map<std::uint32_t, std::string_view> source;
    std::unordered_map<std::string_view, Illustrations> artwork;
    std::unordered_map<std::string_view, std::size_t> occurrences;
    std::unordered_map<std::string_view, Box> anchors;
    std::mutex speech_mutex;
    std::unordered_map<std::uint32_t, std::vector<SpeechCursor>> checkpoints;
    std::once_flag once;
    std::unique_ptr<SceneTextIndex> text;

    explicit Impl(const Scene& input) : scene(input), nodes(input.reading_order->nodes),
        ends(nodes.size()) {
        for (const auto& t : scene.text_nodes) source.emplace(t.id, t.text);
        for (const auto& a : scene.anchors) anchors.try_emplace(a.id, a.bounds);
        for (const auto& c : scene.commands)
            if ((c.kind == CommandKind::Image || c.kind == CommandKind::Svg) &&
                std::isfinite(Illustrations::x(&c)) && std::isfinite(Illustrations::y(&c)))
                artwork[c.text].by_x.push_back(&c);
        for (auto& [key, set] : artwork) set.prepare();
        for (std::uint32_t i = 0; i < nodes.size(); ++i) {
            const auto& n = nodes[i];
            switch (n.role) {
            case Role::Document: case Role::Section: case Role::Heading:
            case Role::Paragraph: case Role::ListItem: case Role::Row:
            case Role::ColumnHeader: case Role::RowHeader: case Role::Cell:
            case Role::Figure: case Role::Caption: case Role::Note:
                blocks.push_back(i + 1);
                break;
            default: blocks.push_back(n.block ? i + 1 : blocks.at(n.parent - 1));
            }
            if (!n.id.empty()) ids.try_emplace(n.id, i + 1);
            if (n.role == Role::Text) owners.emplace(n.source.start.node, i + 1);
            if (n.role == Role::Image) ++occurrences[n.href];
        }
        // Derive exclusive subtree ends in one reverse pass. This index is
        // disposable and does not enter the cache.
        for (std::size_t i = nodes.size(); i-- > 0;) {
            if (!ends[i]) ends[i] = static_cast<std::uint32_t>(i + 1);
            if (nodes[i].parent) {
                auto& end = ends[nodes[i].parent - 1];
                end = std::max(end, ends[i]);
            }
        }
    }

    std::string_view separator(std::uint32_t before, std::uint32_t after, bool hard) const {
        if (!before) return "";
        if (hard || blocks[before - 1] != blocks[after - 1]) return "\n";
        const auto& a = nodes[before - 1].source.end;
        const auto& b = nodes[after - 1].source.start;
        if (!a.node || !b.node) return " ";
        return a.offset < source.at(a.node).size() || b.offset || nodes[after - 1].space_before ? " " : "";
    }

    std::vector<TextGeometry> image(const ReadingNode& n) const {
        const auto found = artwork.find(n.href);
        if (n.href.empty() || found == artwork.end()) return {};
        const auto element = anchors.find(n.id);
        const bool linked = !n.id.empty() && element != anchors.end();
        const auto& set = found->second;
        if (!linked && (set.by_x.size() != 1 || occurrences.at(n.href) != 1)) return {};
        // A repeated illustration needs an unambiguous match in the current
        // window. The renderer can round its raster box to device pixels.
        const Command* hit = linked ? set.within(element->second) : set.by_x.front();
        if (!hit) return {};
        return {{hit->box, hit->scroll_region}};
    }

    // For long passages, keep a restart point approximately every 512
    // source bytes. Many word callbacks then cost one scan plus local seeks.
    SpeechCursor seek(std::uint32_t number, std::string_view text,
                      std::uint32_t offset, SpeechUnit unit) {
        constexpr std::size_t stride = 512;
        if (text.size() < stride) return {};
        std::lock_guard lock(speech_mutex);
        auto& entries = checkpoints[number];
        if (entries.empty()) {
            SpeechCursor cursor;
            std::vector<SpeechCursor> built{cursor};
            while (cursor.raw < text.size()) {
                if (cursor.next(text).value.empty()) break;
                if (cursor.raw - built.back().raw >= stride) built.push_back(cursor);
            }
            entries = std::move(built);
        }
        return *std::prev(std::upper_bound(entries.begin(), entries.end(), offset,
            [unit](auto x, const SpeechCursor& c) { return x < c.units(unit); }));
    }

    std::string content(const ReadingNode& n) const {
        auto [a, b] = n.source;
        return spoken(source.at(a.node).substr(a.offset, b.offset - a.offset));
    }
};

ReadingIndex::ReadingIndex(const Scene& scene) {
    if (!scene.reading_order) throw std::invalid_argument("Reading order was not requested");
    validate_reading_order(*scene.reading_order, scene);
    impl_ = std::make_unique<Impl>(scene);
}
ReadingIndex::~ReadingIndex() = default;

const ReadingNode& ReadingIndex::node(std::uint32_t number) const {
    if (!number || number > impl_->nodes.size()) throw std::out_of_range("Invalid reading node");
    return impl_->nodes[number - 1];
}

std::optional<std::uint32_t> ReadingIndex::find_id(std::string_view id) const {
    const auto it = impl_->ids.find(id);
    if (it == impl_->ids.end()) return std::nullopt;
    return it->second;
}

std::optional<std::uint32_t> ReadingIndex::at(TextAnchor position) const {
    const auto it = impl_->owners.find(position.node);
    if (it == impl_->owners.end()) return std::nullopt;
    const auto& source = node(it->second).source;
    if (position.offset < source.start.offset || position.offset >= source.end.offset ||
        (static_cast<unsigned char>(impl_->source.at(position.node)[position.offset]) & 0xc0) == 0x80)
        return std::nullopt;
    return it->second;
}

std::vector<ReadingStep> ReadingIndex::sequence(ReadingOptions options) const {
    std::vector<ReadingStep> result;
    bool hard = false;
    std::uint32_t annotation_end = 0;
    bool entering_annotation = false;
    const auto emit = [&](std::uint32_t number, std::string text) {
        if (text.empty()) return;
        const auto previous = result.empty() ? 0 : result.back().node;
        auto separator = impl_->separator(previous, number, hard);
        if (previous && separator.empty() &&
            (entering_annotation || (previous <= annotation_end && number > annotation_end)))
            separator = " ";
        result.push_back({number, std::move(text), separator});
        entering_annotation = false;
        hard = false;
    };
    for (std::uint32_t i = 0; i < impl_->nodes.size();) {
        const auto& item = impl_->nodes[i];
        const auto role = item.role;
        if (role == Role::PageBreak || role == Role::Backlink ||
            (!options.include_notes && role == Role::Note) ||
            (!options.include_ruby && role == Role::RubyText)) {
            i = impl_->ends[i];
            continue;
        }
        if (role == Role::RubyText) {
            entering_annotation = true;
            annotation_end = impl_->ends[i];
        } else if (role == Role::Break) {
            hard = true;
        } else if (role == Role::Text) {
            emit(i + 1, impl_->content(item));
        } else if (!item.label.empty() && (role == Role::Math || role == Role::Image ||
                   role == Role::Audio || role == Role::Video || role == Role::Link ||
                   role == Role::NoteReference || role == Role::Heading)) {
            emit(i + 1, spoken(item.label));
            i = impl_->ends[i];
            continue;
        }
        ++i;
    }
    return result;
}

std::optional<TextRange> ReadingIndex::speech_range(
    std::uint32_t number, std::uint32_t first, std::uint32_t last, SpeechUnit unit) const {
    const auto& item = node(number);
    if (item.role != Role::Text || first >= last ||
        (unit != SpeechUnit::Utf8Bytes && unit != SpeechUnit::Utf16Units)) return std::nullopt;
    const auto [a, b] = item.source;
    const auto raw = impl_->source.at(a.node).substr(a.offset, b.offset - a.offset);
    auto cursor = impl_->seek(number, raw, first, unit);
    std::optional<std::uint32_t> begin;
    while (cursor.raw < raw.size()) {
        const auto pos = cursor.units(unit);
        const auto symbol = cursor.next(raw);
        if (symbol.value.empty()) break;
        if (pos == first) begin = a.offset + symbol.first;
        if ((!begin && cursor.units(unit) > first) || cursor.units(unit) > last) break;
        if (begin && cursor.units(unit) == last)
            return TextRange{{a.node, *begin}, {a.node, a.offset + symbol.last}};
    }
    return std::nullopt;
}

std::vector<TextRange> ReadingIndex::ranges(std::uint32_t number) const {
    (void)node(number);
    std::vector<TextRange> result;
    for (auto i = number - 1; i < impl_->ends[number - 1]; ++i) {
        const auto& item = impl_->nodes[i];
        if (item.role == Role::Text) result.push_back(item.source);
    }
    return result;
}

std::vector<TextGeometry> ReadingIndex::highlights(std::uint32_t number) const {
    const auto& item = node(number);
    if (item.role == Role::Image) return impl_->image(item);
    // An SVG subregion has a semantic ID but shares the image's one command.
    // An off-window image has no ink even though its anchor survives projection.
    if (item.role == Role::Group && !item.id.empty()) {
        auto parent = item.parent;
        while (parent && node(parent).role == Role::Group) parent = node(parent).parent;
        if (parent && node(parent).role == Role::Image) {
            const auto anchor = impl_->anchors.find(item.id);
            if (anchor == impl_->anchors.end() || impl_->image(node(parent)).empty()) return {};
            return {{anchor->second}};
        }
    }
    const auto source = ranges(number);
    std::vector<TextGeometry> result;
    if (item.role != Role::Text) {
        for (auto i = number; i < impl_->ends[number - 1]; ++i) {
            if (impl_->nodes[i].role != Role::Image) continue;
            const auto image = impl_->image(impl_->nodes[i]);
            result.insert(result.end(), image.begin(), image.end());
        }
    }
    if (source.empty()) return result;
    std::call_once(impl_->once, [&] { impl_->text = std::make_unique<SceneTextIndex>(impl_->scene); });
    for (const auto& range : source) {
        auto boxes = impl_->text->selection_geometry(range.start, range.end);
        result.insert(result.end(), boxes.begin(), boxes.end());
    }
    return result;
}

} // namespace bookcore::html
