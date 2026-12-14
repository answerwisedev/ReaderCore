#include "html_paint.h"
#include <algorithm>
#include <cmath>

namespace bookcore::html::paint {
namespace {
using Path = std::vector<float>;
using Insets = std::array<float, 4>; // top, right, bottom, left
constexpr float K = 0.5522847498307936f;
Box box(const litehtml::position& p) { return {p.x, p.y, p.width, p.height}; }
Radii normalize(Box b, Radii r) {
    for (auto& v : r) v = std::isfinite(v) ? std::max(0.f, v) : 0;
    // If either radius of a corner is zero, that corner is square.
    for (int i = 0; i < 8; i += 2) if (!r[i] || !r[i+1]) r[i] = r[i+1] = 0;
    float factor = 1;
    auto limit = [&](float length, float sum) { if (sum > 0) factor = std::min(factor, std::max(0.f, length) / sum); };
    limit(b.width, r[0] + r[2]); limit(b.width, r[6] + r[4]);
    limit(b.height, r[1] + r[7]); limit(b.height, r[3] + r[5]);
    for (auto& v : r) v *= factor;
    return r;
}
Box inset(Box b, Insets v) {
    return {b.x + v[3], b.y + v[0], std::max(0.f, b.width - v[3] - v[1]), std::max(0.f, b.height - v[0] - v[2])};
}
Insets scaled(Insets in, float scale) { for (auto& v : in) v *= scale; return in; }
Radii inner_radii(Radii r, Insets v) {
    r[0] -= v[3]; r[1] -= v[0]; r[2] -= v[1]; r[3] -= v[0];
    r[4] -= v[1]; r[5] -= v[2]; r[6] -= v[3]; r[7] -= v[2];
    for (auto& n : r) n = std::max(0.f, n);
    return r;
}
Path rounded_rect(Box b, Radii r) {
    if (b.width <= 0 || b.height <= 0) return {};
    r = normalize(b, r);
    const float l = b.x, t = b.y, right = l + b.width, bottom = t + b.height;
    // Most code spans/table cells are square. Avoid emitting degenerate cubics
    // (and their JNI payload/Path construction) for those ordinary rectangles.
    if (!rounded(r)) return {0,l,t,1,right,t,1,right,bottom,1,l,bottom,3};
    return {0, l+r[0],t, 1,right-r[2],t,
        2,right-r[2]+K*r[2],t, right,t+r[3]-K*r[3], right,t+r[3],
        1,right,bottom-r[5],
        2,right,bottom-r[5]+K*r[5], right-r[4]+K*r[4],bottom, right-r[4],bottom,
        1,l+r[6],bottom,
        2,l+r[6]-K*r[6],bottom, l,bottom-r[7]+K*r[7], l,bottom-r[7],
        1,l,t+r[1],
        2,l,t+r[1]-K*r[1], l+r[0]-K*r[0],t, l+r[0],t, 3};
}
Path ring(Box b, Radii r, Insets widths, float start = 0, float end = 1) {
    auto outer = scaled(widths, start), inner = scaled(widths, end);
    auto path = rounded_rect(inset(b, outer), inner_radii(r, outer));
    auto inside = rounded_rect(inset(b, inner), inner_radii(r, inner));
    path.insert(path.end(), inside.begin(), inside.end());
    return path;
}
std::uint32_t color(litehtml::web_color c) {
    return (std::uint32_t(c.alpha) << 24) | (std::uint32_t(c.red) << 16) | (std::uint32_t(c.green) << 8) | c.blue;
}
std::uint32_t shade(std::uint32_t c, bool light) {
    auto channel = [light](unsigned value) { return light ? value + (255 - value) / 3 : value * 2 / 3; };
    return (c & 0xff000000) | (channel((c >> 16) & 255) << 16) | (channel((c >> 8) & 255) << 8) | channel(c & 255);
}
Command shape(CommandKind kind, Box bounds, Path path, std::uint32_t color = 0) {
    Command out{}; out.kind = kind; out.box = bounds; out.path = std::move(path); out.color = color;
    return out;
}
}
Radii radii(const litehtml::border_radiuses& v) {
    return {v.top_left_x,v.top_left_y,v.top_right_x,v.top_right_y,v.bottom_right_x,v.bottom_right_y,v.bottom_left_x,v.bottom_left_y};
}
bool rounded(const Radii& r) {
    for (int i = 0; i < 8; i += 2) if (r[i] > 0 && r[i+1] > 0) return true;
    return false;
}
Command clip(Box b, Radii r) {
    return shape(rounded(r) ? CommandKind::ClipPath : CommandKind::Clip, b,
                 rounded(r) ? rounded_rect(b, r) : Path{});
}
Command background_clip(const litehtml::background_layer& layer) {
    const auto outer = box(layer.border_box), inner = box(layer.clip_box);
    auto r = normalize(outer, radii(layer.border_radius));
    const Insets in{inner.y-outer.y, outer.x+outer.width-inner.x-inner.width,
                    outer.y+outer.height-inner.y-inner.height, inner.x-outer.x};
    return clip(inner, inner_radii(r, in));
}
void shadow(const litehtml::css_shadow& s, const litehtml::borders& b, Box bounds,
            std::uint32_t color, const Sink& emit) {
    const Insets edges{b.top.width,b.right.width,b.bottom.width,b.left.width};
    auto radius=normalize(bounds,radii(b.radius));
    if(s.inset) { bounds=inset(bounds,edges); radius=normalize(bounds,inner_radii(radius,edges)); }
    if(bounds.width<=0 || bounds.height<=0) return;
    const auto original=rounded_rect(bounds,radius);
    const float spread=s.inset ? -s.spread.val() : s.spread.val();
    Box caster{bounds.x-spread+s.x.val(),bounds.y-spread+s.y.val(),
               std::max(0.f,bounds.width+2*spread),std::max(0.f,bounds.height+2*spread)};
    for(auto& r : radius) {
        float addition=spread;
        if(spread>0 && r<spread) { const float ratio=r/spread-1; addition*=1+ratio*ratio*ratio; }
        r=std::max(0.f,r+addition);
    }
    auto path=rounded_rect(caster,radius);
    const float pad=std::ceil(1.5f*s.blur.val()+2);
    Box ink{caster.x-pad,caster.y-pad,caster.width+2*pad,caster.height+2*pad};
    Path clipping;
    if(s.inset) {
        // A finite exterior surrounding both the padding box and translated
        // hole approximates the infinite opaque exterior past 3 sigma.
        const float left=std::min(bounds.x,caster.x)-pad;
        const float top=std::min(bounds.y,caster.y)-pad;
        const float right=std::max(bounds.x+bounds.width,caster.x+caster.width)+pad;
        const float bottom=std::max(bounds.y+bounds.height,caster.y+caster.height)+pad;
        auto exterior=rounded_rect({left,top,right-left,bottom-top},{});
        exterior.insert(exterior.end(),path.begin(),path.end());
        path=std::move(exterior); ink=bounds; clipping=original;
    } else {
        if(path.empty()) return; // Negative spread can completely collapse the caster.
        // Knock out the original border box even if its background is transparent.
        clipping=rounded_rect(ink,{});
        clipping.insert(clipping.end(),original.begin(),original.end());
    }
    emit(shape(CommandKind::ClipPath,ink,std::move(clipping)));
    auto command=shape(CommandKind::BoxShadow,ink,std::move(path),color);
    command.blur_radius=s.blur.val();
    emit(std::move(command));
    emit(shape(CommandKind::Restore,{},{}));
}
void borders(const litehtml::borders& b, Box bounds, const Sink& emit) {
    using namespace litehtml;
    if (bounds.width <= 0 || bounds.height <= 0) return;
    const std::array<border,4> edges{b.top,b.right,b.bottom,b.left};
    const Insets widths{b.top.width,b.right.width,b.bottom.width,b.left.width};
    const Radii r = normalize(bounds, radii(b.radius));
    const Box inner = inset(bounds, widths);
    const Path outline = ring(bounds, r, widths);
    const auto restore = [&] { emit(shape(CommandKind::Restore, {}, {})); };
    const auto fill = [&](Path path, std::uint32_t c) { emit(shape(CommandKind::FillPath, bounds, std::move(path), c)); };
    const bool uniform = std::all_of(edges.begin(), edges.end(), [&](const border& e) {
        return e.style == b.top.style && color(e.color) == color(b.top.color) && e.width == b.top.width;
    });
    const float l=bounds.x, t=bounds.y, right=l+bounds.width, bottom=t+bounds.height;
    const float il=inner.x, it=inner.y, ir=il+inner.width, ib=it+inner.height;
    const std::array<Path,4> wedges{{
        {0,l,t,1,right,t,1,ir,it,1,il,it,3},
        {0,right,t,1,right,bottom,1,ir,ib,1,ir,it,3},
        {0,right,bottom,1,l,bottom,1,il,ib,1,ir,ib,3},
        {0,l,bottom,1,l,t,1,il,it,1,il,ib,3}
    }};
    for (int side = 0; side < 4; ++side) {
        const auto& e = edges[side];
        if (e.width <= 0 || e.style == border_style_none || e.style == border_style_hidden || !e.color.alpha) continue;
        const bool three_d = e.style >= border_style_groove;
        const bool whole = uniform && !three_d;
        if (whole && side != 0) break;
        if (!whole) emit(shape(CommandKind::ClipPath, bounds, wedges[side]));
        auto c = color(e.color);
        switch (e.style) {
        case border_style_double:
            fill(ring(bounds,r,widths,0,1.f/3),c); fill(ring(bounds,r,widths,2.f/3,1),c);
            break;
        case border_style_dotted: case border_style_dashed: {
            emit(shape(CommandKind::ClipPath,bounds,outline));
            auto half = scaled(widths,.5f);
            auto stroke = shape(CommandKind::StrokePath,bounds,rounded_rect(inset(bounds,half),inner_radii(r,half)),c);
            stroke.stroke_width = e.width;
            stroke.round_caps = e.style == border_style_dotted;
            stroke.dashes = stroke.round_caps ? std::vector<float>{0,2*e.width} : std::vector<float>{3*e.width,3*e.width};
            emit(std::move(stroke)); restore();
            break;
        }
        case border_style_inset: case border_style_outset: {
            bool light = side == 1 || side == 2;
            if (e.style == border_style_outset) light = !light;
            fill(outline,shade(c,light)); break;
        }
        case border_style_groove: case border_style_ridge: {
            bool light = side == 1 || side == 2;
            if (e.style == border_style_ridge) light = !light;
            fill(ring(bounds,r,widths,0,.5f),shade(c,light));
            fill(ring(bounds,r,widths,.5f,1),shade(c,!light)); break;
        }
        default: fill(outline,c); break;
        }
        if (!whole) restore();
    }
}
}
