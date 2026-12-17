#include "html_flow_math_dom.h"
#include <stdexcept>

namespace bookcore::html::flow::dom {
namespace {

MathRole math_role(std::string_view name) {
    if (name == "math") return MathRole::Formula;
    if (name == "mrow" || name == "semantics") return MathRole::Row;
    if (name == "mi") return MathRole::Identifier;
    if (name == "mn") return MathRole::Number;
    if (name == "mo") return MathRole::Operator;
    if (name == "mtext") return MathRole::Text;
    if (name == "msup") return MathRole::Superscript;
    if (name == "msub") return MathRole::Subscript;
    if (name == "msubsup") return MathRole::SubSup;
    if (name == "mfrac") return MathRole::Fraction;
    if (name == "msqrt") return MathRole::SquareRoot;
    if (name == "mroot") return MathRole::Root;
    if (name == "mtable") return MathRole::Matrix;
    if (name == "mtr") return MathRole::MatrixRow;
    if (name == "mtd") return MathRole::MatrixCell;
    throw FlowUnsupported("Unsupported Flow MathML element: " + std::string(name));
}

void math_attributes(const Element& element, MathNode& node) {
    const auto tag = std::dynamic_pointer_cast<litehtml::html_tag>(element);
    if (!tag) throw std::invalid_argument("Invalid Flow MathML element");
    for (const auto& [key, value] : tag->flow_attributes()) {
        if (key == "id" || key == "class" || key == "style" || key == "title" ||
            key == "role" || key == "lang" || key == "xml:lang" || key == "xmlns" ||
            key.starts_with("xmlns:") || key.starts_with("aria-") || key.starts_with("data-") ||
            key == "mathsize" || key == "mathcolor") continue;
        if (node.role == MathRole::Formula && key == "alttext") {
            if (value.size() > 65536) throw std::length_error("Flow MathML alttext exceeds 64 KiB");
            node.alt_text = value;
            continue;
        }
        if (node.role == MathRole::Formula && key == "display") {
            const auto display = litehtml::lowcase(value);
            if (display == "block" || display == "inline") continue;
        }
        throw FlowUnsupported("Unsupported Flow MathML attribute: " + key);
    }
    node.id = element->get_attr("id", "");
    if (node.id.size() > 65536) throw std::length_error("Flow MathML id exceeds 64 KiB");
    const auto& css = element->css();
    const auto display = css.get_display();
    node.display = node.role == MathRole::Formula && display == litehtml::display_block;
    if ((!node.display && display != litehtml::display_inline && display != litehtml::display_inline_block) ||
        css.get_direction() == litehtml::direction_rtl || css.get_visibility() != litehtml::visibility_visible ||
        css.get_opacity() != 1 || !css.get_box_shadows().empty() || css.get_bg().m_color.alpha)
        throw FlowUnsupported("Unsupported Flow MathML display, direction or paint effect");
}

struct MathReader {
    const FlowMediaContext& media;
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
                throw FlowUnsupported("Flow MathML tokens require plain text");
            const auto length = text->source_end() - text->source_begin();
            token_bytes += length;
            bytes += length;
            if (token_bytes > 16 * 1024 || bytes > 256 * 1024)
                throw std::length_error("Flow MathML text budget exceeded");
            std::string value;
            text->get_text(value);
            if (value.size() != length) throw std::invalid_argument("Mismatched Flow MathML source");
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
        if (!visible) throw std::invalid_argument("Empty Flow MathML token");
        while (node.spans.size() > visible) {
            media.runs.fallback.insert(node.spans.back().node);
            node.spans.pop_back();
        }
        node.spans.back().end = stop;
    }

    MathNode read(const Element& element, const Style& parent, MathRole role, int depth = 0) {
        media.platform.check_cancelled();
        if (depth >= 64 || ++count > 4096 || ++media.runs.math_nodes > 131072)
            throw std::length_error("Flow MathML nesting or node budget exceeded");
        check_supported(element, mode);
        MathNode node;
        node.role = role;
        node.style = style_of(element, parent);
        math_attributes(element, node);
        if (role == MathRole::Identifier || role == MathRole::Number ||
            role == MathRole::Operator || role == MathRole::Text) {
            token(element, node);
            return node;
        }
        const auto name = tag_name(element);
        const bool semantics = name == "semantics";
        std::size_t cells = 0;
        for (const auto& child : element->children()) {
            if (child->is_comment()) continue;
            if (const auto text = std::dynamic_pointer_cast<litehtml::el_text>(child)) {
                std::string value;
                text->get_text(value);
                if (!whitespace(value)) throw std::invalid_argument("Flow MathML text outside token");
                media.runs.fallback.insert(text->source_node());
                continue;
            }
            const auto tag = tag_name(child);
            if (child->css().get_display() == litehtml::display_none ||
                (semantics && (tag == "annotation" || tag == "annotation-xml" || !node.children.empty()))) {
                skip_reading_text(child, media.runs, depth + 1);
                continue;
            }
            const auto child_role = math_role(tag);
            if (child_role == MathRole::Formula ||
                (role == MathRole::Matrix) != (child_role == MathRole::MatrixRow) ||
                (role == MathRole::MatrixRow) != (child_role == MathRole::MatrixCell))
                throw std::invalid_argument("Invalid Flow MathML child: " + tag + " in " + name);
            if ((role == MathRole::Matrix || role == MathRole::MatrixRow) && node.children.size() >= 64)
                throw std::length_error("Flow MathML matrix exceeds 64 rows or columns");
            auto part = read(child, node.style, child_role, depth + 1);
            if (role == MathRole::Matrix) {
                cells += part.children.size();
                if (cells > 1024) throw std::length_error("Flow MathML matrix exceeds 1024 cells");
                if (!node.children.empty() && node.children.front().children.size() != part.children.size())
                    throw std::invalid_argument("Flow MathML requires rectangular matrices");
            }
            node.children.push_back(std::move(part));
        }
        const auto n = node.children.size();
        const bool binary = role == MathRole::Fraction || role == MathRole::Root ||
                            role == MathRole::Subscript || role == MathRole::Superscript;
        if (!n || (binary && n != 2) || (role == MathRole::SubSup && n != 3))
            throw std::invalid_argument("Wrong operand count in Flow MathML " + name);
        return node;
    }
};

} // namespace

std::shared_ptr<const MathNode> math_formula(const Element& element, const Style& parent,
                                             WritingMode mode, const FlowMediaContext& media,
                                             const LinkInfo* link) {
    if (!media.allow_noteref || media.note_text || (link && link->footnote))
        throw FlowUnsupported("Flow MathML requires body text");
    return std::make_shared<MathNode>(MathReader{media, link, mode}.read(element, parent, MathRole::Formula));
}

Block math_block(const Element& e, std::shared_ptr<const MathNode> math,
                 const FlowMediaContext& media) {
    auto result = text_block(e, math->style, media.axes, media);
    result.id.clear();
    result.align = Alignment::Center;
    result.justify = false;
    result.indent = 0;
    result.pieces.emplace_back().math = std::move(math);
    return result;
}

} // namespace bookcore::html::flow::dom
