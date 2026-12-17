#pragma once
#include "book/core/html_renderer.h"

#include "book/core/book_core.h"
#include "book/core/epub_media_overlay.h"
#include "book/core/epub_publication.h"
#include "book/core/html_document.h"
#include "book/core/svg.h"

#include <cstddef>
#include <cstdint>
#include <vector>
#include <filesystem>
#include <memory>
#include <string>

namespace reader_render {

// A standalone SVG owns a canvas even in a reflowable publication.
// Apply the same choice to manifest resolution and to the layout path.
inline bool uses_fixed_page(const bookcore::epub::SpineItem& item) {
    using namespace bookcore::epub;
    return item.rendition.layout == RenditionLayout::PrePaginated ||
           fixed_document_type(item.media_type) == FixedDocumentType::Svg;
}

// Keys are decoded, book-root-relative paths, never native paths or URLs.
class Resources : public bookcore::html::PaintResources {
public:
    Resources(const std::filesystem::path& input, std::size_t spine_index, bool read_navigation = false);
    [[nodiscard]] std::string source_path() const;
    [[nodiscard]] std::string language() const;
    [[nodiscard]] bookcore::PageProgression progression() const;
    [[nodiscard]] const bookcore::epub::Publication* publication() const;
    [[nodiscard]] std::optional<bookcore::epub::MediaOverlay> media_overlay(std::size_t index) const;
    [[nodiscard]] const bookcore::epub::ManifestItem& spine_resource(std::size_t index) const;
    [[nodiscard]] std::string resolve(const std::string& reference, const std::string& base) const override;
    [[nodiscard]] std::string read(const std::string& key) const;
    [[nodiscard]] std::vector<std::uint8_t> read_font(const std::string& key) const;
    [[nodiscard]] bookcore::html::Box image_size(const std::string& key) const;
    [[nodiscard]] bookcore::svg::Raster raster(const std::string& key, int width, int height,
        const bookcore::svg::FontLoader& fonts, bookcore::svg::Size viewport = {}) const override;

private:
    struct Impl;
    std::shared_ptr<Impl> impl_;
};

} // namespace reader_render
