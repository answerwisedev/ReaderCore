#pragma once

#include "book/core/html_document.h"

#include <utility>
#include <vector>

namespace bookcore::html::typeset {

// Where a scrolling chapter can stop. A continuous surface has no pages, but
// hosts turn it one screen at a time and must not cut a line or a picture.
// The engine names the edges between blocks, lines and rows; the finished
// scene then rules out those that something beside them crosses.
class ScrollStops {
public:
    void clear() { stops_.clear(); solid_.clear(); wholes_.clear(); }
    void add(float y, FragmentationRule rule) { stops_.push_back({y, rule}); }
    // An extent that is never cut.
    void keep(float top, float bottom) { if (bottom > top) solid_.push_back({top, bottom, top, bottom}); }
    // A floated box: cut only if it does not fit on a screen.
    void whole(float top, float bottom) { if (bottom > top) wholes_.emplace_back(top, bottom); }
    // The inner boundaries of the scene, sorted, without its two ends.
    std::vector<FragmentationBoundary> resolve(const Scene& scene, float screen);
private:
    std::vector<FragmentationBoundary> stops_;
    // Ink that stays in one piece, and the boxes it stands in.
    struct Solid { float top = 0, bottom = 0, over = 0, under = 0; };
    std::vector<Solid> solid_;
    std::vector<std::pair<float, float>> wholes_;
};

} // namespace bookcore::html::typeset
