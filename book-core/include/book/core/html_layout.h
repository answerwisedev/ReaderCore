#pragma once

#include "book/core/html_document.h"
#include "book/core/html_pages.h"
#include "book/core/layout_diagnostics.h"

#include <string>

namespace bookcore::html {

struct LayoutDiagnostics {
    WritingMode writing_mode = WritingMode::HorizontalTb;
    ColumnLayout columns{1, 0, 0, ColumnFill::Balance, false};
    // Structured diagnostics (fonts, approximated styles).
    std::vector<LayoutDiagnostic> items;
};

struct LayoutOptions {
    PageOptions page;
    std::string reader_styles;
    std::string document_language;
    // Called with the first screen as soon as it is composed, before the rest
    // of a longer chapter: at least preview_bottom high, or one page.
    std::function<void(const Scene&)> preview;
    float preview_bottom = 0;
};

struct LayoutResult {
    Scene scene;
    LayoutDiagnostics diagnostics;
};

// Lay out one chapter with explicit faces and layout options. Books are
// better served by reader::layout, which also reports pending fonts. Without
// a resolver horizontal text is measured and drawn by the platform. Vertical
// text or a formula without faces throws UnsupportedLayout.
LayoutResult layout_chapter(const std::string& source, const std::string& path,
                            float width, float height, Platform& platform,
                            FontResolver resolve, LayoutOptions options = {});

} // namespace bookcore::html
