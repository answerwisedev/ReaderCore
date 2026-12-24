#pragma once

#include "html_page_dom_internal.h"
#include <memory>

namespace bookcore::html::typeset::dom {

std::shared_ptr<const MathNode> math_formula(const Element& element, const Style& parent,
                                             WritingMode mode, const MediaContext& media,
                                             const LinkInfo* link = nullptr);
Block math_block(const Element& e, std::shared_ptr<const MathNode> math,
                 const MediaContext& media);

} // namespace bookcore::html::typeset::dom
