#include "litehtml/css_parser.h"

#include <array>
#include <cassert>
#include <string>
#include <thread>
#include <vector>

int main()
{
    using litehtml::css_parser;

    const std::string shared =
        "@media screen { p.note { color: #123456; margin: 1em; } } "
        "@font-face { font-family: Demo; src: url(font.otf); }";
    const auto first = css_parser::parse_stylesheet(shared, true);
    const auto second = css_parser::parse_stylesheet(shared, true);
    assert(!first.empty());
    assert(first.size() == second.size());
    assert(first.front() == second.front());

    // CDO/CDC handling depends on the top-level flag, so the two variants must
    // never alias one cache entry even when the source bytes are identical.
    const auto nested = css_parser::parse_stylesheet(shared, false);
    assert(!nested.empty());
    assert(nested.front() != first.front());

    // A pathological stylesheet must not occupy the shared EPUB cache. Keeping
    // both results alive makes pointer identity an unambiguous miss signal.
    std::string oversized(256 * 1024 + 1, ' ');
    oversized += "p { color: red; }";
    const auto large_first = css_parser::parse_stylesheet(oversized, true);
    const auto large_second = css_parser::parse_stylesheet(oversized, true);
    assert(!large_first.empty());
    assert(!large_second.empty());
    assert(large_first.front() != large_second.front());

    // Concurrent misses may duplicate parsing work, but every caller must
    // observe the one entry that won insertion rather than retaining a private
    // tree. This is the path exercised by parallel chapter prefetch.
    const std::string concurrent =
        "@media screen { section.concurrent { padding: 7px; color: navy; } }";
    std::array<litehtml::raw_rule::ptr, 8> concurrent_rules;
    std::vector<std::thread> workers;
    for (auto& rule : concurrent_rules)
    {
        workers.emplace_back([&rule, &concurrent] {
            const auto parsed = css_parser::parse_stylesheet(concurrent, true);
            assert(!parsed.empty());
            rule = parsed.front();
        });
    }
    for (auto& worker : workers) worker.join();
    for (const auto& rule : concurrent_rules)
        assert(rule == concurrent_rules.front());

    // The entry cap is global across top-level and nested forms. Keep the old
    // pointer alive so a cache miss after deterministic LRU eviction cannot be
    // confused with allocator address reuse.
    const std::string oldest = "p.oldest { color: rgb(1, 2, 3); }";
    const auto oldest_first = css_parser::parse_stylesheet(oldest, true);
    assert(!oldest_first.empty());
    for (int index = 0; index < 40; ++index)
    {
        const auto parsed = css_parser::parse_stylesheet(
            "p.entry" + std::to_string(index) + " { margin: " +
                std::to_string(index) + "px; }",
            true);
        assert(!parsed.empty());
    }
    const auto oldest_after_entry_eviction = css_parser::parse_stylesheet(oldest, true);
    assert(oldest_after_entry_eviction.front() != oldest_first.front());

    // The independent source-byte budget must also evict even when the entry
    // count is small. Parsed trees are intentionally retained by this test.
    std::vector<std::string> budget_sources;
    std::vector<litehtml::raw_rule::vector> budget_rules;
    for (int index = 0; index < 5; ++index)
    {
        std::string source = "p.budget" + std::to_string(index) + "{color:red;}";
        source.append(220 * 1024, ' ');
        budget_sources.push_back(std::move(source));
        budget_rules.push_back(css_parser::parse_stylesheet(budget_sources.back(), true));
        assert(!budget_rules.back().empty());
    }
    const auto budget_first_again = css_parser::parse_stylesheet(budget_sources.front(), true);
    assert(budget_first_again.front() != budget_rules.front().front());
}
