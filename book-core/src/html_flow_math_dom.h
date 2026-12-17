#pragma once

#include "html_flow_dom_internal.h"
#include <memory>

namespace bookcore::html::flow::dom {

std::shared_ptr<const MathNode> math_formula(const Element& element, const Style& parent,
                                             WritingMode mode, const FlowMediaContext& media,
                                             const LinkInfo* link = nullptr);
Block math_block(const Element& e, std::shared_ptr<const MathNode> math,
                 const FlowMediaContext& media);

} // namespace bookcore::html::flow::dom
