#include "book/core/html_layout.h"

#include <stdexcept>
#include <utility>

namespace bookcore::html {

FlowProbeResult try_open_flow(const std::string& source, const std::string& path,
                              float width, float height, Platform& platform,
                              FlowFontResolver resolve, FlowOptions options,
                              const std::string& reader_styles,
                              const std::string& language) {
    FlowProbeResult result;
    try {
        result.cursor.emplace(source, path, width, height, platform, std::move(resolve),
                              std::move(options), reader_styles, language);
    } catch (const FlowUnsupported& error) {
        platform.check_cancelled();
        result.rich_eligible = error.rich_eligible;
        result.fallback_reason = error.what();
    }
    return result;
}

AutoLayoutResult layout_auto(const std::string& source, const std::string& path,
                             float width, float height, Platform& platform,
                             FlowFontResolver resolve, AutoLayoutOptions options) {
    AutoLayoutResult result;
    if (options.engine == LayoutEnginePreference::RichOnly) {
        result.diagnostics.engine = ResolvedLayoutEngine::Rich;
        result.scene = layout(source, path, width, height, platform,
                              options.reader_styles, options.document_language);
        return result;
    }

    try {
        FlowCursor cursor(source, path, width, height, platform, std::move(resolve),
                          std::move(options.flow), options.reader_styles, options.document_language);
        result.diagnostics.engine = ResolvedLayoutEngine::Flow;
        result.diagnostics.writing_mode = cursor.writing_mode();
        result.diagnostics.columns = cursor.columns();
        result.scene = cursor.finish();
        return result;
    } catch (const FlowUnsupported& error) {
        platform.check_cancelled();
        if (options.engine != LayoutEnginePreference::Auto || !error.rich_eligible) throw;
        result.diagnostics.fallback_reason = error.what();
    }

    result.diagnostics.engine = ResolvedLayoutEngine::Rich;
    result.diagnostics.writing_mode = WritingMode::HorizontalTb;
    result.diagnostics.columns = {1, 0, 0, ColumnFill::Balance, false};
    result.scene = layout(source, path, width, height, platform,
                          options.reader_styles, options.document_language);
    return result;
}

} // namespace bookcore::html
