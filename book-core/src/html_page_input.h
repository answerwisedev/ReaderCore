#pragma once

#include "book/core/html_document.h"
#include "book/core/html_pages.h"
#include "book/core/layout_diagnostics.h"

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace litehtml { class element; }

namespace bookcore::html::detail {
using DomVisitor = std::function<void(const std::shared_ptr<litehtml::element>&,
                                       Scene&&, const std::string&)>;
// Visit while the CSS document and its host container are both alive.
void with_styled_document(const std::string& source, const std::string& path,
                        float width, float height, Platform& platform,
                        const std::string& reader_styles, const std::string& language,
                        const LayoutStageCallback& stages, const DomVisitor& visitor,
                        std::optional<WritingMode> writing_mode = {});
// Vertical text or a formula has no faces to draw with.
struct FacesNeeded : std::invalid_argument {
    FacesNeeded() : std::invalid_argument("Layout needs font faces") {}
};
// What only the dispatcher asks of a layout.
struct PageSetup {
    // Called once with the styled document, before any layout.
    std::function<void(const std::shared_ptr<litehtml::element>&)> inspect;
    // A temporary page without faces: formulae appear as their text.
    bool plain_math = false;
    // Receives the scene's address, valid as long as the cursor lives. The
    // text is there before the first font request.
    const Scene** scene = nullptr;
    // Start tags of elements no page could hold, with how often: these are
    // shown plainly from the start. 0 is the body.
    const std::map<std::uint32_t, unsigned>* unplaceable = nullptr;
    // Receives the elements shown as plain content, with their source range.
    std::vector<LayoutDiagnostic>* plain = nullptr;
    // Without pages, vertical text still comes as pages below each other.
    bool stack_vertical = false;
    // Without pages, the chapter's first screens: called with the scene as
    // far as each of these heights, before the rest is composed.
    std::vector<float> preview_heights;
    std::function<void(const Scene&)> preview;
};
struct CursorAccess {
    static PageCursor open(const std::string& source, const std::string& path, float width, float height,
                           Platform& platform, FontResolver resolve, PageOptions options,
                           const std::string& styles, const std::string& language, const PageSetup& setup);
};
// Extract the registered Scene::svgs key and intrinsic dimensions for an inline <svg> element.
// An <audio> that only stands in for the standard player beside it.
bool placeholder_audio(const std::shared_ptr<litehtml::element>& element);
// The mark a computed text-emphasis-style draws; nothing for none.
std::optional<std::string> emphasis_mark(std::string style);
bool inline_svg_info(const litehtml::element& element, std::string& key, Box& intrinsic);
}
