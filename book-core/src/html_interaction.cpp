#include "book/core/html_interaction.h"
#include "utf8_validation.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iterator>
#include <limits>
#include <mutex>
#include <string_view>
#include <stdexcept>
#include <tuple>
#include <unordered_map>

#include <wordbreak.h>

namespace bookcore::html {
namespace {

float right(const Box& box) { return box.x + box.width; }
float bottom(const Box& box) { return box.y + box.height; }

Box unite(const Box& left, const Box& value) {
    const auto x = std::min(left.x, value.x);
    const auto y = std::min(left.y, value.y);
    const auto r = std::max(right(left), right(value));
    const auto b = std::max(bottom(left), bottom(value));
    return {x, y, r - x, b - y};
}

Box caret_box(const TextClusterGeometry& cluster, bool end) {
    const auto& box = cluster.bounds;
    const bool trailing = end != cluster.right_to_left;
    if (cluster.vertical) return {box.x, trailing ? bottom(box) : box.y, box.width, 0.f};
    return {trailing ? right(box) : box.x, box.y, 0.f, box.height};
}

TextGeometry geometry(const TextClusterGeometry& cluster, Box bounds) {
    return {bounds, cluster.scroll_region, cluster.vertical, cluster.column_fragment, cluster.combined_cell};
}

TextHit make_hit(const TextClusterGeometry& cluster, float x, float y, float distance) {
    const auto& b = cluster.bounds;
    const bool trailing = cluster.vertical ? y > b.y + b.height / 2 : x > b.x + b.width / 2;
    const bool end = trailing != cluster.right_to_left;
    return {end ? cluster.end : cluster.begin, cluster.begin, cluster.end,
            caret_box(cluster, end), b, cluster.right_to_left, distance, cluster.scroll_region, cluster.column_fragment};
}

std::vector<TextGeometry> merge_selections(std::vector<TextGeometry> selected) {
    // Sort and merge in inline/block coordinates for both writing directions.
    const auto transpose = [](TextGeometry& item) {
        if (!item.vertical) return;
        std::swap(item.bounds.x, item.bounds.y);
        std::swap(item.bounds.width, item.bounds.height);
    };
    for (auto& item : selected) transpose(item);
    std::sort(selected.begin(), selected.end(), [](const auto& a, const auto& b) {
        return std::tie(a.column_fragment, a.vertical, a.combined_cell, a.bounds.y, a.scroll_region, a.bounds.x) <
               std::tie(b.column_fragment, b.vertical, b.combined_cell, b.bounds.y, b.scroll_region, b.bounds.x);
    });
    std::vector<TextGeometry> merged;
    for (const auto& item : selected) {
        if (!merged.empty()) {
            auto& prev = merged.back();
            // Adjacent tracks and consecutive vertical pages can touch.
            // Horizontal combinations in separate vertical lines can
            // also touch, but each line has its own inline progression.
            if (prev.column_fragment == item.column_fragment && prev.combined_cell == item.combined_cell &&
                prev.vertical == item.vertical && prev.scroll_region == item.scroll_region &&
                std::abs(prev.bounds.y - item.bounds.y) <= .5f &&
                std::abs(bottom(prev.bounds) - bottom(item.bounds)) <= .5f &&
                item.bounds.x <= right(prev.bounds) + 1.f &&
                prev.bounds.x <= right(item.bounds) + 1.f) {
                prev.bounds = unite(prev.bounds, item.bounds);
                continue;
            }
        }
        merged.push_back(item);
    }
    for (auto& item : merged) transpose(item);
    return merged;
}

std::optional<Box> intersect(const Box& left, const Box& value) {
    const auto x = std::max(left.x, value.x);
    const auto y = std::max(left.y, value.y);
    const auto r = std::min(right(left), right(value));
    const auto b = std::min(bottom(left), bottom(value));
    if (r <= x || b <= y) return std::nullopt;
    return Box{x, y, r - x, b - y};
}

float distance_to(const Box& box, float x, float y) {
    const auto dx = x < box.x ? box.x - x : (x > right(box) ? x - right(box) : 0.f);
    const auto dy = y < box.y ? box.y - y : (y > bottom(box) ? y - bottom(box) : 0.f);
    return std::hypot(dx, dy);
}

bool before(const TextAnchor& left, const TextAnchor& value) {
    return std::tie(left.node, left.offset) < std::tie(value.node, value.offset);
}

bool overlaps(TextAnchor begin, TextAnchor end, TextAnchor start, TextAnchor finish) {
    return before(begin, finish) && before(start, end);
}

bool utf8_boundary(std::string_view text, std::size_t offset) {
    return offset <= text.size() &&
        (offset == text.size() || (static_cast<unsigned char>(text[offset]) & 0xc0U) != 0x80U);
}

struct FlatText {
    struct Node {
        const TextNode* source = nullptr;
        std::size_t begin = 0;
    };
    std::string text;
    std::vector<Node> nodes;
    bool ordered = true;

    explicit FlatText(const Scene& scene) {
        std::size_t size = 0;
        for (const auto& node : scene.text_nodes) size += node.text.size();
        text.reserve(size);
        nodes.reserve(scene.text_nodes.size());
        for (const auto& node : scene.text_nodes) {
            if (!nodes.empty() && node.id < nodes.back().source->id) ordered = false;
            nodes.push_back({&node, text.size()});
            text += node.text;
        }
    }

    [[nodiscard]] std::optional<std::size_t> offset(TextAnchor anchor) const {
        const auto found = ordered
            ? std::lower_bound(nodes.begin(), nodes.end(), anchor.node,
                [](const Node& node, std::uint32_t id) { return node.source->id < id; })
            : std::find_if(nodes.begin(), nodes.end(),
                [&](const Node& node) { return node.source->id == anchor.node; });
        if (found == nodes.end() || found->source->id != anchor.node ||
            anchor.offset > found->source->text.size() ||
            !utf8_boundary(found->source->text, anchor.offset)) return std::nullopt;
        return found->begin + anchor.offset;
    }

    [[nodiscard]] std::optional<TextAnchor> anchor(std::size_t offset) const {
        if (offset > text.size() || !utf8_boundary(text, offset) || nodes.empty())
            return std::nullopt;
        // A shared node boundary canonically belongs to the following node.
        const auto next = std::upper_bound(nodes.begin(), nodes.end(), offset,
            [](std::size_t value, const Node& node) { return value < node.begin; });
        auto found = next == nodes.begin() ? nodes.begin() : std::prev(next);
        if (found->begin == offset && found != nodes.end()) return TextAnchor{
            found->source->id, 0};
        if (offset <= found->begin + found->source->text.size()) return TextAnchor{
            found->source->id, static_cast<std::uint32_t>(offset - found->begin)};
        return std::nullopt;
    }

    [[nodiscard]] std::optional<TextQuoteSelector> capture(
        TextRange range, std::size_t context_bytes, std::size_t exact_bytes) const;
    [[nodiscard]] TextQuoteResult resolve(const TextQuoteSelector& selector) const;
};

std::size_t utf8_prefix_begin(std::string_view text, std::size_t finish, std::size_t maximum) {
    auto begin = finish > maximum ? finish - maximum : 0;
    while (begin < finish && !utf8_boundary(text, begin)) ++begin;
    return begin;
}

std::size_t utf8_suffix_end(std::string_view text, std::size_t begin, std::size_t maximum) {
    auto finish = begin + std::min(maximum, text.size() - begin);
    while (finish > begin && !utf8_boundary(text, finish)) --finish;
    return finish;
}

bool matches_prefix(std::string_view text, std::size_t offset, std::string_view prefix) {
    return prefix.size() <= offset && text.substr(offset - prefix.size(), prefix.size()) == prefix;
}

bool matches_suffix(std::string_view text, std::size_t offset, std::string_view suffix) {
    return suffix.size() <= text.size() - offset && text.substr(offset, suffix.size()) == suffix;
}

// Keep constant space even if a short quote occurs throughout the chapter.
// A stale DOM position or encounter order must never break a context tie.
struct BestOffset {
    std::optional<std::size_t> offset;
    std::size_t score = 0;
    bool tied = false;

    void consider(std::size_t position, std::size_t value) {
        if (!offset || value > score) {
            offset = position;
            score = value;
            tied = false;
        } else if (value == score) {
            tied = true;
        }
    }
};

bool has_context(const TextPointSelector& point) {
    return !point.prefix.empty() || !point.suffix.empty();
}

BestOffset resolve_point(const FlatText& flat, const TextPointSelector& selector) {
    BestOffset best;
    if (!has_context(selector)) return best;
    for (std::size_t offset = 0; offset <= flat.text.size(); ++offset) {
        if (!utf8_boundary(flat.text, offset)) continue;
        const bool prefix = !selector.prefix.empty() &&
            matches_prefix(flat.text, offset, selector.prefix);
        const bool suffix = !selector.suffix.empty() &&
            matches_suffix(flat.text, offset, selector.suffix);
        // Requiring one complete side is resilient to an edit immediately on
        // the other side while preventing weak partial-context false matches.
        if (!prefix && !suffix) continue;
        const auto score = (prefix ? selector.prefix.size() : 0) +
            (suffix ? selector.suffix.size() : 0);
        best.consider(offset, score);
    }
    return best;
}

bool point_context_matches(const FlatText& flat, std::size_t offset,
                           const TextPointSelector& selector) {
    return matches_prefix(flat.text, offset, selector.prefix) &&
        matches_suffix(flat.text, offset, selector.suffix);
}

std::size_t quote_context_score(const FlatText& flat, std::size_t begin, std::size_t end,
                                const TextQuoteSelector& selector) {
    // The inner windows may overlap the entire quote and part of the outer
    // windows. Count each byte of surrounding evidence only once.
    const auto length = end - begin;
    auto left = matches_prefix(flat.text, begin, selector.start.prefix)
        ? selector.start.prefix.size() : 0;
    auto right = matches_suffix(flat.text, end, selector.end.suffix)
        ? selector.end.suffix.size() : 0;
    if (selector.end.prefix.size() > length + left &&
        matches_prefix(flat.text, end, selector.end.prefix))
        left = selector.end.prefix.size() - length;
    if (selector.start.suffix.size() > length + right &&
        matches_suffix(flat.text, begin, selector.start.suffix))
        right = selector.start.suffix.size() - length;
    return left + right;
}

bool verified_hint(const FlatText& flat, std::size_t begin, std::size_t end,
                   const TextQuoteSelector& selector) {
    if (begin > end || !point_context_matches(flat, begin, selector.start) ||
        !point_context_matches(flat, end, selector.end)) return false;
    if (!selector.exact_complete || selector.exact.empty()) {
        if (!has_context(selector.start) || !has_context(selector.end)) return false;
        return selector.exact_complete ? begin == end : begin < end;
    }
    // Inner windows can simply repeat the quote. With no outside evidence,
    // check uniqueness unless the selection still covers the entire chapter.
    if (selector.start.prefix.empty() && selector.end.suffix.empty() &&
        selector.exact.size() != flat.text.size()) return false;
    return end - begin == selector.exact.size() &&
        flat.text.compare(begin, selector.exact.size(), selector.exact) == 0;
}

BestOffset resolve_exact(const FlatText& flat, const TextQuoteSelector& selector) {
    const auto& text = flat.text;
    const auto& quote = selector.exact;
    // A long, unique outer window plus a fully verified quote proves a
    // unique best match without visiting every copy of a common short phrase.
    const bool after = selector.end.suffix.size() >= selector.start.prefix.size();
    const auto& window = after ? selector.end.suffix : selector.start.prefix;
    if (window.size() > quote.size()) {
        const auto at = text.find(window);
        if (at != std::string::npos && (!after || at >= quote.size())) {
            const auto begin = after ? at - quote.size() : at + window.size();
            if (quote.size() <= text.size() - begin &&
                verified_hint(flat, begin, begin + quote.size(), selector) &&
                text.find(window, at + 1) == std::string::npos)
                return {begin, selector.start.prefix.size() + selector.end.suffix.size(), false};
        }
    }

    BestOffset best;
    for (auto pos = text.find(quote); pos != std::string::npos; pos = text.find(quote, pos + 1)) {
        const auto end = pos + quote.size();
        if (utf8_boundary(text, pos) && utf8_boundary(text, end))
            best.consider(pos, quote_context_score(flat, pos, end, selector));
    }
    return best;
}

// An edited selection can leave just one exact occurrence elsewhere. If the
// outer contexts still identify a disjoint range, neither is safe to draw.
bool conflicting_context(std::string_view text, std::size_t begin, std::size_t end,
                         const TextQuoteSelector& selector,
                         std::optional<std::size_t> hinted_begin,
                         std::optional<std::size_t> hinted_end) {
    const auto& prefix = selector.start.prefix;
    const auto& suffix = selector.end.suffix;
    if (prefix.empty() || suffix.empty()) return false;
    if (hinted_begin && hinted_end && *hinted_begin <= *hinted_end &&
        (*hinted_end <= begin || *hinted_begin >= end) &&
        matches_prefix(text, *hinted_begin, prefix) && matches_suffix(text, *hinted_end, suffix))
        return true;
    if (matches_prefix(text, begin, prefix) && matches_suffix(text, end, suffix)) return false;

    // Node IDs may have changed too. Look for a unique ordered pair.
    const auto first = text.find(prefix);
    if (first == std::string_view::npos) return false;
    const auto start = first + prefix.size();
    const auto finish = text.find(suffix, start);
    if (finish == std::string_view::npos || (start < end && finish > begin)) return false;
    // There is exactly one ordered pair if no other prefix fits before this
    // suffix and no other suffix follows this prefix. Include overlapping hits.
    return text.find(prefix, first + 1) > finish - prefix.size() &&
        text.find(suffix, finish + 1) == std::string_view::npos;
}

constexpr std::size_t max_serialized_context = 4096;
constexpr std::size_t max_serialized_exact = 64 * 1024;

using bookcore::encoding::valid_utf8;

void append_u32(std::vector<std::uint8_t>& output, std::uint32_t value) {
    for (unsigned shift = 0; shift < 32; shift += 8)
        output.push_back(static_cast<std::uint8_t>(value >> shift));
}

std::optional<std::uint32_t> read_u32(std::span<const std::uint8_t> bytes,
                                      std::size_t& offset) {
    if (bytes.size() - std::min(bytes.size(), offset) < 4) return std::nullopt;
    std::uint32_t value = 0;
    for (unsigned shift = 0; shift < 32; shift += 8)
        value |= static_cast<std::uint32_t>(bytes[offset++]) << shift;
    return value;
}

void append_string(std::vector<std::uint8_t>& output, std::string_view value) {
    append_u32(output, static_cast<std::uint32_t>(value.size()));
    output.insert(output.end(), value.begin(), value.end());
}

std::optional<std::string> read_string(std::span<const std::uint8_t> bytes,
                                       std::size_t& offset, std::size_t limit) {
    const auto size = read_u32(bytes, offset);
    if (!size || *size > limit || *size > bytes.size() - std::min(bytes.size(), offset))
        return std::nullopt;
    std::string value(reinterpret_cast<const char*>(bytes.data() + offset), *size);
    offset += *size;
    return valid_utf8(value) ? std::optional<std::string>(std::move(value)) : std::nullopt;
}

struct ClusterKey {
    std::uint32_t node;
    std::uint32_t begin;
    std::uint32_t end;
    bool rtl;
    friend bool operator==(const ClusterKey&, const ClusterKey&) = default;
};

struct ClusterKeyHash {
    std::size_t operator()(const ClusterKey& key) const noexcept {
        auto result = static_cast<std::size_t>(key.node);
        result = result * 16777619U ^ key.begin;
        result = result * 16777619U ^ key.end;
        return result * 2U + key.rtl;
    }
};

} // namespace

struct SceneTextIndex::Impl {
    explicit Impl(const Scene& scene) : clusters(text_clusters(scene)) {
        by_top.resize(clusters.size());
        for (std::size_t index = 0; index < clusters.size(); ++index) {
            by_top[index] = index;
            max_height = std::max(max_height, clusters[index].bounds.height);
            first_by_begin.try_emplace(anchor_key(clusters[index].begin), index);
            first_by_end.try_emplace(anchor_key(clusters[index].end), index);
        }
        std::stable_sort(by_top.begin(), by_top.end(), [&](std::size_t left, std::size_t value) {
            return clusters[left].bounds.y < clusters[value].bounds.y;
        });
        ordered_nodes.reserve(scene.text_nodes.size());
        for (const auto& node : scene.text_nodes) {
            nodes.emplace(node.id, &node);
            ordered_nodes.push_back(&node);
        }
        std::sort(ordered_nodes.begin(), ordered_nodes.end(),
            [](const TextNode* left, const TextNode* value) { return left->id < value->id; });
    }

    static std::uint64_t anchor_key(TextAnchor anchor) noexcept {
        return static_cast<std::uint64_t>(anchor.node) << 32U | anchor.offset;
    }

    // Geometry-only sessions need no second copy of the chapter. Publish the
    // immutable stream once, including when multiple readers query this index.
    const FlatText& flat_text(const Scene& scene) {
        std::call_once(flat_once, [&] { flat.emplace(scene); });
        return *flat;
    }

    [[nodiscard]] std::size_t lower_bound(float top) const {
        return static_cast<std::size_t>(std::lower_bound(
            by_top.begin(), by_top.end(), top,
            [&](std::size_t index, float value) {
                return clusters[index].bounds.y < value;
            }) - by_top.begin());
    }

    [[nodiscard]] std::pair<std::size_t, std::size_t> vertical_band(
        float y, float max_distance) const {
        if (std::isinf(max_distance)) return {0, by_top.size()};
        const auto first = lower_bound(y - max_distance - max_height);
        const auto last_top = y + max_distance;
        auto finish = first;
        while (finish < by_top.size() &&
               clusters[by_top[finish]].bounds.y <= last_top) ++finish;
        return {first, finish};
    }

    std::vector<TextClusterGeometry> clusters;
    std::vector<std::size_t> by_top;
    // Reading order can ask for each DOM leaf once, independently of its
    // painting position. Build a compact index only for those queries.
    std::once_flag source_once;
    std::vector<std::size_t> by_source;
    float max_height = 0;
    std::unordered_map<std::uint64_t, std::size_t> first_by_begin;
    std::unordered_map<std::uint64_t, std::size_t> first_by_end;
    std::unordered_map<std::uint32_t, const TextNode*> nodes;
    std::vector<const TextNode*> ordered_nodes;
    std::once_flag flat_once;
    std::optional<FlatText> flat;
};

SceneTextIndex::SceneTextIndex(const Scene& scene)
    : scene_(scene), impl_(std::make_unique<Impl>(scene)) {}

SceneTextIndex::~SceneTextIndex() = default;

std::vector<TextRange> SceneTextIndex::painted_ranges(Box clip) const {
    if (!(clip.width > 0 && clip.height > 0)) return {};
    std::vector<TextRange> ranges;
    const auto first = impl_->lower_bound(clip.y - impl_->max_height);
    for (auto i = first; i < impl_->by_top.size(); ++i) {
        const auto& c = impl_->clusters[impl_->by_top[i]];
        if (c.bounds.y >= bottom(clip)) break;
        if (bottom(c.bounds) <= clip.y || right(c.bounds) <= clip.x || c.bounds.x >= right(clip)) continue;
        ranges.push_back({c.begin, c.end});
    }
    std::sort(ranges.begin(), ranges.end(), [](const auto& a, const auto& b) {
        return before(a.start, b.start);
    });
    std::size_t written = 0;
    for (const auto& r : ranges) {
        if (written) {
            auto& last = ranges[written - 1];
            if (!before(last.end, r.start) ||
                selected_text(last.end, r.start).find_first_not_of(" \t\r\n\f") == std::string::npos) {
                if (before(last.end, r.end)) last.end = r.end;
                continue;
            }
        }
        ranges[written++] = r;
    }
    ranges.resize(written);
    return ranges;
}

std::optional<TextHit> SceneTextIndex::hit_test(
    float x, float y, float max_distance,
    std::optional<std::uint32_t> scroll_region) const {
    if (!std::isfinite(x) || !std::isfinite(y) || std::isnan(max_distance) || max_distance < 0)
        throw std::invalid_argument("Invalid HTML text hit-test geometry");
    const auto [first, finish] = impl_->vertical_band(y, max_distance);
    const TextClusterGeometry* nearest = nullptr;
    float nearest_distance = std::numeric_limits<float>::infinity();
    for (auto position = first; position < finish; ++position) {
        const auto& cluster = impl_->clusters[impl_->by_top[position]];
        if (scroll_region && cluster.scroll_region != *scroll_region) continue;
        const auto candidate_distance = distance_to(cluster.bounds, x, y);
        if (candidate_distance < nearest_distance) {
            nearest = &cluster;
            nearest_distance = candidate_distance;
        }
    }
    if (!nearest || nearest_distance > max_distance) return std::nullopt;
    return make_hit(*nearest, x, y, nearest_distance);
}

std::optional<TextGeometry> SceneTextIndex::caret_geometry(
    TextAnchor anchor, bool prefer_trailing_edge) const {
    // Search and portable selectors canonically put a shared text boundary at
    // offset zero of the following DOM node. A range end still belongs to the
    // preceding painted cluster, even when that following node is whitespace
    // without any paint geometry.
    if (prefer_trailing_edge && anchor.offset == 0 && impl_->nodes.contains(anchor.node)) {
        auto node = std::lower_bound(impl_->ordered_nodes.begin(), impl_->ordered_nodes.end(), anchor.node,
            [](const TextNode* value, std::uint32_t id) { return value->id < id; });
        while (node != impl_->ordered_nodes.begin()) {
            const auto* previous = *--node;
            if (previous->text.empty()) continue;
            const TextAnchor end{previous->id, static_cast<std::uint32_t>(previous->text.size())};
            const auto found = impl_->first_by_end.find(Impl::anchor_key(end));
            if (found != impl_->first_by_end.end()) {
                const auto& cluster = impl_->clusters[found->second];
                return geometry(cluster, caret_box(cluster, true));
            }
            break; // Do not skip nonempty, unpainted source text.
        }
    }
    const auto key = Impl::anchor_key(anchor);
    const auto& preferred = prefer_trailing_edge ? impl_->first_by_end : impl_->first_by_begin;
    const auto& fallback = prefer_trailing_edge ? impl_->first_by_begin : impl_->first_by_end;
    const auto preferred_match = preferred.find(key);
    const auto fallback_match = fallback.find(key);
    if (preferred_match == preferred.end() && fallback_match == fallback.end()) {
        // A portable anchor can come from a host with finer glyph clusters.
        // Keep the source position intact while snapping its geometry to the
        // containing painted cluster's legal edge (also covers ligatures).
        // Never search across hidden text, source gaps, or UTF-8 continuations.
        const auto node = impl_->nodes.find(anchor.node);
        if (node == impl_->nodes.end() ||
            !utf8_boundary(node->second->text, anchor.offset)) return std::nullopt;
        for (const auto& cluster : impl_->clusters) {
            if (!before(cluster.begin, anchor) || !before(anchor, cluster.end)) continue;
            return geometry(cluster, caret_box(cluster, prefer_trailing_edge));
        }
        return std::nullopt;
    }
    const auto index = preferred_match != preferred.end() ?
        preferred_match->second : fallback_match->second;
    const auto& cluster = impl_->clusters[index];
    const bool at_begin = cluster.begin == anchor;
    return geometry(cluster, caret_box(cluster, !at_begin));
}

std::vector<TextGeometry> SceneTextIndex::selection_geometry(
    TextAnchor start, TextAnchor end, float vertical_top, float vertical_bottom) const {
    if (std::isnan(vertical_top) || std::isnan(vertical_bottom) ||
        vertical_top > vertical_bottom)
        throw std::invalid_argument("Invalid HTML selection viewport");
    if (start.node == 0 || end.node == 0) return {};
    if (before(end, start)) std::swap(start, end);
    if (start == end) return {};
    std::vector<TextGeometry> selected;
    if (start.node == end.node && std::isinf(vertical_top) && vertical_top < 0 &&
        std::isinf(vertical_bottom) && vertical_bottom > 0) {
        const auto& clusters = impl_->clusters;
        const auto source = [&](std::size_t i) { return clusters[i].begin.node; };
        auto& order = impl_->by_source;
        std::call_once(impl_->source_once, [&] {
            order.resize(clusters.size());
            for (std::size_t i = 0; i < order.size(); ++i) order[i] = i;
            const auto less = [&](auto a, auto b) { return source(a) < source(b); };
            if (!std::is_sorted(order.begin(), order.end(), less))
                std::stable_sort(order.begin(), order.end(), less);
        });
        const auto first = std::lower_bound(order.begin(), order.end(), start.node,
            [&](auto i, auto id) { return source(i) < id; });
        for (auto it = first; it != order.end() && source(*it) == start.node; ++it) {
            const auto& cluster = clusters[*it];
            if (overlaps(cluster.begin, cluster.end, start, end))
                selected.push_back(geometry(cluster, cluster.bounds));
        }
        return merge_selections(std::move(selected));
    }
    const auto first = impl_->lower_bound(vertical_top - impl_->max_height);
    for (auto position = first; position < impl_->by_top.size(); ++position) {
        const auto& cluster = impl_->clusters[impl_->by_top[position]];
        if (cluster.bounds.y >= vertical_bottom) break;
        if (bottom(cluster.bounds) <= vertical_top) continue;
        if (overlaps(cluster.begin, cluster.end, start, end))
            selected.push_back(geometry(cluster, cluster.bounds));
    }
    return merge_selections(std::move(selected));
}

std::string SceneTextIndex::selected_text(TextAnchor start, TextAnchor end) const {
    if (before(end, start)) std::swap(start, end);
    if (start == end || start.node == 0 || end.node == 0) return {};
    const auto start_node = impl_->nodes.find(start.node);
    const auto end_node = impl_->nodes.find(end.node);
    if (start_node == impl_->nodes.end() || end_node == impl_->nodes.end() ||
        start.offset > start_node->second->text.size() ||
        end.offset > end_node->second->text.size() ||
        !utf8_boundary(start_node->second->text, start.offset) ||
        !utf8_boundary(end_node->second->text, end.offset)) return {};
    std::string result;
    const auto first = std::lower_bound(impl_->ordered_nodes.begin(), impl_->ordered_nodes.end(),
        start.node, [](const auto* node, auto id) { return node->id < id; });
    for (auto it = first; it != impl_->ordered_nodes.end() && (*it)->id <= end.node; ++it) {
        const auto* node = *it;
        const auto begin = node->id == start.node ? start.offset : 0U;
        const auto finish = node->id == end.node ? end.offset :
            static_cast<std::uint32_t>(node->text.size());
        if (begin < finish) result.append(node->text, begin, finish - begin);
    }
    return result;
}

std::string SceneTextIndex::text_context(TextAnchor anchor, std::size_t maximum_characters) const {
    if (maximum_characters < 8 || maximum_characters > 4096) return {};
    const auto found = impl_->nodes.find(anchor.node);
    if (found == impl_->nodes.end()) return {};
    const auto& text = found->second->text;
    if (anchor.offset > text.size() || !utf8_boundary(text, anchor.offset)) return {};
    auto begin = static_cast<std::size_t>(anchor.offset);
    for (std::size_t count = 0; begin > 0 && count < maximum_characters / 4; ++count) {
        --begin;
        while (begin > 0 && !utf8_boundary(text, begin)) --begin;
    }
    auto end = begin;
    for (std::size_t count = 0; end < text.size() && count < maximum_characters - 2; ++count) {
        ++end;
        while (end < text.size() && !utf8_boundary(text, end)) ++end;
    }
    return (begin > 0 ? std::string("…") : std::string()) + text.substr(begin, end - begin) +
        (end < text.size() ? "…" : "");
}

namespace {

[[nodiscard]] bool ascii_search_space(unsigned char value) noexcept {
    return value == ' ' || value == '\t' || value == '\r' || value == '\n' ||
        value == '\f';
}

[[nodiscard]] unsigned char ascii_search_fold(unsigned char value) noexcept {
    return value >= 'A' && value <= 'Z' ?
        static_cast<unsigned char>(value + ('a' - 'A')) : value;
}

// Stream normalized bytes and their original boundaries. U+00AD can be
// invisible or painted as a discretionary hyphen. Neither case changes the
// publication spelling or the source bytes returned by a successful search.
template<class Emit>
void search_bytes(std::string_view source, Emit emit) {
    bool started = false;
    std::size_t gap = std::string_view::npos;
    for (std::size_t i = 0; i < source.size(); ++i) {
        const auto value = static_cast<unsigned char>(source[i]);
        if (value == 0xC2 && i + 1 < source.size() &&
            static_cast<unsigned char>(source[i + 1]) == 0xAD) {
            ++i;
            continue;
        }
        if (ascii_search_space(value)) {
            if (started && gap == std::string_view::npos) gap = i;
            continue;
        }
        if (gap != std::string_view::npos) {
            if (!emit(' ', gap, i)) return;
            gap = std::string_view::npos;
        }
        if (!emit(static_cast<char>(ascii_search_fold(value)), i, i + 1)) return;
        started = true;
    }
}

} // namespace

template<class Emit>
void SceneTextIndex::visit_matches(std::string_view query, Emit emit) const {
    if (query.empty() || query.size() > 4 * 1024 ||
        !valid_utf8(query)) return;
    std::string needle;
    search_bytes(query, [&](char value, std::size_t, std::size_t) {
        needle.push_back(value);
        return true;
    });
    if (needle.empty()) return;

    // KMP keeps only one query's worth of source positions, including when a
    // match crosses a text node, a collapsed whitespace run or a soft hyphen.
    std::vector<std::size_t> failure(needle.size()), starts(needle.size());
    for (std::size_t i = 1, n = 0; i < needle.size(); ++i) {
        while (n && needle[i] != needle[n]) n = failure[n - 1];
        if (needle[i] == needle[n]) ++n;
        failure[i] = n;
    }
    const auto& flat = impl_->flat_text(scene_);
    std::size_t seen = 0, count = 0;
    search_bytes(flat.text, [&](char value, std::size_t begin, std::size_t end) {
        starts[seen] = begin;
        if (++seen == starts.size()) seen = 0;
        while (count && value != needle[count]) count = failure[count - 1];
        if (value == needle[count]) ++count;
        if (count == needle.size()) {
            const auto from = flat.anchor(starts[seen]);
            const auto to = flat.anchor(end);
            if (from && to && *from != *to && !emit(TextRange{*from, *to})) return false;
            count = 0; // Non-overlapping matches.
        }
        return true;
    });
}

std::vector<TextRange> SceneTextIndex::find_text(
    std::string_view query, std::size_t maximum_results) const {
    if (!maximum_results) return {};
    std::vector<TextRange> result;
    result.reserve(std::min<std::size_t>(maximum_results, 32));
    visit_matches(query, [&](TextRange hit) {
        result.push_back(hit);
        return result.size() < maximum_results;
    });
    return result;
}

std::size_t SceneTextIndex::count_text(std::string_view query) const {
    std::size_t total = 0;
    visit_matches(query, [&](TextRange) { ++total; return true; });
    return total;
}

std::optional<TextRange> SceneTextIndex::text_occurrence(
    std::string_view query, std::size_t occurrence) const {
    std::optional<TextRange> match;
    visit_matches(query, [&](TextRange hit) {
        if (occurrence) {
            --occurrence;
            return true;
        }
        match = hit;
        return false;
    });
    return match;
}

std::optional<TextRange> SceneTextIndex::word_range(
    TextAnchor cluster_begin, TextAnchor cluster_end) const {
    return bookcore::html::word_range(scene_, cluster_begin, cluster_end);
}

std::optional<TextQuoteSelector> SceneTextIndex::capture_selector(
    TextRange range, std::size_t context_bytes, std::size_t exact_bytes) const {
    return impl_->flat_text(scene_).capture(range, context_bytes, exact_bytes);
}

std::optional<TextQuoteResolution> SceneTextIndex::resolve_selector(
    const TextQuoteSelector& selector) const {
    return resolve_selector_detailed(selector).resolution;
}

TextQuoteResult SceneTextIndex::resolve_selector_detailed(
    const TextQuoteSelector& selector) const {
    return impl_->flat_text(scene_).resolve(selector);
}

std::size_t SceneTextIndex::cluster_count() const noexcept {
    return impl_->clusters.size();
}

std::size_t SceneTextIndex::hit_test_candidate_count(
    float y, float max_distance, std::optional<std::uint32_t> scroll_region) const {
    if (!std::isfinite(y) || std::isnan(max_distance) || max_distance < 0)
        throw std::invalid_argument("Invalid HTML text hit-test geometry");
    const auto [first, finish] = impl_->vertical_band(y, max_distance);
    if (!scroll_region) return finish - first;
    std::size_t count = 0;
    for (auto position = first; position < finish; ++position) {
        if (impl_->clusters[impl_->by_top[position]].scroll_region == *scroll_region) ++count;
    }
    return count;
}

struct SceneInteractionIndex::Impl {
    static constexpr float tile_height = 256.f;
    static constexpr std::int64_t maximum_direct_tiles = 32;

    template<class Region>
    struct SpatialIndex {
        const std::vector<Region>* values = nullptr;
        std::unordered_map<std::int64_t, std::vector<std::size_t>> tiles;
        std::vector<std::size_t> long_entries;

        explicit SpatialIndex(const std::vector<Region>& source) : values(&source) {
            for (std::size_t index = 0; index < source.size(); ++index) {
                const auto& box = source[index].bounds;
                if (!valid_box(box)) continue;
                const auto first = tile(box.y);
                const auto last = tile(std::nextafter(
                    box.y + box.height, -std::numeric_limits<float>::infinity()));
                const auto span = first && last ?
                    static_cast<long double>(*last) - static_cast<long double>(*first) : -1.L;
                if (!first || !last || span < 0 || span > maximum_direct_tiles) {
                    long_entries.push_back(index);
                    continue;
                }
                for (auto bucket = *first;; ++bucket) {
                    tiles[bucket].push_back(index);
                    if (bucket == *last) break;
                }
            }
        }

        [[nodiscard]] std::optional<Region> hit(
            float x, float y, std::optional<std::uint32_t> scroll_region) const {
            validate_point(x, y);
            const auto bucket = tile(y);
            const Region* best = nullptr;
            std::size_t best_index = std::numeric_limits<std::size_t>::max();
            float best_area = std::numeric_limits<float>::infinity();
            const auto consider = [&](std::size_t index) {
                const auto& value = values->at(index);
                if (scroll_region && value.scroll_region != *scroll_region) return;
                const auto& box = value.bounds;
                if (x < box.x || x >= right(box) || y < box.y || y >= bottom(box)) return;
                const auto area = box.width * box.height;
                if (area < best_area || (area == best_area && index < best_index)) {
                    best = &value;
                    best_area = area;
                    best_index = index;
                }
            };
            if (bucket) {
                const auto found = tiles.find(*bucket);
                if (found != tiles.end())
                    for (const auto index : found->second) consider(index);
            }
            for (const auto index : long_entries) consider(index);
            return best ? std::optional<Region>(*best) : std::nullopt;
        }

        [[nodiscard]] std::size_t candidate_count(
            float y, std::optional<std::uint32_t> scroll_region) const {
            if (!std::isfinite(y)) throw std::invalid_argument("Invalid HTML interaction y");
            std::size_t result = 0;
            const auto count = [&](std::size_t index) {
                if (!scroll_region || values->at(index).scroll_region == *scroll_region) ++result;
            };
            if (const auto bucket = tile(y)) {
                const auto found = tiles.find(*bucket);
                if (found != tiles.end())
                    for (const auto index : found->second) count(index);
            }
            for (const auto index : long_entries) count(index);
            return result;
        }

    private:
        static bool valid_box(const Box& box) noexcept {
            return std::isfinite(box.x) && std::isfinite(box.y) &&
                std::isfinite(box.width) && std::isfinite(box.height) &&
                box.width > 0 && box.height > 0 &&
                std::isfinite(box.x + box.width) && std::isfinite(box.y + box.height);
        }

        static std::optional<std::int64_t> tile(float value) noexcept {
            if (!std::isfinite(value)) return std::nullopt;
            const auto result = std::floor(static_cast<double>(value) / tile_height);
            if (result < static_cast<double>(std::numeric_limits<std::int64_t>::min()) ||
                result > static_cast<double>(std::numeric_limits<std::int64_t>::max()))
                return std::nullopt;
            return static_cast<std::int64_t>(result);
        }

        static void validate_point(float x, float y) {
            if (!std::isfinite(x) || !std::isfinite(y))
                throw std::invalid_argument("Invalid HTML interaction point");
        }
    };

    explicit Impl(const Scene& scene) : links(scene.links), media(scene.media_regions) {
        anchors.reserve(scene.anchors.size());
        for (std::size_t index = 0; index < scene.anchors.size(); ++index)
            anchors.try_emplace(scene.anchors[index].id, index);
    }

    std::unordered_map<std::string_view, std::size_t> anchors;
    SpatialIndex<LinkRegion> links;
    SpatialIndex<MediaRegion> media;
};

SceneInteractionIndex::SceneInteractionIndex(const Scene& scene)
    : scene_(scene), impl_(std::make_unique<Impl>(scene)) {}

SceneInteractionIndex::~SceneInteractionIndex() = default;

std::optional<ElementAnchor> SceneInteractionIndex::element_anchor(std::string_view id) const {
    const auto found = impl_->anchors.find(id);
    return found == impl_->anchors.end() ? std::nullopt :
        std::optional<ElementAnchor>(scene_.anchors[found->second]);
}

std::optional<LinkRegion> SceneInteractionIndex::hit_test_link(
    float x, float y, std::optional<std::uint32_t> scroll_region) const {
    return impl_->links.hit(x, y, scroll_region);
}

std::optional<MediaRegion> SceneInteractionIndex::hit_test_media(
    float x, float y, std::optional<std::uint32_t> scroll_region) const {
    return impl_->media.hit(x, y, scroll_region);
}

std::size_t SceneInteractionIndex::link_count() const noexcept { return scene_.links.size(); }
std::size_t SceneInteractionIndex::media_count() const noexcept { return scene_.media_regions.size(); }

std::size_t SceneInteractionIndex::link_hit_candidate_count(
    float y, std::optional<std::uint32_t> scroll_region) const {
    return impl_->links.candidate_count(y, scroll_region);
}

std::size_t SceneInteractionIndex::media_hit_candidate_count(
    float y, std::optional<std::uint32_t> scroll_region) const {
    return impl_->media.candidate_count(y, scroll_region);
}

std::vector<TextRange> word_ranges(const Scene& scene, std::uint32_t text_node) {
    const auto found = std::find_if(scene.text_nodes.begin(), scene.text_nodes.end(),
        [text_node](const TextNode& node) { return node.id == text_node; });
    return found == scene.text_nodes.end() ? std::vector<TextRange>{} : word_ranges(*found);
}

std::vector<TextRange> word_ranges(const TextNode& node) {
    if (node.text.empty()) return {};
    const auto text_node = node.id;
    std::vector<char> breaks(node.text.size(), WORDBREAK_BREAK);
    set_wordbreaks_utf8(reinterpret_cast<const utf8_t*>(node.text.data()),
                        node.text.size(), "", breaks.data());
    std::vector<TextRange> result;
    std::uint32_t begin = 0;
    for (std::size_t index = 0; index < breaks.size(); ++index) {
        if (breaks[index] != WORDBREAK_BREAK) continue;
        const auto end = static_cast<std::uint32_t>(index + 1);
        if (end > begin) result.push_back({{text_node, begin}, {text_node, end}});
        begin = end;
    }
    const auto end = static_cast<std::uint32_t>(node.text.size());
    if (begin < end) result.push_back({{text_node, begin}, {text_node, end}});
    return result;
}

std::optional<TextRange> word_range(const Scene& scene, TextAnchor cluster_begin,
                                    TextAnchor cluster_end) {
    if (cluster_begin.node == 0 || cluster_begin.node != cluster_end.node ||
        cluster_begin.offset >= cluster_end.offset) return std::nullopt;
    for (const auto& range : word_ranges(scene, cluster_begin.node)) {
        if (!before(cluster_begin, range.start) && !before(range.end, cluster_end))
            return range;
    }
    return std::nullopt;
}

std::vector<TextClusterGeometry> text_clusters(const Scene& scene) {
    std::vector<TextClusterGeometry> result;
    struct ClipScope { Box bounds; std::uint32_t region; };
    std::vector<ClipScope> clips;
    std::size_t fragment = 0;
    for (std::size_t index = 0; index < scene.commands.size(); ++index) {
        const auto& command = scene.commands[index];
        if (command.kind == CommandKind::Clip || command.kind == CommandKind::ClipPath) {
            clips.push_back({command.box, command.scroll_region});
            continue;
        }
        if (command.kind == CommandKind::Restore) {
            if (!clips.empty()) clips.pop_back();
            continue;
        }
        if (command.kind != CommandKind::Text || command.text_node == 0 ||
            command.source_begin >= command.source_end) continue;
        while (fragment < scene.column_fragments.size() && index >= scene.column_fragments[fragment].command_end)
            ++fragment;
        const auto owner = fragment < scene.column_fragments.size() &&
            index >= scene.column_fragments[fragment].command_begin ? static_cast<std::uint32_t>(fragment + 1) : 0u;
        // Viewport clips belong to parent coordinates. Baking their X limit
        // into child source clusters would lose text that scrolling can reveal.
        // Hosts project retained geometry through the horizontal ancestors.
        // Same-space hidden clips and vertical clipping remain authoritative.
        std::optional<Box> source_clip;
        if (!clips.empty()) {
            float left = -1.0e9f, top = -1.0e9f, right_edge = 1.0e9f, bottom_edge = 1.0e9f;
            for (const auto& clip : clips) {
                top = std::max(top, clip.bounds.y);
                bottom_edge = std::min(bottom_edge, bottom(clip.bounds));
                if (clip.region == command.scroll_region) {
                    left = std::max(left, clip.bounds.x);
                    right_edge = std::min(right_edge, right(clip.bounds));
                }
            }
            source_clip = Box{left, top, std::max(0.f, right_edge-left), std::max(0.f, bottom_edge-top)};
        }
        // A combined cell advances down the parent line, but its own
        // glyphs, caret and selection run horizontally in physical space.
        const bool combined = command.text_axis == TextAxis::VerticalCombined;
        const auto cell = combined ? static_cast<std::uint32_t>(index + 1) : 0u;
        const bool vertical = command.text_axis == TextAxis::VerticalSideways ||
                              command.text_axis == TextAxis::VerticalUpright;
        // A stretched delimiter has one source cluster even if the
        // font construction consists of multiple overlapping parts.
        if (command.text_axis == TextAxis::VerticalUpright || command.text_axis == TextAxis::MathStretch ||
            !command.shaped_text || command.shaped_text->runs.empty()) {
            auto bounds = std::optional<Box>(command.box);
            if (source_clip) bounds = intersect(*bounds, *source_clip);
            if (bounds) result.push_back({{command.text_node, command.source_begin},
                                          {command.text_node, command.source_end}, *bounds, false,
                                          command.scroll_region, vertical, owner, cell});
            continue;
        }
        std::unordered_map<ClusterKey, std::size_t, ClusterKeyHash> indexes;
        bool has_source_glyph = false;
        for (const auto& run : command.shaped_text->runs) {
            for (const auto& glyph : run.glyphs) {
                if (glyph.source_begin >= glyph.source_end ||
                    glyph.source_begin < command.source_begin ||
                    glyph.source_end > command.source_end) continue;
                has_source_glyph = true;
                // Bidi controls and joiners carry source bytes but add no
                // horizontal area. A synthetic hit target would cover the
                // following digit or extend the base cluster into its cell.
                if (glyph.x_advance == 0 && (combined || (!vertical && !command.box.width) ||
                    (command.text_axis == TextAxis::VerticalSideways && command.box.height == 0))) continue;
                const auto start = combined ? command.text_x + glyph.x * command.text_scale_x :
                    (vertical ? command.box.y : command.box.x) + glyph.x;
                const auto finish = start + (combined ? glyph.x_advance * command.text_scale_x : glyph.x_advance);
                Box bounds{std::min(start, finish), command.box.y,
                           std::abs(finish - start), command.box.height};
                // Combining marks can have zero advance. They still belong to
                // the base cluster; preserve a finite caret target meanwhile.
                if (bounds.width == 0) bounds.width = 1.f / 64.f;
                if (vertical) bounds = {command.box.x, bounds.x, command.box.width, bounds.width};
                if (combined) {
                    const auto clipped = intersect(bounds, command.box);
                    if (!clipped) continue;
                    bounds = *clipped;
                }
                if (source_clip) {
                    const auto clipped = intersect(bounds, *source_clip);
                    if (!clipped) continue;
                    bounds = *clipped;
                }
                const ClusterKey key{command.text_node, glyph.source_begin,
                                     glyph.source_end, run.right_to_left};
                const auto found = indexes.find(key);
                if (found == indexes.end()) {
                    indexes.emplace(key, result.size());
                    result.push_back({{key.node, key.begin}, {key.node, key.end},
                                      bounds, key.rtl, command.scroll_region, vertical, owner, cell});
                } else {
                    result[found->second].bounds = unite(result[found->second].bounds, bounds);
                }
            }
        }
        // One cluster is its whole cell, wherever its glyph stands in it.
        if (!combined && indexes.size() == 1 && (vertical ? command.box.height : command.box.width) > 0) {
            const auto& entry = *indexes.begin();
            if (entry.first.begin == command.source_begin && entry.first.end == command.source_end) {
                auto bounds = std::optional<Box>(command.box);
                if (source_clip) bounds = intersect(*bounds, *source_clip);
                if (bounds) result[entry.second].bounds = *bounds;
            }
        }
        // A host may shape no drawable glyphs for control-only text. Retain a
        // coarse selectable range rather than dropping the DOM source entirely.
        if (!has_source_glyph) {
            auto bounds = std::optional<Box>(command.box);
            if (source_clip) bounds = intersect(*bounds, *source_clip);
            if (bounds) result.push_back({{command.text_node, command.source_begin},
                                          {command.text_node, command.source_end}, *bounds, false,
                                          command.scroll_region, vertical, owner, cell});
        }
    }
    return result;
}

std::optional<TextHit> hit_test_text(const Scene& scene, float x, float y,
                                     float max_distance) {
    if (!std::isfinite(x) || !std::isfinite(y) || std::isnan(max_distance) || max_distance < 0)
        throw std::invalid_argument("Invalid HTML text hit-test geometry");
    const auto clusters = text_clusters(scene);
    const TextClusterGeometry* nearest = nullptr;
    float nearest_distance = std::numeric_limits<float>::infinity();
    for (const auto& cluster : clusters) {
        const auto distance = distance_to(cluster.bounds, x, y);
        if (distance < nearest_distance) {
            nearest = &cluster;
            nearest_distance = distance;
        }
    }
    if (!nearest || nearest_distance > max_distance) return std::nullopt;
    return make_hit(*nearest, x, y, nearest_distance);
}

std::vector<Box> selection_boxes(const Scene& scene, TextAnchor start, TextAnchor end) {
    if (start.node == 0 || end.node == 0) return {};
    if (before(end, start)) std::swap(start, end);
    if (start == end) return {};
    std::vector<TextGeometry> selected;
    for (const auto& cluster : text_clusters(scene)) {
        if (overlaps(cluster.begin, cluster.end, start, end))
            selected.push_back(geometry(cluster, cluster.bounds));
    }
    std::vector<Box> boxes;
    for (const auto& item : merge_selections(std::move(selected))) boxes.push_back(item.bounds);
    return boxes;
}

namespace {

std::optional<TextQuoteSelector> FlatText::capture(
    TextRange range, std::size_t context_bytes, std::size_t exact_bytes) const {
    const auto begin = offset(range.start);
    const auto end = offset(range.end);
    if (!begin || !end || *end < *begin) return std::nullopt;

    const auto point = [&](TextAnchor hint, std::size_t at) {
        const auto prefix_begin = utf8_prefix_begin(text, at, context_bytes);
        const auto suffix_end = utf8_suffix_end(text, at, context_bytes);
        return TextPointSelector{
            hint,
            text.substr(prefix_begin, at - prefix_begin),
            text.substr(at, suffix_end - at),
        };
    };
    TextQuoteSelector selector;
    selector.start = point(range.start, *begin);
    selector.end = point(range.end, *end);
    selector.exact_complete = *end - *begin <= exact_bytes;
    if (selector.exact_complete) selector.exact = text.substr(*begin, *end - *begin);
    return selector;
}

TextQuoteResult FlatText::resolve(const TextQuoteSelector& selector) const {
    const auto resolved = [](TextRange range, TextQuoteMatch match) {
        return TextQuoteResult{TextQuoteStatus::Resolved, TextQuoteResolution{range, match}};
    };
    const TextQuoteResult ambiguous{TextQuoteStatus::Ambiguous, std::nullopt};
    const auto hinted_begin = offset(selector.start.hint);
    const auto hinted_end = offset(selector.end.hint);
    const bool point = selector.exact_complete && selector.exact.empty();
    if (hinted_begin && hinted_end && verified_hint(*this, *hinted_begin, *hinted_end, selector))
        return resolved({selector.start.hint, selector.end.hint}, TextQuoteMatch::Hint);

    if (selector.exact_complete && !point) {
        const auto best = resolve_exact(*this, selector);
        // Never splice independent endpoints to bypass an ambiguous quote.
        if (best.tied) return ambiguous;
        if (best.offset) {
            const auto finish = *best.offset + selector.exact.size();
            if (conflicting_context(text, *best.offset, finish, selector, hinted_begin, hinted_end))
                return ambiguous;
            const auto start = anchor(*best.offset);
            const auto end = anchor(finish);
            if (!start || !end) return {};
            return resolved({*start, *end}, TextQuoteMatch::Exact);
        }
    }

    const auto start = resolve_point(*this, selector.start);
    if (start.tied) return ambiguous;
    if (!start.offset) return {};
    const auto end = point ? start : resolve_point(*this, selector.end);
    if (end.tied) return ambiguous;
    // A deleted highlight must not silently become a zero-width bookmark.
    if (!end.offset || (!point && *end.offset <= *start.offset)) return {};
    const auto start_anchor = anchor(*start.offset);
    const auto end_anchor = anchor(*end.offset);
    if (!start_anchor || !end_anchor) return {};
    return resolved({*start_anchor, *end_anchor}, TextQuoteMatch::Context);
}

} // namespace

std::optional<TextQuoteSelector> capture_text_quote(
    const Scene& scene, TextRange range, std::size_t context_bytes,
    std::size_t exact_bytes) {
    return FlatText(scene).capture(range, context_bytes, exact_bytes);
}

std::optional<TextQuoteResolution> resolve_text_quote(
    const Scene& scene, const TextQuoteSelector& selector) {
    return resolve_text_quote_detailed(scene, selector).resolution;
}

TextQuoteResult resolve_text_quote_detailed(
    const Scene& scene, const TextQuoteSelector& selector) {
    return FlatText(scene).resolve(selector);
}

std::vector<std::uint8_t> serialize_text_quote_selector(
    const TextQuoteSelector& selector) {
    const auto valid_context = [](const std::string& value) {
        return value.size() <= max_serialized_context && valid_utf8(value);
    };
    if (selector.start.hint.node == 0 || selector.end.hint.node == 0 ||
        !valid_context(selector.start.prefix) || !valid_context(selector.start.suffix) ||
        !valid_context(selector.end.prefix) || !valid_context(selector.end.suffix) ||
        selector.exact.size() > max_serialized_exact || !valid_utf8(selector.exact) ||
        (!selector.exact_complete && !selector.exact.empty()))
        throw std::invalid_argument("Invalid text quote selector");
    std::vector<std::uint8_t> output;
    output.reserve(44 + selector.start.prefix.size() + selector.start.suffix.size() +
                   selector.end.prefix.size() + selector.end.suffix.size() +
                   selector.exact.size());
    append_u32(output, 0x31415142U); // "BQA1" in little endian.
    append_u32(output, selector.exact_complete ? 1U : 0U);
    append_u32(output, selector.start.hint.node);
    append_u32(output, selector.start.hint.offset);
    append_u32(output, selector.end.hint.node);
    append_u32(output, selector.end.hint.offset);
    append_string(output, selector.start.prefix);
    append_string(output, selector.start.suffix);
    append_string(output, selector.end.prefix);
    append_string(output, selector.end.suffix);
    append_string(output, selector.exact);
    return output;
}

std::optional<TextQuoteSelector> deserialize_text_quote_selector(
    std::span<const std::uint8_t> bytes) {
    constexpr std::size_t maximum = 44 + max_serialized_context * 4 + max_serialized_exact;
    if (bytes.size() < 44 || bytes.size() > maximum) return std::nullopt;
    std::size_t offset = 0;
    const auto magic = read_u32(bytes, offset);
    const auto flags = read_u32(bytes, offset);
    const auto start_node = read_u32(bytes, offset);
    const auto start_offset = read_u32(bytes, offset);
    const auto end_node = read_u32(bytes, offset);
    const auto end_offset = read_u32(bytes, offset);
    if (!magic || *magic != 0x31415142U || !flags || *flags > 1U ||
        !start_node || *start_node == 0 || !start_offset ||
        !end_node || *end_node == 0 || !end_offset) return std::nullopt;
    auto start_prefix = read_string(bytes, offset, max_serialized_context);
    auto start_suffix = read_string(bytes, offset, max_serialized_context);
    auto end_prefix = read_string(bytes, offset, max_serialized_context);
    auto end_suffix = read_string(bytes, offset, max_serialized_context);
    auto exact = read_string(bytes, offset, max_serialized_exact);
    if (!start_prefix || !start_suffix || !end_prefix || !end_suffix || !exact ||
        offset != bytes.size() || (*flags == 0U && !exact->empty())) return std::nullopt;
    return TextQuoteSelector{
        {{*start_node, *start_offset}, std::move(*start_prefix), std::move(*start_suffix)},
        {{*end_node, *end_offset}, std::move(*end_prefix), std::move(*end_suffix)},
        std::move(*exact),
        *flags == 1U,
    };
}

} // namespace bookcore::html
