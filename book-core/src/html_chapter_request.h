#pragma once
// What a chapter's computed styles ask for, reported to hosts.

#include "book/core/book_core.h"

#include <functional>
#include <memory>
#include <optional>

namespace litehtml { class element; }

namespace bookcore::html::detail {

// Capabilities requested by the computed style of elements taking part in
// layout. display:none subtrees are skipped; visibility:hidden elements still
// shape, wrap and paginate, so they and their descendants are visited.
struct ChapterRequest {
    bool vertical_rl = false;
    bool vertical_lr = false;
    bool math = false;
    bool columns = false;
    bool vertical() const { return vertical_rl || vertical_lr; }
};

ChapterRequest scan_chapter_request(const std::shared_ptr<litehtml::element>& root,
                                    const std::function<void()>& check_cancelled = {});

} // namespace bookcore::html::detail
