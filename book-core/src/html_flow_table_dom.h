#pragma once

#include "html_flow_dom_internal.h"
#include <vector>

namespace bookcore::html::flow::dom {

void table_blocks(std::vector<Block>& blocks, const Element& element, const Style& parent,
                  const FlowMediaContext& media, std::size_t& cells);

} // namespace bookcore::html::flow::dom
