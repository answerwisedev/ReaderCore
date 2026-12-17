#pragma once

#include "book/core/html_document.h"

#include <cstdint>
#include <unordered_map>
#include <utility>
#include <vector>

namespace bookcore::html::detail {

// A print-page boundary is a position in the source, not a synthetic glyph.
// Associate it with the first non-space source run, then follow that run
// through line breaking, bidirectional ordering and page/column placement.
template<class Key>
struct PrintPageMarkers {
    struct Run {
        std::uint32_t offset;
        std::vector<Key> keys;
    };
    std::vector<Key> pending;
    std::unordered_map<std::uint32_t, Run> runs;

    template<class Text>
    void attach(const Text& text) {
        if (pending.empty() || !text.source_node() || text.is_space() ||
            text.source_begin() == text.source_end()) return;
        runs.emplace(text.source_node(), Run{text.source_begin(), std::move(pending)});
        pending.clear();
    }

    template<class Emit>
    void place(const Scene& scene, std::size_t begin, Platform& platform, Emit emit) const {
        if (runs.empty()) return;
        for (auto i = begin; i < scene.commands.size(); ++i) {
            if (i % 256 == 0) platform.check_cancelled();
            const auto& c = scene.commands[i];
            if (c.kind != CommandKind::Text || !c.text_node || c.box.width <= 0 || c.box.height <= 0) continue;
            const auto marker = runs.find(c.text_node);
            if (marker == runs.end() || marker->second.offset < c.source_begin ||
                marker->second.offset >= c.source_end) continue;
            for (const auto& key : marker->second.keys) emit(key, c.box);
        }
    }
};

} // namespace bookcore::html::detail
