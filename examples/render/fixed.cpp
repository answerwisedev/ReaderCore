#include "fixed.h"
#include "painter.h"
#include "resources.h"
#include "book/core/html_scene_cache.h"

#include <iostream>
#include <stdexcept>

namespace reader_render {
int render_fixed(const Options& opt, Resources& resources) {
    using namespace bookcore::epub;
    using namespace bookcore::html;
    if (opt.page != 1 || opt.continuous || opt.fit_plate || opt.first_side || opt.progression ||
        !opt.spread.empty() || !opt.writing.empty() || opt.mode == "custom")
        throw std::invalid_argument("Fixed EPUB pages use --spine, --fixed-spread and the book's own styles");
    const auto& book = *resources.publication();
    const auto focus = static_cast<std::size_t>(opt.spine - 1);
    const FixedViewport surface{static_cast<float>(opt.width), static_cast<float>(opt.height)};
    const auto policy = opt.fixed_spread.value_or(SpreadPreference::Publisher);
    const RenditionPlan plan(book, surface, policy);
    const auto& view = plan.view(focus);
    std::vector<FixedSheet> sheets;
    std::vector<FixedViewport> sizes;
    std::set<std::string> warnings;
    Report report;
    report.chapter = resources.source_path();
    report.spine = opt.spine;
    std::size_t selected = 0;
    for (const auto& slot : view.pages) {
        if (slot.spine_index == focus) selected = sheets.size();
        const auto& item = resources.spine_resource(slot.spine_index);
        auto& sheet = sheets.emplace_back();
        sheet.href = item.href;
        sheet.media = item.media_type;
        if (opt.media_overlay) sheet.overlay = resources.media_overlay(slot.spine_index);
        sheet.rendition = book.spine.at(slot.spine_index).rendition;
        // The ZIP and byte budget are shared. CSS rules, fonts and source
        // node identifiers belong to precisely one document.
        sheet.platform = std::make_unique<TextPlatform>(resources, opt.fonts, opt.reading_order);
        FixedFonts fonts;
        fonts.display = surface;
        fonts.fonts = [&](auto id, const auto&) { return sheet.platform->font_cascade(id); };
        sheet.scene = layout_fixed_page(resources.read(item.href), item.href, item.media_type,
                                        *sheet.platform, resources.language(), {},
            [&](const std::string& family, bool bold, bool italic) {
                return sheet.platform->svg_font(family, bold, italic);
            }, fonts);
        if (opt.replay) {
            const auto bytes = serialize_scene(sheet.scene);
            sheet.cache_bytes = bytes.size();
            report.cache_bytes += bytes.size();
            sheet.scene = deserialize_scene(bytes);
            sheet.platform = std::make_unique<TextPlatform>(resources, opt.fonts, opt.reading_order);
            rebind_scene_fonts(sheet.scene, *sheet.platform);
        }
        sizes.push_back({sheet.scene.width, sheet.scene.height});
        warnings.insert(sheet.scene.warnings.begin(), sheet.scene.warnings.end());
    }
    const auto placements = compose_fixed_view(view, surface, sizes);
    for (std::size_t i = 0; i < sheets.size(); ++i) sheets[i].placement = placements[i];
    if (opt.resume) {
        // The durable position is a spine index. No layout cursor or
        // presentation-dependent spread number is needed to resume.
        const RenditionPlan fresh(book, surface, policy);
        for (const auto& slot : view.pages) {
            const auto& recovered = fresh.view(slot.spine_index);
            if (recovered.pages != view.pages || recovered.previous != view.previous ||
                recovered.next != view.next) throw std::runtime_error("Fixed-layout resume mismatch");
            ++report.resumes;
        }
    }
    if (opt.drag) {
        std::vector<const Scene*> scenes;
        for (const auto& sheet : sheets) scenes.push_back(&sheet.scene);
        const FixedViewIndex index(placements, scenes);
        for (auto& part : index.select(opt.drag->front(), opt.drag->back())) {
            for (auto& sheet : sheets) if (sheet.placement.page.spine_index == part.spine_index) {
                sheet.highlights = selection_boxes(sheet.scene, part.range.start, part.range.end);
                sheet.drag = std::move(part);
                break;
            }
        }
    } else if (!opt.query.empty() || !opt.load_quote.empty()) {
        select_text(opt, sheets[selected].scene, report, true);
        sheets[selected].highlights = std::move(report.highlights);
    }
    const auto paint = [&](const auto& path, bool highlight) {
        Painter painter(opt.width, opt.height, resources, *sheets.front().platform);
        const std::vector<Box> empty;
        for (const auto& sheet : sheets) {
            const auto& p = sheet.placement;
            painter.paint_fixed(sheet.scene, p.destination, p.scale,
                                highlight ? sheet.highlights : empty, *sheet.platform);
        }
        painter.write_png(path);
        warnings.insert(painter.warnings().begin(), painter.warnings().end());
    };
    if (!opt.preview.empty()) paint(opt.preview, false);
    paint(opt.output, true);
    if (!opt.json.empty()) write_fixed_report(opt, report, view, sheets, warnings, book);
    for (const auto& warning : warnings) std::cerr << "warning: " << warning << '\n';
    std::cout << report.chapter << " | " << sheets.size() << " fixed page(s) | " << opt.output << '\n';
    return 0;
}
} // namespace reader_render
