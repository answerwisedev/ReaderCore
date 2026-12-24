#include "book/core/html_math.h"

#include <algorithm>
#include <array>
#include <stdexcept>
#include <tuple>

namespace bookcore::html {

std::string_view math_role_name(MathRole role) {
    static constexpr std::array names{
        "math", "mrow", "mi", "mn", "mo", "mtext", "msup", "msub", "msubsup",
        "mfrac", "msqrt", "mroot", "mtable", "mtr", "mtd",
        "munder", "mover", "munderover", "mmultiscripts", "mfenced", "menclose"
    };
    return names.at(static_cast<unsigned>(role));
}

std::string_view math_operand_name(MathOperand operand) {
    static constexpr std::array names{
        "expression", "item", "base", "subscript", "superscript", "numerator", "denominator",
        "radicand", "degree", "matrix-row", "matrix-cell", "underscript", "overscript"
    };
    return names.at(static_cast<unsigned>(operand));
}

namespace {

MathOperand branch(MathRole role, unsigned child) {
    using O = MathOperand;
    switch (role) {
    case MathRole::Superscript: return child == 1 ? O::Base : O::Superscript;
    case MathRole::Subscript: return child == 1 ? O::Base : O::Subscript;
    case MathRole::SubSup: return child == 1 ? O::Base : child == 2 ? O::Subscript : O::Superscript;
    case MathRole::Fraction: return child == 1 ? O::Numerator : O::Denominator;
    case MathRole::SquareRoot: return O::Radicand;
    case MathRole::Root: return child == 1 ? O::Radicand : O::Degree;
    case MathRole::Matrix: return O::MatrixRow;
    case MathRole::MatrixRow: return O::MatrixCell;
    case MathRole::Under: return child == 1 ? O::Base : O::Underscript;
    case MathRole::Over: return child == 1 ? O::Base : O::Overscript;
    case MathRole::UnderOver: return child == 1 ? O::Base : child == 2 ? O::Underscript : O::Overscript;
    case MathRole::Multiscripts: return child == 1 ? O::Base : O::Item;
    default: return O::Item;
    }
}

bool before(TextAnchor a, TextAnchor b) {
    return std::tie(a.node, a.offset) < std::tie(b.node, b.offset);
}

} // namespace

MathNavigator::MathNavigator(const Scene& scene, std::size_t expression_index) {
    const auto& nodes = scene.math.at(expression_index).nodes;
    if (nodes.empty()) throw std::invalid_argument("Empty formula");
    visits_.reserve(nodes.size());
    struct Children { std::uint32_t last = 0, count = 0; };
    std::vector<Children> children(nodes.size());
    for (const auto& n : nodes) {
        const auto me = static_cast<std::uint32_t>(visits_.size() + 1);
        const bool blank = n.role == MathRole::MatrixCell || n.role == MathRole::MatrixRow;
        if (n.parent >= me || (!n.parent && me > 1) || n.command_begin > n.command_end ||
            (n.command_begin == n.command_end && !blank) ||
            n.command_end > scene.commands.size()) throw std::invalid_argument("Invalid formula address");
        auto& v = visits_.emplace_back(MathVisit{n.role, MathOperand::Expression, {}, n.bounds, n.parent});
        if (n.parent) {
            auto& siblings = children[n.parent - 1];
            auto& parent = visits_[n.parent - 1];
            v.operand = branch(parent.role, ++siblings.count);
            if (v.operand == MathOperand::MatrixRow) v.row = siblings.count;
            if (v.operand == MathOperand::MatrixCell) {
                v.row = parent.row;
                v.column = siblings.count;
            }
            v.previous_sibling = siblings.last;
            if (siblings.last) visits_[siblings.last - 1].next_sibling = me;
            else parent.first_child = me;
            siblings.last = me;
        }
        if (n.role == MathRole::Identifier || n.role == MathRole::Number ||
            n.role == MathRole::Operator || n.role == MathRole::Text) {
            const auto& first = scene.commands[n.command_begin];
            const auto& last = scene.commands[n.command_end - 1];
            v.source = {{first.text_node, first.source_begin}, {last.text_node, last.source_end}};
            if (!v.source.start.node || !before(v.source.start, v.source.end) ||
                (!tokens_.empty() && before(v.source.start, visits_[tokens_.back() - 1].source.end)))
                throw std::invalid_argument("Invalid formula token order");
            tokens_.push_back(me);
        }
    }
    // A single bottom-up pass excludes generated ink from every ancestor.
    for (auto i = visits_.size(); i-- > 0;) {
        auto& v = visits_[i];
        for (auto c = v.first_child; c; c = visits_[c - 1].next_sibling) {
            const auto& part = visits_[c - 1].source;
            if (!part.start.node) continue;
            if (!v.source.start.node) v.source.start = part.start;
            v.source.end = part.end;
        }
        // Empty cells and fences, and what holds nothing else, have no text.
        if (!v.source.start.node && (!i || (!v.first_child && v.role != MathRole::MatrixCell &&
                                           v.role != MathRole::MatrixRow && v.role != MathRole::Fenced)))
            throw std::invalid_argument("Missing formula text");
    }
}

std::optional<std::uint32_t> MathNavigator::locate(TextAnchor position) const {
    const auto it = std::upper_bound(tokens_.begin(), tokens_.end(), position,
        [&](TextAnchor p, auto index) { return before(p, visits_[index - 1].source.end); });
    if (it == tokens_.end() || before(position, visits_[*it - 1].source.start)) return std::nullopt;
    return *it;
}

std::optional<std::uint32_t> MathNavigator::hit_test(float x, float y) const {
    for (auto i = visits_.size(); i-- > 0;) {
        const auto& b = visits_[i].bounds;
        if (x >= b.x && x < b.x + b.width && y >= b.y && y < b.y + b.height)
            return static_cast<std::uint32_t>(i + 1);
    }
    return std::nullopt;
}

} // namespace bookcore::html
