#pragma once
// Pictures written into the text of a book as data: URLs. Layout reads them
// itself, so that no host has to, and names them by short keys.

#include "book/core/html_document.h"

#include <unordered_map>
#include <vector>

namespace bookcore::html::detail {

// The size of a Scene::svgs source that is a raster picture's data: URL.
std::optional<Box> embedded_picture_size(const std::string& source);

// The host's platform, which this answers for on embedded pictures only.
// Forwards everything else: a new Platform function needs a line here.
class EmbeddedImages final : public Platform {
public:
    explicit EmbeddedImages(Platform& host) : host(host) {}
    // Every picture asked for so far, for Scene::svgs.
    [[nodiscard]] const std::vector<SvgResource>& resources() const { return found; }

    std::string resolve(const std::string& reference, const std::string& base) override;
    Box image_size(const std::string& path) override;

    bool wants_reading_order() const override { return host.wants_reading_order(); }
    bool cancellation_requested() const override { return host.cancellation_requested(); }
    void check_cancelled() const override { host.check_cancelled(); }
    float device_scale() const override { return host.device_scale(); }
    void set_language(const std::string& language) override { host.set_language(language); }
    void font_face(const FontFace& face) override { host.font_face(face); }
    std::string read_css(const std::string& path) override { return host.read_css(path); }
    Font font(const std::vector<std::string>& families, float size, int weight, bool italic, int decoration,
              float letter_spacing, const std::vector<FontFeature>& features) override {
        return host.font(families, size, weight, italic, decoration, letter_spacing, features);
    }
    Font font_with_style(const std::vector<std::string>& families, float size, int weight, bool italic,
                         int decoration, float letter_spacing, const std::vector<FontFeature>& features,
                         bool oblique, float angle, std::uint8_t synthesis) override {
        return host.font_with_style(families, size, weight, italic, decoration, letter_spacing, features, oblique,
                                    angle, synthesis);
    }
    float measure(const std::string& text, std::uint32_t font) override { return host.measure(text, font); }
    bool measures_horizontal_text() const override { return host.measures_horizontal_text(); }
    float measure_directional(const std::string& text, std::uint32_t font, bool rtl) override {
        return host.measure_directional(text, font, rtl);
    }
    float measure_contextual_directional(const std::string& text, std::uint32_t font, const std::string& before,
                                         const std::string& after, bool rtl) override {
        return host.measure_contextual_directional(text, font, before, after, rtl);
    }
    float measure_contextual_range_directional(const std::string& context, std::uint32_t begin, std::uint32_t end,
                                               std::uint32_t font, bool rtl) override {
        return host.measure_contextual_range_directional(context, begin, end, font, rtl);
    }
    std::vector<float> measure_advances(const std::string& text, const std::vector<std::string>& clusters,
                                        std::uint32_t font) override {
        return host.measure_advances(text, clusters, font);
    }
    std::vector<float> measure_advances_directional(const std::string& text, const std::vector<std::string>& clusters,
                                                    std::uint32_t font, bool rtl) override {
        return host.measure_advances_directional(text, clusters, font, rtl);
    }
    std::array<float, 2> text_em(const std::string& text, std::uint32_t font) override {
        return host.text_em(text, font);
    }
    std::array<float, 2> text_line_metrics(const std::string& text, std::uint32_t font) override {
        return host.text_line_metrics(text, font);
    }
    std::array<float, 2> text_decoration_metrics(const std::string& text, std::uint32_t font, bool rtl) override {
        return host.text_decoration_metrics(text, font, rtl);
    }
    std::vector<DecorationInkInterval> text_decoration_ink(const std::string& text, std::uint32_t font,
                                                           const std::string& language, const std::string& before,
                                                           const std::string& after, bool rtl, float top,
                                                           float bottom) override {
        return host.text_decoration_ink(text, font, language, before, after, rtl, top, bottom);
    }
    std::vector<DecorationInkInterval> text_decoration_ink_range(const std::string& context, std::uint32_t begin,
                                                                 std::uint32_t end, std::uint32_t font,
                                                                 const std::string& language, bool rtl, float top,
                                                                 float bottom) override {
        return host.text_decoration_ink_range(context, begin, end, font, language, rtl, top, bottom);
    }
    std::optional<Box> text_ink_bounds(const ShapedText& text, std::uint32_t font) override {
        return host.text_ink_bounds(text, font);
    }
    std::shared_ptr<const ShapedText> shape(const std::string& text, std::uint32_t font,
                                            const std::string& language) override {
        return host.shape(text, font, language);
    }
    std::shared_ptr<const ShapedText> shape_directional(const std::string& text, std::uint32_t font,
                                                        const std::string& language, bool rtl) override {
        return host.shape_directional(text, font, language, rtl);
    }
    std::shared_ptr<const ShapedText> shape_contextual_directional(const std::string& text, std::uint32_t font,
                                                                   const std::string& language,
                                                                   const std::string& before,
                                                                   const std::string& after, bool rtl) override {
        return host.shape_contextual_directional(text, font, language, before, after, rtl);
    }
    std::shared_ptr<const ShapedText> shape_contextual_range_directional(const std::string& context,
                                                                         std::uint32_t begin, std::uint32_t end,
                                                                         std::uint32_t font,
                                                                         const std::string& language,
                                                                         bool rtl) override {
        return host.shape_contextual_range_directional(context, begin, end, font, language, rtl);
    }

private:
    Platform& host;
    std::vector<SvgResource> found;
    std::unordered_map<std::string, Box> sizes;       // by key
    std::unordered_map<std::string, std::string> keys; // by URL; empty when unreadable
};

} // namespace bookcore::html::detail
