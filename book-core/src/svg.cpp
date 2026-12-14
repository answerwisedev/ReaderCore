#include "book/core/svg.h"
#include <lunasvg.h>
#include <cmath>
#include <cstring>
#include <stdexcept>

namespace bookcore::svg {
namespace {
void validate(const std::string& source) {
    if (source.size() > 4 * 1024 * 1024) throw std::invalid_argument("SVG exceeds 4 MiB");
}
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
Raster render(const std::string& source, int width, int height, const ImageLoader& images,
    const FontLoader& fonts) {
    validate(source);
    if (width <= 0 || height <= 0 || width > 2048 || height > 2048)
        throw std::invalid_argument("SVG raster dimensions exceed budget");
    std::size_t pixels = 0;
    auto image_loader = [&](const std::string& href) {
        auto raster = images(href);
        if (raster.width <= 0 || raster.height <= 0) return lunasvg::Bitmap();
        const auto count = std::size_t(raster.width) * raster.height;
        if (raster.width > 2048 || raster.height > 2048 || count != raster.pixels.size() ||
            (pixels += count) > 8 * 1024 * 1024) throw std::invalid_argument("SVG image budget exceeded");
        lunasvg::Bitmap bitmap(raster.width, raster.height);
        if (bitmap.isNull()) throw std::bad_alloc();
        for (int y = 0; y < raster.height; ++y)
            std::memcpy(bitmap.data() + y * bitmap.stride(), raster.pixels.data() + y * raster.width, raster.width * 4);
        return bitmap;
    };
    std::size_t font_bytes = 0;
    std::size_t font_calls = 0;
    auto font_loader = [&](const std::string& family, bool bold, bool italic) {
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
    auto root = doc->documentElement();
    root.setAttribute("width", std::to_string(width));
    root.setAttribute("height", std::to_string(height));
    auto bitmap = doc->renderToBitmap(width, height);
    if (bitmap.isNull()) throw std::runtime_error("SVG rasterization failed");
    Raster out{width, height, std::vector<std::uint32_t>(std::size_t(width) * height)};
    for (int y = 0; y < height; ++y)
        std::memcpy(out.pixels.data() + y * width, bitmap.data() + y * bitmap.stride(), width * 4);
    return out;
}
}
