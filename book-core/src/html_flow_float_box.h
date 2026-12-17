#pragma once

#include "book/core/html_document.h"
#include "html_flow_model.h"
#include <functional>
#include <string>
#include <vector>

namespace bookcore::html::flow {

struct FloatLine {
    std::size_t atom;
    float height;
};

struct FloatPart {
    std::size_t atom, begin, end;
    float height;
    bool picture;
};

std::vector<FloatPart> split_float_lines(
    const std::vector<FloatLine>& lines, float room, std::size_t orphans, std::size_t widows,
    bool picture, bool leading, float image_margins, double image_height,
    bool continuous, Platform& platform, float first_room = 0);

struct FloatChildLayout {
    std::vector<LocalLine> lines;
    float widest = 0;
};

struct MeasuredFloatChild {
    const Block* block = nullptr;
    bool opening = true, closing = true;
    float top = 0;
    float box_height = 0;
    float prev_gap = 0;
    std::vector<LocalLine> lines;
    std::vector<Box> images;
    float fig_x = 0, fig_w = 0, fig_h = 0;
    float caption_y = 0, caption_w = 0, caption_h = 0;
    float picture_y = 0;
};

struct MeasuredFloatBox {
    float width = 0;
    float height = 0;
    std::vector<MeasuredFloatChild> children;
};

void paint_box_borders(const Axes& axes, float x, float y, float w, float h, float slot,
                       const detail::FlowRule& top, const detail::FlowRule& bottom,
                       const detail::FlowRule& inline_start, const detail::FlowRule& inline_end,
                       const std::function<void(const Box&, std::uint32_t)>& fill);

std::vector<MeasuredFloatBox> measure_float_children(
    const Block& container, float available_width, float max_height, bool auto_width,
    Platform& platform,
    const std::function<FloatChildLayout(const Block&, float)>& layout_paragraph);

void paint_float_children(
    const MeasuredFloatBox& measured, const Axes& axes, float x, float y, float slot,
    Scene& scene,
    const std::function<void(const Box&, std::uint32_t)>& fill,
    const std::function<void(const std::string&, const Box&)>& anchor,
    const std::function<void(const Block&, const Box&)>& opening_targets);

} // namespace bookcore::html::flow
