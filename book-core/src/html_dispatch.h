#pragma once
// The one path from a chapter to a scene, shared by reader::layout,
// html::layout, html::layout_chapter, fixed pages and the C session.

#include "book/core/html_layout.h"
#include "book/core/layout_diagnostics.h"
#include "html_chapter_request.h"

#include <cstddef>
#include <functional>
#include <string>

namespace bookcore::html::detail {

using SceneFontResolver = std::function<FontCascade(std::uint32_t, const Scene&)>;
using SceneFontSupply = std::function<FontSupply(std::uint32_t, const Scene&)>;

struct DispatchOptions {
    PageOptions page;
    std::string styles;
    std::string language;
    // Empty: the host has not supplied fonts yet.
    SceneFontResolver fonts;
    // Versioned supply; takes precedence over fonts.
    SceneFontSupply supply;
    const std::function<void(const Scene&)>* preview = nullptr;
    float preview_top = 0, preview_bottom = 0;
    const LayoutStageCallback* stage = nullptr;
    // With page.continuous: vertical text comes as pages below each other.
    bool stack_vertical = false;
};

struct DispatchResult {
    Scene scene;
    ChapterRequest requested;
    // The chapter needs fonts that are not available yet. The scene is
    // provisional: hosts must not confirm, cache or checkpoint it.
    bool needs_fonts = false;
    // Why font supply failed (a legacy resolver threw). Implies needs_fonts.
    std::string font_error;
    // Glyphs drawn as missing in the returned scene (confirmed font gaps).
    std::size_t missing_glyphs = 0;
    WritingMode writing_mode = WritingMode::HorizontalTb;
    ColumnLayout columns{1, 0, 0, ColumnFill::Balance, false};
    // Union of the supply's pending / confirmed-missing scalars.
    std::vector<UnicodeRange> pending_fonts, missing_fonts;
    // Structured form of all of the above plus the chosen scene's warnings.
    std::vector<LayoutDiagnostic> diagnostics;
};

DispatchResult dispatch_layout(const std::string& source, const std::string& path,
                               float width, float height, Platform& platform,
                               DispatchOptions options);

std::size_t missing_glyphs(const Scene& scene);

// Sorted disjoint union; adjacent ranges merge.
std::vector<UnicodeRange> merge_unicode_ranges(std::vector<UnicodeRange> ranges);
// CSS unicode-range syntax: "U+3000-30FF, U+4E00-9FFF".
std::string format_unicode_ranges(const std::vector<UnicodeRange>& ranges);

} // namespace bookcore::html::detail
