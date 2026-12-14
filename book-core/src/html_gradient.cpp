#include "html_gradient.h"
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace bookcore::html::paint {
namespace {
struct Stop { float offset; std::uint32_t color; };
std::uint32_t argb(litehtml::web_color c) {
    return (std::uint32_t(c.alpha)<<24)|(std::uint32_t(c.red)<<16)|(std::uint32_t(c.green)<<8)|c.blue;
}
std::uint32_t mix(std::uint32_t a, std::uint32_t b, float t) {
    t = std::clamp(t, 0.f, 1.f);
    const float aa = float(a >> 24), ab = float(b >> 24), alpha = aa + (ab-aa)*t;
    if (alpha <= 0) return 0;
    auto channel = [&](int shift) {
        const float ca = float((a>>shift)&255)*aa, cb = float((b>>shift)&255)*ab;
        return std::uint32_t(std::clamp(std::round((ca+(cb-ca)*t)/alpha),0.f,255.f));
    };
    return (std::uint32_t(std::round(alpha))<<24)|(channel(16)<<16)|(channel(8)<<8)|channel(0);
}
void append(std::vector<Stop>& out, Stop value) {
    if (out.size() >= 4096) throw std::runtime_error("Gradient stop budget exceeded");
    out.push_back(value);
}
std::uint32_t at(const std::vector<Stop>& stops, float x) {
    auto right = std::upper_bound(stops.begin(), stops.end(), x,
        [](float value, const Stop& s) { return value < s.offset; });
    if (right == stops.begin()) return right->color;
    if (right == stops.end()) return stops.back().color;
    const auto& left = *(right-1);
    return mix(left.color, right->color, (x-left.offset)/(right->offset-left.offset));
}
std::vector<Stop> crop(const std::vector<Stop>& stops, float low, float high) {
    std::vector<Stop> out;
    append(out,{low,at(stops,low)});
    for (auto stop : stops) if (stop.offset >= low && stop.offset <= high) append(out,stop);
    append(out,{high,at(stops,high)});
    return out;
}
std::vector<Stop> repeat_range(const std::vector<Stop>& stops, float high, float period) {
    const double count = std::ceil(double(high)/period)+3;
    if (!std::isfinite(count) || count*stops.size() > 4096)
        throw std::runtime_error("Repeating conic gradient stop budget exceeded");
    const double start = std::floor(-double(stops.front().offset)/period);
    std::vector<Stop> out;
    for (int i=0; i<int(count); ++i)
        for (auto stop : stops) { stop.offset += float((start+i)*period); append(out,stop); }
    return crop(out,0,high);
}
// CSS Images 3: zero period uses evenly spaced original colors, not a loop.
std::uint32_t collapsed_average(const std::vector<Stop>& stops) {
    double alpha=0, channels[3]{};
    for (size_t i=0;i<stops.size();++i) {
        const double weight=(i==0 || i+1==stops.size() ? .5 : 1.)/double(stops.size()-1);
        const auto c=stops[i].color;
        alpha += (c>>24)*weight;
        for (int j=0;j<3;++j) channels[j] += ((c>>(j*8))&255)*(c>>24)*weight;
    }
    if (alpha<=0) return 0;
    std::uint32_t result=std::uint32_t(std::round(alpha))<<24;
    for(int j=0;j<3;++j) result |= std::uint32_t(std::round(channels[j]/alpha))<<(j*8);
    return result;
}
}

std::shared_ptr<Gradient> gradient(const litehtml::background_layer::gradient_base& source,
                                  CommandKind kind, std::array<float,4> geometry) {
    if (source.color_space != litehtml::color_space_none && source.color_space != litehtml::color_space_srgb)
        throw std::runtime_error("Gradient color space not yet supported");
    if (source.color_points.size()<2 || source.color_points.size()>1024)
        throw std::runtime_error("Invalid or excessive gradient stops");
    for(float v:geometry) if (!std::isfinite(v)) throw std::runtime_error("Non-finite gradient geometry");
    std::vector<Stop> stops;
    for (size_t i=0;i<source.color_points.size();++i) {
        const auto& p=source.color_points[i];
        if (!std::isfinite(p.offset)) throw std::runtime_error("Non-finite gradient stop");
        if (i) {
            const auto& prev=source.color_points[i-1];
            const float span=p.offset-prev.offset;
            // Materialize nonlinear hints and premultiplied alpha in portable
            // sRGB stops, rather than relying on a host's alpha interpolation.
            if (span>0 && (prev.hint || prev.color.alpha!=p.color.alpha)) {
                float hint=prev.hint ? std::clamp((*prev.hint-prev.offset)/span,0.f,1.f) : .5f;
                for(int step=1;step<64;++step) {
                    const float x=float(step)/64;
                    const float t=hint<=0 ? 1 : hint>=1 ? 0 : std::pow(x,std::log(.5f)/std::log(hint));
                    append(stops,{prev.offset+x*span,mix(argb(prev.color),argb(p.color),t)});
                }
            }
        }
        append(stops,{p.offset,argb(p.color)});
    }
    auto out=std::make_shared<Gradient>();
    out->geometry=geometry;
    float low=0, high=1;
    if (source.repeating) {
        const float period=stops.back().offset-stops.front().offset;
        if (period<=0) {
            const auto average=collapsed_average(stops);
            out->offsets={0,1}; out->colors={average,average};
            if(kind==CommandKind::RadialGradient) out->geometry[2]=out->geometry[3]=1;
            return out;
        }
        if (kind==CommandKind::LinearGradient) {
            low=stops.front().offset; high=stops.back().offset; out->repeat=true;
        } else if(kind==CommandKind::RadialGradient) {
            high=period; stops=repeat_range(stops,high,period); out->repeat=true;
        } else stops=repeat_range(stops,1,period);
    } else if(kind==CommandKind::LinearGradient) {
        low=std::min(0.f,stops.front().offset); high=std::max(1.f,stops.back().offset);
    } else if(kind==CommandKind::RadialGradient) high=std::max(1.f,stops.back().offset);
    stops=crop(stops,low,high);
    const float span=high-low;
    if (!std::isfinite(span) || span<=0) throw std::runtime_error("Invalid gradient interval");
    if (kind==CommandKind::LinearGradient) {
        const float dx=geometry[2]-geometry[0],dy=geometry[3]-geometry[1];
        out->geometry={geometry[0]+dx*low,geometry[1]+dy*low,geometry[0]+dx*high,geometry[1]+dy*high};
    } else if(kind==CommandKind::RadialGradient) {
        out->geometry[2]*=high; out->geometry[3]*=high;
        if(out->geometry[2]<=0 || out->geometry[3]<=0)
            throw std::runtime_error("Degenerate radial gradient not yet supported");
    }
    for(float v:out->geometry) if(!std::isfinite(v)) throw std::runtime_error("Gradient geometry overflow");
    for(const auto& s:stops) { out->offsets.push_back(std::clamp((s.offset-low)/span,0.f,1.f)); out->colors.push_back(s.color); }
    return out;
}
}
