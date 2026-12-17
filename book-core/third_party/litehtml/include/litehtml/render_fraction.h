#ifndef LH_RENDER_FRACTION_H
#define LH_RENDER_FRACTION_H

#include "document.h"
#include "document_container.h"
#include "html_tag.h"
#include "render_block.h"
#include <algorithm>
#include <iterator>

namespace litehtml {

// A compact horizontal MathML fraction. Its parent's inline formatting context
// sees one atomic box. The two rows still paint their original DOM text items.
class render_item_fraction final : public render_item {
    pixel_t m_baseline = 0;

    std::shared_ptr<render_item> row(const std::shared_ptr<render_item>& operand) {
        auto tag = std::make_shared<html_tag>(operand->src_el(),
            "display:block;white-space:nowrap;text-indent:0;text-align:left;line-height:normal");
        auto flow = std::make_shared<render_item_block>(tag);
        flow->parent(shared_from_this());
        flow->add_child(operand);
        operand->parent(flow);
        return flow;
    }

protected:
    rendered_width _render(pixel_t, pixel_t, const containing_block_context& containing,
                           formatting_context*, bool) override {
        const auto self = calculate_containing_block_context(containing);
        const auto measure = [&](const std::shared_ptr<render_item>& flow) {
            const auto natural = flow->render(0, 0, self, nullptr).natural_width;
            flow->render(0, 0, self.new_width(natural), nullptr);
        };
        const auto& numerator = m_children.front();
        const auto& denominator = m_children.back();
        auto& rule = *std::next(m_children.begin());
        measure(numerator);
        measure(denominator);

        // With no OpenType MATH constants exposed by the host, use the same
        // stroke fallback as text decoration. The rule lies on the x-height
        // axis, and one stroke of clearance separates it from each font box.
        const auto& fm = css().get_font_metrics();
        const pixel_t scale = src_el()->get_document()->container()->device_pixel_ratio();
        const pixel_t stroke = std::max(1.f / scale, fm.font_size / 16);
        const pixel_t axis = fm.x_height > 0 ? fm.x_height / 2 : fm.font_size / 4;
        m_pos.width = std::max(numerator->width(), denominator->width()) + 2 * stroke;
        numerator->pos().x = (m_pos.width - numerator->width()) / 2;
        rule->pos() = position(0, numerator->height() + stroke, m_pos.width, stroke);
        denominator->pos().x = (m_pos.width - denominator->width()) / 2;
        denominator->pos().y = rule->pos().bottom() + stroke;
        m_pos.height = denominator->pos().y + denominator->height();
        m_baseline = rule->pos().y + stroke / 2 + axis;
        return {width(), width()};
    }

public:
    explicit render_item_fraction(const element::ptr& el) : render_item(el) {}

    std::shared_ptr<render_item> init() override {
        // Only validated fractions reach this renderer. An anonymous block
        // paints the rule via the existing CSS background and clipping path.
        auto numerator = row(m_children.front()), denominator = row(m_children.back());
        auto rule = std::make_shared<render_item_block>(std::make_shared<html_tag>(
            src_el(), "display:block;background-color:currentColor"));
        rule->parent(shared_from_this());
        m_children = {numerator, rule, denominator};
        return render_item::init();
    }
    pixel_t get_first_baseline() override { return content_offset_top() + m_baseline; }
    pixel_t get_last_baseline() override { return get_first_baseline(); }
    std::shared_ptr<render_item> clone() override {
        return std::make_shared<render_item_fraction>(src_el());
    }
};

// Validate the supported subset after styles have resolved. Other expressions
// keep the ordinary HTML text flow and a visible diagnostic.
class el_math final : public html_tag {
    static bool ignorable(const element::ptr& el) {
        return el->is_white_space() || el->is_comment();
    }
    static bool token(const element::ptr& el) {
        const auto tag = el->tag();
        if (el->css().get_display() != display_inline ||
            (tag != _id("mn") && tag != _id("mi") && tag != _id("mo") && tag != _id("mtext")))
            return false;
        bool content = false;
        for (const auto& child : el->children()) {
            if (ignorable(child)) continue;
            if (child->css().get_display() != display_inline_text) return false;
            content = true;
        }
        return content;
    }
    static bool operand(const element::ptr& el) {
        if (el->tag() != _id("mrow")) return token(el);
        if (el->css().get_display() != display_inline) return false;
        bool content = false;
        for (const auto& child : el->children()) {
            if (ignorable(child)) continue;
            if (!token(child)) return false;
            content = true;
        }
        return content;
    }
    static bool fraction(const element::ptr& el) {
        if (el->css().get_display() != display_inline_block ||
            el->get_attr("linethickness") || el->get_attr("bevelled") ||
            el->get_attr("numalign") || el->get_attr("denomalign")) return false;
        unsigned count = 0;
        for (const auto& child : el->children()) {
            if (ignorable(child)) continue;
            if (++count > 2 || !operand(child)) return false;
        }
        return count == 2;
    }
    bool supported() const {
        const auto display = get_attr("display");
        if ((display && string(display) != "inline") || css().get_display() != display_inline)
            return false;
        bool found = false;
        for (const auto& child : element::children()) {
            if (ignorable(child)) continue;
            if (child->tag() == _id("mfrac")) {
                if (!fraction(child)) return false;
                found = true;
            } else if (!operand(child)) return false;
        }
        return found;
    }

public:
    explicit el_math(const document::ptr& doc) : html_tag(doc) {}
    std::shared_ptr<render_item> create_render_item(const std::shared_ptr<render_item>& outer) override {
        if (css().get_display() == display_none) return nullptr;
        if (tag() == _id("math")) {
            if (!supported()) get_document()->container()->report_layout_warning(
                "Unsupported MathML expression: expected inline mfrac with two token or simple mrow operands");
        } else if (parent() && parent()->tag() == _id("math") && fraction(shared_from_this())) {
            auto item = std::make_shared<render_item_fraction>(shared_from_this());
            item->parent(outer);
            for (const auto& child : element::children()) {
                if (!ignorable(child)) item->add_child(child->create_render_item(item));
            }
            return item;
        }
        return html_tag::create_render_item(outer);
    }
};

} // namespace litehtml
#endif
