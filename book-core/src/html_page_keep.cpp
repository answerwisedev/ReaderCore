#include "html_page_keep.h"

#include <algorithm>
#include <stdexcept>

namespace bookcore::html::typeset {
namespace {
bool transparent(const Block& b) {
    if (b.figure) return b.figure->side != FloatSide::None;
    if (b.positioned) return true;  // out of flow
    return !b.table && b.child_blocks.empty() && std::none_of(b.pieces.begin(), b.pieces.end(),
        [](const Source& s) { return s.image || s.math || !s.base.empty(); });
}
} // namespace

ForcedBreak page_request(const std::vector<Block>& blocks, std::size_t block,
                         std::size_t first, TablePosition position) {
    if (block >= blocks.size() || first || position.part) return {};
    const auto& current = blocks[block];
    if (position.row) {
        if (!current.table || position.row >= current.table->rows.size())
            throw std::invalid_argument("Invalid table frontier");
        const auto& rows = current.table->rows;
        if (rows[position.row].force_before) return rows[position.row].force_before;
        return rows[position.row - 1].force_after;
    }
    if (current.table && current.table->rows.front().force_before)
        return *current.table->rows.front().force_before;
    if (current.force_before) return *current.force_before;
    if (!block) return {};
    const auto& previous = blocks[block - 1];
    if (previous.force_after) return *previous.force_after;
    return previous.table ? previous.table->rows.back().force_after : ForcedBreak{};
}

void KeepEdges::resolve(std::vector<Block>& blocks) {
    // A run of empty boxes occupies a single boundary. Resolve its
    // before/after requests in source order, including any later request
    // from the first real block. A terminal bookmark needs no extra page.
    trailing_ids.clear();
    ForcedBreak force;
    bool pending = false, avoid = false, column = false;
    Margin gap;
    std::size_t count = 0;
    for (auto& b : blocks) {
        if (b.footnote_id.empty() && b.pieces.empty() && b.child_blocks.empty() && !b.figure && !b.table &&
            !b.positioned && b.anchor_ids.empty() && b.closing_ids.empty() &&
            !b.empty_height && !b.pad_top && !b.pad_bottom && b.clear == FloatSide::None) {
            pending = true;
            for (auto& frame : b.enclosures)
                if (!frame.id.empty()) trailing_ids.push_back(std::move(frame.id));
            for (auto& id : b.opening_ids) trailing_ids.push_back(std::move(id));
            if (!b.id.empty()) trailing_ids.push_back(std::move(b.id));
            if (b.force_before) force = b.force_before;
            if (b.force_after) force = b.force_after;
            column |= b.column_before || b.column_after;
            avoid |= b.avoid_before || b.avoid_after;
            gap.join(b.before);
            gap.join(b.after);
            continue;
        }
        if (pending) {
            // A lifted display formula can already own the id of its
            // paragraph. Keep those ids here, after the empty predecessors.
            for (auto& id : b.opening_ids) trailing_ids.push_back(std::move(id));
            b.opening_ids.clear();
            b.opening_ids.swap(trailing_ids);
            if (!b.force_before) b.force_before = force;
            if (!b.force_before && column) b.column_before = true;
            if (!b.force_before && !b.column_before && avoid) b.avoid_before = true;
            b.before.join(gap);
            force.reset();
            pending = avoid = column = false;
            gap = {};
        }
        if (&b != &blocks[count]) blocks[count] = std::move(b);
        ++count;
    }
    blocks.resize(count);
    links_.clear();
    if (blocks.size() < 2) return;
    links_.resize(blocks.size() - 1);
    const auto forced = [&](std::size_t n) {
        const auto& a = blocks[n];
        const auto& b = blocks[n + 1];
        return a.force_after || b.force_before || a.column_after || b.column_before ||
               (a.table && (a.table->rows.back().force_after || a.table->rows.back().column_after)) ||
               (b.table && (b.table->rows.front().force_before || b.table->rows.front().column_before));
    };
    bool follow = false;
    for (std::size_t i = 0; i < links_.size(); ++i) {
        const auto& b = blocks[i];
        follow = !forced(i) && (b.avoid_after || (follow && transparent(b)));
        links_[i] = follow;
    }
    bool precede = false;
    for (auto i = links_.size(); i-- > 0;) {
        const auto& b = blocks[i + 1];
        precede = !forced(i) && (b.avoid_before || (precede && transparent(b)));
        if (precede) links_[i] = true;
    }
}

} // namespace bookcore::html::typeset
