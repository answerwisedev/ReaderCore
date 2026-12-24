#pragma once

#include "html_page_deferred.h"
#include "html_page_notes.h"
#include "html_page_table.h"

#include <optional>

namespace bookcore::html::typeset {

// Resolve adjacent forced edges in document order, once per source break.
// Continuations inside a paragraph or row have no new side requirement.
ForcedBreak page_request(const std::vector<Block>& blocks, std::size_t block,
                         std::size_t first, TablePosition position);

// An avoid edge has two contributors. Transparent intervening boxes (e.g.
// a captioned float or an empty anchor) cannot stand in for the first
// line of the next in-flow block. Forced boundaries end both passes.
class KeepEdges {
    std::vector<bool> links_;
public:
    std::vector<std::string> trailing_ids;
    void resolve(std::vector<Block>& blocks);
    bool after(std::size_t n) const { return n < links_.size() && links_[n]; }
};

// One candidate for the *current* page, before link generation and note
// painting. All retained commands already have their final coordinates.
// Keep the occupied extent including any floats that survive this cut.
// No need to clone the scene, the float profile or an entire paragraph.
struct PageCut {
    std::size_t block = 0, first = 0, shaped = 0;
    std::size_t commands = 0, anchors = 0, links = 0, link_bytes = 0, media = 0, media_sources = 0;
    float bottom = 0;
    DeferredFloats waiting;
    NotePage notes;
    std::vector<float> measures;
    DeferredFloats::Frozen frozen;
    // A cut through prose shortens only the anchors opened by that
    // paragraph. Text links are found later, from surviving ink.
    std::size_t start_anchor = 0, end_anchor = 0;
    Box fragment{};
    // So do the stretches of the boxes around it, from own_fragments on.
    std::size_t fragments = 0, own_fragments = 0;
    float fragment_bottom = 0;
};

struct KeepRun {
    bool pending = false, last_heading = false;
    std::optional<PageCut> cut;
    std::optional<std::size_t> first_float;
    void finish(bool linked) {
        pending = linked;
        if (!linked) {
            last_heading = false;
            cut.reset();
            first_float.reset();
        }
    }
};

} // namespace bookcore::html::typeset
