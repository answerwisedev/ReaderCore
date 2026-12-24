#pragma once

#include "book/core/html_document.h"

#include <cstdint>
#include <stdexcept>
#include <unordered_map>
#include <vector>

namespace bookcore::html::typeset {

// Content wider than its box, panned by the host inside a window.
//
// While lines are still being moved, copied and taken back, a region travels
// inside the command stream: a real Clip of the window that carries the
// content width, the commands drawn in it, and a Restore. Its number is a
// draft until the page is final (publish_scroll_regions).
inline constexpr std::uint32_t draft_region_bit = 0x80000000u;

inline std::uint32_t draft_region() {
    thread_local std::uint32_t last = 0;
    return draft_region_bit | (++last & ~draft_region_bit);
}

inline bool opens_scroll_region(const Command& c) {
    return c.kind == CommandKind::Clip && c.decoration_origin != 0;
}

// Put `commands` behind a window. Regions already inside keep their number.
inline std::uint32_t wrap_scroll_region(std::vector<Command>& commands, Box window, float content_width) {
    const auto id = draft_region();
    for (auto& c : commands) if (!c.scroll_region) c.scroll_region = id;
    Command open{};
    open.kind = CommandKind::Clip;
    open.box = window;
    open.decoration_origin = id;
    open.stroke_width = content_width;
    commands.insert(commands.begin(), std::move(open));
    Command close{};
    close.kind = CommandKind::Restore;
    commands.push_back(std::move(close));
    return id;
}

// Number the regions opened from command `begin` on, in Scene order. A fixed
// page cannot be panned and keeps only the clips.
inline void publish_scroll_regions(Scene& scene, std::size_t begin, std::size_t links, std::size_t media, bool fixed) {
    std::unordered_map<std::uint32_t, std::uint32_t> numbers;
    const auto number = [&](std::uint32_t draft) {
        const auto found = numbers.find(draft);
        return found == numbers.end() ? 0u : found->second;
    };
    for (auto i = begin; i < scene.commands.size(); ++i) {
        auto& c = scene.commands[i];
        if (c.scroll_region) c.scroll_region = number(c.scroll_region);
        if (!opens_scroll_region(c)) continue;
        const auto draft = static_cast<std::uint32_t>(c.decoration_origin);
        const float width = c.stroke_width;
        c.decoration_origin = 0;
        c.stroke_width = 0;
        if (fixed || !(c.box.width > 0 && c.box.height > 0) || width <= c.box.width + .5f) continue;
        if (scene.horizontal_scroll_regions.size() >= 4096) throw std::length_error("Too many horizontal scroll regions");
        const auto id = static_cast<std::uint32_t>(scene.horizontal_scroll_regions.size() + 1);
        scene.horizontal_scroll_regions.push_back({id, c.scroll_region, c.box, width});
        numbers[draft] = id;
    }
    for (auto i = links; i < scene.links.size(); ++i)
        scene.links[i].scroll_region = number(scene.links[i].scroll_region);
    for (auto i = media; i < scene.media_regions.size(); ++i)
        scene.media_regions[i].scroll_region = number(scene.media_regions[i].scroll_region);
}

} // namespace bookcore::html::typeset
