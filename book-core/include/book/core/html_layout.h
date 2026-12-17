#pragma once

#include "book/core/html_document.h"
#include "book/core/html_flow.h"

#include <optional>
#include <string>

namespace bookcore::html {

enum class LayoutEnginePreference { Auto, FlowOnly, RichOnly };
enum class ResolvedLayoutEngine { Flow, Rich };

struct LayoutDiagnostics {
    ResolvedLayoutEngine engine = ResolvedLayoutEngine::Flow;
    // Non-empty when Auto falls back from Flow to Rich, recording why Flow declined.
    std::string fallback_reason;
    WritingMode writing_mode = WritingMode::HorizontalTb;
    FlowColumnLayout columns{1, 0, 0, ColumnFill::Balance, false};
};

struct AutoLayoutOptions {
    LayoutEnginePreference engine = LayoutEnginePreference::Auto;
    FlowOptions flow;
    std::string reader_styles;
    std::string document_language;
};

struct FlowProbeResult {
    std::optional<FlowCursor> cursor;
    std::string fallback_reason;
    bool rich_eligible = false;
    [[nodiscard]] bool supported() const { return cursor.has_value(); }
};

struct AutoLayoutResult {
    Scene scene;
    LayoutDiagnostics diagnostics;
};

// Probe Flow without throwing on unsupported Flow structures. Host cancellation
// and unexpected runtime errors propagate unchanged.
FlowProbeResult try_open_flow(const std::string& source, const std::string& path,
                              float width, float height, Platform& platform,
                              FlowFontResolver resolve, FlowOptions options = {},
                              const std::string& reader_styles = {},
                              const std::string& language = {});

// Auto retries Rich only for eligible horizontal FlowUnsupported failures.
// Inspect diagnostics before accepting the result.
AutoLayoutResult layout_auto(const std::string& source, const std::string& path,
                             float width, float height, Platform& platform,
                             FlowFontResolver resolve, AutoLayoutOptions options = {});

} // namespace bookcore::html
