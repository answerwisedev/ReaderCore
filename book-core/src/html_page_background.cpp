#include "html_page_background.h"

#include "html_gradient.h"
#include "html_paint.h"
#include <litehtml/background.h>
#include <litehtml/element.h>
#include <cmath>
#include <optional>

namespace bookcore::html::typeset {

struct BackgroundPaint {
    litehtml::background css;
    struct Image {
        std::string path;   // resolved resource; empty for gradient layers
        float width = 0, height = 0;
    };
    std::vector<Image> images;  // one per css.m_image entry
    bool layers = false;        // any image or gradient layer is painted
    struct Border {
        litehtml::border_image image;
        std::string path;
        Box intrinsic;
        std::array<float, 4> widths{};  // top, right, bottom, left
    };
    std::optional<Border> border;
    std::array<float, 4> edges{}, padding{};  // top, right, bottom, left
};

namespace {

// The border, padding or content box of a border box.
Box reference_box(const BackgroundPaint& paint, Box box, int kind, SplitSides sides) {
    if (kind == litehtml::background_box_border) return box;
    const auto inset = [&](std::size_t i, bool there) {
        return there ? paint.edges[i] + (kind == litehtml::background_box_content ? paint.padding[i] : 0.f) : 0.f;
    };
    const float top = inset(0, sides.top), right = inset(1, sides.right);
    const float bottom = inset(2, sides.bottom), left = inset(3, sides.left);
    return {box.x + left, box.y + top, std::max(0.f, box.width - left - right), std::max(0.f, box.height - top - bottom)};
}

constexpr int image_budget = 65536, gradient_budget = 4096;

litehtml::position position(Box b) { return {b.x, b.y, b.width, b.height}; }

// The tile size of one layer (CSS Backgrounds 3 §3.9), as in litehtml.
litehtml::size layer_size(const litehtml::background& bg, int idx, const BackgroundPaint::Image& image,
                          Box area) {
    const litehtml::css_size auto_auto(litehtml::css_length::predef_value(litehtml::background_size_auto),
                                       litehtml::css_length::predef_value(litehtml::background_size_auto));
    const auto size = bg.m_size.empty() ? auto_auto : bg.m_size[idx % bg.m_size.size()];
    litehtml::size out(area.width, area.height);
    if (bg.get_layer_type(idx) == litehtml::background::type_image) {
        if (!(image.width > 0 && image.height > 0)) return {0, 0};
        const float ar_w = image.width / image.height, ar_h = image.height / image.width;
        out = {image.width, image.height};
        if (size.width.is_predefined()) {
            switch (size.width.predef()) {
            case litehtml::background_size_contain:
                if (area.width * ar_h <= area.height) out = {area.width, area.width * ar_h};
                else out = {area.height * ar_w, area.height};
                break;
            case litehtml::background_size_cover:
                if (area.width * ar_h >= area.height) out = {area.width, area.width * ar_h};
                else out = {area.height * ar_w, area.height};
                break;
            default:
                if (!size.height.is_predefined()) {
                    out.height = size.height.calc_percent(area.height);
                    out.width = out.height * ar_w;
                }
                break;
            }
        } else {
            out.width = size.width.calc_percent(area.width);
            out.height = size.height.is_predefined() ? out.width * ar_h : size.height.calc_percent(area.height);
        }
        return out;
    }
    if (!size.width.is_predefined()) out.width = size.width.calc_percent(area.width);
    if (!size.height.is_predefined()) out.height = size.height.calc_percent(area.height);
    return out;
}

} // namespace

BackgroundRef read_background(const litehtml::element& element, Platform& platform,
                              const std::string& chapter_path,
                              const std::function<void(const std::string&)>& warn, bool layers, float width) {
    const auto& bg = element.css().get_bg();
    bool painted = false;
    auto out = std::make_shared<BackgroundPaint>();
    out->css = bg;
    out->images.resize(bg.m_image.size());
    for (std::size_t i = 0; layers && i < bg.m_image.size(); ++i) {
        const auto& layer = bg.m_image[i];
        if (layer.is_empty()) continue;
        if (layer.type == litehtml::image::type_gradient) {
            painted = true;
            continue;
        }
        auto& image = out->images[i];
        image.path = platform.resolve(layer.url, bg.m_baseurl.empty() ? chapter_path : bg.m_baseurl);
        const auto natural = image.path.empty() ? Box{} : platform.image_size(image.path);
        if (!(natural.width > 0 && natural.height > 0 && std::isfinite(natural.width) &&
              std::isfinite(natural.height))) {
            warn("Missing background image: " + layer.url.substr(0, 256));
            image.path.clear();
            continue;
        }
        image.width = natural.width;
        image.height = natural.height;
        painted = true;
    }
    out->layers = painted;
    if (width >= 0) {
        const auto& b = element.css().get_borders();
        const auto& p = element.css().get_padding();
        const auto edge = [](const litehtml::css_border& e) {
            const bool drawn = e.style != litehtml::border_style_none && e.style != litehtml::border_style_hidden;
            return drawn ? float(e.width.val()) : 0.f;
        };
        out->edges = {edge(b.top), edge(b.right), edge(b.bottom), edge(b.left)};
        out->padding = {p.top.calc_percent(width), p.right.calc_percent(width), p.bottom.calc_percent(width),
                        p.left.calc_percent(width)};
    }
    if (const auto& image = element.css().get_border_image(); !image.empty()) {
        BackgroundPaint::Border border;
        border.image = image;
        border.path = platform.resolve(image.source, image.baseurl.empty() ? chapter_path : image.baseurl);
        border.intrinsic = border.path.empty() ? Box{} : platform.image_size(border.path);
        const auto& b = element.css().get_borders();
        border.widths = {b.top.width.val(), b.right.width.val(), b.bottom.width.val(), b.left.width.val()};
        if (border.intrinsic.width > 0 && border.intrinsic.height > 0 && std::isfinite(border.intrinsic.width) &&
            std::isfinite(border.intrinsic.height))
            out->border = std::move(border);
        else
            warn("Missing border image: " + image.source.substr(0, 256));
    }
    if (!painted && !out->border) return nullptr;
    return out;
}

std::vector<std::size_t> paint_background(const BackgroundPaint& paint, const Box box, const Box box_area,
                                          std::vector<Command>& out, const BackgroundView* view, SplitSides sides,
                                          const std::function<void(const std::string&)>& warn) {
    std::vector<std::size_t> clips;
    if (!(box.width > 0 && box.height > 0 && box_area.width > 0 && box_area.height > 0)) return clips;
    const auto& bg = paint.css;
    for (int idx = paint.layers ? static_cast<int>(bg.m_image.size()) - 1 : -1; idx >= 0; --idx) {
        const auto& source = bg.m_image[idx];
        if (source.is_empty()) continue;
        const auto& image = paint.images[idx];
        const bool url = bg.get_layer_type(idx) == litehtml::background::type_image;
        if (url && image.path.empty()) continue;
        const bool fixed = view && !bg.m_attachment.empty() &&
            bg.m_attachment[idx % bg.m_attachment.size()] == litehtml::background_attachment_fixed;
        const auto box_of = [&](const litehtml::int_vector& kinds, int fallback) {
            return kinds.empty() ? fallback : kinds[idx % kinds.size()];
        };
        const Box area = fixed ? view->box
            : reference_box(paint, box_area, box_of(bg.m_origin, litehtml::background_box_padding), sides);
        const Box shown = reference_box(paint, box, box_of(bg.m_clip, litehtml::background_box_border), sides);
        if (!(area.width > 0 && area.height > 0 && shown.width > 0 && shown.height > 0)) continue;
        // Where the tiles have to reach.
        const Box clip = fixed && view->scrolls ? view->box : shown;
        const auto size = layer_size(bg, idx, image, area);
        if (!(size.width > 0 && size.height > 0)) continue;
        const auto px = bg.m_position_x.empty() ? litehtml::css_length(0, litehtml::css_units_percentage)
                                                : bg.m_position_x[idx % bg.m_position_x.size()];
        const auto py = bg.m_position_y.empty() ? litehtml::css_length(0, litehtml::css_units_percentage)
                                                : bg.m_position_y[idx % bg.m_position_y.size()];
        const Box tile{area.x + px.calc_percent(area.width - size.width),
                       area.y + py.calc_percent(area.height - size.height), size.width, size.height};
        const auto repeat = bg.m_repeat.empty() ? litehtml::background_repeat_repeat
            : static_cast<litehtml::background_repeat>(bg.m_repeat[idx % bg.m_repeat.size()]);
        const bool rx = repeat == litehtml::background_repeat_repeat || repeat == litehtml::background_repeat_repeat_x;
        const bool ry = repeat == litehtml::background_repeat_repeat || repeat == litehtml::background_repeat_repeat_y;
        const float x0 = rx ? tile.x + std::floor((clip.x - tile.x) / tile.width) * tile.width : tile.x;
        const float y0 = ry ? tile.y + std::floor((clip.y - tile.y) / tile.height) * tile.height : tile.y;
        const double nx = rx ? std::ceil((clip.x + clip.width - x0) / tile.width) : 1;
        const double ny = ry ? std::ceil((clip.y + clip.height - y0) / tile.height) : 1;
        if (!(nx >= 1 && ny >= 1)) continue;
        if (!std::isfinite(nx * ny) || nx * ny > (url ? image_budget : gradient_budget)) {
            if (warn) warn("Background tile budget exceeded");
            continue;
        }
        // A single tile entirely outside the fragment paints nothing.
        if (!rx && (tile.x >= clip.x + clip.width || tile.x + tile.width <= clip.x)) continue;
        if (!ry && (tile.y >= clip.y + clip.height || tile.y + tile.height <= clip.y)) continue;

        std::shared_ptr<Gradient> gradient;
        CommandKind kind = CommandKind::Image;
        if (!url) {
            litehtml::background_layer layer;
            layer.origin_box = position(tile);
            layer.border_box = layer.clip_box = position(clip);
            try {
                switch (bg.get_layer_type(idx)) {
                case litehtml::background::type_linear_gradient: {
                    const auto g = bg.get_linear_gradient_layer(idx, layer);
                    if (!g) continue;
                    kind = CommandKind::LinearGradient;
                    gradient = paint::gradient(*g, kind, {g->start.x, g->start.y, g->end.x, g->end.y});
                    break;
                }
                case litehtml::background::type_radial_gradient: {
                    const auto g = bg.get_radial_gradient_layer(idx, layer);
                    if (!g) continue;
                    kind = CommandKind::RadialGradient;
                    gradient = paint::gradient(*g, kind, {g->position.x, g->position.y, g->radius.x, g->radius.y});
                    break;
                }
                case litehtml::background::type_conic_gradient: {
                    const auto g = bg.get_conic_gradient_layer(idx, layer);
                    if (!g) continue;
                    kind = CommandKind::ConicGradient;
                    gradient = paint::gradient(*g, kind, {g->position.x, g->position.y, g->angle, 0});
                    break;
                }
                default: continue;
                }
            } catch (const std::exception& e) {
                if (warn) warn(e.what());
                continue;
            }
            // Tile-local geometry.
            gradient->geometry[0] -= tile.x;
            gradient->geometry[1] -= tile.y;
            if (kind == CommandKind::LinearGradient) {
                gradient->geometry[2] -= tile.x;
                gradient->geometry[3] -= tile.y;
            }
        }
        clips.push_back(out.size());
        out.push_back(paint::clip(shown, {}));
        for (int y = 0; y < static_cast<int>(ny); ++y)
            for (int x = 0; x < static_cast<int>(nx); ++x) {
                Command cmd{};
                cmd.kind = kind;
                cmd.box = {x0 + x * tile.width, y0 + y * tile.height, tile.width, tile.height};
                if (url) cmd.text = image.path;
                else cmd.gradient = gradient;
                cmd.viewport_fixed = fixed && view->scrolls;
                out.push_back(std::move(cmd));
            }
        Command restore{};
        restore.kind = CommandKind::Restore;
        out.push_back(std::move(restore));
    }
    return clips;
}

bool has_border_image(const BackgroundPaint& paint) { return paint.border.has_value(); }
bool has_layers(const BackgroundPaint& paint) { return paint.layers; }

void background_sources(const BackgroundPaint& paint, std::unordered_set<std::string>& out) {
    for (const auto& image : paint.images)
        if (!image.path.empty()) out.insert(image.path);
    if (paint.border) out.insert(paint.border->path);
}

void paint_background_border(const BackgroundPaint& paint, Box clip, Box border_box, std::vector<Command>& out) {
    if (!paint.border || !(clip.width > 0 && clip.height > 0)) return;
    const auto& b = *paint.border;
    // The image may stand out of the box, except where the box is cut.
    const auto outset = [&](int side) {
        const auto& value = b.image.outset[side];
        const float size = value.units() == litehtml::css_units_none ? value.val() * b.widths[side] : value.val();
        return std::isfinite(size) ? std::clamp(size, 0.f, 1000.f) : 0.f;
    };
    const auto meets = [](float x, float y) { return std::abs(x - y) < .5f; };
    const float right = clip.x + clip.width, bottom = clip.y + clip.height;
    const float to_left = meets(clip.x, border_box.x) ? outset(3) : 0.f, to_top = meets(clip.y, border_box.y) ? outset(0) : 0.f;
    const float to_right = meets(right, border_box.x + border_box.width) ? outset(1) : 0.f;
    const float to_bottom = meets(bottom, border_box.y + border_box.height) ? outset(2) : 0.f;
    clip = {clip.x - to_left, clip.y - to_top, clip.width + to_left + to_right, clip.height + to_top + to_bottom};
    out.push_back(paint::clip(clip, {}));
    // Pieces of edges sliced away by the fragment are not emitted.
    const auto visible = [&](const Box& p) {
        return p.x < clip.x + clip.width && p.x + p.width > clip.x && p.y < clip.y + clip.height &&
               p.y + p.height > clip.y;
    };
    paint::border_image(b.image, b.path, b.intrinsic, b.widths, border_box,
                        [&](Command cmd) { if (visible(cmd.box)) out.push_back(std::move(cmd)); },
                        [](const std::string&) {});
    if (out.back().kind == CommandKind::Clip) {
        out.pop_back();
        return;
    }
    Command restore{};
    restore.kind = CommandKind::Restore;
    out.push_back(std::move(restore));
}

struct ShadowPaint {
    // Back to front.
    std::vector<litehtml::css_shadow> shadows;
    std::vector<std::uint32_t> colors;
    litehtml::borders borders;
    // Resolved against each painted box: percentages refer
    // to the border box.
    litehtml::css_border_radius radius;
};

namespace {
// A side without a style takes no space.
litehtml::borders used_borders(const litehtml::css_borders& css) {
    litehtml::borders out = css;
    for (auto* side : {&out.top, &out.right, &out.bottom, &out.left})
        if (side->style == litehtml::border_style_none || side->style == litehtml::border_style_hidden)
            side->width = 0;
    return out;
}
}

bool reasonable_shadow(const litehtml::css_shadow& s) {
    const float x = s.x.val(), y = s.y.val(), blur = s.blur.val(), spread = s.spread.val();
    return std::isfinite(x) && std::isfinite(y) && std::isfinite(blur) && std::isfinite(spread) &&
           std::abs(x) <= 100000 && std::abs(y) <= 100000 && blur >= 0 && blur <= 256 && std::abs(spread) <= 4096;
}

ShadowRef read_shadows(const litehtml::element& element, ShadowKind kind) {
    const auto& css = element.css();
    const auto& list = css.get_box_shadows();
    if (list.empty() || list.size() > 64) return {};
    auto out = std::make_shared<ShadowPaint>();
    out->borders = used_borders(css.get_borders());
    out->radius = css.get_borders().radius;
    for (auto it = list.rbegin(); it != list.rend(); ++it) {
        if (it->inset && kind == ShadowKind::OnlyOuter) return {};
        if (it->inset != (kind == ShadowKind::Inset)) continue;
        if (!reasonable_shadow(*it)) continue;
        const auto ink = it->color.is_current_color ? css.get_color() : it->color;
        if (!ink.alpha) continue;
        out->shadows.push_back(*it);
        out->colors.push_back((std::uint32_t(ink.alpha) << 24) | (std::uint32_t(ink.red) << 16) |
                              (std::uint32_t(ink.green) << 8) | ink.blue);
    }
    return out;
}

float shadow_reach(const ShadowPaint& paint) {
    float reach = 1;
    for (const auto& s : paint.shadows)
        reach = std::max(reach, std::abs(s.x.val()) + std::abs(s.y.val()) + 2 * s.blur.val() +
                                    std::abs(s.spread.val()) + 1);
    return reach;
}

void paint_shadows(const ShadowPaint& paint, Box box, std::vector<Command>& out) {
    auto borders = paint.borders;
    borders.radius = paint.radius.calc_percents(box.width, box.height);
    for (std::size_t i = 0; i < paint.shadows.size(); ++i)
        paint::shadow(paint.shadows[i], borders, box, paint.colors[i],
                      [&](Command command) { out.push_back(std::move(command)); });
}

struct RoundedPaint {
    litehtml::borders borders;
    litehtml::css_border_radius radius;
    [[nodiscard]] litehtml::borders resolve(Box box, SplitSides sides = {}) const {
        auto out = borders;
        auto& r = out.radius = radius.calc_percents(box.width, box.height);
        if (!sides.left) {
            out.left.width = 0;
            r.top_left_x = r.top_left_y = r.bottom_left_x = r.bottom_left_y = 0;
        }
        if (!sides.right) {
            out.right.width = 0;
            r.top_right_x = r.top_right_y = r.bottom_right_x = r.bottom_right_y = 0;
        }
        if (!sides.top) {
            out.top.width = 0;
            r.top_left_x = r.top_left_y = r.top_right_x = r.top_right_y = 0;
        }
        if (!sides.bottom) {
            out.bottom.width = 0;
            r.bottom_left_x = r.bottom_left_y = r.bottom_right_x = r.bottom_right_y = 0;
        }
        return out;
    }
};

RoundedRef read_rounded(const litehtml::element& element) {
    auto out = std::make_shared<RoundedPaint>();
    out->borders = used_borders(element.css().get_borders());
    out->radius = element.css().get_borders().radius;
    if (!paint::rounded(paint::radii(out->resolve({0, 0, 1000, 1000}).radius))) return {};
    return out;
}

static void add_padding(litehtml::borders& borders, const litehtml::css_margins& p, float width) {
    borders.left.width += p.left.calc_percent(width);
    borders.right.width += p.right.calc_percent(width);
    borders.top.width += p.top.calc_percent(width);
    borders.bottom.width += p.bottom.calc_percent(width);
}

RoundedRef read_picture_shape(const litehtml::element& element, float width) {
    if (!read_rounded(element)) return {};
    auto out = std::make_shared<RoundedPaint>();
    out->borders = used_borders(element.css().get_borders());
    out->radius = element.css().get_borders().radius;
    add_padding(out->borders, element.css().get_padding(), width);
    return out;
}

void paint_picture(Command picture, const RoundedRef& shape, std::vector<Command>& out) {
    if (!shape) return out.push_back(std::move(picture));
    const auto& b = shape->borders;
    const Box box{picture.box.x - b.left.width, picture.box.y - b.top.width,
                  picture.box.width + b.left.width + b.right.width, picture.box.height + b.top.width + b.bottom.width};
    out.push_back(rounded_clip(*shape, box, true));
    out.push_back(std::move(picture));
    out.emplace_back().kind = CommandKind::Restore;
}

RoundedRef read_ground(const litehtml::element& element, float width) {
    const auto& css = element.css();
    const auto& clips = css.get_bg().m_clip;
    if (clips.empty() || clips.back() == litehtml::background_box_border || !css.get_bg().m_color.alpha) return {};
    auto out = std::make_shared<RoundedPaint>();
    out->borders = used_borders(css.get_borders());
    out->radius = css.get_borders().radius;
    if (clips.back() == litehtml::background_box_content) add_padding(out->borders, css.get_padding(), width);
    return out;
}

RoundedRef read_outline(const litehtml::element& element) {
    const auto& css = element.css();
    if (!(css.get_outline().width.val() > 0) || !read_rounded(element)) return {};
    litehtml::css_borders sides;
    sides.left = sides.top = sides.right = sides.bottom = css.get_outline();
    auto out = std::make_shared<RoundedPaint>();
    out->borders = used_borders(sides);
    out->radius = css.get_borders().radius;
    return out;
}

void paint_rounded_outline(const RoundedPaint& paint, Box border_box, Box frame, float reach, std::vector<Command>& out,
                           SplitSides sides) {
    auto borders = paint.resolve(border_box, sides);
    auto& r = borders.radius;
    for (auto* corner : {&r.top_left_x, &r.top_left_y, &r.top_right_x, &r.top_right_y, &r.bottom_right_x,
                         &r.bottom_right_y, &r.bottom_left_x, &r.bottom_left_y})
        if (*corner > 0) *corner = std::max(0.f, float(*corner) + reach);
    paint::borders(borders, frame, [&](Command command) { out.push_back(std::move(command)); });
}

Command rounded_clip(const RoundedPaint& paint, Box border_box, bool padding_box, SplitSides sides) {
    return paint::box_clip(paint.resolve(border_box, sides), border_box, padding_box);
}

void paint_rounded_borders(const RoundedPaint& paint, Box border_box, std::vector<Command>& out, SplitSides sides) {
    paint::borders(paint.resolve(border_box, sides), border_box, [&](Command command) { out.push_back(std::move(command)); });
}

} // namespace bookcore::html::typeset
