#include "html_flow_deferred.h"

#include <algorithm>
#include <stdexcept>

namespace bookcore::html::flow {

void DeferredFloats::pop() {
    queue_.erase(queue_.begin());
}

bool DeferredFloats::clears(FloatSide side) const {
    if (side == FloatSide::None) return false;
    return side == FloatSide::Both || std::any_of(queue_.begin(), queue_.end(),
        [side](const Item& item) { return item.side == side; });
}

bool DeferredFloats::permits(const Block& b) const {
    if (empty()) return true;
    if (b.table || b.force_before || b.force_after || b.column_before || b.column_after || clears(b.clear)) return false;
    if (!b.figure) return true;
    return b.figure->side != FloatSide::None && !clears(b.figure->parent_clear);
}

bool DeferredFloats::enqueue(const Block& b, std::size_t index) {
    if (queue_.size() == capacity || !b.figure || b.figure->side == FloatSide::None ||
        b.force_before || b.force_after || b.column_before || b.column_after || !permits(b)) return false;
    queue_.push_back({index, b.figure->side});
    return true;
}

bool DeferredFloats::contains(std::size_t index) const {
    return std::any_of(queue_.begin(), queue_.end(),
                       [index](const Item& item) { return index == item.block; });
}

void DeferredFloats::save(detail::CheckpointWriter& out, const Frozen& frozen) const {
    out.word(queue_.size());
    for (const auto& item : queue_) out.word(item.block);
    out.word(frozen ? frozen->size() : 0);
    if (frozen) for (const auto& line : *frozen) {
        out.word(line.next);
        out.word(line.byte | (line.mark ? 0x80000000u : 0u));
    }
}

DeferredFloats::Frozen DeferredFloats::read(detail::CheckpointReader& in,
    const std::vector<Block>& blocks, std::size_t block, std::size_t first, bool in_table) {
    const auto count = in.word();
    if (block > blocks.size() || count > capacity || (count && in_table))
        throw std::invalid_argument("Invalid deferred float count");
    for (std::size_t i = 0; i < count; ++i) {
        const auto index = in.word();
        if (index >= block || (i && index <= queue_.back().block))
            throw std::invalid_argument("Invalid deferred float order");
        // No float can overtake a waiting one. Check everything that
        // passed it, including the paragraph interrupted at this boundary.
        if (i) for (auto n = queue_.back().block + 1; n < index; ++n)
            if (blocks[n].figure || !permits(blocks[n]))
                throw std::invalid_argument("Invalid float intervening block");
        if (!enqueue(blocks[index], index))
            throw std::invalid_argument("Invalid deferred figure");
    }
    if (count) {
        if (first && block == blocks.size()) throw std::invalid_argument("Invalid float continuation");
        for (auto n = queue_.back().block + 1; n < block + (first ? 1 : 0); ++n)
            if (blocks[n].figure || !permits(blocks[n]))
                throw std::invalid_argument("Invalid float clearance");
    }

    const auto lines = in.word();
    if (!lines) return {};
    if (lines > frozen_limit || lines > first || block >= blocks.size() || in_table)
        throw std::invalid_argument("Invalid frozen line count");
    auto frozen = std::make_shared<Ends>();
    frozen->reserve(lines);
    for (std::size_t i = 0; i < lines; ++i) {
        const auto next = in.word(), packed = in.word();
        frozen->push_back({next, packed & 0x7fffffffu, bool(packed >> 31)});
    }
    return frozen;
}

void BodyCoverage::add(const Command& command) {
    if (command.kind == CommandKind::Image || command.kind == CommandKind::Svg) ++images[command.text];
    if (command.text_node) interrupted[command.text_node] = command.source_end;
}

void BodyCoverage::verify(const std::vector<Block>& blocks, std::size_t block,
                          const DeferredFloats& deferred, const Scene& prefix,
                          const std::unordered_map<std::uint32_t, const TextNode*>& nodes,
                          const Offsets& consumed, Platform& platform) {
    for (std::size_t n = 0; n < blocks.size(); ++n) {
        if (n % 128 == 0) platform.check_cancelled();
        const auto& b = blocks[n];
        if (b.table) continue; // Validated independently with row/cell offsets.
        const bool complete = n < block && !deferred.contains(n);
        if (complete && b.figure && !b.figure->text_only)
            for (const auto& img : b.figure->images) ++images[img.path];
        if (complete && !b.child_blocks.empty()) {
            for (const auto& child : b.child_blocks)
                if (child.figure && !child.figure->text_only)
                    for (const auto& img : child.figure->images) ++images[img.path];
        }
        for (const auto& paragraph : b.paragraphs()) for (const auto& piece : paragraph.pieces) {
            if (complete && piece.image) ++images[piece.image->path];
            const auto validate = [&](const Span& span) {
                if (span.style.hidden) return;
                const auto source = std::string_view(nodes.at(span.node)->text)
                    .substr(span.begin, span.end - span.begin);
                const auto last = source.find_last_not_of(" \n\r\t\f");
                if (last == std::string_view::npos) return;
                const auto actual = consumed.contains(span.node) ? consumed.at(span.node) : 0;
                if (complete) {
                    if (actual < span.begin + last + 1 || actual > span.end)
                        throw std::invalid_argument("Incomplete body text in float checkpoint");
                } else {
                    const auto expected = n == block && interrupted.contains(span.node) ?
                        interrupted.at(span.node) : 0;
                    if (actual != expected)
                        throw std::invalid_argument("Inconsistent text continuation at a float");
                }
            };
            for (const auto& span : piece.base) validate(span);
            if (piece.math) piece.math->each_span(validate);
            for (const auto& span : piece.annotation) validate(span);
        }
    }
    for (const auto& c : prefix.commands) if (c.kind == CommandKind::Image || c.kind == CommandKind::Svg) {
        auto found = images.find(c.text);
        if (found == images.end()) throw std::invalid_argument("Unexpected image in float checkpoint");
        if (!--found->second) images.erase(found);
    }
    if (!images.empty()) throw std::invalid_argument("Missing image in float checkpoint");
}

} // namespace bookcore::html::flow
