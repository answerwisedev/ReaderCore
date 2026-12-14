#include "book/core/html_interaction.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iterator>
#include <limits>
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

    explicit FlatText(const Scene& scene) {
        std::size_t size = 0;
        for (const auto& node : scene.text_nodes) size += node.text.size();
        text.reserve(size);
        nodes.reserve(scene.text_nodes.size());
        for (const auto& node : scene.text_nodes) {
            nodes.push_back({&node, text.size()});
            text += node.text;
        }
    }

    [[nodiscard]] std::optional<std::size_t> offset(TextAnchor anchor) const {
        const auto found = std::find_if(nodes.begin(), nodes.end(), [&](const Node& node) {
            return node.source->id == anchor.node;
        });
        if (found == nodes.end() || anchor.offset > found->source->text.size() ||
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
};

std::size_t utf8_prefix_begin(std::string_view text, std::size_t finish, std::size_t maximum) {
    auto begin = finish > maximum ? finish - maximum : 0;
    while (begin < finish && !utf8_boundary(text, begin)) ++begin;
    return begin;
}

std::size_t utf8_suffix_end(std::string_view text, std::size_t begin, std::size_t maximum) {
    auto finish = std::min(text.size(), begin + maximum);
    while (finish > begin && !utf8_boundary(text, finish)) --finish;
    return finish;
}

bool matches_prefix(std::string_view text, std::size_t offset, std::string_view prefix) {
    return prefix.size() <= offset && text.substr(offset - prefix.size(), prefix.size()) == prefix;
}

bool matches_suffix(std::string_view text, std::size_t offset, std::string_view suffix) {
    return suffix.size() <= text.size() - offset && text.substr(offset, suffix.size()) == suffix;
}

std::size_t distance(std::size_t left, std::size_t right) {
    return left > right ? left - right : right - left;
}

struct PointCandidate {
    std::size_t offset = 0;
    std::size_t score = 0;
    std::size_t hint_distance = 0;
};

std::optional<PointCandidate> resolve_point(const FlatText& flat,
                                             const TextPointSelector& selector) {
    const auto hint = flat.offset(selector.hint);
    if (selector.prefix.empty() && selector.suffix.empty()) {
        if (!hint) return std::nullopt;
        return PointCandidate{*hint, 0, 0};
    }
    std::optional<PointCandidate> best;
    for (std::size_t offset = 0; offset <= flat.text.size(); ++offset) {
        if (!utf8_boundary(flat.text, offset)) continue;
        const bool prefix = !selector.prefix.empty() &&
            matches_prefix(flat.text, offset, selector.prefix);
        const bool suffix = !selector.suffix.empty() &&
            matches_suffix(flat.text, offset, selector.suffix);
        // Requiring one complete side is resilient to an edit immediately on
        // the other side while preventing weak partial-context false matches.
        if ((!selector.prefix.empty() || !selector.suffix.empty()) && !prefix && !suffix) continue;
        const auto score = (prefix ? selector.prefix.size() : 0) +
            (suffix ? selector.suffix.size() : 0);
        const auto hint_distance = hint ? distance(offset, *hint) : 0;
        const PointCandidate candidate{offset, score, hint_distance};
        if (!best || candidate.score > best->score ||
            (candidate.score == best->score && candidate.hint_distance < best->hint_distance) ||
            (candidate.score == best->score && candidate.hint_distance == best->hint_distance &&
             candidate.offset < best->offset)) best = candidate;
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
    return (matches_prefix(flat.text, begin, selector.start.prefix) ?
                selector.start.prefix.size() : 0) +
        (matches_suffix(flat.text, begin, selector.start.suffix) ?
                selector.start.suffix.size() : 0) +
        (matches_prefix(flat.text, end, selector.end.prefix) ?
                selector.end.prefix.size() : 0) +
        (matches_suffix(flat.text, end, selector.end.suffix) ?
                selector.end.suffix.size() : 0);
}

constexpr std::size_t max_serialized_context = 4096;
constexpr std::size_t max_serialized_exact = 64 * 1024;

bool valid_utf8(std::string_view text) {
    for (std::size_t index = 0; index < text.size();) {
        const auto first = static_cast<unsigned char>(text[index]);
        std::size_t length = 0;
        std::uint32_t value = 0;
        if (first <= 0x7fU) { length = 1; value = first; }
        else if (first >= 0xc2U && first <= 0xdfU) { length = 2; value = first & 0x1fU; }
        else if (first >= 0xe0U && first <= 0xefU) { length = 3; value = first & 0x0fU; }
        else if (first >= 0xf0U && first <= 0xf4U) { length = 4; value = first & 0x07U; }
        else return false;
        if (index + length > text.size()) return false;
        for (std::size_t part = 1; part < length; ++part) {
            const auto byte = static_cast<unsigned char>(text[index + part]);
            if ((byte & 0xc0U) != 0x80U) return false;
            value = (value << 6U) | (byte & 0x3fU);
        }
        if ((length == 3 && value < 0x800U) || (length == 4 && value < 0x10000U) ||
            (value >= 0xd800U && value <= 0xdfffU) || value > 0x10ffffU) return false;
        index += length;
    }
    return true;
}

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
    float max_height = 0;
    std::unordered_map<std::uint64_t, std::size_t> first_by_begin;
    std::unordered_map<std::uint64_t, std::size_t> first_by_end;
    std::unordered_map<std::uint32_t, const TextNode*> nodes;
    std::vector<const TextNode*> ordered_nodes;
};

SceneTextIndex::SceneTextIndex(const Scene& scene)
    : scene_(scene), impl_(std::make_unique<Impl>(scene)) {}

SceneTextIndex::~SceneTextIndex() = default;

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
    const auto midpoint = nearest->bounds.x + nearest->bounds.width / 2.f;
    const bool physical_left = x <= midpoint;
    const bool choose_begin = nearest->right_to_left ? !physical_left : physical_left;
    const auto anchor = choose_begin ? nearest->begin : nearest->end;
    const auto caret_x = choose_begin == nearest->right_to_left ?
        right(nearest->bounds) : nearest->bounds.x;
    return TextHit{anchor, nearest->begin, nearest->end,
                   {caret_x, nearest->bounds.y, 0.f, nearest->bounds.height},
                   nearest->bounds, nearest->right_to_left, nearest_distance,
                   nearest->scroll_region};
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
                const auto x = cluster.right_to_left ? cluster.bounds.x : right(cluster.bounds);
                return TextGeometry{{x, cluster.bounds.y, 0.f, cluster.bounds.height}, cluster.scroll_region};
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
            const auto x = prefer_trailing_edge != cluster.right_to_left ?
                right(cluster.bounds) : cluster.bounds.x;
            return TextGeometry{{x, cluster.bounds.y, 0.f, cluster.bounds.height},
                                cluster.scroll_region};
        }
        return std::nullopt;
    }
    const auto index = preferred_match != preferred.end() ?
        preferred_match->second : fallback_match->second;
    const auto& cluster = impl_->clusters[index];
    const bool at_begin = cluster.begin == anchor;
    const auto x = at_begin == cluster.right_to_left ? right(cluster.bounds) : cluster.bounds.x;
    return TextGeometry{{x, cluster.bounds.y, 0.f, cluster.bounds.height},
                        cluster.scroll_region};
}

std::vector<TextGeometry> SceneTextIndex::selection_geometry(
    TextAnchor start, TextAnchor end, float vertical_top, float vertical_bottom) const {
    if (std::isnan(vertical_top) || std::isnan(vertical_bottom) ||
        vertical_top > vertical_bottom)
        throw std::invalid_argument("Invalid HTML selection viewport");
    if (start.node == 0 || end.node == 0) return {};
    if (before(end, start)) std::swap(start, end);
    if (start == end) return {};
    const auto first = impl_->lower_bound(vertical_top - impl_->max_height);
    std::vector<TextGeometry> selected;
    for (auto position = first; position < impl_->by_top.size(); ++position) {
        const auto& cluster = impl_->clusters[impl_->by_top[position]];
        if (cluster.bounds.y >= vertical_bottom) break;
        if (bottom(cluster.bounds) <= vertical_top) continue;
        if (overlaps(cluster.begin, cluster.end, start, end))
            selected.push_back({cluster.bounds, cluster.scroll_region});
    }
    std::sort(selected.begin(), selected.end(), [](const TextGeometry& left,
                                                    const TextGeometry& value) {
        if (std::abs(left.bounds.y - value.bounds.y) > .5f)
            return left.bounds.y < value.bounds.y;
        if (left.scroll_region != value.scroll_region)
            return left.scroll_region < value.scroll_region;
        return left.bounds.x < value.bounds.x;
    });
    std::vector<TextGeometry> merged;
    for (const auto& geometry : selected) {
        if (!merged.empty()) {
            auto& previous = merged.back();
            const bool same_line = previous.scroll_region == geometry.scroll_region &&
                std::abs(previous.bounds.y - geometry.bounds.y) <= .5f &&
                std::abs(bottom(previous.bounds) - bottom(geometry.bounds)) <= .5f;
            if (same_line && geometry.bounds.x <= right(previous.bounds) + 1.f) {
                previous.bounds = unite(previous.bounds, geometry.bounds);
                continue;
            }
        }
        merged.push_back(geometry);
    }
    return merged;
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
    for (const auto* node : impl_->ordered_nodes) {
        if (node->id < start.node || node->id > end.node) continue;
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

struct SearchText {
    std::string value;
    std::vector<std::size_t> source_begin;
    std::vector<std::size_t> source_end;
};

[[nodiscard]] bool ascii_search_space(unsigned char value) noexcept {
    return value == ' ' || value == '\t' || value == '\r' || value == '\n' ||
        value == '\f';
}

[[nodiscard]] unsigned char ascii_search_fold(unsigned char value) noexcept {
    return value >= 'A' && value <= 'Z' ?
        static_cast<unsigned char>(value + ('a' - 'A')) : value;
}

[[nodiscard]] SearchText normalize_search_text(std::string_view source) {
    SearchText result;
    result.value.reserve(source.size());
    result.source_begin.reserve(source.size());
    result.source_end.reserve(source.size());
    for (std::size_t index = 0; index < source.size();) {
        const auto value = static_cast<unsigned char>(source[index]);
        if (ascii_search_space(value)) {
            const auto begin = index;
            while (index < source.size() &&
                   ascii_search_space(static_cast<unsigned char>(source[index]))) ++index;
            if (!result.value.empty() && index < source.size()) {
                result.value.push_back(' ');
                result.source_begin.push_back(begin);
                result.source_end.push_back(index);
            }
            continue;
        }
        result.value.push_back(static_cast<char>(ascii_search_fold(value)));
        result.source_begin.push_back(index);
        result.source_end.push_back(index + 1);
        ++index;
    }
    return result;
}

[[nodiscard]] std::string normalize_search_query(std::string_view query) {
    return normalize_search_text(query).value;
}

} // namespace

std::vector<TextRange> SceneTextIndex::find_text(
    std::string_view query, std::size_t maximum_results) const {
    if (maximum_results == 0 || query.empty() || query.size() > 4 * 1024 ||
        !valid_utf8(query)) return {};
    const FlatText flat(scene_);
    const auto normalized = normalize_search_text(flat.text);
    const auto needle = normalize_search_query(query);
    if (needle.empty() || normalized.value.empty()) return {};
    std::vector<TextRange> result;
    result.reserve(std::min<std::size_t>(maximum_results, 32));
    auto position = normalized.value.find(needle);
    while (position != std::string::npos && result.size() < maximum_results) {
        const auto last = position + needle.size() - 1;
        if (last < normalized.source_end.size()) {
            const auto source_begin = normalized.source_begin[position];
            const auto source_end = normalized.source_end[last];
            const auto start = flat.anchor(source_begin);
            const auto end = flat.anchor(source_end);
            if (start && end && *start != *end) result.push_back({*start, *end});
        }
        position = normalized.value.find(needle, position + needle.size());
    }
    return result;
}

std::optional<TextRange> SceneTextIndex::word_range(
    TextAnchor cluster_begin, TextAnchor cluster_end) const {
    return bookcore::html::word_range(scene_, cluster_begin, cluster_end);
}

std::optional<TextQuoteSelector> SceneTextIndex::capture_selector(
    TextRange range, std::size_t context_bytes, std::size_t exact_bytes) const {
    return capture_text_quote(scene_, range, context_bytes, exact_bytes);
}

std::optional<TextQuoteResolution> SceneTextIndex::resolve_selector(
    const TextQuoteSelector& selector) const {
    return resolve_text_quote(scene_, selector);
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
    for (const auto& command : scene.commands) {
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
        if (!command.shaped_text || command.shaped_text->runs.empty()) {
            auto bounds = std::optional<Box>(command.box);
            if (source_clip) bounds = intersect(*bounds, *source_clip);
            if (bounds) result.push_back({{command.text_node, command.source_begin},
                                          {command.text_node, command.source_end}, *bounds, false,
                                          command.scroll_region});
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
                const auto start = command.box.x + glyph.x;
                const auto finish = start + glyph.x_advance;
                Box bounds{std::min(start, finish), command.box.y,
                           std::abs(finish - start), command.box.height};
                // Combining marks can have zero advance. They still belong to
                // the base cluster; preserve a finite caret target meanwhile.
                if (bounds.width == 0) bounds.width = 1.f / 64.f;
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
                                      bounds, key.rtl, command.scroll_region});
                } else {
                    result[found->second].bounds = unite(result[found->second].bounds, bounds);
                }
            }
        }
        if (command.text_offset_x != 0 && indexes.size() == 1) {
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
                                          command.scroll_region});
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
    const auto midpoint = nearest->bounds.x + nearest->bounds.width / 2.f;
    const bool physical_left = x <= midpoint;
    const bool choose_begin = nearest->right_to_left ? !physical_left : physical_left;
    const auto anchor = choose_begin ? nearest->begin : nearest->end;
    const auto caret_x = choose_begin == nearest->right_to_left ?
        right(nearest->bounds) : nearest->bounds.x;
    return TextHit{anchor, nearest->begin, nearest->end,
                   {caret_x, nearest->bounds.y, 0.f, nearest->bounds.height},
                   nearest->bounds, nearest->right_to_left, nearest_distance,
                   nearest->scroll_region};
}

std::vector<Box> selection_boxes(const Scene& scene, TextAnchor start, TextAnchor end) {
    if (start.node == 0 || end.node == 0) return {};
    if (before(end, start)) std::swap(start, end);
    if (start == end) return {};
    std::vector<Box> boxes;
    for (const auto& cluster : text_clusters(scene)) {
        if (overlaps(cluster.begin, cluster.end, start, end)) boxes.push_back(cluster.bounds);
    }
    std::sort(boxes.begin(), boxes.end(), [](const Box& left, const Box& value) {
        if (std::abs(left.y - value.y) > .5f) return left.y < value.y;
        return left.x < value.x;
    });
    std::vector<Box> merged;
    for (const auto& box : boxes) {
        if (!merged.empty()) {
            auto& previous = merged.back();
            const bool same_line = std::abs(previous.y - box.y) <= .5f &&
                std::abs(bottom(previous) - bottom(box)) <= .5f;
            if (same_line && box.x <= right(previous) + 1.f) {
                previous = unite(previous, box);
                continue;
            }
        }
        merged.push_back(box);
    }
    return merged;
}

std::optional<TextQuoteSelector> capture_text_quote(
    const Scene& scene, TextRange range, std::size_t context_bytes,
    std::size_t exact_bytes) {
    const FlatText flat(scene);
    const auto begin = flat.offset(range.start);
    const auto end = flat.offset(range.end);
    if (!begin || !end || *end < *begin) return std::nullopt;

    const auto point = [&](TextAnchor hint, std::size_t offset) {
        const auto prefix_begin = utf8_prefix_begin(flat.text, offset, context_bytes);
        const auto suffix_end = utf8_suffix_end(flat.text, offset, context_bytes);
        return TextPointSelector{
            hint,
            flat.text.substr(prefix_begin, offset - prefix_begin),
            flat.text.substr(offset, suffix_end - offset),
        };
    };
    TextQuoteSelector selector;
    selector.start = point(range.start, *begin);
    selector.end = point(range.end, *end);
    selector.exact_complete = *end - *begin <= exact_bytes;
    if (selector.exact_complete) selector.exact = flat.text.substr(*begin, *end - *begin);
    return selector;
}

std::optional<TextQuoteResolution> resolve_text_quote(
    const Scene& scene, const TextQuoteSelector& selector) {
    const FlatText flat(scene);
    const auto hinted_begin = flat.offset(selector.start.hint);
    const auto hinted_end = flat.offset(selector.end.hint);
    if (hinted_begin && hinted_end && *hinted_begin <= *hinted_end) {
        bool verified = false;
        if (selector.exact_complete) {
            verified = *hinted_end - *hinted_begin == selector.exact.size() &&
                flat.text.compare(*hinted_begin, selector.exact.size(), selector.exact) == 0;
            if (selector.exact.empty()) {
                verified = *hinted_begin == *hinted_end &&
                    point_context_matches(flat, *hinted_begin, selector.start);
            }
        } else {
            verified = point_context_matches(flat, *hinted_begin, selector.start) &&
                point_context_matches(flat, *hinted_end, selector.end);
        }
        if (verified) return TextQuoteResolution{
            {selector.start.hint, selector.end.hint}, TextQuoteMatch::Hint};
    }

    if (selector.exact_complete && !selector.exact.empty()) {
        struct QuoteCandidate {
            std::size_t begin = 0;
            std::size_t end = 0;
            std::size_t score = 0;
            std::size_t hint_distance = 0;
        };
        std::optional<QuoteCandidate> best;
        auto position = flat.text.find(selector.exact);
        while (position != std::string::npos) {
            const auto end = position + selector.exact.size();
            if (utf8_boundary(flat.text, position) && utf8_boundary(flat.text, end)) {
                const auto score = quote_context_score(flat, position, end, selector);
                const auto hint_distance =
                    (hinted_begin ? distance(position, *hinted_begin) : 0) +
                    (hinted_end ? distance(end, *hinted_end) : 0);
                const QuoteCandidate candidate{position, end, score, hint_distance};
                if (!best || candidate.score > best->score ||
                    (candidate.score == best->score &&
                     candidate.hint_distance < best->hint_distance) ||
                    (candidate.score == best->score &&
                     candidate.hint_distance == best->hint_distance &&
                     candidate.begin < best->begin)) best = candidate;
            }
            position = flat.text.find(selector.exact, position + 1);
        }
        if (best) {
            const auto start = flat.anchor(best->begin);
            const auto end = flat.anchor(best->end);
            if (start && end) return TextQuoteResolution{{*start, *end}, TextQuoteMatch::Exact};
        }
    }

    const auto start = resolve_point(flat, selector.start);
    if (!start) return std::nullopt;
    if (selector.exact_complete && selector.exact.empty()) {
        const auto anchor = flat.anchor(start->offset);
        if (!anchor) return std::nullopt;
        return TextQuoteResolution{{*anchor, *anchor}, TextQuoteMatch::Context};
    }
    const auto end = resolve_point(flat, selector.end);
    if (!end || end->offset < start->offset) return std::nullopt;
    const auto start_anchor = flat.anchor(start->offset);
    const auto end_anchor = flat.anchor(end->offset);
    if (!start_anchor || !end_anchor) return std::nullopt;
    return TextQuoteResolution{{*start_anchor, *end_anchor}, TextQuoteMatch::Context};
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
