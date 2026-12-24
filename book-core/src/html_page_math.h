#pragma once

#include "html_page_model.h"

namespace bookcore::html::typeset {

// A complete expression is an indivisible inline object. All coordinates in
// this immutable, reusable result are relative to the top left of its box.
struct MathLayout {
    MathExpression expression;
    std::vector<Command> commands;
    float advance = 0, ascent = 0, descent = 0;
};

struct MathContext {
    float width, height, minimum_above, minimum_below;
    std::function<const FontCascade&(const Style&)> fonts;
    std::function<const FontDefinition&(std::uint32_t)> definition;
    std::function<std::string_view(const Span&)> content;
    std::function<void()> account;
};

MathLayout layout_math(const MathNode& source, const MathContext& context);
void translate_math_ink(Command& command, float dx, float dy);

} // namespace bookcore::html::typeset
