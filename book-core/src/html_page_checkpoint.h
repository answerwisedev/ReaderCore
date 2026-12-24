#pragma once

#include "html_page_model.h"
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

namespace bookcore::html::typeset {

struct CheckpointPrefixReport {
    std::unordered_map<std::uint32_t, std::uint32_t> consumed;
    std::unordered_set<std::string> anchors;
    std::size_t link_bytes = 0;
};

struct CheckpointPrefixContext {
    const Scene& live_scene;
    const Axes& axes;
    std::size_t pages = 0;
    FragmentationPageSide opening = FragmentationPageSide::Any;
    FragmentationPageSide next_side = FragmentationPageSide::Any;
    const std::unordered_map<std::uint32_t, const TextNode*>& nodes;
    const std::unordered_set<std::uint32_t>& hidden_nodes;
    const std::unordered_set<std::uint32_t>& partly_hidden;
    const std::unordered_set<std::uint32_t>& header_nodes;
    const std::unordered_set<std::string_view>& marker_texts;
    const std::unordered_set<std::string>& image_sources;
    std::size_t max_link_bytes = 0;
    // Distinct generated-content texts, each terminated by NUL.
    const std::string& generated_corpus;
};

CheckpointPrefixReport validate_checkpoint_prefix(Scene& prefix,
                                                  const CheckpointPrefixContext& ctx);

} // namespace bookcore::html::typeset
