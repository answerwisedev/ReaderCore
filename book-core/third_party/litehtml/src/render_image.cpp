#include "render_image.h"
#include "document.h"
#include "types.h"
#include <algorithm>
#include <limits>

litehtml::rendered_width litehtml::render_item_image::_render(pixel_t x, pixel_t y,
        const containing_block_context& containing_block_size,
        formatting_context* /*fmt_ctx*/, bool /*second_pass*/)
{
    // Resolve padding/borders before computing border-box constraints.
    calc_outlines(containing_block_size.width);
    const auto self = calculate_containing_block_context(containing_block_size);
    using context = containing_block_context;
    const auto definite = [](const context::typed_pixel& value) {
        return value.type == context::cbc_value_type_absolute ||
               value.type == context::cbc_value_type_percentage;
    };
    const auto limit = [&definite](const context::typed_pixel& value, pixel_t fallback) {
        return definite(value) ? std::max(pixel_t(0), value.value) : fallback;
    };
    const auto unlimited = std::numeric_limits<pixel_t>::infinity();
    const auto min_w = limit(self.min_width, 0);
    const auto max_w = std::max(min_w, limit(self.max_width, unlimited));

    // CSS 2.2 10.7: percentage height limits under an auto-height normal-flow
    // parent behave as 0/none, not as a fraction of the numeric viewport value.
    const bool indefinite_height = !definite(containing_block_size.height) &&
        css().get_position() != element_position_absolute && css().get_position() != element_position_fixed;
    const auto height_limit = [&](const context::typed_pixel& value, pixel_t fallback) {
        return indefinite_height && value.type == context::cbc_value_type_percentage ? fallback : limit(value, fallback);
    };
    const auto min_h = height_limit(self.min_height, 0);
    const auto max_h = std::max(min_h, height_limit(self.max_height, unlimited));

    size intrinsic;
    src_el()->get_content_size(intrinsic, containing_block_size.width);
    pixel_t w = std::max(pixel_t(0), intrinsic.width);
    pixel_t h = std::max(pixel_t(0), intrinsic.height);
    const bool auto_w = !definite(self.width);
    const bool auto_h = !definite(self.height);

    if (auto_w && auto_h && w > 0 && h > 0)
    {
        // CSS 2.2 10.4 replaced-element constraint table. Preserve the intrinsic
        // ratio unless the author's two-axis constraints make that impossible.
        if ((w < min_w && h > max_h) || (w > max_w && h < min_h))
        {
            w = std::clamp(w, min_w, max_w);
            h = std::clamp(h, min_h, max_h);
        }
        else if (w > max_w || h > max_h)
        {
            const auto scale = std::min(max_w / w, max_h / h);
            w = std::max(min_w, w * scale);
            h = std::max(min_h, h * scale);
        }
        else if (w < min_w || h < min_h)
        {
            const auto scale = std::max(min_w / w, min_h / h);
            w = std::min(max_w, w * scale);
            h = std::min(max_h, h * scale);
        }
    }
    else
    {
        // Constrain an explicit axis before deriving an auto axis. Constraints
        // on the auto axis must not change an explicit other axis. A definite
        // zero is meaningful and must not fall back to the intrinsic size.
        if (!auto_w) w = std::clamp(std::max(pixel_t(0), self.render_width.value), min_w, max_w);
        if (!auto_h) h = std::clamp(std::max(pixel_t(0), self.height.value - box_sizing_height()), min_h, max_h);
        if (auto_w && !auto_h && intrinsic.height > 0) w = h * intrinsic.width / intrinsic.height;
        if (auto_h && !auto_w && intrinsic.width > 0) h = w * intrinsic.height / intrinsic.width;
        w = std::clamp(w, min_w, max_w);
        h = std::clamp(h, min_h, max_h);
    }

    m_pos.move_to(x + content_offset_left(), y + content_offset_top());
    m_pos.width = w;
    m_pos.height = h;
    src_el()->css_w().line_height_w().computed_value = height();

    rendered_width ret;
    ret.natural_width = ret.min_width = m_pos.width + content_offset_left() + content_offset_right();
    return ret;
}
