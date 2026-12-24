#pragma once

#include "book/core/html_document.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <span>
#include <vector>

namespace litehtml { class element; }

namespace bookcore::html::typeset {

// One decorating box (CSS Text Decoration): its lines keep its own colour,
// thickness and position under all the text of its descendants.
struct Decoration {
    std::uintptr_t origin = 0;
    std::uint8_t lines = 0;  // litehtml::text_decoration_line
    std::uint8_t style = 0;  // litehtml::text_decoration_style
    bool from_font = false, position_from_font = false, under = false;
    bool right = false;  // of vertical text: the underline's side
    std::uint32_t color = 0, font = 0;
    float thickness = 1, offset = 0;
    float size = 0, ascent = 0, descent = 0, x_height = 0;
    float shift = 0;  // of its baseline above the line's
    bool operator==(const Decoration&) const = default;
};
struct TextDecorations {
    std::vector<Decoration> boxes;  // outermost first
    int skip_ink = 0;               // litehtml::text_decoration_skip_ink
    std::string language;
    bool operator==(const TextDecorations&) const = default;
};
using TextDecorationsRef = std::shared_ptr<const TextDecorations>;

struct Emphasis {
    std::string mark;
    std::uint32_t font = 0, color = 0;
    bool under = false;
    bool operator==(const Emphasis&) const = default;
};
using EmphasisRef = std::shared_ptr<const Emphasis>;

// The decorations and marks in force on an element's text. The parent's
// object is returned when nothing differs, so that text still merges.
TextDecorationsRef read_decorations(const litehtml::element& element, const TextDecorationsRef& parent,
                                    float shift);
EmphasisRef read_emphasis(const litehtml::element& element, const EmphasisRef& parent);

// Whether lines stop short of the glyphs of `text`.
bool avoids_ink(const TextDecorations& style, const std::string& text);

// A stretch of one line under one decorating box.
struct DecorationShadow {
    float x = 0, y = 0, blur = 0;
    std::uint32_t color = 0;
    bool operator==(const DecorationShadow&) const = default;
};
struct DecorationRun {
    const Decoration* box = nullptr;
    float begin = 0, end = 0;  // along the line
    float line = 0;            // baseline of the line; the text's top edge when vertical
    float size = 0;            // of the text, across a vertical line
    float ascent = 0, descent = 0;
    std::vector<DecorationShadow> shadows;  // front to back
    struct Text { std::string text; std::uint32_t font; float x, begin, end, baseline; bool rtl; const TextDecorations* style; };
    std::vector<Text> texts;
    struct Strike { float begin, end, size; };  // the stretches of a line-through
    std::vector<Strike> strikes;
};

// Physical position of a point given along and across the line.
using PlacePoint = std::function<std::pair<float, float>(float along, float across)>;
void paint_decoration(const DecorationRun& run, bool vertical, const PlacePoint& place, Platform& platform,
                      std::vector<Command>& out, std::vector<std::string>& warnings);

// CSS painting order of one line's text: shadows from the back, underlines,
// overlines, text, emphasis marks, line-throughs. Other paint is a barrier.
void order_text_paint(std::vector<Command>& commands, std::size_t begin, std::span<MathExpression> formulas = {});

} // namespace bookcore::html::typeset
