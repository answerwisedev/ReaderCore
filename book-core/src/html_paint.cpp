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
Command shape(CommandKind kind, Box bounds, Path path, std::uint32_t color = 0) {
    Command out{}; out.kind = kind; out.box = bounds; out.path = std::move(path); out.color = color;
    return out;
}
}
std::uint32_t shade(std::uint32_t c, bool light) {
    auto channel = [light](unsigned value) { return light ? value + (255 - value) / 3 : value * 2 / 3; };
    return (c & 0xff000000) | (channel((c >> 16) & 255) << 16) | (channel((c >> 8) & 255) << 8) | channel(c & 255);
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
Command box_clip(const litehtml::borders& b, Box border_box, bool padding_box) {
    const auto r = normalize(border_box, radii(b.radius));
    if (!padding_box) return clip(border_box, r);
    const Insets in{b.top.width, b.right.width, b.bottom.width, b.left.width};
    return clip(inset(border_box, in), inner_radii(r, in));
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
            stroke.dashes = stroke.round_caps ? std::vector<float>{0,2*e.width} :
                e.width >= 3 ? std::vector<float>{2*e.width,e.width} : std::vector<float>{3*e.width,2*e.width};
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

void border_image(const litehtml::border_image& image, const std::string& path, Box intrinsic,
                  std::array<float, 4> widths, Box border_box, const Sink& emit, const Warn& warn) {
    float sw = intrinsic.width, sh = intrinsic.height;
    if (!(sw > 0 && sh > 0) || !std::isfinite(sw) || !std::isfinite(sh)) {
        warn("Border image has no usable intrinsic size"); return;
    }
    auto slice = [](const litehtml::css_length& value, float extent) {
        return std::clamp(value.units() == litehtml::css_units_percentage ?
            float(value.calc_percent(extent)) : value.val(), 0.f, extent);
    };
    float st=slice(image.slice[0],sh), sr=slice(image.slice[1],sw);
    float sb=slice(image.slice[2],sh), sl=slice(image.slice[3],sw);
    if (sl+sr > sw && sl+sr > 0) { const float k=sw/(sl+sr); sl*=k; sr*=k; }
    if (st+sb > sh && st+sb > 0) { const float k=sh/(st+sb); st*=k; sb*=k; }

    const float border_widths[4]={widths[0],widths[1],widths[2],widths[3]};
    auto outset=[&](int side) {
        const auto& value=image.outset[side];
        return std::max(0.f,value.units()==litehtml::css_units_none ?
            value.val()*border_widths[side] : value.val());
    };
    const float ot=outset(0), oright=outset(1), ob=outset(2), ol=outset(3);
    const Box p={border_box.x-ol,border_box.y-ot,
        border_box.width+ol+oright,border_box.height+ot+ob};
    auto image_width=[&](int side, float extent, float natural) {
        const auto& value=image.width[side];
        if(value.is_predefined()) return natural;
        if(value.units()==litehtml::css_units_none) return value.val()*border_widths[side];
        if(value.units()==litehtml::css_units_percentage) return float(value.calc_percent(extent));
        return value.val();
    };
    float dt=std::max(0.f,image_width(0,p.height,st));
    float dr=std::max(0.f,image_width(1,p.width,sr));
    float db=std::max(0.f,image_width(2,p.height,sb));
    float dl=std::max(0.f,image_width(3,p.width,sl));
    float overlap=1.f;
    if(dl+dr>0) overlap=std::min(overlap,p.width/(dl+dr));
    if(dt+db>0) overlap=std::min(overlap,p.height/(dt+db));
    if(overlap<1.f) { dl*=overlap; dr*=overlap; dt*=overlap; db*=overlap; }
    const float xs[4]={p.x,p.x+dl,p.x+p.width-dr,p.x+p.width};
    const float ys[4]={p.y,p.y+dt,p.y+p.height-db,p.y+p.height};
    const float sx[4]={0,sl,sw-sr,sw};
    const float sy[4]={0,st,sh-sb,sh};
    auto piece=[&](float x0,float y0,float x1,float y1,float u0,float v0,float u1,float v1) {
        if (!(x1>x0 && y1>y0 && u1>u0 && v1>v0)) return;
        Command command{}; command.kind=CommandKind::ImageSlice;
        command.box={x0,y0,x1-x0,y1-y0}; command.text=path;
        command.image_source={u0/sw,v0/sh,(u1-u0)/sw,(v1-v0)/sh};
        emit(std::move(command));
    };
    // Corners never repeat.
    piece(xs[0],ys[0],xs[1],ys[1],sx[0],sy[0],sx[1],sy[1]);
    piece(xs[2],ys[0],xs[3],ys[1],sx[2],sy[0],sx[3],sy[1]);
    piece(xs[2],ys[2],xs[3],ys[3],sx[2],sy[2],sx[3],sy[3]);
    piece(xs[0],ys[2],xs[1],ys[3],sx[0],sy[2],sx[1],sy[3]);

    auto strip=[&](bool horizontal, litehtml::border_image_repeat mode,
                   float x0,float y0,float x1,float y1,float u0,float v0,float u1,float v1) {
        const float length=horizontal ? x1-x0 : y1-y0;
        const float cross=horizontal ? y1-y0 : x1-x0;
        const float source_length=horizontal ? u1-u0 : v1-v0;
        const float source_cross=horizontal ? v1-v0 : u1-u0;
        if (!(length>0 && cross>0 && source_length>0 && source_cross>0)) return;
        if (mode==litehtml::border_image_stretch) { piece(x0,y0,x1,y1,u0,v0,u1,v1); return; }
        float natural=source_length*cross/source_cross;
        if (!(natural>0) || !std::isfinite(natural)) { piece(x0,y0,x1,y1,u0,v0,u1,v1); return; }
        int count=1; float tile=natural, gap=0, start=0;
        if (mode==litehtml::border_image_round) {
            count=std::max(1,int(std::round(length/natural))); tile=length/count;
        } else if (mode==litehtml::border_image_space) {
            count=std::max(1,int(std::floor(length/natural)));
            if (count==1) start=(length-natural)/2;
            else gap=(length-count*natural)/(count-1);
        } else {
            count=std::max(1,int(std::ceil(length/natural))+1);
            start=(length-count*natural)/2;
        }
        if (count>4096) { warn("Border image tile budget exceeded"); return; }
        for(int i=0;i<count;++i) {
            const float a=start+i*(tile+gap), b=a+tile;
            const float ca=std::max(0.f,a), cb=std::min(length,b);
            if (!(cb>ca)) continue;
            const float q0=(ca-a)/tile, q1=(cb-a)/tile;
            if(horizontal) piece(x0+ca,y0,x0+cb,y1,u0+q0*(u1-u0),v0,u0+q1*(u1-u0),v1);
            else piece(x0,y0+ca,x1,y0+cb,u0,v0+q0*(v1-v0),u1,v0+q1*(v1-v0));
        }
    };
    strip(true,image.repeat_x,xs[1],ys[0],xs[2],ys[1],sx[1],sy[0],sx[2],sy[1]);
    strip(true,image.repeat_x,xs[1],ys[2],xs[2],ys[3],sx[1],sy[2],sx[2],sy[3]);
    strip(false,image.repeat_y,xs[0],ys[1],xs[1],ys[2],sx[0],sy[1],sx[1],sy[2]);
    strip(false,image.repeat_y,xs[2],ys[1],xs[3],ys[2],sx[2],sy[1],sx[3],sy[2]);
    if(image.fill) {
        if(image.repeat_x!=litehtml::border_image_stretch || image.repeat_y!=litehtml::border_image_stretch)
            warn("Repeated border-image center currently stretches");
        piece(xs[1],ys[1],xs[2],ys[2],sx[1],sy[1],sx[2],sy[2]);
    }
}

}
