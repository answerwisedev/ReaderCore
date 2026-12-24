#pragma once

#include "html_page_dom_internal.h"
#include <vector>

namespace bookcore::html::typeset::dom {

void table_blocks(std::vector<Block>& blocks, const Element& element, const Style& parent,
                  const MediaContext& media, std::size_t& cells);
void inline_block_content(Block& content, const Element& el, const Style& parent,
                          const MediaContext& media, float width, std::size_t& cells);
bool multicol_block(std::vector<Block>& blocks, const Element& element, const Style& parent,
                    const MediaContext& media, std::size_t& cells);
void fit_cell_child(Block& child, const MediaContext& media);
bool scroll_box(const Element& e, const MediaContext& media);
bool scroll_content(std::vector<Block>& blocks, const Element& container, const Style& style,
                    const MediaContext& media, std::size_t& cells);
bool flex_row(const Element& e);
bool flex_content(std::vector<Block>& blocks, const Element& container, const Style& style,
                  const MediaContext& media, std::size_t& cells);

} // namespace bookcore::html::typeset::dom
