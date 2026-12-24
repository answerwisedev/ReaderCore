#include "html_page_math_dom.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <stdexcept>
#include <utility>

namespace bookcore::html::typeset::dom {
namespace {

std::optional<MathRole> known_role(std::string_view name) {
    if (name == "math") return MathRole::Formula;
    // What these add is paint or behavior, not an arrangement of their parts.
    if (name == "mrow" || name == "semantics" || name == "mstyle" || name == "mpadded" ||
        name == "merror" || name == "maction") return MathRole::Row;
    if (name == "mi") return MathRole::Identifier;
    if (name == "mn") return MathRole::Number;
    if (name == "mo") return MathRole::Operator;
    if (name == "mtext" || name == "ms") return MathRole::Text;
    if (name == "msup") return MathRole::Superscript;
    if (name == "msub") return MathRole::Subscript;
    if (name == "msubsup") return MathRole::SubSup;
    if (name == "mfrac") return MathRole::Fraction;
    if (name == "msqrt") return MathRole::SquareRoot;
    if (name == "mroot") return MathRole::Root;
    if (name == "mtable") return MathRole::Matrix;
    if (name == "mtr" || name == "mlabeledtr") return MathRole::MatrixRow;
    if (name == "mtd") return MathRole::MatrixCell;
    if (name == "munder") return MathRole::Under;
    if (name == "mover") return MathRole::Over;
    if (name == "munderover") return MathRole::UnderOver;
    if (name == "mmultiscripts") return MathRole::Multiscripts;
    if (name == "mfenced") return MathRole::Fenced;
    if (name == "menclose") return MathRole::Enclosed;
    return std::nullopt;
}

MathRole math_role(std::string_view name) {
    if (const auto role = known_role(name)) return *role;
    throw UnsupportedLayout("Unsupported MathML element: " + std::string(name));
}

bool token_role(MathRole role) {
    return role == MathRole::Identifier || role == MathRole::Number ||
           role == MathRole::Operator || role == MathRole::Text;
}

std::vector<std::string> words(std::string_view value) {
    std::vector<std::string> out;
    for (std::size_t i = 0; i < value.size() && out.size() < 64;) {
        const auto begin = value.find_first_not_of(" \t\n\r\f", i);
        if (begin == value.npos) break;
        const auto end = std::min(value.find_first_of(" \t\n\r\f", begin), value.size());
        out.push_back(litehtml::lowcase(std::string(value.substr(begin, end - begin))));
        i = end;
    }
    return out;
}

// A MathML length in pixels, or a multiple of the default for "2" and "150%".
std::optional<MathLength> math_length(const std::string& value, const Style& style) {
    static constexpr std::array names{"veryverythinmathspace", "verythinmathspace", "thinmathspace",
        "mediummathspace", "thickmathspace", "verythickmathspace", "veryverythickmathspace"};
    for (std::size_t i = 0; i < names.size(); ++i) {
        if (value == names[i]) return MathLength{style.size * float(i + 1) / 18};
        if (value == std::string("negative") + names[i]) return MathLength{-style.size * float(i + 1) / 18};
    }
    if (value.empty() || value.size() > 32) return std::nullopt;
    char* end = nullptr;
    const float n = std::strtof(value.c_str(), &end);
    if (end == value.c_str() || !std::isfinite(n) || std::abs(n) > 10000) return std::nullopt;
    const std::string_view unit = end;
    if (unit.empty()) return MathLength{n, true};
    if (unit == "%") return MathLength{n / 100, true};
    const auto scale = unit == "em" ? style.size : unit == "ex" ? style.size / 2 : unit == "px" ? 1.f :
        unit == "pt" ? 4.f / 3 : unit == "pc" ? 16.f : unit == "in" ? 96.f : unit == "cm" ? 96 / 2.54f :
        unit == "mm" ? 96 / 25.4f : 0.f;
    if (!scale) return std::nullopt;
    return MathLength{n * scale};
}

std::int8_t choice(const std::string& value) {
    return value == "true" ? 1 : value == "false" ? 0 : -1;
}

std::int8_t column_align(const std::string& value) {
    return value == "left" ? -1 : value == "right" ? 1 : 0;
}

MathLook::Variant variant(const std::string& value) {
    static constexpr std::array names{"", "normal", "bold", "italic", "bold-italic", "script", "bold-script",
        "fraktur", "double-struck", "bold-fraktur", "sans-serif", "bold-sans-serif", "sans-serif-italic",
        "sans-serif-bold-italic", "monospace"};
    const auto it = std::ranges::find(names, value);
    return it == names.end() ? MathLook::Variant::Automatic : MathLook::Variant(it - names.begin());
}

// Attributes that place the parts are read. Any other is a refinement the
// formula can do without, so it never turns the formula into plain text.
void math_attributes(const Element& element, MathNode& node) {
    const auto tag = std::dynamic_pointer_cast<litehtml::html_tag>(element);
    if (!tag) throw std::invalid_argument("Invalid MathML element");
    auto& look = node.look;
    const auto attribute = [&](const char* name) { return litehtml::lowcase(element->get_attr(name, "")); };
    if (node.role == MathRole::Formula) {
        node.alt_text = element->get_attr("alttext", "");
        if (node.alt_text.size() > 65536) throw UnsupportedLayout("MathML alttext exceeds 64 KiB");
    }
    if (const auto style = attribute("displaystyle"); !style.empty()) look.display = choice(style);
    if (const auto level = attribute("scriptlevel"); !level.empty() && level.size() < 4) {
        look.script_level = std::clamp(std::atoi(level.c_str()), -8, 8);
        look.script_level_relative = level.front() == '+' || level.front() == '-';
    }
    look.variant = variant(attribute("mathvariant"));
    if (node.role == MathRole::Operator) {
        look.stretchy = choice(attribute("stretchy"));
        look.large = choice(attribute("largeop"));
        look.movable = choice(attribute("movablelimits"));
        look.accent = choice(attribute("accent"));
        const auto space = [&](const char* name) -> std::optional<float> {
            const auto length = math_length(attribute(name), node.style);
            if (!length || length->relative) return std::nullopt;
            return std::clamp(length->value, -node.style.size, 4 * node.style.size);
        };
        look.before = space("lspace");
        look.after = space("rspace");
    }
    if (node.role == MathRole::Under || node.role == MathRole::Over || node.role == MathRole::UnderOver) {
        look.accent = choice(attribute("accent"));
        look.accent_under = choice(attribute("accentunder"));
    }
    if (node.role == MathRole::Fraction) {
        const auto value = attribute("linethickness");
        look.rule = value == "thin" ? MathLength{.5f, true} : value == "medium" ? MathLength{1, true} :
                    value == "thick" ? MathLength{2, true} : math_length(value, node.style);
        if (look.rule && look.rule->value < 0) look.rule.reset();
    }
    if (node.role == MathRole::Matrix) {
        const auto gaps = [&](const char* name) {
            std::vector<MathLength> out;
            for (const auto& word : words(element->get_attr(name, "")))
                if (const auto length = math_length(word, node.style); length && length->value >= 0)
                    out.push_back(*length);
            return out;
        };
        const auto lines = [&](const char* name) {
            std::vector<bool> out;
            for (const auto& word : words(element->get_attr(name, ""))) out.push_back(word != "none");
            return out;
        };
        look.column_gaps = gaps("columnspacing");
        look.row_gaps = gaps("rowspacing");
        look.column_lines = lines("columnlines");
        look.row_lines = lines("rowlines");
        if (const auto frame = attribute("frame"); frame == "solid" || frame == "dashed")
            look.lines = MathLook::Left | MathLook::Right | MathLook::Top | MathLook::Bottom;
    }
    if (node.role == MathRole::Enclosed) {
        auto notation = words(element->get_attr("notation", "longdiv"));
        for (const auto& n : notation)
            look.lines |= n == "box" || n == "roundedbox" || n == "circle" ?
                    MathLook::Left | MathLook::Right | MathLook::Top | MathLook::Bottom :
                n == "longdiv" ? MathLook::Left | MathLook::Top : n == "actuarial" ? MathLook::Right | MathLook::Top :
                n == "madruwb" ? MathLook::Right | MathLook::Bottom : n == "left" ? MathLook::Left :
                n == "right" ? MathLook::Right : n == "top" ? MathLook::Top : n == "bottom" ? MathLook::Bottom :
                n == "updiagonalstrike" ? MathLook::Rising : n == "downdiagonalstrike" ? MathLook::Falling :
                n == "horizontalstrike" ? MathLook::Across : n == "verticalstrike" ? MathLook::Down : 0u;
    }
    node.id = element->get_attr("id", "");
    if (node.id.size() > 65536) throw UnsupportedLayout("MathML id exceeds 64 KiB");
    const auto& css = element->css();
    node.display = node.role == MathRole::Formula && css.get_display() == litehtml::display_block;
    if (css.get_direction() == litehtml::direction_rtl || css.get_visibility() != litehtml::visibility_visible)
        throw UnsupportedLayout("Unsupported MathML direction or visibility");
}

struct MathReader {
    const MediaContext& media;
    const LinkInfo* link;
    WritingMode mode;
    std::size_t count = 0, bytes = 0;

    void token(const Element& element, MathNode& node) {
        constexpr auto spaces = " \t\n\r\f";
        std::size_t token_bytes = 0, visible = 0;
        std::uint32_t stop = 0;
        for (const auto& child : element->children()) {
            if (child->is_comment()) continue;
            const auto text = std::dynamic_pointer_cast<litehtml::el_text>(child);
            if (!text || !text->source_node())
                throw UnsupportedLayout("MathML tokens require plain text");
            const auto length = text->source_end() - text->source_begin();
            token_bytes += length;
            bytes += length;
            if (token_bytes > 16 * 1024 || bytes > 256 * 1024)
                throw UnsupportedLayout("MathML text budget exceeded");
            std::string value;
            text->get_text(value);
            if (value.size() != length) throw std::invalid_argument("Mismatched MathML source");
            const auto begin = node.spans.empty() ? value.find_first_not_of(spaces) : 0;
            if (begin == value.npos || value.empty()) {
                media.runs.fallback.insert(text->source_node());
                continue;
            }
            if (link) media.links.record(*text, *link);
            node.spans.push_back({text->source_node(), text->source_begin() + std::uint32_t(begin),
                                  text->source_end(), node.style});
            const auto last = value.find_last_not_of(spaces);
            if (last != value.npos) {
                visible = node.spans.size();
                stop = text->source_begin() + std::uint32_t(last + 1);
            }
        }
        if (!visible) throw std::invalid_argument("Empty MathML token");
        while (node.spans.size() > visible) {
            media.runs.fallback.insert(node.spans.back().node);
            node.spans.pop_back();
        }
        node.spans.back().end = stop;
    }

    // Elements without ink. They separate their neighbors or stand for an
    // operand that is absent, such as the base of an isotope number.
    bool blank(const Element& element, int depth, bool in_matrix = false) {
        if (depth >= 64) throw UnsupportedLayout("MathML nesting or node budget exceeded");
        const auto name = tag_name(element);
        if (element->css().get_display() == litehtml::display_none || name == "mspace" || name == "mphantom" ||
            name == "none" || name == "mprescripts" || name == "maligngroup" || name == "malignmark" ||
            name == "annotation" || name == "annotation-xml") return true;
        const auto role = known_role(name);
        // A row or cell without ink keeps its place, unless the matrix has none.
        const bool part = role == MathRole::MatrixRow || role == MathRole::MatrixCell;
        if (!role || *role == MathRole::SquareRoot || *role == MathRole::Enclosed || (part && !in_matrix) ||
            (*role == MathRole::Fenced && (*element->get_attr("open", "(") || *element->get_attr("close", ")"))))
            return false;
        for (const auto& child : element->children()) {
            if (child->is_comment()) continue;
            if (const auto text = std::dynamic_pointer_cast<litehtml::el_text>(child)) {
                std::string value;
                text->get_text(value);
                if (!whitespace(value)) return false;
            } else if (token_role(*role) ||
                       !blank(child, depth + 1, *role == MathRole::Matrix || *role == MathRole::MatrixRow)) return false;
        }
        return true;
    }

    float width(const Element& element, const Style& style) const {
        if (tag_name(element) != "mspace") return 0;
        const auto length = math_length(litehtml::lowcase(element->get_attr("width", "")), style);
        return length && !length->relative ? std::clamp(length->value, -4 * style.size, 16 * style.size) : 0;
    }

    void skip(const Element& element, int depth) { skip_reading_text(element, media.runs, depth); }

    // The element children, after checking that no text stands between them.
    std::vector<Element> parts(const Element& element) {
        std::vector<Element> out;
        for (const auto& child : element->children()) {
            if (child->is_comment()) continue;
            if (const auto text = std::dynamic_pointer_cast<litehtml::el_text>(child)) {
                std::string value;
                text->get_text(value);
                if (!whitespace(value)) throw std::invalid_argument("MathML text outside token");
                media.runs.fallback.insert(text->source_node());
                continue;
            }
            out.push_back(child);
        }
        return out;
    }

    MathNode read(const Element& element, const Style& parent, MathRole role, int depth = 0) {
        media.platform.check_cancelled();
        if (depth >= 64 || ++count > 4096 || ++media.runs.math_nodes > 131072)
            throw UnsupportedLayout("MathML nesting or node budget exceeded");
        check_supported(element, mode);
        MathNode node;
        node.role = role;
        node.style = style_of(element, parent);
        // Size 0 has no font to lay a formula out with. As plain content it takes no room.
        if (!(node.style.size > 0)) throw UnsupportedLayout("MathML of size 0");
        math_attributes(element, node);
        if (token_role(role)) {
            token(element, node);
            return node;
        }
        const auto name = tag_name(element);
        const auto wrong = [&] { throw std::invalid_argument("Wrong operand count in MathML " + name); };
        auto children = parts(element);
        const auto member = [&](const Element& child) {
            const auto tag = tag_name(child);
            const auto child_role = math_role(tag);
            if (child_role == MathRole::Formula ||
                (role == MathRole::Matrix) != (child_role == MathRole::MatrixRow) ||
                (role == MathRole::MatrixRow) != (child_role == MathRole::MatrixCell))
                throw std::invalid_argument("Invalid MathML child: " + tag + " in " + name);
            return read(child, node.style, child_role, depth + 1);
        };
        switch (role) {
        case MathRole::Superscript: case MathRole::Subscript: case MathRole::SubSup: case MathRole::Fraction:
        case MathRole::Root: case MathRole::Under: case MathRole::Over: case MathRole::UnderOver:
        case MathRole::Multiscripts:
            operands(node, children, member, depth, wrong);
            return node;
        case MathRole::Matrix:
            matrix(element, node, children, member);
            return node;
        default: break;
        }
        if (name == "semantics" && !children.empty()) {
            // Only the first visible presentation branch.
            const auto shown = std::ranges::find_if(children, [&](const auto& c) { return !blank(c, depth + 1); });
            for (auto it = children.begin(); it != children.end(); ++it) if (it != shown) skip(*it, depth + 1);
            children = shown == children.end() ? std::vector<Element>{} : std::vector<Element>{*shown};
        } else if (name == "maction" && !children.empty()) {
            const auto chosen = std::clamp(std::atoi(element->get_attr("selection", "1")), 1, int(children.size()));
            for (int i = 1; i <= int(children.size()); ++i) if (i != chosen) skip(children[i - 1], depth + 1);
            children = {children[chosen - 1]};
        }
        float space = 0;
        for (const auto& child : children) {
            if (blank(child, depth + 1)) {
                space += width(child, node.style);
                skip(child, depth + 1);
                continue;
            }
            auto& part = node.children.emplace_back(member(child));
            part.look.lead += std::exchange(space, 0);
        }
        if (node.children.empty()) {
            if (role != MathRole::MatrixCell && role != MathRole::MatrixRow && role != MathRole::Fenced) wrong();
        } else node.children.back().look.trail += space;
        if (role == MathRole::Fenced) {
            const auto mark = [&](const char* key, const char* initial) {
                std::string value = element->get_attr(key, initial);
                std::erase_if(value, [](unsigned char c) { return c <= ' '; });
                if (value.size() > 16) throw UnsupportedLayout("Oversized MathML fence");
                return value;
            };
            node.look.open = mark("open", "(");
            node.look.close = mark("close", ")");
            const std::string separators = element->get_attr("separators", ",");
            for (std::size_t i = 0; i < separators.size() && node.look.separators.size() < node.children.size();) {
                std::size_t n = 1;
                while (i + n < separators.size() && (static_cast<unsigned char>(separators[i + n]) & 0xc0) == 0x80) ++n;
                if (static_cast<unsigned char>(separators[i]) > ' ' && n <= 4)
                    node.look.separators.push_back(separators.substr(i, n));
                i += n;
            }
        }
        return node;
    }

    // Elements whose children are told apart by position. An absent operand
    // leaves the rest in place and never invents a node without text.
    void operands(MathNode& node, const std::vector<Element>& children, const auto& member, int depth,
                  const auto& wrong) {
        std::vector<bool> present;
        std::size_t shown = 0;
        for (const auto& child : children) {
            present.push_back(!blank(child, depth + 1));
            shown += present.back();
        }
        const auto role = node.role;
        const bool ternary = role == MathRole::SubSup || role == MathRole::UnderOver;
        if (!shown || (role == MathRole::Multiscripts ? children.empty() : children.size() != (ternary ? 3u : 2u))) wrong();
        for (std::size_t i = 0; i < children.size(); ++i) {
            if (present[i]) node.children.push_back(member(children[i]));
            else skip(children[i], depth + 1);
        }
        if (shown == children.size() && role != MathRole::Multiscripts) return;
        auto& look = node.look;
        look.has_base = present[0];
        if (role == MathRole::Fraction || role == MathRole::Root) {
            node.role = role == MathRole::Root && look.has_base ? MathRole::SquareRoot : MathRole::Row;
            return;
        }
        if (role == MathRole::Under || role == MathRole::Over || role == MathRole::UnderOver) {
            node.role = !look.has_base || shown == 1 ? MathRole::Row :
                        present[1] ? MathRole::Under : MathRole::Over;
            return;
        }
        std::uint16_t column = 0;
        bool above = role == MathRole::Superscript, before = false;
        for (std::size_t i = 1; i < children.size(); ++i) {
            if (role == MathRole::Multiscripts && tag_name(children[i]) == "mprescripts") {
                if (before) wrong();
                before = true;
                above = false;
                column = 0;
                continue;
            }
            if (present[i]) look.scripts.push_back({column, above, before});
            if (above) ++column;
            above = !above;
        }
        node.role = look.has_base && !look.scripts.empty() ? MathRole::Multiscripts : MathRole::Row;
    }

    void matrix(const Element& element, MathNode& node, const std::vector<Element>& rows, const auto& member) {
        if (rows.empty() || rows.size() > 64) throw UnsupportedLayout("MathML matrix exceeds 64 rows or columns");
        const auto table = words(element->get_attr("columnalign", ""));
        std::size_t columns = 0;
        bool visible = false;
        for (const auto& row : rows) {
            // Reads the row itself, whose cells are its only children.
            auto& line = node.children.emplace_back(member(row));
            auto cells = parts(row);
            std::erase_if(cells, [&](const auto& cell) { return blank(cell, 1); });
            const auto own = words(row->get_attr("columnalign", ""));
            const auto& aligned = own.empty() ? table : own;
            std::vector<MathNode> placed;
            for (std::size_t i = 0; i < line.children.size(); ++i) {
                const auto column = placed.size();
                auto& cell = placed.emplace_back(std::move(line.children[i]));
                visible |= !cell.children.empty();
                auto value = litehtml::lowcase(cells.at(i)->get_attr("columnalign", ""));
                if (value.empty() && !aligned.empty()) value = aligned[std::min(column, aligned.size() - 1)];
                cell.look.align = column_align(value);
                // A cell over several columns keeps to its first one.
                for (int span = std::clamp(std::atoi(cells[i]->get_attr("columnspan", "1")), 1, 64); --span;)
                    placed.push_back(empty_cell(line.style));
                if (placed.size() > 64) throw UnsupportedLayout("MathML matrix exceeds 64 rows or columns");
            }
            line.children = std::move(placed);
            columns = std::max(columns, line.children.size());
        }
        if (!visible || !columns) throw std::invalid_argument("MathML matrix without content");
        if (columns * rows.size() > 1024) throw UnsupportedLayout("MathML matrix exceeds 1024 cells");
        for (auto& row : node.children)
            while (row.children.size() < columns) row.children.push_back(empty_cell(row.style));
    }

    static MathNode empty_cell(const Style& style) {
        MathNode cell;
        cell.role = MathRole::MatrixCell;
        cell.style = style;
        return cell;
    }
};

} // namespace

std::shared_ptr<const MathNode> math_formula(const Element& element, const Style& parent,
                                             WritingMode mode, const MediaContext& media,
                                             const LinkInfo* link) {
    if (media.note_text || (link && link->footnote)) throw UnsupportedLayout("Formula inside a footnote or its reference");
    auto formula = std::make_shared<MathNode>(MathReader{media, link, mode}.read(element, parent, MathRole::Formula));
    // Positions in the book are positions in text, so fences alone are no formula.
    const auto has_text = [](const auto& self, const MathNode& node) -> bool {
        return !node.spans.empty() || std::ranges::any_of(node.children, [&](const auto& c) { return self(self, c); });
    };
    if (!has_text(has_text, *formula)) throw std::invalid_argument("MathML formula without text");
    return formula;
}

Block math_block(const Element& e, std::shared_ptr<const MathNode> math,
                 const MediaContext& media) {
    auto result = text_block(e, math->style, media.axes, media);
    result.id.clear();
    result.align = Alignment::Center;
    result.justify = false;
    result.indent = 0;
    result.pieces.emplace_back().math = std::move(math);
    return result;
}

} // namespace bookcore::html::typeset::dom
