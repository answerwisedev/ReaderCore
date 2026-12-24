#pragma once

#include "book/core/html_interaction.h"

namespace bookcore::html {

// A role identifies an element. The operand describes how it participates
// in its parent. A host can localize these labels, enter a subtree or
// announce author-supplied alt_text without inferring order from glyphs.
enum class MathOperand : std::uint8_t {
    Expression, Item, Base, Subscript, Superscript, Numerator, Denominator,
    Radicand, Degree, MatrixRow, MatrixCell, Underscript, Overscript
};

std::string_view math_role_name(MathRole role);
std::string_view math_operand_name(MathOperand operand);

struct MathVisit {
    MathRole role;
    MathOperand operand;
    TextRange source;
    Box bounds;
    // One-based indices within this expression. Zero denotes no such node.
    std::uint32_t parent = 0, first_child = 0, previous_sibling = 0, next_sibling = 0;
    // An empty matrix cell has an empty source.
    // One-based coordinates on matrix row and cell visits.
    std::uint32_t row = 0, column = 0;
};

// Snapshot of a single scene expression. Visits are in MathML preorder.
// The index retains no references to the scene. Persist only the underlying
// source anchors or text quotes across a reader reflow.
class MathNavigator {
public:
    MathNavigator(const Scene& scene, std::size_t expression_index);
    [[nodiscard]] std::span<const MathVisit> visits() const noexcept { return visits_; }
    // Deepest containing node, one-based. A tap on the rule selects the
    // fraction, not an unrelated operand on the same line.
    [[nodiscard]] std::optional<std::uint32_t> hit_test(float x, float y) const;
    // Token containing a decoded UTF-8 source position (end excluded).
    [[nodiscard]] std::optional<std::uint32_t> locate(TextAnchor position) const;
private:
    std::vector<MathVisit> visits_;
    std::vector<std::uint32_t> tokens_;
};

} // namespace bookcore::html
