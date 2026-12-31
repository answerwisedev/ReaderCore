#include "book/core/svg.h"
#include <lunasvg.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <locale>
#include <sstream>
#include <stdexcept>

namespace bookcore::svg {
namespace {
void validate(const std::string& source) {
    if (source.size() > 4 * 1024 * 1024) throw std::invalid_argument("SVG exceeds 4 MiB");
}

std::string dimension(float value) {
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out.precision(std::numeric_limits<float>::max_digits10);
    out << value;
    return out.str();
}
// Only a viewBox makes a drawing follow its viewport. Without one it is laid
// out near its own size and enlarged, or it would shrink on a dense screen.
Size default_viewport(const lunasvg::Document& doc, Size pixels) {
    const auto root = doc.documentElement();
    if (root.hasAttribute("viewBox")) return pixels;
    for (const auto* name : {"width", "height"}) {
        const auto& value = root.getAttribute(name);
        if (value.empty() || value.find('%') != std::string::npos) return pixels;
    }
    const auto scale = std::min(pixels.width / doc.width(), pixels.height / doc.height());
    const Size size{pixels.width / scale, pixels.height / scale};
    return size.width > 0 && size.height > 0 && std::isfinite(size.width) && std::isfinite(size.height) ? size : pixels;
}
// Without a viewport one is chosen for the output size in pixels.
std::unique_ptr<lunasvg::Document> layout(const std::string& source, Size viewport, Size pixels,
    lunasvg::Document::ImageLoader image_loader, const FontLoader& fonts) {
    auto font_loader = [&fonts, font_calls = std::size_t{}, font_bytes = std::size_t{}]
        (const std::string& family, bool bold, bool italic) mutable {
        if(!fonts) return lunasvg::Document::FontResource{};
        if(family.size() > 4096 || ++font_calls > 64)
            throw std::invalid_argument("SVG font request budget exceeded");
        auto font = fonts(family, bold, italic);
        if(font.collection_index > 4095 || font.path.size() > 32768 ||
            (!font.path.empty() && !font.bytes.empty()) || font.bytes.size() > 16 * 1024 * 1024 ||
            font_bytes + font.bytes.size() > 32 * 1024 * 1024)
            throw std::invalid_argument("SVG font resource budget exceeded");
        font_bytes += font.bytes.size();
        return lunasvg::Document::FontResource{
            std::move(font.path), std::move(font.bytes), static_cast<int>(font.collection_index)};
    };
    auto doc = lunasvg::Document::loadFromData(source, std::move(image_loader), std::move(font_loader));
    if (!doc) throw std::invalid_argument("Invalid SVG");
    // SVG's viewport changes with the replaced-element box. Scaling a bitmap
    // made at intrinsic dimensions would distort xMidYMid meet/slice artwork.
    if (viewport.width == 0) viewport = default_viewport(*doc, pixels);
    auto root = doc->documentElement();
    root.setAttribute("width", dimension(viewport.width));
    root.setAttribute("height", dimension(viewport.height));
    return doc;
}
}

std::vector<Bounds> element_bounds(const std::string& source, Size viewport,
    std::span<const std::string_view> ids, const FontLoader& fonts) {
    validate(source);
    if (!(viewport.width > 0 && viewport.height > 0) ||
        !std::isfinite(viewport.width) || !std::isfinite(viewport.height))
        throw std::invalid_argument("Invalid SVG layout viewport");
    if (ids.size() > 65536) throw std::length_error("Too many SVG targets");
    std::vector<Bounds> result(ids.size());
    if (ids.empty()) return result;
    auto doc = layout(source, viewport, viewport, [](const auto&) { return lunasvg::Bitmap{}; }, fonts);
    // Use the same final viewport transform as Document::renderToBitmap.
    // getGlobalBoundingBox() has already applied the viewBox and all groups.
    const float w = doc->width(), h = doc->height();
    if (!(w > 0 && h > 0)) return result;
    const float sx = viewport.width / w, sy = viewport.height / h;
    std::size_t bytes = 4 * 1024 * 1024;
    for (std::size_t i = 0; i < ids.size(); ++i) {
        if (ids[i].size() > 65536 || ids[i].size() > bytes)
            throw std::length_error("SVG target names exceed limit");
        bytes -= ids[i].size();
        if (ids[i].empty()) continue;
        auto element = doc->getElementById(std::string(ids[i]));
        if (!element) continue;
        float left = 0, top = 0, right = viewport.width, bottom = viewport.height;
        bool first = true;
        for (auto current = element; current; current = current.parentElement()) {
            if (current.getAttribute("display") == "none" ||
                current.getAttribute("visibility") == "hidden" || current.getAttribute("opacity") == "0") {
                right = left;
                break;
            }
            if (first || current.hasAttribute("clip-path") || current.hasAttribute("mask")) {
                const auto b = current.getGlobalBoundingBox();
                if (!(b.w > 0 && b.h > 0) || !std::isfinite(b.x) || !std::isfinite(b.y) ||
                    !std::isfinite(b.x + b.w) || !std::isfinite(b.y + b.h)) {
                    right = left;
                    break;
                }
                left = std::max(left, b.x * sx);
                top = std::max(top, b.y * sy);
                right = std::min(right, (b.x + b.w) * sx);
                bottom = std::min(bottom, (b.y + b.h) * sy);
            }
            first = false;
        }
        if (right > left && bottom > top) result[i] = {left, top, right - left, bottom - top};
    }
    return result;
}

Size size(const std::string& source) {
    validate(source);
    // Intrinsic geometry must not eagerly decode off-screen resources. Install
    // a document-local no-op font loader as well: BookCore must never fall back
    // to LunaSVG's process-global font cache, even during a dimension probe.
    auto doc = lunasvg::Document::loadFromData(
        source,
        [](const auto&) { return lunasvg::Bitmap(); },
        [](const auto&, bool, bool) { return lunasvg::Document::FontResource{}; });
    if (!doc) throw std::invalid_argument("Invalid SVG");
    const float w = doc->width(), h = doc->height();
    if (!std::isfinite(w) || !std::isfinite(h) || w < 0 || h < 0)
        throw std::invalid_argument("Invalid SVG dimensions");
    return {w, h};
}
// Average every source pixel over the smaller grid. Pixels are premultiplied.
static Raster shrink(const Raster& in, int limit) {
    const auto scale = double(limit) / std::max(in.width, in.height);
    Raster out{std::max(1, int(std::lround(in.width * scale))),
               std::max(1, int(std::lround(in.height * scale))), {}};
    out.pixels.resize(std::size_t(out.width) * out.height);
    const auto edge = [](int i, int from, int to) { return int(std::int64_t(i) * from / to); };
    for (int y = 0; y < out.height; ++y) {
        const int top = edge(y, in.height, out.height), bottom = std::max(top + 1, edge(y + 1, in.height, out.height));
        for (int x = 0; x < out.width; ++x) {
            const int left = edge(x, in.width, out.width), right = std::max(left + 1, edge(x + 1, in.width, out.width));
            std::uint32_t sum[4]{};
            for (int j = top; j < bottom; ++j)
                for (int i = left; i < right; ++i) {
                    const auto p = in.pixels[std::size_t(j) * in.width + i];
                    for (int c = 0; c < 4; ++c) sum[c] += p >> (8 * c) & 255;
                }
            const auto n = std::uint32_t(bottom - top) * (right - left);
            std::uint32_t p = 0;
            for (int c = 0; c < 4; ++c) p |= (sum[c] + n / 2) / n << (8 * c);
            out.pixels[std::size_t(y) * out.width + x] = p;
        }
    }
    return out;
}

Raster render(const std::string& source, int width, int height, const ImageLoader& images,
    const FontLoader& fonts) {
    return render(source, width, height, images, fonts, {});
}

Raster render(const std::string& source, int width, int height, const ImageLoader& images,
    const FontLoader& fonts, Size viewport) {
    validate(source);
    if (width <= 0 || height <= 0 || width > 2048 || height > 2048)
        throw std::invalid_argument("SVG raster dimensions exceed budget");
    if ((viewport.width != 0 || viewport.height != 0) &&
        (!(viewport.width > 0 && viewport.height > 0) ||
         !std::isfinite(viewport.width) || !std::isfinite(viewport.height) ||
         !std::isfinite(width / viewport.width) || !std::isfinite(height / viewport.height)))
        throw std::invalid_argument("Invalid SVG layout viewport");
    std::size_t pixels = 0;
    auto image_loader = [&](const std::string& href) {
        auto raster = images(href);
        if (raster.width <= 0 || raster.height <= 0) return lunasvg::Bitmap();
        const auto count = std::size_t(raster.width) * raster.height;
        if (raster.width > 8192 || raster.height > 8192 || count != raster.pixels.size())
            throw std::invalid_argument("SVG image budget exceeded");
        // Covers are often larger than the page. Keep their full extent and
        // lose only detail that a 2048-pixel result cannot show.
        if (raster.width > 2048 || raster.height > 2048) raster = shrink(raster, 2048);
        if ((pixels += raster.pixels.size()) > 8 * 1024 * 1024)
            throw std::invalid_argument("SVG image budget exceeded");
        lunasvg::Bitmap bitmap(raster.width, raster.height);
        if (bitmap.isNull()) throw std::bad_alloc();
        for (int y = 0; y < raster.height; ++y)
            std::memcpy(bitmap.data() + y * bitmap.stride(), raster.pixels.data() + y * raster.width, raster.width * 4);
        return bitmap;
    };
    auto doc = layout(source, viewport, {static_cast<float>(width), static_cast<float>(height)}, std::move(image_loader), fonts);
    auto bitmap = doc->renderToBitmap(width, height);
    if (bitmap.isNull()) throw std::runtime_error("SVG rasterization failed");
    Raster out{width, height, std::vector<std::uint32_t>(std::size_t(width) * height)};
    for (int y = 0; y < height; ++y)
        std::memcpy(out.pixels.data() + y * width, bitmap.data() + y * bitmap.stride(), width * 4);
    return out;
}
}
