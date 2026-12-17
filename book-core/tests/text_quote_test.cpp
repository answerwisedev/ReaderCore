#if defined(NDEBUG)
#error "Text quote tests require assertions"
#endif

#include "book/core/html_interaction.h"

#include <cassert>
#include <limits>
#include <string>
#include <thread>
#include <vector>

namespace {
using namespace bookcore::html;

Scene chapter(const std::string& text, std::uint32_t id = 1) {
    Scene scene;
    scene.text_nodes.push_back({id, text});
    return scene;
}

TextRange range(std::uint32_t start, std::uint32_t end, std::uint32_t id = 1) {
    return {{id, start}, {id, end}};
}

// Exercise both API paths and the same storage boundary used by native shells.
void check(const Scene& scene, const TextQuoteSelector& selector, TextQuoteStatus status,
           TextRange expected = {}, TextQuoteMatch match = TextQuoteMatch::Hint) {
    const auto bytes = serialize_text_quote_selector(selector);
    const auto saved = deserialize_text_quote_selector(bytes);
    assert(saved && *saved == selector);
    const SceneTextIndex index(scene);
    const auto verify = [&](const std::optional<TextQuoteResolution>& result) {
        assert(result.has_value() == (status == TextQuoteStatus::Resolved));
        if (result) assert(result->range == expected && result->match == match);
    };
    const auto indexed = index.resolve_selector_detailed(*saved);
    const auto direct = resolve_text_quote_detailed(scene, *saved);
    assert(indexed.status == status && direct.status == status);
    verify(indexed.resolution);
    verify(direct.resolution);
    verify(index.resolve_selector(*saved));
    verify(resolve_text_quote(scene, *saved));
    assert(serialize_text_quote_selector(*saved) == bytes);
}

void repeated_quotes() {
    using enum TextQuoteStatus;
    const auto original = chapter("left X right");
    const auto quote = capture_text_quote(original, range(5, 6)).value();
    check(original, quote, Resolved, range(5, 6));
    check(chapter("left X revised"), quote, Resolved, range(5, 6), TextQuoteMatch::Exact);
    // Old location still contains X. Neither proximity nor order breaks a tie.
    check(chapter("xxxx X yyyy X"), quote, Ambiguous);
    check(chapter("left X right left X right", 9), quote, Ambiguous);
    // Two equally weak candidates must not prevent a later unique winner.
    check(chapter("xxxx X yyyy X left X revised"), quote, Resolved, range(19, 20),
          TextQuoteMatch::Exact);
    // Unchanged, repeated paragraphs retain a verified same-edition DOM hint.
    check(chapter("left X right left X right"), quote, Resolved, range(5, 6));
    // A quote that used to occupy the entire chapter has no external evidence.
    const auto whole = capture_text_quote(chapter("同文"), range(0, 6)).value();
    check(chapter("同文同文"), whole, Ambiguous);
    const auto overlap = capture_text_quote(chapter("aaa"), range(0, 3)).value();
    check(chapter("aaaa"), overlap, Ambiguous);
    const auto bare = capture_text_quote(original, range(5, 6), 0).value();
    check(chapter("xxxx X yyyy X"), bare, Ambiguous);
    check(chapter("xxxx X"), bare, Resolved, range(5, 6), TextQuoteMatch::Exact);
    check(chapter("left Y right"), bare, NotFound);
    check(chapter("left  right"), quote, NotFound);
    // A single matching full window can prove uniqueness on either side.
    check(chapter("X left X right"), quote, Resolved, range(7, 8), TextQuoteMatch::Exact);
    const auto last = capture_text_quote(chapter("left X"), range(5, 6)).value();
    check(chapter("X left X"), last, Resolved, range(7, 8), TextQuoteMatch::Exact);
}

void legacy_batch() {
    // Emitted by b0b44b9 for "abXcd", selecting X with two bytes of context.
    const std::vector<std::uint8_t> bytes = {
        'B', 'Q', 'A', '1', 1, 0, 0, 0,
        1, 0, 0, 0, 2, 0, 0, 0, 1, 0, 0, 0, 3, 0, 0, 0,
        2, 0, 0, 0, 'a', 'b', 2, 0, 0, 0, 'X', 'c',
        2, 0, 0, 0, 'b', 'X', 2, 0, 0, 0, 'c', 'd', 1, 0, 0, 0, 'X',
    };
    const auto saved = deserialize_text_quote_selector(bytes).value();
    assert(capture_text_quote(chapter("abXcd"), range(2, 3), 2) == saved);
    const auto changed = chapter("zzXaaabXcd");
    const SceneTextIndex index(changed);
    // Concurrent first uses share the same immutable stream.
    std::vector<std::thread> workers;
    for (int i = 0; i < 8; ++i) {
        workers.emplace_back([&] {
            const auto restored = index.resolve_selector(saved);
            assert(restored && restored->range == range(7, 8));
            assert(index.find_text("X").at(1) == restored->range);
            const auto captured = index.capture_selector(restored->range, 2);
            assert(captured && captured->exact == "X");
        });
    }
    for (auto& worker : workers) worker.join();
    assert(serialize_text_quote_selector(saved) == bytes);
}

void points_and_boundaries() {
    using enum TextQuoteStatus;
    const auto start = capture_text_quote(chapter("起点"), range(0, 0)).value();
    const auto end = capture_text_quote(chapter("终点"), range(6, 6)).value();
    check(chapter("序起点"), start, Resolved, range(3, 3), TextQuoteMatch::Context);
    check(chapter("序终点"), end, Resolved, range(9, 9), TextQuoteMatch::Context);
    check(chapter("序起点起点"), start, Ambiguous);
    const auto point = capture_text_quote(chapter("abcd"), range(2, 2)).value();
    check(chapter("abXd abcd abcd"), point, Ambiguous);
    check(chapter("abXd abcd"), point, Resolved, range(7, 7), TextQuoteMatch::Context);
    check(chapter("zzzz"), point, NotFound);
    const auto empty = capture_text_quote(chapter("abcd"), range(2, 2), 0).value();
    check(chapter("zzzz"), empty, NotFound);

    // UTF-8 limits clip both sides at whole scalars, even at the size_t limit.
    const auto scene = chapter("a😀中𠀀b");
    const auto clipped = capture_text_quote(scene, range(5, 8), 4).value();
    assert(clipped.start.prefix == "😀" && clipped.end.suffix == "𠀀");
    assert(clipped.start.suffix == "中" && clipped.end.prefix == "中");
    const auto full = capture_text_quote(scene, range(5, 8),
        std::numeric_limits<std::size_t>::max()).value();
    assert(full.start.prefix == "a😀" && full.end.suffix == "𠀀b");
    assert(full.start.suffix == "中𠀀b" && full.end.prefix == "a😀中");
    check(chapter("前😀中𠀀后"), clipped, Resolved, range(7, 10), TextQuoteMatch::Exact);
}

void edits_and_long_ranges() {
    using enum TextQuoteStatus;
    const auto variant = capture_text_quote(chapter("甲臺，乙臺。"), range(12, 15)).value();
    // An edit can leave an unrelated exact occurrence elsewhere.
    check(chapter("甲臺，乙台。"), variant, Ambiguous);
    check(chapter("甲臺，乙台。后记。"), variant, Ambiguous);
    check(chapter("新序甲臺，乙台。", 7), variant, Ambiguous);
    const auto punctuation = capture_text_quote(chapter("甲臺。乙臺。"), range(12, 15)).value();
    check(chapter("甲臺。乙台。"), punctuation, Ambiguous);
    const auto single = capture_text_quote(chapter("乙臺。"), range(3, 6)).value();
    check(chapter("乙台。", 2), single, Resolved, range(3, 6, 2), TextQuoteMatch::Context);

    const std::string body = "BEGIN" + std::string(70000, 'x') + "END";
    const auto large = chapter("left" + body + "right");
    const auto bounded = capture_text_quote(large, range(4, 70012), 8).value();
    assert(!bounded.exact_complete && bounded.exact.empty());
    check(large, bounded, Resolved, range(4, 70012));
    check(chapter("new left" + body + "right"), bounded, Resolved,
          range(8, 70016), TextQuoteMatch::Context);
    // Independent endpoint fallback cannot guess between repeated starts or ends.
    check(chapter("new left" + body + "right leftBEGINxxx"), bounded, Ambiguous);
    check(chapter("new left" + body + "right xxxxxENDright"), bounded, Ambiguous);
    check(chapter("leftright"), bounded, NotFound);
    check(chapter("rightleft"), bounded, NotFound);
}
} // namespace

int main() {
    {
        const std::string soft = "\xC2\xAD";
        auto scene = chapter("  UN" + soft);
        scene.text_nodes.push_back({2, "expected  " + soft + "  change. Un-expected. Unexpected"});
        const SceneTextIndex index(scene);
        const auto matches = index.find_text("unexpected");
        assert(matches.size() == 2);
        assert((matches.front() == TextRange{{1, 2}, {2, 8}}));
        assert(index.selected_text(matches.front().start, matches.front().end) == "UN" + soft + "expected");
        assert(index.find_text("un" + soft + "expected") == matches);
        assert(index.find_text("unexpected CHANGE").size() == 1);
        assert(index.find_text("un-expected").size() == 1);
        assert(index.find_text("unexpected", 1).size() == 1);
        assert(index.find_text("  " + soft).empty());
        assert(index.find_text("un").at(0).end.offset == 4);
        const auto runs = chapter("aaaaab aaab aaab");
        const SceneTextIndex repeated(runs);
        assert((repeated.find_text("aaab") == std::vector<TextRange>{
            range(2, 6), range(7, 11), range(12, 16)}));
        assert(repeated.find_text("aa").size() == 4);
    }
    repeated_quotes();
    legacy_batch();
    points_and_boundaries();
    edits_and_long_ranges();
}
