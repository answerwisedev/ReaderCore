#pragma once
// The boxes drawn around blocks: background, borders, rounded corners,
// shadows, opacity and clipping. Every block of a box adds its own stretch
// while a column is composed. When the column is complete each box is painted
// once, over all its stretches, beneath the floats and text of the column.

#include "html_page_model.h"

#include <functional>
#include <string>
#include <vector>

namespace bookcore::html::typeset {

// Along-the-line and across-the-line coordinates to the scene.
using BoxMap = std::function<Box(float, float, float, float)>;
using BoxNotes = std::function<void(const std::string&)>;

// One box, or the part of it on one page: a side that is not on this page
// (sides.top, sides.bottom) has no edge there. `page` is a page's extent.
void paint_box(const BoxDecoration& look, const BoxRules& rules, const BoxMap& map, Box area, SplitSides sides,
               float page, std::vector<Command>& out, const BoxNotes& note, bool outlined = true);

// Beside the border box, outside its layout and over its content.
void paint_outline(const BoxDecoration& look, const BoxMap& map, Box area, SplitSides sides,
                   std::vector<Command>& out);
// The clip of its padding box; closed by a Restore.
Command box_window(const BoxDecoration& look, const BoxRules& rules, const BoxMap& map, Box area, SplitSides sides);
void close_clip(std::vector<Command>& out);
Command open_opacity(float opacity);
// Close an opacity group with the bounds of its ink.
void close_opacity(std::vector<Command>& out, std::size_t begin);
// Give the groups opened and closed since `begin` without a box theirs.
void bound_opacity(std::vector<Command>& out, std::size_t begin);

struct BoxFragment {
    std::uint64_t box = 0, parent = 0;  // identity; 0 is no parent
    int level = 0;                      // index in the block's enclosures; own_level for its own box
    const BoxDecoration* look = nullptr;
    BoxRules rules;
    float x = 0, width = 0, top = 0, bottom = 0;
    bool opens = false, closes = false;
    std::size_t begin = 0, end = 0;  // the block's commands
    float dx = 0, dy = 0;            // relative position
    const std::string* id = nullptr;
};

// Merge the column's fragments and rebuild its commands from `begin` on.
// `named` receives the border box of each box with an id that opens here.
using BoxNames = std::function<void(const std::string&, Box)>;
void paint_box_fragments(std::vector<BoxFragment>& fragments, Scene& scene, std::size_t begin, const BoxMap& map,
                         float page, const BoxNotes& note, const BoxNames& named);

} // namespace bookcore::html::typeset
