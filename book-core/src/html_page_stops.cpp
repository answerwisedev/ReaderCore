#include "html_page_stops.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace bookcore::html::typeset {
namespace {
constexpr float same_edge = .5f;

int strength(FragmentationRule rule) {
    return rule == FragmentationRule::Force ? 2 : rule == FragmentationRule::Avoid ? 1 : 0;
}
} // namespace

std::vector<FragmentationBoundary> ScrollStops::resolve(const Scene& scene, float screen) {
    // Pictures are whole, unless text is painted over them: then they are
    // the backdrop of a box that can be cut.
    constexpr std::size_t picture_limit = 512;
    std::vector<const Command*> pictures;
    for (const auto& c : scene.commands) {
        if (c.box.width <= 0 || c.box.height <= 0 || c.viewport_fixed) continue;
        if (c.kind == CommandKind::Image || c.kind == CommandKind::Svg) {
            if (pictures.size() < picture_limit) pictures.push_back(&c);
        } else if (c.kind == CommandKind::Text && c.text_axis == TextAxis::Horizontal) {
            const float x = c.box.x + c.box.width / 2, y = c.box.y + c.box.height / 2;
            std::erase_if(pictures, [&](const Command* p) {
                return x > p->box.x && x < p->box.x + p->box.width && y > p->box.y && y < p->box.y + p->box.height;
            });
            // Tight lines overlap. Only their ink has to stay in one piece.
            const float size = c.shaped_text && c.shaped_text->font_size > 0 ? c.shaped_text->font_size : c.box.height;
            const float top = std::max(c.box.y, c.text_baseline - .75f * size);
            const float bottom = std::min(c.box.y + c.box.height, c.text_baseline + .2f * size);
            if (bottom > top) solid_.push_back({top, bottom, c.box.y, c.box.y + c.box.height});
        } else if (c.kind == CommandKind::Text) {
            keep(c.box.y, c.box.y + c.box.height);
        }
    }
    for (const auto* p : pictures) keep(p->box.y, p->box.y + p->box.height);
    for (const auto& formula : scene.math)
        if (!formula.nodes.empty()) {
            const auto& box = formula.nodes.front().bounds;
            keep(box.y, box.y + box.height);
        }

    std::ranges::sort(solid_, {}, &Solid::top);
    std::vector<Solid> merged;
    for (const auto& s : solid_) {
        if (!merged.empty() && s.top < merged.back().bottom - .01f) {
            auto& m = merged.back();
            m = {m.top, std::max(m.bottom, s.bottom), std::min(m.over, s.over), std::max(m.under, s.under)};
        } else {
            merged.push_back(s);
        }
    }
    std::erase_if(stops_, [&](const FragmentationBoundary& stop) {
        auto next = std::ranges::upper_bound(merged, stop.y, {}, &Solid::top);
        return next != merged.begin() && std::prev(next)->bottom > stop.y + same_edge &&
               std::prev(next)->top < stop.y - same_edge;
    });
    std::ranges::sort(wholes_);
    float reach = -std::numeric_limits<float>::infinity();
    std::ranges::stable_sort(stops_, {}, &FragmentationBoundary::y);
    for (std::size_t i = 0; auto& stop : stops_) {
        while (i < wholes_.size() && wholes_[i].first < stop.y - same_edge) reach = std::max(reach, wholes_[i++].second);
        if (stop.rule == FragmentationRule::Allow && reach > stop.y + same_edge) stop.rule = FragmentationRule::Avoid;
    }
    // The content of cells, floats and nested tables has edges of its own.
    // They serve when nothing better is near, as inside a very tall row.
    std::vector<FragmentationBoundary> gaps;
    auto stop = stops_.begin();
    for (std::size_t i = 1; i < merged.size(); ++i) {
        const float from = merged[i - 1].bottom, to = merged[i].top;
        while (stop != stops_.end() && stop->y < from - same_edge) ++stop;
        if (stop == stops_.end() || stop->y > to + same_edge) {
            // Between the lines, or close above what comes after more space.
            const float room = merged[i].over - merged[i - 1].under;
            const float y = merged[i].over - std::min(room / 2, (merged[i].under - merged[i].over) / 8);
            gaps.push_back({std::max(from, std::min(to, y)), FragmentationRule::Avoid});
        }
    }
    stops_.insert(stops_.end(), gaps.begin(), gaps.end());
    std::ranges::stable_sort(stops_, {}, &FragmentationBoundary::y);
    std::vector<std::pair<float, float>> floats;
    for (const auto& [top, bottom] : wholes_) {
        if (!floats.empty() && top < floats.back().second - same_edge)
            floats.back().second = std::max(floats.back().second, bottom);
        else floats.emplace_back(top, bottom);
    }
    std::vector<FragmentationBoundary> out;
    std::size_t near = 0;
    float before = 0;  // the last stop above the floats at hand
    for (const auto& s : stops_) {
        if (!std::isfinite(s.y) || s.y < same_edge || s.y > scene.height - same_edge) continue;
        while (near < floats.size() && floats[near].second <= s.y + same_edge) ++near;
        if (near < floats.size() && floats[near].first < s.y - same_edge) {
            if (s.rule == FragmentationRule::Avoid && floats[near].second - before <= screen) continue;
        } else {
            before = s.y;
        }
        if (!out.empty() && s.y - out.back().y < same_edge) {
            if (strength(s.rule) > strength(out.back().rule)) out.back().rule = s.rule;
        } else {
            out.push_back(s);
        }
    }
    clear();
    return out;
}

} // namespace bookcore::html::typeset
