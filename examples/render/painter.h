#pragma once

#include "book/core/html_pagination.h"
#include <filesystem>
#include <memory>
#include <set>

namespace reader_render {
class Resources;
class TextPlatform;

class Painter {
public:
    Painter(int width, int height, const Resources& resources, TextPlatform& platform);
    ~Painter();
    void paint(const bookcore::html::Scene& scene,
               const bookcore::html::PageComposition& composition,
               const std::vector<bookcore::html::Box>& highlights);
    // A fixed page and its highlights use author coordinates. The destination
    // in device pixels both locates the author origin and clips this sheet.
    void paint_fixed(const bookcore::html::Scene& scene,
                     const bookcore::html::Box& destination, float scale,
                     const std::vector<bookcore::html::Box>& highlights,
                     TextPlatform& page_platform);
    void write_png(const std::filesystem::path& output) const;
    [[nodiscard]] const std::set<std::string>& warnings() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
