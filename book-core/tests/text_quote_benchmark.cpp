#include "book/core/html_interaction.h"

#include <chrono>
#include <cstdint>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

namespace {
using namespace bookcore::html;

constexpr std::uint32_t paragraphs = 2048;
constexpr std::uint32_t stride = 4;

// Each paragraph has the same quote at the same UTF-8 offset, but unique
// context. Inserting one paragraph renumbers all the original text nodes.
Scene chapter(bool prepend) {
    Scene scene;
    for (std::uint32_t i = prepend ? 0 : 1; i <= paragraphs; ++i) {
        const auto label = std::to_string(10000 + i);
        const auto id = static_cast<std::uint32_t>(scene.text_nodes.size() + 1);
        scene.text_nodes.push_back({id,
            "清晨，江水渐暖。第" + label + "段：春天来了，岸边的第" + label + "棵柳树又绿了。"});
    }
    return scene;
}

bool measure(const Scene& scene, const std::vector<TextQuoteSelector>& selectors,
             const std::vector<TextRange>& expected, const char* name) {
    // Use one fresh index for the entire batch. Exclude construction, capture
    // and validation, but include any lazy work on the first lookup.
    const SceneTextIndex index(scene);
    std::vector<std::optional<TextQuoteResolution>> results(selectors.size());
    const auto start = std::chrono::steady_clock::now();
    for (std::size_t i = 0; i < selectors.size(); ++i)
        results[i] = index.resolve_selector(selectors[i]);
    const auto elapsed = std::chrono::steady_clock::now() - start;

    std::size_t correct = 0, missing = 0;
    for (std::size_t i = 0; i < results.size(); ++i) {
        if (!results[i]) ++missing;
        else if (results[i]->range == expected[i]) ++correct;
    }
    std::cout << name << " nodes=" << scene.text_nodes.size()
              << " correct=" << correct << '/' << results.size()
              << " wrong=" << results.size() - correct - missing << " unresolved=" << missing
              << " batch_ms=" << std::chrono::duration<double, std::milli>(elapsed).count() << '\n';
    return correct == results.size();
}
}  // namespace

int main() {
    using namespace bookcore::html;
    const auto original = chapter(false);
    const SceneTextIndex source(original);
    const auto hits = source.find_text("春天来了", paragraphs);
    if (hits.size() != paragraphs) return 2;
    std::vector<TextQuoteSelector> selectors;
    std::vector<TextRange> expected;
    for (std::size_t i = 0; i < hits.size(); i += stride) {
        selectors.push_back(source.capture_selector(hits[i]).value());
        expected.push_back(hits[i]);
    }

    const bool same = measure(original, selectors, expected, "unchanged");
    for (auto& range : expected) {
        ++range.start.node;
        ++range.end.node;
    }
    const bool moved = measure(chapter(true), selectors, expected, "repeated_quote_after_insert");
    return same && moved ? 0 : 1;
}
