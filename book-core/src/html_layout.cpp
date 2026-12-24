#include "book/core/html_layout.h"
#include "book/core/reader.h"
#include "html_dispatch.h"
#include "html_page_input.h"
#include "html_page_model.h"
#ifdef BOOKCORE_TEST_LAYOUT_OBSERVATION
#include "../tests/layout_observation.h"
#endif

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <stdexcept>
#include <utility>

namespace bookcore::html::detail {
std::size_t missing_glyphs(const Scene& scene) {
    std::size_t count = 0;
    for (const auto& cmd : scene.commands) if (cmd.shaped_text)
        for (const auto& run : cmd.shaped_text->runs)
            for (const auto& glyph : run.glyphs) if (!glyph.id) ++count;
    return count;
}

DispatchResult dispatch_layout(const std::string& source, const std::string& path,
                               float width, float height, Platform& platform,
                               DispatchOptions options) {
    DispatchResult result;
    std::string font_error;
    std::vector<LayoutDiagnostic> plain, unplaced;
    std::map<std::uint32_t, unsigned> unplaceable;
    const Scene* scene = nullptr;
    const FontResolver resolve = [&](std::uint32_t id) -> FontCascade {
        if (options.supply) {
            auto supply = options.supply(id, *scene);
            if (supply.version != FontSupply::current_version)
                throw std::invalid_argument("Unsupported font supply version");
            for (const auto* ranges : {&supply.pending, &supply.missing})
                if (!ranges->empty() && !valid_unicode_ranges(*ranges))
                    throw std::invalid_argument("Invalid font supply ranges");
            result.pending_fonts.insert(result.pending_fonts.end(), supply.pending.begin(), supply.pending.end());
            result.missing_fonts.insert(result.missing_fonts.end(), supply.missing.begin(), supply.missing.end());
            if (supply.fonts.faces.empty() && supply.pending.empty()) font_error = "Font supply returned no faces";
            return std::move(supply.fonts);
        }
        if (!options.fonts) return {};
        // A font callback reports failure by throwing UnsupportedLayout.
        try { return options.fonts(id, *scene); }
        catch (const UnsupportedLayout& error) { font_error = error.what(); return {}; }
    };
    const auto attempt = [&](const std::string& styles, const PageOptions& settings, bool provisional) {
        PageSetup setup;
        setup.plain_math = provisional;
        setup.stack_vertical = options.stack_vertical;
        setup.scene = &scene;
        setup.plain = &plain;
        setup.unplaceable = &unplaceable;
        if (!provisional)
            setup.inspect = [&](const std::shared_ptr<litehtml::element>& root) {
                result.requested = scan_chapter_request(root, [&] { platform.check_cancelled(); });
            };
        // The first screen, then everything the host asked for, are published
        // as soon as they are composed.
        bool preview = !provisional && options.preview && *options.preview;
        float wanted = std::min(height, options.preview_bottom);
        const auto publish = [&](const Scene& page) {
            if (!result.pending_fonts.empty()) return;
            if (settings.stage_ready) settings.stage_ready(LayoutStage::PreviewPaintComplete);
            (*options.preview)(page);
        };
        if (preview && settings.continuous) {
            setup.preview = publish;
            setup.preview_heights = {wanted};
            if (options.preview_bottom > wanted) setup.preview_heights.push_back(options.preview_bottom);
            preview = false;
        }
        auto cursor = CursorAccess::open(source, path, width, height, platform, resolve, settings, styles,
                                       options.language, setup);
        result.writing_mode = cursor.writing_mode();
        if (setup.stack_vertical && settings.continuous && result.writing_mode != WritingMode::HorizontalTb)
            preview = static_cast<bool>(setup.preview);
        result.columns = cursor.columns();
        while (cursor.next()) {  // composed pages are final
            if (!preview || (!cursor.done() && cursor.scene().height < wanted)) continue;
            preview = !cursor.done() && cursor.scene().height < options.preview_bottom;
            wanted = options.preview_bottom;
            publish(cursor.scene());
            platform.check_cancelled();
        }
        result.scene = cursor.finish();
    };
    const auto run = [&](const std::string& styles, const PageOptions& settings, bool provisional) {
        for (unsigned tries = 0;; ++tries) {
            result.pending_fonts.clear();
            result.missing_fonts.clear();
            try { return attempt(styles, settings, provisional); }
            catch (const typeset::Unplaceable& error) {
                platform.check_cancelled();
                if (unplaceable.contains(0)) throw;
                const auto source = tries < 12 ? error.source : 0;
                if (++unplaceable[source] > 1) continue;
                LayoutDiagnostic item;
                item.code = DiagnosticCode::Unsupported;
                item.message = std::string("Approximated layout: shown as plain content: ") + error.what();
                item.source_begin = item.source_end = source;
                unplaced.push_back(std::move(item));
            }
        }
    };
    if (options.preview && *options.preview &&
        !(options.preview_top >= 0 && options.preview_bottom > options.preview_top &&
          std::isfinite(options.preview_bottom)))
        throw std::invalid_argument("Invalid preview range");
    auto settings = options.page;
    if (options.stage && *options.stage) settings.stage_ready = *options.stage;
#ifdef BOOKCORE_TEST_LAYOUT_OBSERVATION
    if (settings.fixed_canvas) ++bookcore::test::observation.fixed_pages;
    else ++bookcore::test::observation.chapters;
#endif
    try {
        run(options.styles, settings, false);
        result.needs_fonts = !result.pending_fonts.empty();
    } catch (const FacesNeeded&) {
        platform.check_cancelled();
        // Something readable until the faces arrive: horizontal lines drawn
        // by the host, with formulae as their text.
        result.needs_fonts = true;
        result.font_error = font_error;
        settings.writing_mode = WritingMode::HorizontalTb;
        run(options.styles + "\n*{writing-mode:horizontal-tb!important;text-combine-upright:none!important}",
            settings, true);
    }
    result.missing_glyphs = missing_glyphs(result.scene);
    result.pending_fonts = merge_unicode_ranges(std::move(result.pending_fonts));
    result.missing_fonts = merge_unicode_ranges(std::move(result.missing_fonts));
    if (result.needs_fonts || !font_error.empty()) {
        LayoutDiagnostic fonts;
        fonts.code = font_error.empty() ? DiagnosticCode::FontsPending : DiagnosticCode::FontSupplyFailed;
        // Horizontal text without faces is complete in the host's own fonts.
        fonts.handling = result.needs_fonts ? DiagnosticHandling::Provisional : DiagnosticHandling::Substituted;
        fonts.message = font_error.empty() ? "Fonts are not available yet" : font_error;
        fonts.subject = format_unicode_ranges(result.pending_fonts);
        result.diagnostics.push_back(std::move(fonts));
    }
    if (result.missing_glyphs || !result.missing_fonts.empty()) {
        LayoutDiagnostic missing;
        missing.code = DiagnosticCode::FontsMissing;
        missing.handling = DiagnosticHandling::Substituted;
        missing.subject = format_unicode_ranges(result.missing_fonts);
        missing.message = "Glyphs drawn as missing";
        missing.count = static_cast<std::uint32_t>(std::min<std::size_t>(result.missing_glyphs, UINT32_MAX));
        result.diagnostics.push_back(std::move(missing));
    }
    for (const auto& warning : result.scene.warnings)
        if (std::ranges::find(plain, warning, &LayoutDiagnostic::message) == plain.end())
            result.diagnostics.push_back(classify_warning(warning));
    result.diagnostics.insert(result.diagnostics.end(), std::make_move_iterator(plain.begin()),
                              std::make_move_iterator(plain.end()));
    for (auto& item : unplaced) {
        result.scene.warnings.push_back(item.message);
        result.diagnostics.push_back(std::move(item));
    }
    return result;
}

std::vector<UnicodeRange> merge_unicode_ranges(std::vector<UnicodeRange> ranges) {
    std::sort(ranges.begin(), ranges.end(),
              [](const auto& a, const auto& b) { return a.first < b.first; });
    std::vector<UnicodeRange> merged;
    for (const auto& range : ranges) {
        if (!merged.empty() && range.first <= merged.back().last + 1)
            merged.back().last = std::max(merged.back().last, range.last);
        else
            merged.push_back(range);
    }
    return merged;
}

std::string format_unicode_ranges(const std::vector<UnicodeRange>& ranges) {
    std::string out;
    char buffer[32];
    for (const auto& range : ranges) {
        if (!out.empty()) out += ", ";
        if (range.first == range.last)
            std::snprintf(buffer, sizeof buffer, "U+%04X", static_cast<unsigned>(range.first));
        else
            std::snprintf(buffer, sizeof buffer, "U+%04X-%04X", static_cast<unsigned>(range.first),
                          static_cast<unsigned>(range.last));
        out += buffer;
    }
    return out;
}

LayoutDiagnostic unsupported_diagnostic(const UnsupportedLayout& error) {
    LayoutDiagnostic diagnostic;
    diagnostic.code = DiagnosticCode::Unsupported;
    diagnostic.handling = DiagnosticHandling::Rejected;
    diagnostic.subject = "layout";
    diagnostic.message = error.what();
    diagnostic.source_begin = error.source_begin;
    diagnostic.source_end = error.source_end;
    return diagnostic;
}
} // namespace bookcore::html::detail

namespace bookcore::html {

LayoutResult layout_chapter(const std::string& source, const std::string& path,
                            float width, float height, Platform& platform,
                            FontResolver resolve, LayoutOptions options) {
    detail::DispatchOptions dispatch;
    dispatch.page = std::move(options.page);
    dispatch.styles = std::move(options.reader_styles);
    dispatch.language = std::move(options.document_language);
    if (options.preview) {
        dispatch.preview = &options.preview;
        dispatch.preview_bottom = options.preview_bottom > 0 ? options.preview_bottom : height;
    }
    if (resolve)
        dispatch.fonts = [resolve = std::move(resolve)](std::uint32_t id, const Scene&) { return resolve(id); };
    auto dispatched = detail::dispatch_layout(source, path, width, height, platform, std::move(dispatch));
    if (dispatched.needs_fonts) {
        // This entry has no provisional result: report the font failure.
        throw UnsupportedLayout(dispatched.font_error.empty() ? "Layout requires fonts" : dispatched.font_error);
    }
    LayoutResult result;
    result.scene = std::move(dispatched.scene);
    result.diagnostics.writing_mode = dispatched.writing_mode;
    result.diagnostics.columns = dispatched.columns;
    result.diagnostics.items = std::move(dispatched.diagnostics);
    return result;
}

Scene layout(const std::string& source, const std::string& path, float width, float height, Platform& platform,
             const std::string& reader_styles, const std::string& document_language) {
    detail::DispatchOptions dispatch;
    dispatch.styles = reader_styles;
    dispatch.language = document_language;
    dispatch.page.continuous = true;
    return detail::dispatch_layout(source, path, width, height, platform, std::move(dispatch)).scene;
}

} // namespace bookcore::html

namespace bookcore::reader {
Page fixed_page(const std::string&,const std::string&,float,float,html::Platform&,const Options&);

Page layout(const std::string& source,const std::string& href,float width,float height,
            html::Platform& platform,const Options& options) {
    if (!options.fixed_media.empty()) return fixed_page(source,href,width,height,platform,options);
    html::detail::DispatchOptions dispatch;
    dispatch.page.continuous = options.continuous;
    dispatch.stack_vertical = true;
    dispatch.styles = options.styles;
    dispatch.language = options.language;
    dispatch.fonts = options.fonts;
    dispatch.supply = options.font_supply;
    dispatch.preview = options.preview ? &options.preview : nullptr;
    dispatch.preview_top = options.top;
    dispatch.preview_bottom = options.bottom;
    dispatch.stage = &options.stage;
    auto result = html::detail::dispatch_layout(source,href,width,height,platform,std::move(dispatch));
    Page page;
    page.scene = std::move(result.scene);
    auto& diag = page.diagnostics;
    diag.requested = {result.requested.vertical_rl, result.requested.vertical_lr,
                      result.requested.math, result.requested.columns};
    diag.needs_fonts = result.needs_fonts;
    diag.font_error = std::move(result.font_error);
    diag.missing_glyphs = result.missing_glyphs;
    diag.items = std::move(result.diagnostics);
    diag.pending_fonts = std::move(result.pending_fonts);
    diag.missing_fonts = std::move(result.missing_fonts);
    return page;
}
}
