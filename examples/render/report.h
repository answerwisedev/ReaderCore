#pragma once

#include "book/core/epub_media_overlay.h"
#include "book/core/html_pagination.h"
#include "book/core/html_flow.h"
#include "book/core/html_interaction.h"
#include <map>
#include <optional>
#include <set>

namespace reader_render {
struct Options;
struct Report {
    int width = 0, height = 0;
    std::size_t page = 0, spine = 1;
    std::string chapter, mode, selected;
    std::optional<bookcore::epub::MediaOverlay> overlay;
    bookcore::html::TextRange selection{};
    std::vector<std::pair<std::string, double>> milestones;
    std::vector<bookcore::html::Box> highlights;
    std::map<std::string, double> milliseconds;
    std::size_t cache_bytes = 0;
    bool preview_early = false;
    std::string strategy;
    std::optional<bookcore::html::FlowColumnLayout> columns;
    std::vector<bookcore::html::ParagraphStats> paragraphs;
    std::string engine = "litehtml", writing_mode = "horizontal-tb";
    bool layout_complete = false;
    std::size_t preview_commands = 0, resumes = 0, flow_resumes = 0, flow_checkpoint_bytes = 0;

    void write(const Options& options, const bookcore::html::Scene& scene,
               const bookcore::html::PaginationConfig& config,
               const std::vector<bookcore::html::PageSlice>& pages,
               const bookcore::html::PageComposition& composition,
               const std::set<std::string>& warnings, const bookcore::epub::Publication* navigation) const;
};
} // namespace reader_render
