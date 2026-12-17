#pragma once
#include "book/core/html_renderer.h"

#include "book/core/html_native_text.h"
#include "book/core/svg.h"

#include <ft2build.h>
#include FT_FREETYPE_H

#include <filesystem>
#include <memory>

namespace reader_render {

class Resources;

// One document per instance. Only supplied fonts and document @font-face
// resources participate in matching, independent of the machine's font set.
class TextPlatform final : public bookcore::html::NativeTextPlatform, public bookcore::html::PaintFonts {
public:
    TextPlatform(Resources& resources, const std::vector<std::filesystem::path>& fonts,
                 bool reading_order = false);
    ~TextPlatform() override;
    [[nodiscard]] bool wants_reading_order() const override { return reading_order_; }

    // Borrowed for sequential painting. Changing size on this FT_Face does
    // not touch the shaper's face or invalidate its size and advance caches.
    [[nodiscard]] FT_Face face(const bookcore::html::GlyphFont& font) const override;
    [[nodiscard]] bookcore::svg::Font svg_font(const std::string& family, bool bold, bool italic) override;

    void font_face(const bookcore::html::FontFace& face) override;
    bookcore::html::Font font(const std::vector<std::string>& families, float size,
        int weight, bool italic, int decoration, float spacing,
        const std::vector<bookcore::html::FontFeature>& features) override;

    std::string resolve(const std::string& reference, const std::string& base) override;
    std::string read_css(const std::string& key) override;
    bookcore::html::Box image_size(const std::string& key) override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    bool reading_order_;
};

} // namespace reader_render
