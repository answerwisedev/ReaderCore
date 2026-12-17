#pragma once

#include "book/core/html_document.h"

namespace litehtml { class element; }

namespace bookcore::html::detail {
using FlowVisitor = std::function<void(const std::shared_ptr<litehtml::element>&,
                                       Scene&&, const std::string&)>;
// Visit while the CSS document and its host container are both alive.
void with_flow_document(const std::string& source, const std::string& path,
                        float width, float height, Platform& platform,
                        const std::string& reader_styles, const std::string& language,
                        const LayoutStageCallback& stages, const FlowVisitor& visitor);
// Extract the registered Scene::svgs key and intrinsic dimensions for an inline <svg> element.
bool inline_svg_info(const litehtml::element& element, std::string& key, Box& intrinsic);
}
