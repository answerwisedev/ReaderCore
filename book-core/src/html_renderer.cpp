#include "book/core/html_renderer.h"
#include <ft2build.h>
#include FT_FREETYPE_H
#include <map>
#include <cstring>

#include <plutovg.h>
#include FT_OUTLINE_H

#include <algorithm>
#include <cmath>
#include <fstream>
#include <numbers>
#include <stdexcept>

namespace bookcore::html {
namespace {
using namespace bookcore::html;
using K = CommandKind;
using Surface = std::unique_ptr<plutovg_surface_t, decltype(&plutovg_surface_destroy)>;
using Canvas = std::unique_ptr<plutovg_canvas_t, decltype(&plutovg_canvas_destroy)>;

Canvas canvas(int width, int height) {
    Surface surface(plutovg_surface_create(width, height), plutovg_surface_destroy);
    if (!surface) throw std::runtime_error("Cannot create drawing surface");
    Canvas result(plutovg_canvas_create(surface.get()), plutovg_canvas_destroy);
    if (!result) throw std::runtime_error("Cannot create drawing context");
    return result;
}

void clip(plutovg_canvas_t* ctx, const Box& b) {
    plutovg_canvas_clip_rect(ctx, b.x, b.y, b.width, b.height);
}

void color(plutovg_canvas_t* ctx, std::uint32_t argb) {
    plutovg_color_t ink;
    plutovg_color_init_argb32(&ink, argb);
    plutovg_canvas_set_color(ctx, &ink);
}

// Adjacent pages must agree which device pixel owns their shared edge.
// Snap only ink and clips coincident with the trim. Keep glyphs, gradients
// and the interior of the artwork in the original uniform transform.
struct FixedPage {
    PaintFonts& platform;
    Box destination, clip;
    float scale;

    float edge(float value, float origin, float length) const {
        const auto mapped = value * scale;
        if (std::abs(mapped) < 1.f / 64) return (std::round(origin) - origin) / scale;
        if (std::abs(mapped - length) < 1.f / 64) return (std::round(origin + length) - origin) / scale;
        return value;
    }
    float x(float value) const { return edge(value, destination.x, destination.width); }
    float y(float value) const { return edge(value, destination.y, destination.height); }

    Box align(const Box& b) const {
        const float left = x(b.x), top = y(b.y);
        return {left, top, std::max(0.f, x(b.x + b.width) - left), std::max(0.f, y(b.y + b.height) - top)};
    }
};

void path(plutovg_canvas_t* ctx, const std::vector<float>& ops, const FixedPage* fixed = nullptr) {
    plutovg_canvas_set_fill_rule(ctx, PLUTOVG_FILL_RULE_EVEN_ODD);
    const auto x = [&](float v) { return fixed ? fixed->x(v) : v; };
    const auto y = [&](float v) { return fixed ? fixed->y(v) : v; };
    for (std::size_t i = 0; i < ops.size();) {
        const auto op = ops[i++];
        const auto* v = ops.data() + i;
        const auto remaining = ops.size() - i;
        if (op == 0 && remaining >= 2) {
            plutovg_canvas_move_to(ctx, x(v[0]), y(v[1]));
            i += 2;
        } else if (op == 1 && remaining >= 2) {
            plutovg_canvas_line_to(ctx, x(v[0]), y(v[1]));
            i += 2;
        } else if (op == 2 && remaining >= 6) {
            plutovg_canvas_cubic_to(ctx, x(v[0]), y(v[1]), x(v[2]), y(v[3]), x(v[4]), y(v[5]));
            i += 6;
        } else if (op == 3) {
            plutovg_canvas_close_path(ctx);
        } else throw std::runtime_error("Invalid display-list path");
    }
}

// FreeType paths use a y-up baseline. Keep the positions computed by the
// shaper, including offsets of combining marks and contextual substitutions.
struct Outline {
    plutovg_path_t* path;
    float x, y;
    float px(const FT_Vector* v) const { return x + v->x / 64.f; }
    float py(const FT_Vector* v) const { return y - v->y / 64.f; }
};

const FT_Outline_Funcs outline_ops{
    [](const FT_Vector* p, void* data) {
        auto& o = *static_cast<Outline*>(data);
        plutovg_path_move_to(o.path, o.px(p), o.py(p));
        return 0;
    },
    [](const FT_Vector* p, void* data) {
        auto& o = *static_cast<Outline*>(data);
        plutovg_path_line_to(o.path, o.px(p), o.py(p));
        return 0;
    },
    [](const FT_Vector* a, const FT_Vector* p, void* data) {
        auto& o = *static_cast<Outline*>(data);
        plutovg_path_quad_to(o.path, o.px(a), o.py(a), o.px(p), o.py(p));
        return 0;
    },
    [](const FT_Vector* a, const FT_Vector* b, const FT_Vector* p, void* data) {
        auto& o = *static_cast<Outline*>(data);
        plutovg_path_cubic_to(o.path, o.px(a), o.py(a), o.px(b), o.py(b), o.px(p), o.py(p));
        return 0;
    }, 0, 0
};

struct GlyphPath {
    std::unique_ptr<plutovg_path_t, decltype(&plutovg_path_destroy)> path{
        plutovg_path_create(), plutovg_path_destroy};
    float left, right;
};

// PlutoVG rescans the entire outline when a complex fill overflows its
// rasterizer's cell pool. Split only where the two halves occupy disjoint
// device pixel columns. A later combining mark may extend back across several
// glyphs, so checking just the next glyph would change the nonzero fill.
void fill_glyphs(plutovg_canvas_t* ctx, std::vector<GlyphPath>& paths) {
    for (std::size_t i = paths.size(); i > 1; --i)
        paths[i - 2].left = std::min(paths[i - 2].left, paths[i - 1].left);
    float right = paths.front().right;
    for (std::size_t i = 0; i < paths.size(); ++i) {
        plutovg_canvas_add_path(ctx, paths[i].path.get());
        right = std::max(right, paths[i].right);
        if (i + 1 == paths.size() || right < paths[i + 1].left)
            plutovg_canvas_fill(ctx);
    }
}

void draw_text(plutovg_canvas_t* ctx, const Command& command, PaintFonts& platform,
               bool allow_batches = false) {
    if (command.text.empty()) return;
    if (!command.shaped_text) throw std::runtime_error("Text command has no glyph data");
    if (command.text_axis == TextAxis::VerticalSideways || command.text_axis == TextAxis::VerticalCombined ||
        command.text_axis == TextAxis::MathStretch) {
        plutovg_canvas_translate(ctx, command.text_x, command.text_baseline);
        if (command.text_axis == TextAxis::VerticalSideways) {
            plutovg_canvas_rotate(ctx, std::numbers::pi_v<float> / 2);
        } else {
            // Both transforms keep horizontal shaping. Scale the glyph
            // outlines and their pen offsets about the supplied baseline.
            if (!(command.text_scale_x > 0) || !std::isfinite(command.text_scale_x))
                throw std::runtime_error("Invalid horizontal glyph scale");
            plutovg_canvas_scale(ctx, command.text_scale_x, 1);
        }
        plutovg_canvas_translate(ctx, -command.text_x, -command.text_baseline);
    }
    const auto& shape = *command.shaped_text;
    plutovg_canvas_set_fill_rule(ctx, PLUTOVG_FILL_RULE_NON_ZERO);
    plutovg_matrix_t matrix;
    plutovg_canvas_get_matrix(ctx, &matrix);
    // Keep short runs allocation-free and cap temporary per-glyph paths.
    // Opacity groups, shadows and transformed text retain the single fill.
    const bool batch = allow_batches && (command.color >> 24) == 255 &&
        command.text_axis == TextAxis::Horizontal && shape.runs.size() == 1 &&
        !shape.runs.front().right_to_left && shape.runs.front().glyphs.size() >= 4 &&
        shape.runs.front().glyphs.size() <= 2048 &&
        matrix.a == 1 && matrix.b == 0 && matrix.c == 0 && matrix.d == 1;
    std::vector<GlyphPath> paths;
    if (batch) paths.reserve(shape.runs.front().glyphs.size());
    auto* path = plutovg_canvas_get_path(ctx);
    for (const auto& run : shape.runs) {
        FT_Face face = platform.face(run.font);
        if (!face || FT_Set_Char_Size(face, 0, std::lround(shape.font_size * 64), 72, 72))
            throw std::runtime_error("Cannot select glyph face or size");
        for (const auto& glyph : run.glyphs) {
            if (FT_Load_Glyph(face, glyph.id, FT_LOAD_NO_HINTING | FT_LOAD_NO_BITMAP) ||
                face->glyph->format != FT_GLYPH_FORMAT_OUTLINE)
                throw std::runtime_error("The reference renderer requires outline glyphs");
            Outline pen{path, command.text_x + command.text_offset_x + glyph.x,
                         command.text_baseline + glyph.y};
            if (batch) {
                if (!face->glyph->outline.n_points) continue;
                auto& item = paths.emplace_back();
                if (!item.path) throw std::runtime_error("Cannot create glyph path");
                pen.path = item.path.get();
                FT_BBox box;
                FT_Outline_Get_CBox(&face->glyph->outline, &box);
                // Include all control points and one 26.6 quantization step.
                // Floor handles negative origins and fractional translations.
                item.left = std::floor(pen.x + box.xMin / 64.f + matrix.e - 1.f / 64);
                item.right = std::floor(pen.x + box.xMax / 64.f + matrix.e + 1.f / 64);
            }
            if (FT_Outline_Decompose(&face->glyph->outline, &outline_ops, &pen))
                throw std::runtime_error("Invalid glyph outline");
        }
    }
    if (paths.empty()) plutovg_canvas_fill(ctx);
    else fill_glyphs(ctx, paths);
}

void texture(plutovg_canvas_t* ctx, bookcore::svg::Raster& image, const Box& target) {
    if (image.width <= 0 || image.height <= 0 || image.width > 16384 || image.height > 16384 ||
        image.pixels.size() != std::size_t(image.width) * image.height)
        throw std::invalid_argument("Invalid raster dimensions or storage");
    Surface surface(plutovg_surface_create_for_data(
        reinterpret_cast<unsigned char*>(image.pixels.data()), image.width, image.height,
        image.width * 4), plutovg_surface_destroy);
    if (!surface) throw std::runtime_error("Invalid texture surface");
    plutovg_matrix_t matrix;
    plutovg_matrix_init(&matrix, target.width / image.width, 0, 0,
                        target.height / image.height, target.x, target.y);
    plutovg_canvas_save(ctx);
    plutovg_canvas_set_texture(ctx, surface.get(), PLUTOVG_TEXTURE_TYPE_PLAIN, 1, &matrix);
    plutovg_canvas_fill_rect(ctx, target.x, target.y, target.width, target.height);
    plutovg_canvas_restore(ctx);
}

void gradient(plutovg_canvas_t* ctx, const Command& c, const Box& area) {
    const auto& g = *c.gradient;
    const auto& b = c.box;
    const auto& v = g.geometry;
    std::vector<plutovg_gradient_stop_t> stops(g.offsets.size());
    for (std::size_t i = 0; i < stops.size(); ++i) {
        stops[i].offset = g.offsets[i];
        plutovg_color_init_argb32(&stops[i].color, g.colors.at(i));
    }
    const auto spread = g.repeat ? PLUTOVG_SPREAD_METHOD_REPEAT : PLUTOVG_SPREAD_METHOD_PAD;
    if (c.kind == K::LinearGradient) {
        plutovg_canvas_set_linear_gradient(ctx, b.x + v[0], b.y + v[1], b.x + v[2], b.y + v[3],
                                          spread, stops.data(), static_cast<int>(stops.size()), nullptr);
    } else {
        plutovg_matrix_t matrix;
        plutovg_matrix_init(&matrix, v[2], 0, 0, v[3], b.x + v[0], b.y + v[1]);
        plutovg_canvas_set_radial_gradient(ctx, 0, 0, 1, 0, 0, 0, spread, stops.data(),
                                          static_cast<int>(stops.size()), &matrix);
    }
    plutovg_canvas_fill_rect(ctx, area.x, area.y, area.width, area.height);
}

void draw_path(plutovg_canvas_t* ctx, const Command& c, const FixedPage* fixed = nullptr) {
    path(ctx, c.path, fixed);
    if (c.stroke_width > 0) {
        plutovg_canvas_set_line_width(ctx, c.stroke_width);
        if (c.round_caps) plutovg_canvas_set_line_cap(ctx, PLUTOVG_LINE_CAP_ROUND);
        if (!c.dashes.empty())
            plutovg_canvas_set_dash(ctx, 0, c.dashes.data(), static_cast<int>(c.dashes.size()));
        plutovg_canvas_stroke(ctx);
    } else plutovg_canvas_fill(ctx);
}

// The core has expanded repeating conics into one turn. At a hard stop take
// the last color at that offset. PlutoVG surfaces store premultiplied ARGB.
std::uint32_t conic_color(const Gradient& g, double t) {
    const auto it = std::upper_bound(g.offsets.begin(), g.offsets.end(), t);
    const auto hi = std::min<std::size_t>(it - g.offsets.begin(), g.offsets.size() - 1);
    const auto lo = it == g.offsets.begin() || it == g.offsets.end() ? hi : hi - 1;
    const double mix = lo == hi ? 0 : (t - g.offsets[lo]) / (g.offsets[hi] - g.offsets[lo]);
    const auto a = g.colors[lo], b = g.colors[hi];
    const double wa = (a >> 24) * (1 - mix), wb = (b >> 24) * mix;
    auto channel = [&](int shift) {
        return std::uint32_t((wa * ((a >> shift) & 255) + wb * ((b >> shift) & 255)) / 255 + .5);
    };
    return (std::uint32_t(wa + wb + .5) << 24) | (channel(16) << 16) | (channel(8) << 8) | channel(0);
}

std::uint32_t* row(plutovg_surface_t* surface, int y) {
    return reinterpret_cast<std::uint32_t*>(plutovg_surface_get_data(surface)
        + y * plutovg_surface_get_stride(surface));
}

void conic(plutovg_surface_t* surface, const Gradient& g, double cx, double cy) {
    if (g.offsets.empty() || g.offsets.size() != g.colors.size())
        throw std::runtime_error("Invalid conic gradient stops");
    const double rotation = std::fmod(g.geometry[2], 360.) / 360.;
    const int w = plutovg_surface_get_width(surface), h = plutovg_surface_get_height(surface);
    for (int y = 0; y < h; ++y) {
        auto* pixels = row(surface, y);
        for (int x = 0; x < w; ++x) {
            // CSS angles start at twelve o'clock, increasing clockwise.
            const double t = std::atan2(x + .5 - cx, cy - y - .5) / (2 * std::numbers::pi) - rotation;
            pixels[x] = conic_color(g, t - std::floor(t));
        }
    }
}

// Three separable box passes approximate a Gaussian. Give each edge sample
// fractional weight so every pass has variance sigma^2 / 3 even for subpixel
// shadows. A sliding sum keeps the cost per pixel independent of blur radius.
struct Blur {
    int radius;
    double edge;
    explicit Blur(double sigma) {
        const double variance = sigma * sigma;
        radius = int((std::sqrt(1 + 4 * variance) - 1) / 2);
        const int r = radius;
        edge = (2 * r + 1) * (variance - r * (r + 1)) / (6 * (r + 1) * (r + 1) - 2 * variance);
    }
    int padding() const { return 3 * (radius + 1); }

    void line(std::vector<float>& src, std::vector<float>& dst, int n) const {
        const double scale = 1 / (2 * radius + 1 + 2 * edge);
        for (int pass = 0; pass < 3; ++pass) {
            double sum = 0;
            for (int i = 0; i <= radius; ++i) sum += src[i];
            for (int i = 0; i < n; ++i) {
                const double left = i > radius ? src[i - radius - 1] : 0;
                const double right = i + radius + 1 < n ? src[i + radius + 1] : 0;
                dst[i] = float((sum + (left + right) * edge) * scale);
                sum += right;
                if (i >= radius) sum -= src[i - radius];
            }
            src.swap(dst);
        }
    }

    void apply(plutovg_surface_t* surface, std::uint32_t argb) const {
        const int w = plutovg_surface_get_width(surface), h = plutovg_surface_get_height(surface);
        std::vector<float> alpha(w * h), src(std::max(w, h)), dst(src.size());
        for (int y = 0; y < h; ++y) {
            const auto* pixels = row(surface, y);
            for (int x = 0; x < w; ++x) src[x] = float(pixels[x] >> 24);
            line(src, dst, w);
            std::copy_n(src.begin(), w, alpha.begin() + y * w);
        }
        // Colorize only once, after blurring the opaque mask.
        auto* pixels = row(surface, 0);
        const int stride = plutovg_surface_get_stride(surface) / sizeof(std::uint32_t);
        for (int x = 0; x < w; ++x) {
            for (int y = 0; y < h; ++y) src[y] = alpha[y * w + x];
            line(src, dst, h);
            for (int y = 0; y < h; ++y) {
                const auto a = std::uint32_t(std::clamp(src[y], 0.f, 255.f) * (argb >> 24) / 255 + .5f);
                auto channel = [&](int shift) { return (((argb >> shift) & 255) * a + 127) / 255; };
                pixels[y * stride + x] = (a << 24) | (channel(16) << 16) | (channel(8) << 8) | channel(0);
            }
        }
    }
};

struct Layer {
    Canvas paint;
    float opacity;
    unsigned clips = 0;
};
} // namespace

struct MemoryPaintFonts::Impl {
    FT_Library library{};
    struct Face {
        std::vector<std::uint8_t> data;
        FT_Face handle{};
        ~Face() { if (handle) FT_Done_Face(handle); }
    };
    std::map<std::string, Face> faces;
    std::size_t bytes{};
    Impl() { if (FT_Init_FreeType(&library)) throw std::runtime_error("FreeType initialization failed"); }
    ~Impl() { faces.clear(); FT_Done_FreeType(library); }
};
MemoryPaintFonts::MemoryPaintFonts() : impl_(std::make_unique<Impl>()) {}
MemoryPaintFonts::~MemoryPaintFonts() = default;
void MemoryPaintFonts::add(std::string source, std::span<const std::uint8_t> data) {
    if (source.empty() || data.empty() || impl_->faces.contains(source))
        throw std::invalid_argument("Invalid or duplicate paint font");
    if (data.size() > 32u << 20 || impl_->bytes + data.size() > 128u << 20 || impl_->faces.size() >= 64)
        throw std::length_error("Paint font budget exceeded");
    auto& face = impl_->faces[source];
    try {
        face.data.assign(data.begin(), data.end());
        if (FT_New_Memory_Face(impl_->library, face.data.data(), static_cast<FT_Long>(data.size()), 0, &face.handle))
            throw std::invalid_argument("Invalid paint font");
        impl_->bytes += data.size();
    } catch (...) { impl_->faces.erase(source); throw; }
}
FT_Face MemoryPaintFonts::face(const GlyphFont& font) const {
    if (font.collection_index || !font.axes.empty()) throw std::invalid_argument("Unsupported paint font variation");
    if (!impl_->faces.contains(font.source)) throw std::invalid_argument("Missing paint font: " + font.source);
    return impl_->faces.at(font.source).handle;
}

struct Painter::Impl final : PageCanvas {
    int width, height;
    const PaintResources& resources;
    PaintFonts& platform;
    std::vector<Layer> layers;
    std::set<std::string> warnings;
    int effect_pixels_left = 64000000;

    Impl(int w, int h, const PaintResources& book, PaintFonts& fonts)
        : width(w), height(h), resources(book), platform(fonts) {
        if (w < 1 || h < 1 || w > 16384 || h > 16384 || w * h > 32000000)
            throw std::invalid_argument("Invalid page surface dimensions");
        layers.push_back({canvas(w, h), 1});
        plutovg_canvas_set_rgb(context(), 1, 1, 1);
        plutovg_canvas_paint(context());
    }

    plutovg_canvas_t* context() const { return layers.back().paint.get(); }

    void image(const Scene& scene, const Command& c, const FixedPage* fixed) {
        if (!(c.box.width > 0 && c.box.height > 0)) return;
        auto target = c.box;
        if (c.kind == K::ImageSlice) {
            const auto& crop = c.image_source;
            if (!(crop.width > 0 && crop.height > 0)) return;
            target.width /= crop.width;
            target.height /= crop.height;
            target.x -= crop.x * target.width;
            target.y -= crop.y * target.height;
        }
        if (!std::isfinite(target.width) || !std::isfinite(target.height) ||
            !std::isfinite(target.x) || !std::isfinite(target.y))
            throw std::runtime_error("Invalid image crop");
        // Raster resolution follows the page transform, while SVG percentages,
        // absolute lengths and preserveAspectRatio use the original viewport.
        const float scale = std::min(fixed ? fixed->scale : 1.f, 2048.f / std::max(target.width, target.height));
        const int w = std::clamp(static_cast<int>(std::ceil(target.width * scale)), 1, 2048);
        const int h = std::clamp(static_cast<int>(std::ceil(target.height * scale)), 1, 2048);
        const auto viewport = fixed ? bookcore::svg::Size{target.width, target.height} : bookcore::svg::Size{};
        auto& page_fonts = fixed ? fixed->platform : platform;
        bookcore::svg::Raster raster;
        // Loaders are synchronous and never retained by Resources. Give each
        // inline, linked or nested SVG the same document-local typefaces.
        const bookcore::svg::FontLoader fonts = [&](const std::string& family, bool bold, bool italic) {
            return page_fonts.svg_font(family, bold, italic);
        };
        if (c.kind == K::Svg) {
            const auto svg = std::find_if(scene.svgs.begin(), scene.svgs.end(),
                [&](const auto& entry) { return entry.key == c.text; });
            if (svg != scene.svgs.end()) {
                raster = bookcore::svg::render(svg->source, w, h, [&](const auto& url) {
                    return resources.raster(resources.resolve(url, svg->base), w, h, fonts);
                }, fonts, viewport);
            }
        } else raster = resources.raster(c.text, w, h, fonts, viewport);
        if (raster.pixels.empty()) {
            warnings.insert("Missing or unsupported image: " + c.text);
            return;
        }
        const auto area = fixed ? fixed->align(target) : target;
        if (!(area.width > 0 && area.height > 0)) return;
        if (!fixed || c.kind == K::ImageSlice)
            clip(context(), fixed ? fixed->align(c.box) : c.box);
        texture(context(), raster, area);
    }

    // Composite the entire opacity group once, including overlapping children.
    void begin_layer(float opacity, const FixedPage* fixed) {
        if (layers.size() >= 16 || layers.size() * width * height > 32000000)
            throw std::runtime_error("Opacity surface budget exceeded");
        plutovg_matrix_t transform;
        plutovg_canvas_get_matrix(context(), &transform);
        layers.push_back({canvas(width, height), opacity});
        if (fixed) clip(context(), fixed->clip);
        plutovg_canvas_set_matrix(context(), &transform);
    }

    void end_layer() {
        if (layers.size() == 1 || layers.back().clips)
            throw std::runtime_error("Unbalanced opacity group");
        auto layer = std::move(layers.back());
        layers.pop_back();
        auto* ctx = context();
        plutovg_canvas_save(ctx);
        plutovg_canvas_reset_matrix(ctx);
        plutovg_canvas_set_texture(ctx, plutovg_canvas_get_surface(layer.paint.get()),
                                   PLUTOVG_TEXTURE_TYPE_PLAIN, layer.opacity, nullptr);
        plutovg_canvas_paint(ctx);
        plutovg_canvas_restore(ctx);
    }

    // Device-aligned tiles bound temporary memory independently of document
    // size. Page transforms here are translations with a uniform scale.
    void effect(const Command& c, const FixedPage* fixed) {
        const bool gradient = c.kind == K::ConicGradient;
        if (gradient && !c.gradient) throw std::runtime_error("Missing conic gradient data");
        if (!(c.blur_radius >= 0 && c.blur_radius <= 256))
            throw std::runtime_error("Shadow blur radius exceeds 256 px");
        const float scale = fixed ? fixed->scale : 1.f;
        const double radius = c.blur_radius * double(scale);
        // Cap each padded tile at 4096 x 4096, even on a magnified sheet.
        if (radius > 1024)
            throw std::runtime_error("Scaled shadow blur radius exceeds 1024 device pixels");
        const Blur blur(radius * .5);
        const int pad = gradient ? 0 : blur.padding();
        auto* ctx = context();
        plutovg_rect_t bounds;
        plutovg_canvas_clip_extents(ctx, &bounds);
        plutovg_matrix_t m;
        plutovg_canvas_get_matrix(ctx, &m);
        const auto area = fixed && gradient ? fixed->align(c.box) : c.box;
        const float left = area.x * scale + m.e, top = area.y * scale + m.f;
        const float x0 = std::max(left, bounds.x), y0 = std::max(top, bounds.y);
        const float x1 = std::min(left + area.width * scale, bounds.x + bounds.w);
        const float y1 = std::min(top + area.height * scale, bounds.y + bounds.h);
        if (!(x0 < x1 && y0 < y1)) return;

        constexpr int tile = 1024;
        plutovg_canvas_reset_matrix(ctx);
        if (gradient) clip(ctx, {x0, y0, x1 - x0, y1 - y0});
        for (int y = int(std::floor(y0)); y < y1; y += tile) {
            for (int x = int(std::floor(x0)); x < x1; x += tile) {
                const int w = std::min(tile, int(std::ceil(x1)) - x);
                const int h = std::min(tile, int(std::ceil(y1)) - y);
                const int sw = w + 2 * pad, sh = h + 2 * pad;
                if ((effect_pixels_left -= sw * sh) < 0)
                    throw std::runtime_error("Conic and blur effects exceed 64 MP per page including padding");
                auto tmp = canvas(sw, sh);
                auto* surface = plutovg_canvas_get_surface(tmp.get());
                if (gradient) {
                    const auto& g = *c.gradient;
                    const float cx = c.box.x * scale + m.e + g.geometry[0] * scale;
                    const float cy = c.box.y * scale + m.f + g.geometry[1] * scale;
                    conic(surface, g, cx - x, cy - y);
                } else {
                    // Apply the outer clip only after filtering. Inset shadows
                    // need the opaque exterior beyond the command box, and
                    // adjacent tiles need the same samples at their seams.
                    auto mask = m;
                    mask.e = m.e - x + pad;
                    mask.f = m.f - y + pad;
                    plutovg_canvas_set_matrix(tmp.get(), &mask);
                    plutovg_canvas_set_rgb(tmp.get(), 1, 1, 1);
                    if (c.kind == K::TextShadow) draw_text(tmp.get(), c, fixed ? fixed->platform : platform);
                    else draw_path(tmp.get(), c);
                    blur.apply(surface, c.color);
                }
                plutovg_matrix_t offset;
                plutovg_matrix_init_translate(&offset, x - pad, y - pad);
                plutovg_canvas_set_texture(ctx, surface, PLUTOVG_TEXTURE_TYPE_PLAIN, 1, &offset);
                plutovg_canvas_fill_rect(ctx, x, y, w, h);
            }
        }
    }

    void begin(const Box& content, const Box& dst, const Box& src) override {
        auto* ctx = context();
        plutovg_canvas_save(ctx);
        clip(ctx, content);
        clip(ctx, dst);
        plutovg_canvas_translate(ctx, dst.x - src.x, dst.y - src.y);
    }
    void highlight(const Box& b) override {
        color(context(), 0x66ffcd36);
        plutovg_canvas_fill_rect(context(), b.x, b.y, b.width, b.height);
    }
    void end() override {
        if (layers.size() != 1 || layers.front().clips)
            throw std::runtime_error("Unbalanced display list");
        plutovg_canvas_restore(context());
    }
    void draw(const Scene& scene, const Command& c, float page_top) override {
        draw(scene, c, page_top, nullptr);
    }
    void draw(const Scene& scene, const Command& c, float page_top, const FixedPage* fixed) {
        auto* ctx = context();
        if (c.kind == K::Restore) {
            if (!layers.back().clips) throw std::runtime_error("Unbalanced clip");
            --layers.back().clips;
            plutovg_canvas_restore(ctx);
            return;
        }
        if (c.kind == K::OpacityBegin) return begin_layer((c.color >> 24) / 255.f, fixed);
        if (c.kind == K::OpacityEnd) return end_layer();
        plutovg_canvas_save(ctx);
        auto region = c.scroll_region;
        for (std::size_t i = 0; region && i < scene.horizontal_scroll_regions.size(); ++i) {
            const auto& scroll = scene.horizontal_scroll_regions.at(region - 1);
            clip(ctx, fixed ? fixed->align(scroll.viewport) : scroll.viewport);
            region = scroll.parent;
        }
        if (c.viewport_fixed) plutovg_canvas_translate(ctx, 0, page_top);
        if (c.kind == K::Clip || c.kind == K::ClipPath) {
            ++layers.back().clips;
            if (c.kind == K::Clip) clip(ctx, fixed ? fixed->align(c.box) : c.box);
            else {
                path(ctx, c.path, fixed);
                plutovg_canvas_clip(ctx);
            }
            if (c.viewport_fixed) plutovg_canvas_translate(ctx, 0, -page_top);
            return;
        }

        color(ctx, c.color);
        const auto& b = c.box;
        switch (c.kind) {
        case K::Text:
            draw_text(ctx, c, fixed ? fixed->platform : platform, layers.size() == 1);
            break;
        case K::TextShadow: case K::BoxShadow: case K::TextDecorationShadow:
            if (c.blur_radius > 0) effect(c, fixed);
            else if (c.kind == K::TextShadow) draw_text(ctx, c, fixed ? fixed->platform : platform);
            else draw_path(ctx, c);
            break;
        case K::Image: case K::ImageSlice: case K::Svg:
            image(scene, c, fixed);
            break;
        case K::Fill: {
            const auto area = fixed ? fixed->align(b) : b;
            plutovg_canvas_fill_rect(ctx, area.x, area.y, area.width, area.height);
            break;
        }
        case K::Ellipse:
            plutovg_canvas_ellipse(ctx, b.x + b.width / 2, b.y + b.height / 2, b.width / 2, b.height / 2);
            if (c.font == 1) plutovg_canvas_stroke(ctx);
            else plutovg_canvas_fill(ctx);
            break;
        case K::StrokePath: case K::FillPath: case K::TextDecoration:
            draw_path(ctx, c, c.kind == K::FillPath ? fixed : nullptr);
            break;
        case K::LinearGradient: case K::RadialGradient:
            if (c.gradient) gradient(ctx, c, fixed ? fixed->align(b) : b);
            break;
        case K::ConicGradient:
            effect(c, fixed);
            break;
        default: throw std::runtime_error("Unknown display command");
        }
        plutovg_canvas_restore(ctx);
    }
};

Painter::Painter(int w, int h, const PaintResources& resources, PaintFonts& platform)
    : impl_(std::make_unique<Impl>(w, h, resources, platform)) {}
Painter::~Painter() = default;

void Painter::paint(const Scene& scene, const PageComposition& composition,
                    const std::vector<Box>& highlights) {
    replay_page(scene, composition, *impl_, highlights);
}

void replay_page(const Scene& scene, const PageComposition& composition,
                 PageCanvas& canvas, std::span<const Box> highlights) {
    for (const auto& fragment : composition.fragments) {
        if (fragment.source_scene) throw std::runtime_error("External scene unavailable");
        const auto& dst = fragment.destination;
        const auto& src = fragment.source;
        const bool edge = fragment.kind == PageFragmentKind::TableFragmentEdge;
        canvas.begin(composition.content_clip, dst, src);
        for (const auto& c : scene.commands) {
            const bool state = c.kind == K::Clip || c.kind == K::ClipPath || c.kind == K::Restore ||
                               c.kind == K::OpacityBegin || c.kind == K::OpacityEnd;
            if (!state && edge && (c.table_fragment_edge != fragment.table_id ||
                std::abs(c.table_fragment_edge_y - fragment.source_edge_y) > .01f)) continue;
            // Shadow command boxes already include their visible blur extent.
            if (!state && !c.viewport_fixed &&
                (c.box.y > src.y + src.height || c.box.y + c.box.height < src.y)) continue;
            canvas.draw(scene, c, src.y - dst.y);
        }
        if (!edge) for (const auto& b : highlights) canvas.highlight(b);
        canvas.end();
    }
}

svg::Raster Painter::pixels() const {
    const auto* surface = plutovg_canvas_get_surface(impl_->context());
    const auto* data = plutovg_surface_get_data(surface);
    const int stride = plutovg_surface_get_stride(surface);
    svg::Raster out{impl_->width, impl_->height, {}};
    out.pixels.resize(std::size_t(out.width) * out.height);
    for (int y = 0; y < out.height; ++y)
        std::memcpy(out.pixels.data() + y * out.width, data + y * stride, out.width * 4);
    return out;
}

void Painter::paint_fixed(const Scene& scene, const Box& destination, float scale,
                          const std::vector<Box>& highlights, PaintFonts& page_platform) {
    const auto& d = destination;
    if (!(scale > 0 && d.width > 0 && d.height > 0) || !std::isfinite(scale) ||
        !std::isfinite(d.x) || !std::isfinite(d.y) || !std::isfinite(d.x + d.width) ||
        !std::isfinite(d.y + d.height) || !std::isfinite(d.width / scale) || !std::isfinite(d.height / scale))
        throw std::invalid_argument("Invalid fixed page transform");

    const auto bound = [](float v, int extent) { return std::clamp(std::round(v), 0.f, float(extent)); };
    const auto x = bound(d.x, impl_->width), y = bound(d.y, impl_->height);
    const auto w = bound(d.x + d.width, impl_->width) - x;
    const auto h = bound(d.y + d.height, impl_->height) - y;
    if (!(w > 0 && h > 0)) return;
    const FixedPage page{page_platform, d, {x, y, w, h}, scale};
    auto* ctx = impl_->context();
    plutovg_canvas_save(ctx);
    clip(ctx, page.clip);
    plutovg_canvas_translate(ctx, d.x, d.y);
    plutovg_canvas_scale(ctx, scale, scale);
    // Fixed elements are already relative to the author's page origin.
    for (const auto& command : scene.commands) impl_->draw(scene, command, 0, &page);
    if (impl_->layers.size() != 1 || impl_->layers.front().clips)
        throw std::runtime_error("Unbalanced fixed page display list");
    color(ctx, 0x66ffcd36);
    for (const auto& b : highlights)
        plutovg_canvas_fill_rect(ctx, b.x, b.y, b.width, b.height);
    plutovg_canvas_restore(ctx);
}

void Painter::write_png(const std::filesystem::path& file) const {
    const auto* surface = plutovg_canvas_get_surface(impl_->context());
    std::ofstream output(file, std::ios::binary);
    if (!output) throw std::runtime_error("Cannot open PNG output: " + file.string());
    const auto write = [](void* context, void* data, int size) {
        // Keep exceptions out of the C callback. Check both encoder and file
        // status after close, including failures on the final buffered write.
        static_cast<std::ofstream*>(context)->write(static_cast<const char*>(data), size);
    };
    const bool encoded = plutovg_surface_write_to_png_stream(surface, write, &output);
    output.close();
    if (!encoded || !output)
        throw std::runtime_error("Cannot write PNG: " + file.string());
}

const std::set<std::string>& Painter::warnings() const { return impl_->warnings; }
} // namespace reader_render
