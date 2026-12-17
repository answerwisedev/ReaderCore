#pragma once

#include "html_flow_model.h"
#include <cstddef>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace bookcore::html::flow {

struct OrthogonalPreparedBlock {
    std::vector<LocalLine> lines;
    float widest_line = 0;
};

struct OrthogonalStrip {
    std::size_t line_begin = 0;
    std::size_t line_end = 0;
    float parent_extent = 0; // Parent block extent for this strip's content box.
    float block_extent = 0;  // Used child block extent (<= max_block).
    std::vector<Command> commands;
    std::vector<std::pair<std::string, Box>> anchors;
};

struct OrthogonalPlan {
    std::vector<OrthogonalStrip> strips;
    std::size_t total_lines = 0;
};

using OrthogonalTypesetter = std::function<OrthogonalPreparedBlock(const Block&, float)>;

// Lay out a single-block or multi-block mixed-writing-mode container (both
// orthogonal horizontal<->vertical and parallel vertical-rl<->vertical-lr) and
// partition it into finite strips so oversized sections paginate across pages.
OrthogonalPlan plan_orthogonal(const Block& outer, bool parallel,
                               float max_block, float child_inline,
                               const OrthogonalTypesetter& typeset);

} // namespace bookcore::html::flow
