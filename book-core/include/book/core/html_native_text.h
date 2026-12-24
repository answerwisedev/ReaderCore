#pragma once

#include "book/core/html_pages.h"
#include <memory>

namespace bookcore::html {

// One instance per document. The host supplies resources and face selection.
// Both layout engines use the same ordered faces, metrics and glyph sources.
class NativeTextPlatform : public Platform {
public:
    NativeTextPlatform();
    ~NativeTextPlatform() override;
    NativeTextPlatform(const NativeTextPlatform&) = delete;
    NativeTextPlatform& operator=(const NativeTextPlatform&) = delete;

    void set_language(const std::string& language) override;
    [[nodiscard]] FontCascade font_cascade(std::uint32_t id) const;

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
    std::vector<DecorationInkInterval> text_decoration_ink(
        const std::string& text, std::uint32_t id, const std::string& language,
        const std::string& before, const std::string& after, bool rtl,
        float top, float bottom) override;

    using Shape = std::shared_ptr<const ShapedText>;
    Shape shape(const std::string& text, std::uint32_t id, const std::string& language) override;
    Shape shape_directional(const std::string& text, std::uint32_t id,
        const std::string& language, bool rtl) override;
    Shape shape_contextual_directional(const std::string& text, std::uint32_t id,
        const std::string& language, const std::string& before, const std::string& after,
        bool rtl) override;
    Shape shape_contextual_range_directional(const std::string& context,
        std::uint32_t begin, std::uint32_t end, std::uint32_t id,
        const std::string& language, bool rtl) override;

protected:
    // Call from font(). Descriptors and faces must correspond one-to-one.
    // Source identifiers must remain stable for painting and cache replay.
    Font register_style(FontCascade fonts, float size, float letter_spacing,
                        const std::vector<FontFeature>& features);

private:
    struct State;
    std::unique_ptr<State> state_;
};

} // namespace bookcore::html
