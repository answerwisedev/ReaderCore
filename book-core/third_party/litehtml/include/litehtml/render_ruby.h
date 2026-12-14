#ifndef LH_RENDER_RUBY_H
#define LH_RENDER_RUBY_H
#include "render_item.h"

namespace litehtml {
// Horizontal interlinear ruby. Anonymous layout boxes never enter the source DOM.
class render_item_ruby : public render_item {
    struct segment {
        std::shared_ptr<render_item> base;
        std::shared_ptr<render_item> annotation;
        string line_break_text;
        pixel_t width = 0;
        pixel_t annotation_top = 0;
        pixel_t base_trailing_space = 0;
    };
    std::vector<segment> m_segments;
    string m_line_break_text;
    bool m_fragment = false;
    bool m_boundary_space_after = false;
    pixel_t m_baseline = 0;
    pixel_t m_annotation_top = 0, m_annotation_bottom = 0;
    pixel_t m_overhang_before = 0, m_overhang_after = 0;
    bool m_has_annotation = false;
    std::shared_ptr<render_item> row(const element::ptr& owner,
        const std::list<std::shared_ptr<render_item>>& children);
protected:
    rendered_width _render(pixel_t, pixel_t, const containing_block_context&,
        formatting_context*, bool) override;
public:
    explicit render_item_ruby(std::shared_ptr<element> el) : render_item(std::move(el)) {}
    std::shared_ptr<render_item> init() override;
    pixel_t get_first_baseline() override { return content_offset_top() + m_baseline; }
    pixel_t get_last_baseline() override { return get_first_baseline(); }
    bool annotation_extent(pixel_t& top, pixel_t& bottom) const override {
        top=m_annotation_top; bottom=m_annotation_bottom; return m_has_annotation;
    }
    bool append_line_break_text(string& text) const override {
        if(m_line_break_text.empty()) return false;
        text += m_line_break_text;
        return true;
    }
    pixel_t ruby_overhang_before() const override { return m_overhang_before; }
    pixel_t ruby_overhang_after() const override { return m_overhang_after; }
    std::shared_ptr<render_item> clone() override { return std::make_shared<render_item_ruby>(src_el()); }
};
}
#endif
