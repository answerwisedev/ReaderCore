#include "html_chapter_request.h"

#include <litehtml/html.h>
#include <litehtml/html_tag.h>
#include <litehtml/utf8_strings.h>

#include <string>
#include <vector>

namespace bookcore::html::detail {

ChapterRequest scan_chapter_request(const std::shared_ptr<litehtml::element>& root,
                                    const std::function<void()>& check_cancelled) {
    ChapterRequest request;
    std::vector<std::shared_ptr<litehtml::element>> pending{root};
    while (!pending.empty()) {
        auto element = std::move(pending.back());
        pending.pop_back();
        if (!element || element->css().get_display() == litehtml::display_none) continue;
        if (check_cancelled) check_cancelled();
        if (const auto* name = element->get_tagName(); name && litehtml::lowcase(name) == "math")
            request.math = true;
        // Every node, text included, starts from column-width:auto (M3 A root
        // cause of e841659), so the walk needs no element-only exception.
        if (element->css().has_columns()) request.columns = true;
        if (const auto tag = std::dynamic_pointer_cast<litehtml::html_tag>(element)) {
            const auto mode = tag->keyword(litehtml::_id("writing-mode"));
            request.vertical_rl |= mode == "vertical-rl";
            request.vertical_lr |= mode == "vertical-lr";
        }
        const auto& children = element->children();
        // Reverse so the walk visits children in document order.
        for (auto child = children.rbegin(); child != children.rend(); ++child)
            pending.push_back(*child);
    }
    return request;
}

} // namespace bookcore::html::detail
