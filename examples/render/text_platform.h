#pragma once

#include "book/core/html_flow.h"
#include "book/core/svg.h"

#include <ft2build.h>
#include FT_FREETYPE_H

#include <filesystem>
#include <memory>

namespace reader_render {

class Resources;

// One document per instance. Only supplied fonts and document @font-face
// resources participate in matching, independent of the machine's font set.
class TextPlatform final : public bookcore::html::Platform {
public:
    TextPlatform(Resources& resources, const std::vector<std::filesystem::path>& fonts,
                 bool reading_order = false);
    ~TextPlatform() override;
    [[nodiscard]] bool wants_reading_order() const override { return reading_order_; }
    [[nodiscard]] bookcore::html::FlowFonts flow_fonts(std::uint32_t id) const;

    // Borrowed for sequential painting. Changing size on this FT_Face does
    // not touch the shaper's face or invalidate its size and advance caches.
    [[nodiscard]] FT_Face face(const bookcore::html::GlyphFont& font) const;
    [[nodiscard]] bookcore::svg::Font svg_font(const std::string& family, bool bold, bool italic);

    void set_language(const std::string& language) override;
    void font_face(const bookcore::html::FontFace& face) override;
    bookcore::html::Font font(const std::vector<std::string>& families, float size,
        int weight, bool italic, int decoration, float spacing,
        const std::vector<bookcore::html::FontFeature>& features) override;

    float measure(const std::string& text, std::uint32_t id) override;
    float measure_directional(const std::string& text, std::uint32_t id, bool rtl) override;
    float measure_contextual_directional(const std::string& text, std::uint32_t id,
        const std::string& before, const std::string& after, bool rtl) override;
    float measure_contextual_range_directional(const std::string& context, std::uint32_t begin,
        std::uint32_t end, std::uint32_t id, bool rtl) override;
    std::vector<float> measure_advances(const std::string& text,
        const std::vector<std::string>& clusters, std::uint32_t id) override;
    std::vector<float> measure_advances_directional(const std::string& text,
        const std::vector<std::string>& clusters, std::uint32_t id, bool rtl) override;

    std::array<float, 2> text_em(const std::string& text, std::uint32_t id) override;
    std::array<float, 2> text_line_metrics(const std::string& text, std::uint32_t id) override;
    std::array<float, 2> text_decoration_metrics(const std::string& text,
        std::uint32_t id, bool rtl) override;
    std::vector<bookcore::html::DecorationInkInterval> text_decoration_ink(
        const std::string& text, std::uint32_t id, const std::string& language,
        const std::string& before, const std::string& after, bool rtl,
        float top, float bottom) override;

    using Shape = std::shared_ptr<const bookcore::html::ShapedText>;
    Shape shape(const std::string& text, std::uint32_t id, const std::string& language) override;
    Shape shape_directional(const std::string& text, std::uint32_t id,
        const std::string& language, bool rtl) override;
    Shape shape_contextual_directional(const std::string& text, std::uint32_t id,
        const std::string& language, const std::string& before, const std::string& after,
        bool rtl) override;
    Shape shape_contextual_range_directional(const std::string& context,
        std::uint32_t begin, std::uint32_t end, std::uint32_t id,
        const std::string& language, bool rtl) override;

    std::string resolve(const std::string& reference, const std::string& base) override;
    std::string read_css(const std::string& key) override;
    bookcore::html::Box image_size(const std::string& key) override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    bool reading_order_;
};

} // namespace reader_render
