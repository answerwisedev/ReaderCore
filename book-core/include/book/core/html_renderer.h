#pragma once

#include "book/core/html_pagination.h"
#include "book/core/svg.h"
#include <filesystem>
#include <memory>
#include <set>

struct FT_FaceRec_;

namespace bookcore::html {

// Synchronous host interfaces. The painter borrows both for its lifetime.
// Return a dedicated paint face. Painting changes its size and glyph slot.
struct PaintFonts {
    virtual ~PaintFonts() = default;
    virtual FT_FaceRec_* face(const GlyphFont&) const = 0;
    virtual svg::Font svg_font(const std::string&, bool, bool) { return {}; }
};

class MemoryPaintFonts final : public PaintFonts {
public:
    MemoryPaintFonts();
    ~MemoryPaintFonts() override;
    void add(std::string source, std::span<const std::uint8_t> bytes);
    FT_FaceRec_* face(const GlyphFont&) const override;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

struct PaintResources {
    virtual ~PaintResources() = default;
    virtual std::string resolve(const std::string&, const std::string&) const { return {}; }
    virtual svg::Raster raster(const std::string&, int, int, const svg::FontLoader&,
                               svg::Size = {}) const { return {}; }
};

// Every fragment starts with a fresh state. Intersect content_clip and
// destination before translating by destination.origin - source.origin.
// For viewport-fixed commands add page_top to the translated y coordinate.
struct PageCanvas {
    virtual ~PageCanvas() = default;
    virtual void begin(const Box& content_clip, const Box& destination, const Box& source) = 0;
    virtual void draw(const Scene&, const Command&, float page_top) = 0;
    virtual void highlight(const Box&) = 0;
    virtual void end() = 0;
};
void replay_page(const Scene&, const PageComposition&, PageCanvas&,
                 std::span<const Box> highlights = {});

class Painter {
public:
    Painter(int width, int height, const PaintResources& resources, PaintFonts& platform);
    ~Painter();
    void paint(const bookcore::html::Scene& scene,
               const bookcore::html::PageComposition& composition,
               const std::vector<bookcore::html::Box>& highlights);
    // A fixed page and its highlights use author coordinates. The destination
    // in device pixels both locates the author origin and clips this sheet.
    void paint_fixed(const bookcore::html::Scene& scene,
                     const bookcore::html::Box& destination, float scale,
                     const std::vector<bookcore::html::Box>& highlights,
                     PaintFonts& page_platform);
    [[nodiscard]] svg::Raster pixels() const;
    void write_png(const std::filesystem::path& output) const;
    [[nodiscard]] const std::set<std::string>& warnings() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
