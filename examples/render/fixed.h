#pragma once

#include "options.h"
#include "report.h"
#include "text_platform.h"

namespace reader_render {
struct FixedSheet {
    std::string href, media;
    std::optional<bookcore::epub::MediaOverlay> overlay;
    bookcore::epub::Rendition rendition;
    bookcore::html::Scene scene;
    std::unique_ptr<TextPlatform> platform;
    bookcore::epub::FixedPlacement placement{};
    std::optional<bookcore::epub::FixedSelection> drag;
    std::vector<bookcore::html::Box> highlights;
    std::size_t cache_bytes = 0;
};

void write_fixed_report(const Options&, const Report&, const bookcore::epub::SpineView&,
                        const std::vector<FixedSheet>&, const std::set<std::string>&,
                        const bookcore::epub::Publication&);
} // namespace reader_render
