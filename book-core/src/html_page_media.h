#pragma once
#include <limits>

#include "book/core/html_document.h"
#include "html_page_background.h"
#include "html_page_floats.h"
#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <tuple>
#include <utility>

namespace bookcore::html::detail {

// Compute the inside extent using the same arithmetic as the outer box.
// A rounded subtraction can otherwise become one representable value too
// wide when the margin is added back to the result.
inline float inner_extent(float outer, float extra) {
    const float inside = outer - extra;
    return inside + extra > outer ? std::nextafter(inside, 0.f) : inside;
}

struct PageInsets {
    float left = 0, top = 0, right = 0, bottom = 0;
    float horizontal() const { return left + right; }
    float vertical() const { return top + bottom; }
};

// Groove and ridge are two bands, outer then inner; inset and outset are
// Solid with the colour already shaded for their side.
// Hidden: nothing is drawn, and no other border is where borders collapse.
enum class RuleStyle : std::uint8_t { Solid, Dotted, Dashed, Double, Groove, Hidden };
enum class RuleSide : std::uint8_t { Top, Right, Bottom, Left, Unknown };
struct BorderRule {
    float size = 0;
    std::uint32_t color = 0;
    RuleStyle style = RuleStyle::Solid;
    std::uint32_t inner = 0;  // Groove: the inner band's colour
    RuleSide side = RuleSide::Unknown;
};

// Dashes of a straight edge, spread so that it begins and ends with one, as
// browsers draw them.
inline std::vector<float> edge_dashes(float thickness, float length) {
    const float dash = thickness * (thickness >= 3 ? 2 : 3), gap = thickness * (thickness >= 3 ? 1 : 2);
    if (length <= 2 * dash) return {};
    if (length <= 2 * dash + gap) {
        const float scale = length / (2 * dash + gap);
        return {dash * scale, gap * scale};
    }
    const float fewer = std::floor((length + gap) / (dash + gap));
    const float wide = (length - fewer * dash) / (fewer - 1), tight = (length - (fewer + 1) * dash) / fewer;
    return {dash, tight <= 0 || std::abs(wide - gap) < std::abs(tight - gap) ? wide : tight};
}

// One border edge: along the box's longer
// side, the thickness across it. Dotted and dashed are a stroked centre
// line clipped to the edge; double is its outer and inner thirds.
template <class Emit>
void rule_commands(Box box, const BorderRule& rule, Emit&& emit) {
    if (!(rule.color >> 24) || !(box.width > 0) || !(box.height > 0)) return;
    const bool along_x = box.width >= box.height;
    const float thickness = along_x ? box.height : box.width;
    const auto fill = [&](Box b) {
        Command c{};
        c.kind = CommandKind::Fill;
        c.box = b;
        c.color = rule.color;
        emit(std::move(c));
    };
    if (rule.style == RuleStyle::Groove) {
        // The outer band lies on the box's outside edge.
        const float half = thickness / 2;
        const bool outer_first = along_x ? rule.side != RuleSide::Bottom : rule.side != RuleSide::Right;
        Box first = along_x ? Box{box.x, box.y, box.width, half} : Box{box.x, box.y, half, box.height};
        Box second = along_x ? Box{box.x, box.y + half, box.width, thickness - half}
                             : Box{box.x + half, box.y, thickness - half, box.height};
        const auto band = [&](Box b, std::uint32_t color) {
            if (!(color >> 24)) return;
            Command c{};
            c.kind = CommandKind::Fill;
            c.box = b;
            c.color = color;
            emit(std::move(c));
        };
        band(first, outer_first ? rule.color : rule.inner);
        band(second, outer_first ? rule.inner : rule.color);
        return;
    }
    if (rule.style == RuleStyle::Double && thickness >= 3) {
        const float third = thickness / 3;
        if (along_x) {
            fill({box.x, box.y, box.width, third});
            fill({box.x, box.y + box.height - third, box.width, third});
        } else {
            fill({box.x, box.y, third, box.height});
            fill({box.x + box.width - third, box.y, third, box.height});
        }
        return;
    }
    if (rule.style != RuleStyle::Dotted && rule.style != RuleStyle::Dashed) {
        fill(box);
        return;
    }
    Command clip{};
    clip.kind = CommandKind::Clip;
    clip.box = box;
    emit(std::move(clip));
    Command stroke{};
    stroke.kind = CommandKind::StrokePath;
    stroke.box = box;
    stroke.color = rule.color;
    stroke.stroke_width = thickness;
    stroke.round_caps = rule.style == RuleStyle::Dotted;
    const float length = along_x ? box.width : box.height;
    float trim = 0;
    if (stroke.round_caps) {
        // Whole dots from one end of the edge to the other.
        trim = thickness / 2;
        const float spaces = std::max(1.f, std::round((length - thickness) / (2 * thickness)));
        stroke.dashes = {0, std::max(thickness, (length - thickness) / spaces)};
    } else {
        stroke.dashes = edge_dashes(thickness, length);
    }
    if (along_x) {
        const float cy = box.y + box.height / 2;
        stroke.path = {0.f, box.x + trim, cy, 1.f, box.x + box.width - trim, cy};
    } else {
        const float cx = box.x + box.width / 2;
        stroke.path = {0.f, cx, box.y + trim, 1.f, cx, box.y + box.height - trim};
    }
    emit(std::move(stroke));
    Command restore{};
    restore.kind = CommandKind::Restore;
    emit(std::move(restore));
}
// Only the resolved reference and CSS dimensions survive the styled DOM.
// Opening an image is deferred until its block is actually considered.
enum class ImageAlign { Baseline, Middle, TextTop, TextBottom, Top, Bottom, Super, Sub, Unsupported };
// Where a picture or an atomic box stands on its line (vertical-align).
struct InlineAlign {
    ImageAlign align = ImageAlign::Baseline;
    float baseline_shift = 0;
    float text_ascent = 0, text_descent = 0, x_height = 0;  // of the text around it
    // Aligned with the line itself, which its neighbours determine.
    [[nodiscard]] bool on_line() const { return align == ImageAlign::Top || align == ImageAlign::Bottom; }
};

// object-fit
enum class PictureFit : std::uint8_t { Fill, Contain, Cover, None, ScaleDown };

struct InlineImage : InlineAlign {
    std::string id, path;
    std::string link_href, link_id;
    bool link_footnote = false;
    PageInsets margin;
    float width = -1, height = -1, min_width = 0, min_height = 0;
    float max_width = std::numeric_limits<float>::infinity(), max_height = std::numeric_limits<float>::infinity();
    bool fits_width = false;  // the greatest width follows the box around
    // Until Axes::map, width is inline advance and height is block
    // thickness. The resource and the final painted image stay upright.
    bool vertical = false;
    bool is_svg = false;
    bool hidden = false;  // visibility: it takes its room only
    PictureFit fit = PictureFit::Fill;
    Box intrinsic{};
    bool auto_left = false, auto_right = false;
    float offset = 0, slide = 0; // position:relative of the enclosing inline boxes, down and right
    typeset::ShadowRef shadows;  // outer box shadows, painted beneath (M3 A)
    typeset::RoundedRef shape;  // its rounded corners

    // False when the resource has no size and CSS supplies none:
    // such an image paints nothing. Opened on demand, like size().
    bool readable(Platform& platform) const {
        if (is_svg || (width >= 0 && height >= 0)) return true;
        const auto natural = platform.image_size(path);
        return natural.width > 0 && natural.height > 0 && std::isfinite(natural.width) && std::isfinite(natural.height);
    }

    // An unreadable image or one without a size takes only its margins.
    static bool visible(const Box& size) { return size.width > 0 && size.height > 0; }
    bool paints(Platform& platform) const {
        constexpr auto any = std::numeric_limits<float>::infinity();
        return visible(size(platform, any, any));
    }

    // The picture in the middle of its box, in the proportions the author asks for.
    Command fitted(Command command) const {
        auto& box = command.box;
        if (fit == PictureFit::Fill || !visible(intrinsic) || !visible(box)) return command;
        const float x = box.width / intrinsic.width, y = box.height / intrinsic.height;
        const float scale = fit == PictureFit::Contain ? std::min(x, y) : fit == PictureFit::Cover ? std::max(x, y) :
                            fit == PictureFit::ScaleDown ? std::min({x, y, 1.f}) : 1.f;
        const float w = intrinsic.width * scale, h = intrinsic.height * scale;
        if (!std::isfinite(w) || !std::isfinite(h) || !(w > 0 && h > 0)) return command;
        const Box part{box.x + std::max(0.f, box.width - w) / 2, box.y + std::max(0.f, box.height - h) / 2,
                       std::min(w, box.width), std::min(h, box.height)};
        if (w > part.width * 1.001f || h > part.height * 1.001f) {
            command.kind = CommandKind::ImageSlice;
            command.image_source = {(1 - part.width / w) / 2, (1 - part.height / h) / 2, part.width / w, part.height / h};
        }
        box = part;
        return command;
    }

    static float within(float value, float least, float most) { return std::max(least, std::min(most, value)); }

    // CSS 2 10.4: a picture of automatic size keeps its proportions unless
    // the limits of both sides contradict each other.
    std::pair<float, float> limited(float w, float h) const {
        const float low_w = min_width, low_h = min_height;
        const float high_w = std::max(low_w, max_width), high_h = std::max(low_h, max_height);
        if (w > high_w && h > high_h)
            return high_w / w <= high_h / h ? std::pair{high_w, std::max(low_h, high_w * h / w)}
                                            : std::pair{std::max(low_w, high_h * w / h), high_h};
        if (w < low_w && h < low_h)
            return low_w / w <= low_h / h ? std::pair{std::min(high_w, low_h * w / h), low_h}
                                          : std::pair{low_w, std::min(high_h, low_w * h / w)};
        if (w < low_w && h > high_h) return {low_w, high_h};
        if (w > high_w && h < low_h) return {high_w, low_h};
        if (w > high_w) return {high_w, std::max(high_w * h / w, low_h)};
        if (w < low_w) return {low_w, std::min(low_w * h / w, high_h)};
        if (h > high_h) return {std::max(high_h * w / h, low_w), high_h};
        if (h < low_h) return {std::min(low_h * w / h, high_w), low_h};
        return {w, h};
    }

    Box size(Platform& platform, float available_width, float available_height) const {
        float w = width, h = height;
        if (w < 0 || h < 0) {
            auto natural = is_svg ? intrinsic : platform.image_size(path);
            if (vertical) std::swap(natural.width, natural.height);
            if (!(natural.width > 0 && natural.height > 0 &&
                  std::isfinite(natural.width) && std::isfinite(natural.height)))
                return {};
            const float ratio = natural.width / natural.height;
            if (w < 0 && h < 0) {
                std::tie(w, h) = limited(natural.width, natural.height);
            } else if (w < 0) {
                h = within(h, min_height, max_height);
                w = within(h * ratio, min_width, max_width);
            } else {
                w = within(w, min_width, max_width);
                h = within(w / ratio, min_height, max_height);
            }
        } else if (fits_width && w > max_width && h <= max_height && max_width >= min_width) {
            // max-width:100% keeps a picture on a small page. CSS would
            // squeeze the one whose height is given as well.
            h = within(h * max_width / w, min_height, max_height);
            w = max_width;
        } else {
            w = within(w, min_width, max_width);
            h = within(h, min_height, max_height);
        }
        if (!(w > 0 && h > 0 && std::isfinite(w) && std::isfinite(h))) return {};
        auto room_x = inner_extent(available_width, margin.horizontal());
        auto room_y = inner_extent(available_height, margin.vertical());
        // Margins can leave no room at all. The picture stays recognizable.
        if (!(room_x > 0)) room_x = 16;
        if (!(room_y > 0)) room_y = 16;
        // Round only the result. Rounding the scale first can turn a
        // full-height image into a box slightly taller than the page.
        const double scale = std::min({1., double(room_x) / w, double(room_y) / h});
        const float scaled_w = static_cast<float>(scale * w);
        const float scaled_h = static_cast<float>(scale * h);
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
        total += box.height;
    }
    return total;
}

struct FigureContent {
    std::vector<InlineImage> images;
    FloatSide side = FloatSide::None;
    PageInsets margin, padding;
    float width = -1, caption_gap = 0, caption_after = 0;
    float height = 0;  // of a text float: the least its content box takes
    float caption_start = 0, caption_end = 0;
    bool auto_start = false, auto_end = false;
    std::string caption_id;
    bool text_only = false;
    bool caption_before = false;
    bool in_paragraph = false;
    FloatSide parent_clear = FloatSide::None;
};

} // namespace bookcore::html::detail
