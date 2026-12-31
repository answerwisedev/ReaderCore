#pragma once
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace bookcore::svg {
// Host-neutral pixels. Same numeric 0xAARRGGBB value on every platform; channels
// are premultiplied by alpha. Host owns safe resource resolution and decoding.
struct Raster {
    int width = 0, height = 0;
    std::vector<std::uint32_t> pixels;
};
struct Size { float width = 0, height = 0; };
struct Font {
    std::string path;
    std::uint32_t collection_index = 0;
    std::vector<std::uint8_t> bytes;
};
using ImageLoader = std::function<Raster(const std::string&)>;
using FontLoader = std::function<Font(const std::string&, bool, bool)>;
Size size(const std::string& source);
struct Bounds { float x = 0, y = 0, width = 0, height = 0; };
// Layout once and return one clipped paint box per element ID in viewport
// coordinates. Unknown or unpainted targets have empty boxes. No bitmap
// assets are decoded. Supply the same fonts as render() for text elements.
std::vector<Bounds> element_bounds(const std::string& source, Size viewport,
    std::span<const std::string_view> ids, const FontLoader& fonts = {});
// Without a viewport, a drawing that has no viewBox but its own width and
// height is enlarged evenly to fit width x height.
Raster render(const std::string& source, int width, int height, const ImageLoader& images,
    const FontLoader& fonts = {});
// width and height are output pixels. A nonempty viewport sets the SVG
// layout size in author units independently of the raster resolution.
Raster render(const std::string& source, int width, int height, const ImageLoader& images,
    const FontLoader& fonts, Size viewport);
}
