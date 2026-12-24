#pragma once

#include "html_checkpoint.h"
#include "html_page_model.h"
#include "html_paragraph.h"

namespace bookcore::html::typeset {

// Where the text styled as the first line of its paragraph ends.
struct FirstLineEnd {
    static constexpr std::uint32_t none = ~0u;
    std::uint32_t piece = none, span = 0, offset = 0;
    bool mark = false;  // a hyphen follows
};

// Floating boxes keep source order relative to each other. Text may pass a
// waiting box, but a matching clearance or an intervening formatting context
// must wait. Only source block numbers survive between sheets.
class DeferredFloats {
public:
    static constexpr std::size_t capacity = 64;
    static constexpr std::size_t frozen_limit = 256 * 1024;
    using Ends = std::vector<detail::LineEnd>;
    struct FrozenLines : Ends {
        FirstLineEnd first_line;
    };
    using Frozen = std::shared_ptr<const FrozenLines>;

    bool empty() const { return queue_.empty(); }
    std::size_t front() const { return queue_.front().block; }
    void pop();
    bool permits(const Block& b) const;
    bool enqueue(const Block& b, std::size_t index);
    bool contains(std::size_t index) const;

    void save(detail::CheckpointWriter& out, const Frozen& frozen) const;
    Frozen read(detail::CheckpointReader& in, const std::vector<Block>& blocks,
                std::size_t block, std::size_t first, bool in_table);
private:
    struct Item { std::size_t block; FloatSide side; };
    std::vector<Item> queue_;
    bool clears(FloatSide side) const;
};

// A deferred figure can be the last painted source even if prose further
// along in the DOM is already on an earlier sheet. Validate source coverage
// by block and image occurrence instead of comparing the last command.
struct BodyCoverage {
    using Offsets = std::unordered_map<std::uint32_t, std::uint32_t>;
    Offsets interrupted;
    std::unordered_map<std::string_view, std::size_t> images;
    void add(const Command& command);
    void verify(const std::vector<Block>& blocks, std::size_t block,
                const DeferredFloats& deferred, const Scene& prefix,
                const std::unordered_map<std::uint32_t, const TextNode*>& nodes,
                const Offsets& consumed, Platform& platform);
};

} // namespace bookcore::html::typeset
