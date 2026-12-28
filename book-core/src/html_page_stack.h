#pragma once
// The blocks of a local container (a table cell, an atomic box, a float),
// one above the other. Where they stand follows from one set of rules for
// all of them: adjoining margins, empty blocks, declared heights, captions.
// A float then parts its stack into pages, a cell hands it on line by line.

#include "html_page_boxes.h"
#include "html_page_model.h"

#include <functional>
#include <memory>
#include <vector>

namespace bookcore::html::typeset {

// Where the next block of a stack goes.
class StackCursor {
    Margin gap_;
    float bottom_ = 0;
    bool started_ = false;
public:
    [[nodiscard]] float bottom() const { return bottom_; }
    // From the block before it to one with this margin. A negative margin
    // pulls it up, as far as there is anything to stand over.
    [[nodiscard]] float gap(const Margin& before) const {
        return std::max(float(joined(gap_, before)), started_ ? -bottom_ : 0.f);
    }
    void place(float extent, const Margin& after) {
        bottom_ += extent;
        gap_ = after;
        started_ = true;
    }
    // The margins of an empty block adjoin through it.
    void pass(const Margin& before, const Margin& after) {
        gap_.join(before);
        gap_.join(after);
    }
    // The container keeps the last margin inside.
    [[nodiscard]] float trailing() const { return started_ ? std::max(float(gap_), -bottom_) : 0.f; }
};

struct ChildLayout {
    std::vector<LocalLine> lines;
    float widest = 0;
};

struct StackedChild {
    // Added to reach a declared height, by the box at this level (an index in
    // the block's enclosures, or own_level) and all the boxes around it.
    struct Growth { int level; float size; };

    const Block* block = nullptr;
    std::shared_ptr<const Block> fitted;  // block, if its insets were fitted to the track
    bool opening = true, closing = true;
    float gap = 0;         // to the child before it, negative over it
    float top = 0;         // of its box, in the stack
    float box_height = 0;  // without growth
    float lead = 0, trail = 0;  // from a figure to the edges of the boxes around it
    std::vector<Growth> grown;
    std::vector<LocalLine> lines;  // stand at the content's start on the line
    std::vector<Box> images;
    float fig_x = 0, fig_w = 0, fig_h = 0;
    float caption_y = 0, caption_w = 0, caption_h = 0;
    float picture_y = 0;

    // The growth of the box at this level.
    [[nodiscard]] float growth(int level) const {
        float size = 0;
        for (const auto& g : grown) if (g.level <= level) size += g.size;
        return size;
    }
    [[nodiscard]] float growth() const { return growth(std::numeric_limits<int>::max()); }
};

// Pictures keep their natural sizes here and are not part of any height:
// the float they are in scales them to the room that is left.
struct BlockStack {
    float width = 0, height = 0;
    float trailing = 0;  // of that height, the last margin; negative if it pulls the end up
    float widest = 0;       // what the content asks for on the line
    bool one_line = true;   // no text is broken into lines
    std::vector<StackedChild> children;
};

// What the stack asks of the composer.
struct StackHost {
    Platform& platform;
    // The lines of text or of a table, for a track of this width at x.
    std::function<ChildLayout(const Block&, float width, float x)> layout;
    // Give a caption the edges of its table, `table` being the child that holds it.
    std::function<void(Block& caption, const Block* table, float width)> fit_caption;
    BoxNotes note;
};

// The margins of a child and what stands between a figure and the outer
// edges of the boxes around it. Padding keeps the figure's margin inside.
struct ChildEdges {
    Margin before, after;
    float lead = 0, trail = 0;
};
ChildEdges child_edges(const Block& b);

// planned is the track the insets of the blocks were read for, unless they
// say so themselves.
BlockStack stack_children(const Block& container, float width, float planned, float max_height, const StackHost& host);

// A stack without figures as lines, each a place to break, with the
// decoration of the boxes around them.
std::vector<LocalLine> stack_lines(BlockStack stack, const Axes& axes, const BoxNotes& note);

// Move a local line's content by v in the block direction.
void advance_line(LocalLine& line, const Axes& axes, float v);

} // namespace bookcore::html::typeset
