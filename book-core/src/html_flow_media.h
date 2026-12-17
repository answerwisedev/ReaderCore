#pragma once

#include "book/core/html_document.h"
#include "html_flow_floats.h"
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace bookcore::html::detail {

// Compute the inside extent using the same arithmetic as the outer box.
// A rounded subtraction can otherwise become one representable value too
// wide when the margin is added back to the result.
inline float inner_extent(float outer, float extra) {
    const float inside = outer - extra;
    return inside + extra > outer ? std::nextafter(inside, 0.f) : inside;
}

struct FlowInsets {
    float left = 0, top = 0, right = 0, bottom = 0;
    float horizontal() const { return left + right; }
    float vertical() const { return top + bottom; }
};

struct FlowRule {
    float size = 0;
    std::uint32_t color = 0;
};
// Only the resolved reference and CSS dimensions survive the styled DOM.
// Opening an image is deferred until its block is actually considered.
enum class ImageAlign { Baseline, Middle, TextTop, TextBottom, Top, Bottom, Super, Sub, Unsupported };
struct FlowImage {
    std::string id, path;
    std::string link_href, link_id;
    FlowInsets margin;
    float width = -1, height = -1, max_width = -1, max_height = -1;
    // Until Axes::map, width is inline advance and height is block
    // thickness. The resource and the final painted image stay upright.
    bool vertical = false;
    bool is_svg = false;
    Box intrinsic{};
    bool auto_left = false, auto_right = false;
    ImageAlign align = ImageAlign::Baseline;
    float baseline_shift = 0;

    Box size(Platform& platform, float available_width, float available_height) const {
        float w = width, h = height;
        if (w < 0 || h < 0) {
            auto natural = is_svg ? intrinsic : platform.image_size(path);
            if (vertical) std::swap(natural.width, natural.height);
            if (!(natural.width > 0 && natural.height > 0 &&
                  std::isfinite(natural.width) && std::isfinite(natural.height)))
                throw std::invalid_argument("Missing intrinsic image dimensions: " + path);
            if (w < 0) w = h < 0 ? natural.width : h * natural.width / natural.height;
            if (h < 0) h = w * natural.height / natural.width;
        }
        if (!(w > 0 && h > 0 && std::isfinite(w) && std::isfinite(h)))
            throw std::length_error("Image must have finite positive dimensions");
        auto room_x = inner_extent(available_width, margin.horizontal());
        auto room_y = inner_extent(available_height, margin.vertical());
        if (max_width >= 0) room_x = std::min(room_x, max_width);
        if (max_height >= 0) room_y = std::min(room_y, max_height);
        // Round only the result. Rounding the scale first can turn a
        // full-height image into a box slightly taller than the page.
        const double scale = std::min({1., double(room_x) / w, double(room_y) / h});
        const float scaled_w = static_cast<float>(scale * w);
        const float scaled_h = static_cast<float>(scale * h);
        if (!(scaled_w > 0 && scaled_h > 0))
            throw std::length_error("Image cannot fit in the available area");
        return {0, 0, scaled_w, scaled_h};
    }
};

// Fit a group without changing the relative scale of its members. Round
// block sizes toward zero so their sum stays within the reserved space.
inline double scale_images(std::vector<Box>& boxes, double scale) {
    double total = 0;
    for (auto& box : boxes) {
        const double height = box.height * scale;
        box.width = static_cast<float>(box.width * scale);
        box.height = static_cast<float>(height);
        if (box.height > height) box.height = std::nextafter(box.height, 0.f);
        if (!(box.width > 0 && box.height > 0))
            throw std::length_error("Image cannot fit in the available area");
        total += box.height;
    }
    return total;
}

struct FlowFigure {
    std::vector<FlowImage> images;
    FloatSide side = FloatSide::None;
    FlowInsets margin, padding;
    float width = -1, caption_gap = 0, caption_after = 0;
    float caption_start = 0, caption_end = 0;
    bool auto_start = false, auto_end = false;
    std::string caption_id;
    bool text_only = false;
    bool caption_before = false;
    bool in_paragraph = false;
    FloatSide parent_clear = FloatSide::None;
};

} // namespace bookcore::html::detail
