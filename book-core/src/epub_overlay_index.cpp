#include "book/core/epub_overlay_index.h"

#include <algorithm>
#include <mutex>
#include <stdexcept>
#include <unordered_map>

namespace bookcore::epub {

struct OverlayTextIndex::Impl {
    struct Target {
        std::vector<std::size_t> cues;
        std::size_t size = 0, first = 0, last = 0;
        std::optional<std::vector<html::TextGeometry>> repeated;
    };

    html::ReadingIndex reading;
    std::vector<std::uint32_t> cue_nodes;
    std::unordered_map<std::uint32_t, Target> targets;
    std::vector<html::TextRange> leaves;
    std::mutex cache_mutex;
    std::size_t cache_left = 4U * 1024U * 1024U / sizeof(html::TextGeometry);

    Impl(const MediaOverlay& overlay, std::string_view href, const html::Scene& scene)
        : reading(scene) {
        if (href.empty()) throw std::invalid_argument("Missing overlay document path");
        cue_nodes.resize(overlay.cues.size());
        for (std::size_t i = 0; i < overlay.cues.size(); ++i) {
            const auto& ref = overlay.cues[i].text;
            if (ref.resource != href) continue;
            const auto number = ref.fragment.empty() ? 1u : reading.find_id(ref.fragment).value_or(0);
            if (!number) continue;
            cue_nodes[i] = number;
            targets[number].cues.push_back(i);
        }
        if (targets.empty()) return;

        // ReadingIndex validated preorder and parent links. All descendants
        // form one contiguous slice, even for a cue enclosing many other cues.
        // Retain only covered text ranges, once each regardless of cue count.
        const auto& nodes = scene.reading_order->nodes;
        std::uint32_t open = 0;
        std::size_t covering = 0;
        const auto close_to = [&](std::uint32_t parent, std::size_t past) {
            while (open != parent) {
                if (const auto it = targets.find(open); it != targets.end()) {
                    it->second.size = past - (open - 1);
                    it->second.last = leaves.size();
                    --covering;
                }
                open = nodes[open - 1].parent;
            }
        };
        for (std::size_t i = 0; i < nodes.size(); ++i) {
            close_to(nodes[i].parent, i);
            open = static_cast<std::uint32_t>(i + 1);
            if (const auto it = targets.find(open); it != targets.end()) {
                it->second.first = leaves.size();
                ++covering;
            }
            if (covering && nodes[i].role == html::ReadingRole::Text) leaves.push_back(nodes[i].source);
        }
        close_to(0, nodes.size());
    }
};

OverlayTextIndex::OverlayTextIndex(const MediaOverlay& overlay, std::string_view document_href,
                                   const html::Scene& scene)
    : impl_(std::make_unique<Impl>(overlay, document_href, scene)) {}

OverlayTextIndex::~OverlayTextIndex() = default;

std::optional<std::uint32_t> OverlayTextIndex::node(std::size_t cue) const {
    const auto number = impl_->cue_nodes.at(cue);
    if (!number) return std::nullopt;
    return number;
}

std::size_t OverlayTextIndex::target_size(std::size_t cue) const {
    const auto number = node(cue);
    return number ? impl_->targets.at(*number).size : 0;
}

std::vector<html::TextRange> OverlayTextIndex::ranges(std::size_t cue) const {
    const auto number = node(cue);
    if (!number) return {};
    const auto& target = impl_->targets.at(*number);
    const auto begin = impl_->leaves.cbegin();
    return {begin + target.first, begin + target.last};
}

std::vector<html::TextGeometry> OverlayTextIndex::highlights(std::size_t cue) const {
    const auto number = node(cue);
    if (!number) return {};
    auto& target = impl_->targets.at(*number);
    if (target.cues.size() < 2) return impl_->reading.highlights(*number);
    // Repeated targets share a lazy result. Keep storage bounded even when
    // many overlapping subtrees refer to the same long chapter.
    std::lock_guard lock(impl_->cache_mutex);
    if (target.repeated) return *target.repeated;
    auto boxes = impl_->reading.highlights(*number);
    if (boxes.size() <= impl_->cache_left) {
        target.repeated = boxes;
        impl_->cache_left -= boxes.size();
    }
    return boxes;
}

std::vector<std::size_t> OverlayTextIndex::cues_at(html::TextAnchor position) const {
    std::vector<std::size_t> result;
    for (auto n = impl_->reading.at(position).value_or(0); n; n = impl_->reading.node(n).parent) {
        const auto it = impl_->targets.find(n);
        if (it == impl_->targets.end()) continue;
        const auto& cues = it->second.cues;
        result.insert(result.end(), cues.begin(), cues.end());
    }
    if (!std::is_sorted(result.begin(), result.end())) std::sort(result.begin(), result.end());
    return result;
}

} // namespace bookcore::epub
