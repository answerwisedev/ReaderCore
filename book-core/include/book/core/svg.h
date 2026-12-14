#pragma once
#include <cstdint>
#include <functional>
#include <string>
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
Raster render(const std::string& source, int width, int height, const ImageLoader& images,
    const FontLoader& fonts = {});
}
