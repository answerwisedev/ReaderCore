#pragma once

#include "book/core/epub_fixed.h"
#include "book/core/html_pages.h"
#include "book/core/html_pagination.h"

#include <filesystem>
#include <array>

namespace reader_render {
struct Report;
class Resources;

struct Options {
    std::filesystem::path input, output = "page.png", json, preview, css, save_quote, load_quote;
    std::vector<std::filesystem::path> fonts;
    std::string query, mode, writing, spread, paragraph;
    std::optional<bookcore::html::PaginationConfig::Progression> progression;
    std::optional<bookcore::html::PaginationConfig::PhysicalSide> first_side;
    std::optional<bookcore::html::ColumnOptions> columns;
    std::optional<bookcore::epub::SpreadPreference> fixed_spread;
    std::optional<bookcore::epub::FixedPoint> hit;
    std::optional<std::array<bookcore::epub::FixedPoint, 2>> drag;
    bool first_page = false, resume = false, fit_plate = false;
    int font_size = 0, occurrence = 0;
    int width = 720, height = 960, page = 1, spine = 1;
    bool continuous = false, replay = false, navigation = false;
    bool reading_order = false, read_footnotes = false, read_ruby = false, media_overlay = false;
};

void select_text(const Options&, const bookcore::html::Scene&, Report&, bool fixed = false);
int render_fixed(const Options&, Resources&);
} // namespace reader_render
