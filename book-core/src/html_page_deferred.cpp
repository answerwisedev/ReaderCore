#include "html_page_deferred.h"

#include <algorithm>
#include <functional>
#include <stdexcept>
#include <unordered_set>

namespace bookcore::html::typeset {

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
    if (frozen && !frozen->empty()) {
        const auto& end = frozen->first_line;
        out.word(end.piece);
        out.word(end.span);
        out.word(end.offset);
        out.word(end.mark);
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
    auto frozen = std::make_shared<FrozenLines>();
    frozen->reserve(lines);
    for (std::size_t i = 0; i < lines; ++i) {
        const auto next = in.word(), packed = in.word();
        frozen->push_back({next, packed & 0x7fffffffu, bool(packed >> 31)});
    }
    frozen->first_line.piece = in.word();
    frozen->first_line.span = in.word();
    frozen->first_line.offset = in.word();
    const auto mark = in.word();
    if (mark > 1) throw std::invalid_argument("Invalid end of the first line");
    frozen->first_line.mark = mark;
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
    // Table text is validated independently with row/cell offsets. Images in
    // cells (M2a) may be painted once per row fragment and again in repeated
    // headers, so a started table only bounds which images may appear.
    std::unordered_set<std::string> table_images;
    for (std::size_t n = 0; n <= block && n < blocks.size(); ++n) {
        if (!blocks[n].table) continue;
        for (const auto& row : blocks[n].table->rows)
            for (const auto& cell : row.cells)
                for_each_cell_block(cell.content, [&](const Block& part) {
                    for (const auto& piece : part.pieces)
                        if (piece.image) table_images.insert(piece.image->path);
                        else if (piece.inline_block && piece.inline_block->image)
                            table_images.insert(piece.inline_block->image->path);
                });
    }
    // List marker images and images inside atomic inline-blocks (M3 A) are
    // painted with their line but are not body pieces: they only bound
    // which images may appear, like table images.
    const std::function<void(const Block&)> boxed = [&](const Block& part) {
        for (const auto& piece : part.pieces) {
            if (!piece.inline_block) continue;
            if (piece.inline_block->image) table_images.insert(piece.inline_block->image->path);
            const auto& content = piece.inline_block->content;
            for (const auto& p : content.pieces) if (p.image) table_images.insert(p.image->path);
            for (const auto& child : content.child_blocks) {
                for (const auto& p : child.pieces) if (p.image) table_images.insert(p.image->path);
                boxed(child);
            }
            boxed(content);
        }
    };
    for (std::size_t n = 0; n <= block && n < blocks.size(); ++n) {
        for (const auto& paragraph : blocks[n].paragraphs()) {
            if (paragraph.marker && paragraph.marker->image) table_images.insert(paragraph.marker->image->path);
            boxed(paragraph);
        }
    }
    std::unordered_map<std::string, std::vector<const detail::InlineImage*>> expected;
    const auto expect = [&](const detail::InlineImage& image) {
        if (image.hidden) return;
        ++images[image.path];
        expected[image.path].push_back(&image);
    };
    for (std::size_t n = 0; n < blocks.size(); ++n) {
        if (n % 128 == 0) platform.check_cancelled();
        const auto& b = blocks[n];
        if (b.table) continue;
        const bool complete = n < block && !deferred.contains(n);
        if (complete && b.figure && !b.figure->text_only)
            for (const auto& img : b.figure->images) expect(img);
        if (complete && !b.child_blocks.empty()) {
            for (const auto& child : b.child_blocks)
                if (child.figure && !child.figure->text_only)
                    for (const auto& img : child.figure->images) expect(img);
        }
        for (const auto& paragraph : b.paragraphs()) for (const auto& piece : paragraph.pieces) {
            if (complete && piece.image) expect(*piece.image);
            const auto validate = [&](const Span& span) {
                if (span.style.hidden || span.generated) return;
                const auto source = std::string_view(nodes.at(span.node)->text)
                    .substr(span.begin, span.end - span.begin);
                const auto last = source.find_last_not_of(" \n\r\t\f");
                if (last == std::string_view::npos) return;
                const auto actual = consumed.contains(span.node) ? consumed.at(span.node) : 0;
                if (complete) {
                    // One node can be several spans, such as a first letter.
                    if (actual < span.begin + last + 1)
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
    // Background and border image layers (M3 A) are drawn between a
    // nodeless Clip and its Restore. So are the images, never expected
    // here, of an atomic box that clips its overflow (M3 D).
    std::size_t clipped = 0;
    for (const auto& c : prefix.commands) {
        if ((c.kind == CommandKind::Clip || c.kind == CommandKind::ClipPath) && !c.text_node) ++clipped;
        if (c.kind == CommandKind::Restore && !c.text_node && clipped) --clipped;
        if (clipped || (c.kind != CommandKind::Image && c.kind != CommandKind::Svg)) continue;
        auto found = images.find(c.text);
        if (found == images.end()) {
            if (table_images.contains(c.text)) continue;
            throw std::invalid_argument("Unexpected image in float checkpoint");
        }
        if (!--found->second) images.erase(found);
    }
    // Only now open the resources of those not painted: some have no size.
    for (const auto& [path, count] : images) {
        const auto& list = expected.at(std::string(path));
        const auto blank = std::ranges::count_if(list, [&](const auto* image) { return !image->paints(platform); });
        if (static_cast<std::size_t>(blank) < count) throw std::invalid_argument("Missing image in float checkpoint");
    }
}

} // namespace bookcore::html::typeset
